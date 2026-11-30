// English names in the menus at their real width (the PS1 patch's SF_VWF, done on the PC).
//
// The menus print item / skill / Persona / demon names into background maps: grids of 16-bit
// cell indices, one 8x12 small-font cell per glyph (TileMapWriteRow, PC 0x421490: src, dst,
// base, count), which libgs' GsSortFastBg (PC 0x5496d0: GsBG, GsOT, otz) turns into one textured
// quad per cell. A name field is ten cells, so the English names, written into the name tables
// as their first ten glyphs (english.c), were cut there.
//
// Here the row writer is watched: when its source is a name's head (data/en/sf_names.bin: by
// the head's address in the name tables, else by its bytes when only one name has that head),
// the row is remembered with the cells it wrote. When the map holding the row is drawn and the
// cells are still those, the cells are hidden for that draw and the whole name is drawn instead
// as quads of the same packet type, each glyph cut to its ink (left column and width from the
// font page), squeezed horizontally when the name is wider than its field. The quads are linked
// into the layer's OT entry before the layer's own cells, so they are drawn after them.
#include "rt.h"
#include "paths.h"
#include <stdlib.h>
#include <string.h>

int vwf_menu_on;
static int sf_log;          // P1_SFLOG: log the rows found and drawn

#define F_SORTBG   0x5496d0u
#define WORK_PTR   0xa65288u     // libgs packet work pointer
#define DRAW_OFSX  0xa65330u
#define DRAW_OFSY  0xa65334u
#define PKT        0x2cu         // the textured quad GsSortFastBg emits per cell
#define HEAD       10
#define NGLYPH     215           // one bank of the small font (base = bank * 215)
#define MAXROWS    512
#define MAXTEXT    96
#define KEYMAX     48            // a menu label row (labels below) is matched on up to this many cells
#define AT_CELL    0xfe          // in a label's text: the next byte is the cell its word starts at

struct name { uint32_t addr; uint8_t head[KEYMAX], hlen, len, label; uint8_t text[MAXTEXT]; };
static struct name *names, *labels;
static int nnames, nlabels;
static uint8_t metric[NGLYPH];   // left << 4 | width (0 = blank)

struct row {
    uint32_t dst;                // guest address of the first cell
    uint16_t count, n;           // the field (cells) and the cells written
    int32_t base;
    uint16_t vals[KEYMAX];
    const struct name *name;
};
static struct row rows[MAXROWS];
static int next_slot;

void sf_names_load(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/sf_names.bin", path_en());
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t magic[4];
    uint32_t n = 0;
    if (fread(magic, 1, 4, f) != 4 || memcmp(magic, "P1SF", 4) || fread(metric, 1, NGLYPH, f) != NGLYPH ||
        fread(&n, 4, 1, f) != 1 || n > 4096) { fclose(f); return; }
    names = calloc(n ? n : 1, sizeof *names);
    for (uint32_t k = 0; names && k < n; k++) {
        struct name *m = &names[nnames];
        if (fread(&m->addr, 4, 1, f) != 1 || fread(m->head, 1, HEAD, f) != HEAD || fread(&m->len, 1, 1, f) != 1) break;
        if (m->len > MAXTEXT || fread(m->text, 1, m->len, f) != m->len) break;
        m->hlen = 0;
        while (m->hlen < HEAD && m->head[m->hlen] != 0xff) m->hlen++;
        if (m->len) nnames++;
    }
    // menu label rows (tools/menu_text.tsv kind "row"): "LBLS", u32 count, {u8 key length, key
    // (the Japanese row as written, up to its FF), u8 text length, text (small-font codes; AT_CELL n
    // starts the next word at cell n)}
    uint32_t nl = 0;
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "LBLS", 4) && fread(&nl, 4, 1, f) == 1 && nl <= 1024) {
        labels = calloc(nl ? nl : 1, sizeof *labels);
        for (uint32_t k = 0; labels && k < nl; k++) {
            struct name *m = &labels[nlabels];
            if (fread(&m->hlen, 1, 1, f) != 1 || m->hlen > KEYMAX || fread(m->head, 1, m->hlen, f) != m->hlen) break;
            if (fread(&m->len, 1, 1, f) != 1 || m->len > MAXTEXT || fread(m->text, 1, m->len, f) != m->len) break;
            m->label = 1;
            if (m->hlen && m->len) nlabels++;
        }
    }
    fclose(f);
    sf_log = getenv("P1_SFLOG") != NULL;
    if (rt_trace || sf_log) fprintf(stderr, "menu names: %d\n", nnames);
}

