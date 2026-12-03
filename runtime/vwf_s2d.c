// English in the town's text objects (the PS1 S2D interpreter 0x8009B2F4, compiled at 0x4bf850 on
// the PC): the street banner, the city map's place labels. The PS1 patch does this in
// src/asm/s2d/vwf_text2.asm; here:
//  * the interpreter's entry swaps a string msg_text.bin has English for (msg_text.c);
//  * the glyph decoder (0x4bf5a0) takes 88..FE as single bytes, the English font's characters
//    (only 80..87 lead the 16 px font's two-byte glyphs);
//  * the glyph put (0x4bf640, ecx = object, edx = glyph) draws an English character at its real
//    width: the object's current line is composed in a buffer of its own, every 16 x 16 cell the
//    character touches is converted and queued for VRAM, and a cell drawn for the first time gets
//    the sprite record retail gives each glyph. A line clips at the object's width (no wrap).
// Object fields (from the retail glyph put): +0x06 sprite count, +0x10 palette row, +0x12 cell
// cursor, +0x1c sprite records (8 bytes: u, v, clut, x, y), +0x1c4 / +0x1c6 the cells' VRAM origin,
// +0x1c8 / +0x1ca the CLUT, +0x1d8 columns. VRAM holds 15 cells per row.
#include "rt.h"
#include <string.h>

int vwf_glyph(int ch, const uint8_t **rows);
#define ENGLISH_BIAS 0x68
#define INK 1
#define SHADOW 2
#define F_UPLOAD 0x4b5350u            // (ecx src, edx x, stack y, w, h; ret 0xc)
#define RING     0x622330u            // retail's cell pixel ring (0x80 per cell, 0x1680 bytes)
#define RING_POS 0x6281b0u
#define MAXCOLS  16

static struct s2d_line {
    uint32_t obj;
    int line, pen, next_cell;          // next_cell: the cursor this line left (else a new line)
    uint32_t made;                     // cells of the line that have a sprite record
    uint8_t img[16][MAXCOLS * 16 + 16];
} lines[8];
static int victim;

static struct s2d_line *line_of(uint32_t obj) {
    for (int k = 0; k < 8; k++)
        if (lines[k].obj == obj) return &lines[k];
    struct s2d_line *l = &lines[victim];
    victim = (victim + 1) % 8;
    memset(l, 0, sizeof *l);
    l->obj = obj;
    l->next_cell = -1;
    return l;
}

static void put_cell(uint32_t obj, struct s2d_line *l, int cols, int col) {
    int cell = l->line * cols + col;
    // the cell's pixels: 4bpp, two pixels a byte, low nibble first
    uint32_t pos = RD32(RING_POS), src = RING + pos;
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x += 2)
            WR8(src + (uint32_t)y * 8u + (uint32_t)x / 2u, (uint8_t)(l->img[y][col * 16 + x] | l->img[y][col * 16 + x + 1] << 4));
    pos += 0x80;
    WR32(RING_POS, pos >= 0x1680 ? 0 : pos);
    int vx = (cell % 15) * 4 + (int16_t)RD16(obj + 0x1c4), vy = (cell / 15) * 16 + (int16_t)RD16(obj + 0x1c6);
    uint32_t a = EAX, c = ECX, d = EDX;
    PUSH32(16u);
    PUSH32(4u);
    PUSH32((uint32_t)(uint16_t)vy);
    ECX = src;
    EDX = (uint32_t)(uint16_t)vx;
    rt_call(F_UPLOAD, MAGIC_RET);
    EAX = a; ECX = c; EDX = d;
    if (l->made & (1u << col)) return;
    l->made |= 1u << col;
    // its sprite record, as retail's glyph put writes it
    uint32_t n = RD16(obj + 0x6), rec = obj + 0x1c + n * 8;
    WR8(rec, (uint8_t)((((cell % 15) * 4 + (RD16(obj + 0x1c4) & 63)) * 4) & 0xff));
    WR8(rec + 1, (uint8_t)(((cell / 15) * 16 + (RD16(obj + 0x1c6) & 0xff)) & 0xff));
    WR16(rec + 2, (uint16_t)(((RD16(obj + 0x1ca) + RD16(obj + 0x10)) << 6) | ((RD16(obj + 0x1c8) >> 4) & 63)));
    WR16(rec + 4, (uint16_t)((cell % cols) << 4));
    WR16(rec + 6, (uint16_t)((cell / cols) << 4));
    WR16(obj + 0x6, (uint16_t)(n + 1));
}

// the glyph put's entry: 1 when it drew an English character (the caller returns), else 0
int s2d_glyph(void) {
    uint32_t obj = ECX, code = EDX & 0xffffu;
    if (code < 0x88 || code > 0xfe) return 0;
    int cols = (int16_t)RD16(obj + 0x1d8);
    if (cols <= 0 || cols > MAXCOLS) return 0;
    struct s2d_line *l = line_of(obj);
    int cell = (int16_t)RD16(obj + 0x12);
    if (cell != l->next_cell) {                      // a new line (string start, line feed, clear)
        l->line = cell / cols;
        l->pen = (cell % cols) * 16;
        l->made = (1u << (cell % cols)) - 1u;        // cells before the cursor are not ours
        memset(l->img, 0, sizeof l->img);
    }
    const uint8_t *rows = 0;
    int adv = vwf_glyph((int)code - ENGLISH_BIAS, &rows);
    if (l->pen + adv <= cols * 16 && rows) {         // a character that would cross the strip is skipped
        for (int r = 0; r < 16; r++) {
            uint32_t bits = (uint32_t)rows[r] << 8;
            for (int b = 0; bits && b < 16; b++)
                if (bits & (0x8000u >> b)) {
                    int x = l->pen + b;
                    l->img[r][x] = INK;
                    if (r + 1 < 16 && x + 1 < MAXCOLS * 16 + 16 && !l->img[r + 1][x + 1]) l->img[r + 1][x + 1] = SHADOW;
                }
        }
        int c0 = l->pen / 16, c1 = (l->pen + adv) / 16;   // the shadow may reach one pixel further
        if (c1 >= cols) c1 = cols - 1;
        for (int c = c0; c <= c1; c++) put_cell(obj, l, cols, c);
        l->pen += adv;
    }
    l->next_cell = l->line * cols + (l->pen + 15) / 16;
    WR16(obj + 0x12, (uint16_t)l->next_cell);
    return 1;
}