static const struct name *find_name(uint32_t src) {
    for (int k = 0; k < nnames; k++)
        if (names[k].addr == src) return &names[k];
    uint8_t b[HEAD];
    int n = 0;
    while (n < HEAD && (b[n] = RD8(src + (uint32_t)n)) != 0xff) n++;
    if (!n) return 0;
    const struct name *hit = 0;
    for (int k = 0; k < nnames; k++) {
        const struct name *m = &names[k];
        if (m->hlen != n || memcmp(m->head, b, (size_t)n)) continue;
        if (hit && (hit->len != m->len || memcmp(hit->text, m->text, m->len))) return 0;   // ambiguous
        hit = m;
    }
    return hit;
}

// a menu label row: the whole row as written, up to its FF
static const struct name *find_label(uint32_t src, int written) {
    if (written > KEYMAX) return 0;
    for (int k = 0; k < nlabels; k++) {
        const struct name *m = &labels[k];
        if (m->hlen != written) continue;
        int i = 0;
        while (i < written && RD8(src + (uint32_t)i) == m->head[i]) i++;
        if (i == written) return m;
    }
    return 0;
}

// TileMapWriteRow's entry (ecx src, edx dst, [esp+4] base, [esp+8] count): remember name rows
void sf_record(void) {
    uint32_t src = ECX, dst = EDX;
    int32_t base = (int32_t)RD32(ESP + 4u);
    uint16_t count = (uint16_t)RD32(ESP + 8u);
    if (!count) return;
    uint16_t written = 0;                   // the cells this call writes (it stops at FF)
    while (written < count && RD8(src + written) != 0xff) written++;
    uint32_t end = dst + 2u * written;
    for (int k = 0; k < MAXROWS; k++)       // a write over a remembered row retires it
        if (rows[k].dst && rows[k].dst < end && dst < rows[k].dst + 2u * rows[k].n) rows[k].dst = 0;
    const struct name *m = find_name(src);
    if (!m) m = find_label(src, written);
    if (!m && sf_log && getenv("P1_SFROWS")) {          // test: every row no table knows
        fprintf(stderr, "sf_row: src %08x count %u:", src, count);
        for (int i = 0; i < written && i < 48; i++) fprintf(stderr, " %02x", RD8(src + (uint32_t)i));
        fprintf(stderr, "\n");
    }
    if (!m) return;
    if (!m->label && sf_log && getenv("P1_SFSWAP")) {            // test: draw another name (by index) in its place
        int k = atoi(getenv("P1_SFSWAP"));
        if (k >= 0 && k < nnames) m = &names[k];
    }
    int slot = -1;
    for (int k = 0; k < MAXROWS && slot < 0; k++)
        if (!rows[k].dst) slot = k;
    if (slot < 0) { slot = next_slot; next_slot = (next_slot + 1) % MAXROWS; }
    struct row *r = &rows[slot];
    r->dst = dst; r->count = count; r->base = base; r->name = m;
    r->n = 0;
    while (r->n < count && r->n < (m->label ? KEYMAX : HEAD)) {
        uint8_t c = RD8(src + r->n);
        if (c == 0xff) break;
        r->vals[r->n++] = (uint16_t)(c + base);
    }
    if (!m->label && count > HEAD && r->n == HEAD) r->dst = 0;   // a wider field than a name's: not a name row
    if (sf_log && r->dst) {
        extern uint8_t vwf_name_ascii[256];
        char t[MAXTEXT + 1];
        for (int i = 0; i <= m->len; i++) t[i] = i < m->len ? (char)(vwf_name_ascii[m->text[i]] ? vwf_name_ascii[m->text[i]] : ' ') : 0;
        fprintf(stderr, "sf_record: '%s' src %08x dst %08x base %d count %u by %s (caller %08x)\n", t,
                src, dst, base, count, m->addr == src ? "address" : "bytes", RD32(ESP));
    }
}

struct bgdraw {
    uint32_t attr, cells, entry;
    int cellw, cellh, clipx, clipy, clipw, cliph;
    uint8_t r, g, b;
};

static void quad(const struct bgdraw *d, int x0, int x1, int y0, int y1, uint32_t value, int u0, int u1, int v0, int v1) {
    uint32_t c = d->cells + value * 8u;
    int cu = RD8(c), cv = RD8(c + 1);
    uint32_t w = RD32(WORK_PTR);
    WR32(WORK_PTR, w + PKT);
    WR32(w, RD32(w) | 0x80000000u);
    if (d->attr & 0x40) WR8(w + 7, 0xf1);
    else { WR8(w + 4, d->r); WR8(w + 5, d->g); WR8(w + 6, d->b); WR8(w + 7, 0xf0); }
    if (d->attr & 0x40000000u) WR8(w + 7, RD8(w + 7) | 2);
    static const uint8_t X[4] = { 0x08, 0x12, 0x1c, 0x24 };
    for (int k = 0; k < 4; k++) {
        WR16(w + X[k], (uint16_t)((k & 1) ? x1 : x0));
        WR16(w + X[k] + 2, (uint16_t)((k & 2) ? y1 : y0));
    }
    // texture coordinates: v0 +0c/+0e, v1 +16/+18, v2 +20/+22, v3 +28/+2a
    WR16(w + 0x0c, (uint16_t)(cu + u0)); WR16(w + 0x0e, (uint16_t)(cv + v0));
    WR16(w + 0x16, (uint16_t)(cu + u1)); WR16(w + 0x18, (uint16_t)(cv + v0));
    WR16(w + 0x20, (uint16_t)(cu + u0)); WR16(w + 0x22, (uint16_t)(cv + v1));
    WR16(w + 0x28, (uint16_t)(cu + u1)); WR16(w + 0x2a, (uint16_t)(cv + v1));
    WR16(w + 0x10, RD16(c + 2));                                    // clut
    WR16(w + 0x1a, (uint16_t)(RD8(c + 6) & 0x1f));                  // tpage
    if (d->attr & 0x2000000u) WR8(w + 0x1b, RD8(w + 0x1b) | 1);
    else if (d->attr & 0x1000000u) WR8(w + 0x1a, RD8(w + 0x1a) | 0x80);
    uint32_t e = RD32(d->entry), t = RD32(w);
    WR32(w, (t & 0x80000000u) | (e & 0x7fffffffu));
    WR32(d->entry, (e & 0x80000000u) | (w & 0x7fffffffu));
}

static int advance(uint8_t code, int gap, int space) {
    if (code >= NGLYPH || !metric[code]) return space;
    return (metric[code] & 15) + gap;
}

// one remembered row, at screen (x, y)
static void draw_row(const struct bgdraw *d, const struct row *r, int x, int y) {
    const struct name *m = r->name;
    int field = r->count * d->cellw, gap = 1, space = 4, w = 0;
    for (int tier = 0; tier < 3; tier++) {
        gap = tier ? 0 : 1;
        space = tier == 2 ? 2 : tier ? 3 : 4;
        w = 0;
        for (int i = 0; i < m->len; i++) w += advance(m->text[i], gap, space);
        w -= gap;
        if (w <= field) break;
    }
    int y0 = y, y1 = y + d->cellh, v0 = 0;
    if (y0 < d->clipy) { v0 = d->clipy - y0; y0 = d->clipy; }
    if (y1 > d->clipy + d->cliph) y1 = d->clipy + d->cliph;
    if (y1 <= y0) return;
    int v1 = v0 + (y1 - y0);
    int pen = 0;
    for (int i = 0; i < m->len; i++) {
        uint8_t code = m->text[i];
        int a = advance(code, gap, space);
        if (code < NGLYPH && metric[code]) {
            int left = metric[code] >> 4, wd = metric[code] & 15;
            int gx0 = x + (w > field ? pen * field / w : pen);
            int gx1 = x + (w > field ? (pen + wd) * field / w : pen + wd);
            if (gx1 <= gx0) gx1 = gx0 + 1;
            if (gx0 >= d->clipx && gx1 <= d->clipx + d->clipw)
                quad(d, gx0, gx1, y0, y1, (uint32_t)(code + r->base), left, left + wd, v0, v1);
        }
        pen += a;
    }
}

// a label row: each word at the cell its Japanese word started at, proportional, squeezed only when
// wider than the room up to the next word (or the row's end)
static void draw_label(const struct bgdraw *d, const struct row *r, int x, int y, int limit) {
    const struct name *m = r->name;
    int y0 = y, y1 = y + d->cellh, v0 = 0;
    if (y0 < d->clipy) { v0 = d->clipy - y0; y0 = d->clipy; }
    if (y1 > d->clipy + d->cliph) y1 = d->clipy + d->cliph;
    if (y1 <= y0) return;
    int v1 = v0 + (y1 - y0);
    for (int i = 0; i < m->len;) {
        int cell = 0;
        if (m->text[i] == AT_CELL && i + 1 < m->len) { cell = m->text[i + 1]; i += 2; }
        int j = i;                                           // the word: up to the next AT_CELL
        while (j < m->len && m->text[j] != AT_CELL) j++;
        int next = j + 1 < m->len ? m->text[j + 1] : limit;
        int room = (next - cell) * d->cellw - (j < m->len ? 4 : 0);
        int w = 0;
        for (int k = i; k < j; k++) w += advance(m->text[k], 1, 4);
        w -= 1;
        int pen = 0, wx = x + cell * d->cellw;
        for (int k = i; k < j; k++) {
            uint8_t code = m->text[k];
            int a = advance(code, 1, 4);
            if (code < NGLYPH && metric[code]) {
                int left = metric[code] >> 4, wd = metric[code] & 15;
                int gx0 = wx + (w > room && room > 0 ? pen * room / w : pen);
                int gx1 = wx + (w > room && room > 0 ? (pen + wd) * room / w : pen + wd);
                if (gx1 <= gx0) gx1 = gx0 + 1;
                if (gx0 >= d->clipx && gx1 <= d->clipx + d->clipw)
                    quad(d, gx0, gx1, y0, y1, (uint32_t)(code + r->base), left, left + wd, v0, v1);
            }
            pen += a;
        }
        i = j;
    }
}

// GsSortFastBg's entry (ecx GsBG, edx GsOT, [esp+4] otz): 1 = drawn here (with the original)
int sf_sort(void) {
    static int busy;
    if (busy || !nnames) return 0;
    uint32_t bg = ECX, ot = EDX, otz = RD32(ESP + 4u);
    struct bgdraw d;
    d.attr = RD32(bg);
    if (d.attr & 0x80000000u || d.attr & 0xc00000u) return 0;   // hidden, or flipped
    d.attr &= ~0xc00000u;
    uint32_t map = RD32(bg + 0x14u);
    d.cellw = RD8(map); d.cellh = RD8(map + 1);
    int ncw = RD16(map + 2), nch = RD16(map + 4);
    d.cells = RD32(map + 8u);
    uint32_t idx = RD32(map + 0xcu), idx_end = idx + 2u * (uint32_t)ncw * (uint32_t)nch;
    if (d.cellw != 8 || d.cellh != 12 || !ncw || !nch) return 0;

    static int mine[MAXROWS];
    int nmine = 0;
    for (int k = 0; k < MAXROWS; k++) {
        struct row *r = &rows[k];
        if (!r->dst || r->dst < idx || r->dst + 2u * r->n > idx_end || (r->dst - idx) & 1) continue;
        // the cells still hold the row - or all of it moved to another colour bank (a menu
        // highlights its selected row by rewriting the cells with another base): follow it
        int delta = (int)RD16(r->dst) - (int)r->vals[0], same = delta % NGLYPH == 0;
        for (int i = 0; i < r->n && same; i++) same = (int)RD16(r->dst + 2u * i) == (int)r->vals[i] + delta;
        if (!same) { r->dst = 0; continue; }
        if (delta) {
            r->base += delta;
            for (int i = 0; i < r->n; i++) r->vals[i] = (uint16_t)(r->vals[i] + delta);
        }
        mine[nmine++] = k;
    }
    if (!nmine) return 0;

    // the OT entry, as GsSortFastBg finds it
    uint32_t len = RD32(ot), z = otz & 0xffffu;
    if (len < 31 && z >= (1u << len)) z = (1u << len) - 1u;
    z = (z - RD16(ot + 8u)) & 0xffffu;
    d.entry = RD32(ot + 4u) + z * 4u;
    d.clipx = (int16_t)RD16(bg + 4) - (int16_t)RD16(bg + 0x18) + (int32_t)RD32(DRAW_OFSX);
    d.clipy = (int16_t)RD16(bg + 6) - (int16_t)RD16(bg + 0x1a) + (int32_t)RD32(DRAW_OFSY);
    d.clipw = (int16_t)RD16(bg + 8); d.cliph = (int16_t)RD16(bg + 0xa);
    d.r = RD8(bg + 0x10); d.g = RD8(bg + 0x11); d.b = RD8(bg + 0x12);
    int scx = (int16_t)RD16(bg + 0xc), scy = (int16_t)RD16(bg + 0xe);
    int tw = ncw * d.cellw, th = nch * d.cellh;

    for (int j = 0; j < nmine; j++) {
        const struct row *r = &rows[mine[j]];
        uint32_t p = (r->dst - idx) / 2u;
        int sx = (int)(p % (uint32_t)ncw) * d.cellw - scx, sy = (int)(p / (uint32_t)ncw) * d.cellh - scy;
        sx = ((sx % tw) + tw) % tw;
        sy = ((sy % th) + th) % th;
        if (sx >= d.clipw + d.cellw) sx -= tw;
        if (sy >= d.cliph + d.cellh) sy -= th;
        if (r->name->label) {
            // the room: the row's field, but not past the next remembered row on the same line
            // (a settings label and its options are two rows)
            int limit = r->n > r->count ? r->n : r->count;
            uint32_t line = (r->dst - idx) / 2u / (uint32_t)ncw;
            for (int o = 0; o < nmine; o++) {
                const struct row *q = &rows[mine[o]];
                if (q->dst > r->dst && (q->dst - idx) / 2u / (uint32_t)ncw == line && (int)(q->dst - r->dst) / 2 < limit)
                    limit = (int)(q->dst - r->dst) / 2;
            }
            draw_label(&d, r, d.clipx + sx, d.clipy + sy, limit);
        }
        else draw_row(&d, r, d.clipx + sx, d.clipy + sy);
        if (sf_log) fprintf(stderr, "sf_sort: bg %08x row %08x at %d,%d (%d glyphs)\n", bg, r->dst, d.clipx + sx, d.clipy + sy, r->name->len);
    }

    // the layer itself, with the rows' cells hidden
    static uint16_t saved[MAXROWS][KEYMAX];
    for (int j = 0; j < nmine; j++) {
        const struct row *r = &rows[mine[j]];
        for (int i = 0; i < r->n; i++) { saved[j][i] = RD16(r->dst + 2u * i); WR16(r->dst + 2u * i, 0xffff); }
    }
    busy = 1;
    PUSH32(otz);
    ECX = bg; EDX = ot;
    rt_call(F_SORTBG, MAGIC_RET);
    busy = 0;
    for (int j = 0; j < nmine; j++) {
        const struct row *r = &rows[mine[j]];
        for (int i = 0; i < r->n; i++) WR16(r->dst + 2u * i, saved[j][i]);
    }
    return 1;
}

// The dialogue interpreters' name inserts (MsgStep cases 8-11: item, skill, demon, Persona; PC
// 0x47941a / 0x4210c3 / 0x4e1f03, after `left = 10`): edi points at the record's ten-glyph head.
// A longer English name is copied whole into a scratch buffer and read from there.
void sf_insert(int copy) {
    static uint32_t scratch[3];
    if (!nnames) return;
    const struct name *m = 0;
    for (int k = 0; k < nnames && !m; k++)
        if (names[k].addr == EDI) m = &names[k];
    if (!m || m->len <= HEAD) return;
    if (!scratch[copy]) scratch[copy] = hostobj_alloc(MAXTEXT + 4);
    for (int i = 0; i < m->len; i++) WR8(scratch[copy] + (uint32_t)i, m->text[i]);
    WR8(scratch[copy] + m->len, 0xff);
    EDI = scratch[copy];
    WR8(ESI + 0x35u, m->len);
    if (sf_log) fprintf(stderr, "sf_insert: copy %d, name at %08x, %d glyphs\n", copy, m->addr, m->len);
}

// Battle messages (the BTLP text system, vwf_btl.c): a name insert is copied into one of seven
// 24-byte slots at 0x6391e0 (0x52e6c0: bytes >= 0x80 get an 0x80 lead; 0x52e6f0: as they are),
// at most 8 or 10 glyphs, and the reader is pointed at the slot (`mov [esi+0xc], slot`,
// 0x52f97f..0x52fa03). A long name is also written whole, in the same encoding, to a buffer of
// our own, and the reader is pointed there while the slot still holds that name's head.
#define BSLOTS     0x6391e0u
#define BSLOT_SIZE 0x18u
#define BSLOT_N    7
#define BBUF       96u
static uint32_t bbuf;
static struct { int on; uint8_t head[4]; } bslot[BSLOT_N];

void btl_name_copy(int lead) {
    uint32_t dst = ECX, src = EDX;
    if (dst < BSLOTS || dst >= BSLOTS + BSLOT_N * BSLOT_SIZE || (dst - BSLOTS) % BSLOT_SIZE) return;
    int k = (int)((dst - BSLOTS) / BSLOT_SIZE);
    bslot[k].on = 0;
    if (!nnames) return;
    const struct name *m = find_name(src);
    if (!m || m->len <= HEAD) return;
    if (!bbuf) bbuf = hostobj_alloc(BSLOT_N * BBUF);
    uint32_t o = bbuf + (uint32_t)k * BBUF, n = 0;
    for (int i = 0; i < m->len && n + 3 < BBUF; i++) {
        if (lead && m->text[i] >= 0x80) WR8(o + n++, 0x80);
        WR8(o + n++, m->text[i]);
    }
    WR8(o + n, 0xff);
    for (int i = 0; i < 4; i++) bslot[k].head[i] = RD8(o + (uint32_t)i);
    bslot[k].on = 1;
    if (sf_log) fprintf(stderr, "btl_name_copy: slot %d, name at %08x, %d glyphs\n", k, m->addr, m->len);
}

// the reader entering a slot: the whole name when the slot still holds its head
uint32_t btl_name_slot(uint32_t slot) {
    int k = (int)((slot - BSLOTS) / BSLOT_SIZE);
    if (k < 0 || k >= BSLOT_N || !bslot[k].on || !bbuf) return slot;
    for (int i = 0; i < 4; i++)
        if (RD8(slot + (uint32_t)i) != bslot[k].head[i]) { bslot[k].on = 0; return slot; }
    return bbuf + (uint32_t)k * BBUF;
}

// vwf_btl.c: is p inside one of those whole-name buffers?
int btl_name_buf(uint32_t p) { return bbuf && p >= bbuf && p < bbuf + BSLOT_N * BBUF; }

// Battle object text (the enemy list, the status and result windows, the skill / item / demon
// boards): rows of {u16 x, u16 y, u32 string, u8 cells, ...} drawn one 8 px small-font cell per
// byte by 0x51b250 (sprites) and 0x51b4a0 (quads). The names in them are the 10-byte heads the
// battle code copies. A row whose bytes are the head of a longer name is drawn whole: the reader
// gets the full name from a buffer of our own, the loop runs for all of its glyphs, and each glyph
// is placed at its proportional pen (left edge of its ink), tightened and then squeezed into the
// row's own room (cells * 8 px) when wider.
static uint32_t rowbuf;
static int row_on, row_len;
static int16_t row_x[MAXTEXT];

uint32_t btl_row_seen;           // the last frame a battle text row was drawn (host.c P1_BATTLEKEYS)

// Battle small-font labels the translation has English for (data/en/btl_labels.bin, tools/
// install_english.py battle_labels(): the ANALYZE personalities...): "P1BL", u32 count, then
// {u32 PC address, u8 length, small-font codes}, by address. Drawn like a name, with the row's
// cells plus 16 px of room (the gap to the next column).
static struct name *blabels;
static int nblabels;

void btl_labels_load(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/btl_labels.bin", path_en());
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t magic[4];
    uint32_t n = 0;
    if (fread(magic, 1, 4, f) == 4 && !memcmp(magic, "P1BL", 4) && fread(&n, 4, 1, f) == 1 && n <= 4096) {
        blabels = calloc(n ? n : 1, sizeof *blabels);
        for (uint32_t k = 0; blabels && k < n; k++) {
            struct name *m = &blabels[nblabels];
            if (fread(&m->addr, 4, 1, f) != 1 || fread(&m->len, 1, 1, f) != 1) break;
            if (m->len > MAXTEXT || fread(m->text, 1, m->len, f) != m->len) break;
            if (m->len) nblabels++;
        }
    }
    fclose(f);
}

static const struct name *find_blabel(uint32_t a) {
    int lo = 0, hi = nblabels - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (blabels[mid].addr == a) return &blabels[mid];
        if (blabels[mid].addr < a) lo = mid + 1; else hi = mid - 1;
    }
    return 0;
}

// the label or cut name a battle string stands for, and its room in px (0: none)
static const struct name *btl_whole(uint32_t str, int cells, int *room) {
    const struct name *m = find_blabel(str);
    if (m) {
        if (cells <= 0) { cells = 0; while (cells < 16 && RD8(str + (uint32_t)cells) != 0xff) cells++; }
        *room = cells * 8 + 16;
        return m;
    }
    if (!nnames || (cells > 0 && cells < HEAD)) return 0;
    int n = 0;
    while (n < HEAD && RD8(str + (uint32_t)n) != 0xff) n++;
    if (n != HEAD) return 0;                         // only a cut name fills all ten bytes
    m = find_name(str);
    if (!m || m->len <= HEAD) return 0;
    *room = (cells > 0 ? cells : HEAD) * 8;
    return m;
}

static uint32_t row_layout(const struct name *m, int room, uint32_t str);

uint32_t btl_row_begin(uint32_t str, uint32_t row) {
    extern uint32_t frame_counter;
    btl_row_seen = frame_counter;
    row_on = 0;
    int room = 0;
    const struct name *m = btl_whole(str, RD8(row + 8u), &room);
    return m ? row_layout(m, room, str) : str;
}

// 0x5223b0 (ecx string, to FF): the CONTACT panel's text (the demon's name, its personalities),
// each glyph a GTE-projected quad at x = X + (i + corner) * 8
uint32_t btl_obj_begin(uint32_t str) {
    row_on = 0;
    int room = 0;
    const struct name *m = vwf_menu_on ? btl_whole(str, 0, &room) : 0;
    return m ? row_layout(m, room, str) : str;
}
uint32_t btl_obj_x(uint32_t i, uint32_t corner) { return row_on && i < (uint32_t)row_len ? (uint32_t)(row_x[i] + 8 * (int)corner) : (i + corner) * 8u; }

static uint32_t row_layout(const struct name *m, int room, uint32_t str) {
    if (!rowbuf) rowbuf = hostobj_alloc(MAXTEXT + 4);
    int gap = 1, space = 4, w = 0;
    for (int tier = 0; tier < 3; tier++) {
        gap = tier ? 0 : 1;
        space = tier == 2 ? 2 : tier ? 3 : 4;
        w = 0;
        for (int i = 0; i < m->len; i++) w += advance(m->text[i], gap, space);
        w -= gap;
        if (w <= room) break;
    }
    int pen = 0;
    for (int i = 0; i < m->len; i++) {
        uint8_t code = m->text[i];
        int left = code < NGLYPH ? metric[code] >> 4 : 0;
        int at = w > room ? pen * room / w : pen;
        row_x[i] = (int16_t)(at - left);
        pen += advance(code, gap, space);
        WR8(rowbuf + (uint32_t)i, code);
    }
    WR8(rowbuf + (uint32_t)m->len, 0xff);
    row_len = m->len;
    row_on = 1;
    if (sf_log) fprintf(stderr, "btl_row: %08x -> name at %08x, %d glyphs, %d px in %d\n", str, m->addr, m->len, w, room);
    return rowbuf;
}

int btl_row_n(uint32_t row) { return row_on ? row_len : RD8(row + 8u); }

uint32_t btl_row_x(uint32_t i) { return row_on && i < (uint32_t)row_len ? (uint32_t)(int32_t)row_x[i] : i * 8u; }

// The name entry's family and given names at eight letters (the PS1 patch's name/long_names.asm).
// The name screen keeps eight u16 glyph cells per field (family 0x657f9c, given 0x657fac); retail
// writes five of them into the 10-byte save slots as 16 px glyphs (0x539096..). With English on,
// the slots get one English font byte per letter (ASCII + 0x68; the interpreters read these
// inserts through their text path, where 88-E6 are English), then FF 01, as on the PS1. A slot
// written before this keeps its form: the readers (sf_name_left) only lift the five-glyph limit
// for a slot with a terminator and no two-byte lead.
static void name_compact(uint32_t dst, uint32_t cells) {
    extern uint8_t vwf_fw_ascii[0x800];
    for (uint32_t i = 0; i < 10; i++) WR8(dst + i, 0);
    int len = 0;
    for (int i = 0; i < 8; i++)
        if (RD16(cells + 2u * (uint32_t)i)) len = i + 1;
    for (int i = 0; i < len; i++) {
        uint16_t g = RD16(cells + 2u * (uint32_t)i);
        uint8_t a = !g ? ' ' : g < 0x800 && vwf_fw_ascii[g] ? vwf_fw_ascii[g] : '?';
        WR8(dst + (uint32_t)i, (uint8_t)(a + 0x68));
    }
    WR8(dst + (uint32_t)len, 0xff);
    WR8(dst + (uint32_t)len + 1, 0x01);
}

void name_save_compact(void) {
    uint32_t slot = RD32(0x647f68u);
    name_compact(slot, 0x657f9cu);                           // family
    name_compact(slot + 0xau, 0x657facu);                    // given
}

// NameEntryComplete (0x53a1b0): every field must hold something, in any of its eight cells
int name_complete(void) {
    static const uint32_t field[3] = { 0x657f9cu, 0x657facu, 0x657fbcu };
    for (int f = 0; f < 3; f++) {
        int any = 0;
        for (uint32_t i = 0; i < 8 && !any; i++) any = RD16(field[f] + 2u * i) != 0;
        if (!any) return 0;
    }
    return 1;
}

// the interpreters' family / given name inserts, once edi points at the slot: a compact slot is
// read to its FF instead of five glyphs
void sf_name_left(void) {
    uint8_t b0 = RD8(EDI);
    if (b0 < 0x88 || b0 == 0xff) return;                     // a 16 px glyph form (older save)
    for (uint32_t i = 0; i < 10; i++)
        if (RD8(EDI + i) == 0xff) { WR8(ESI + 0x35u, 10); return; }
}
