// Files and drives. The game looks for its CD by drive type and volume label, then reads data
// files from it; save files (Perdata.*) live next to the program.
//   Q:\...           -> the disc contents (P1_CD, default data/cd), read-only
//   C:\PERSONA\...   -> the save folder (P1_SAVE, default save)
//   relative paths   -> the save folder (the game's working directory)
#include "win32.h"
#include "paths.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir_host(p) _mkdir(p)
#else
#include <unistd.h>
#define mkdir_host(p) mkdir(p, 0755)
#endif

#define CD_LETTER 'Q'
static char cd_root[512], save_root[512];

void files_init(void) {
    snprintf(cd_root, sizeof cd_root, "%s", path_cd());
    snprintf(save_root, sizeof save_root, "%s", path_save());
    mkdir_host(save_root);
}

#ifndef _WIN32
// Windows file names ignore case; the game asks for "snd\opse1_0.seq" where the disc has
// SND/OPSE1_0.SEQ. On a case-sensitive file system a path that does not exist as written is looked
// up one component at a time, each matched without regard to case below the part that exists.
// Answers are remembered (the sound and battle files are asked for again and again).
#include <dirent.h>
#include <strings.h>
static struct { char from[600], to[600]; } fold_cache[128];
static int fold_next;

static void fold_case(char *path, size_t cap) {
    struct stat st;
    if (stat(path, &st) == 0) return;
    for (int k = 0; k < 128; k++)
        if (fold_cache[k].from[0] && !strcmp(fold_cache[k].from, path)) { snprintf(path, cap, "%s", fold_cache[k].to); return; }
    char from[600];
    snprintf(from, sizeof from, "%s", path);
    // the longest prefix that exists as written
    size_t ok = strlen(path);
    while (ok > 0) {
        while (ok > 0 && path[ok] != '/') ok--;
        if (ok == 0) break;
        char save = path[ok];
        path[ok] = 0;
        int there = stat(path, &st) == 0;
        path[ok] = save;
        if (there) break;
        ok--;
    }
    char out[600];
    size_t n = 0;
    if (ok) { memcpy(out, path, ok); n = ok; } else if (path[0] == '/') { out[0] = '/'; n = 1; ok = 1; }
    out[n] = 0;
    const char *p = path + ok;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = strchr(p, '/');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char part[256];
        if (len >= sizeof part) return;
        memcpy(part, p, len); part[len] = 0;
        char found[256] = "";
        DIR *d = opendir(n ? out : ".");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d)))
                if (!strcasecmp(de->d_name, part)) { snprintf(found, sizeof found, "%s", de->d_name); break; }
            closedir(d);
        }
        if (!found[0]) return;                       // not there in any case: keep the path as asked
        n += (size_t)snprintf(out + n, sizeof out - n, "%s%s", n && out[n - 1] != '/' ? "/" : "", found);
        if (n >= sizeof out) return;
        p += len;
    }
    snprintf(path, cap, "%s", out);
    snprintf(fold_cache[fold_next].from, sizeof fold_cache[0].from, "%s", from);
    snprintf(fold_cache[fold_next].to, sizeof fold_cache[0].to, "%s", out);
    fold_next = (fold_next + 1) % 128;
}
#else
static void fold_case(char *path, size_t cap) { (void)path; (void)cap; }
#endif

static int map_path_raw(const char *g, char *out, size_t cap, int *on_cd);
static int map_path(const char *g, char *out, size_t cap, int *on_cd) {
    int r = map_path_raw(g, out, cap, on_cd);
    if (r) fold_case(out, cap);
    return r;
}

// Map a guest path to a host path; returns 0 if it is outside every mapped area.
static int map_path_raw(const char *g, char *out, size_t cap, int *on_cd) {
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", g);
    char *semi = strchr(tmp, ';');                 // ISO 9660 version suffix "FILE.BIN;1"
    if (semi) *semi = 0;
    for (char *c = tmp; *c; c++) if (*c == '\\') *c = '/';
    const char *rest;
    *on_cd = 0;
    if ((tmp[0] == CD_LETTER || tmp[0] == CD_LETTER + 32) && tmp[1] == ':') {
        rest = tmp + 2; *on_cd = 1;
        if (*rest == '/') rest++;
        snprintf(out, cap, "%s/%s", cd_root, rest);
        // English: a file the overlay replaces (data/en, case-insensitive like the disc) wins
        extern int english_on;
        if (english_on) {
            char en[600], up[512];
            size_t k = 0;
            for (; rest[k] && k + 1 < sizeof up; k++) up[k] = (rest[k] >= 'a' && rest[k] <= 'z') ? (char)(rest[k] - 32) : rest[k];
            up[k] = 0;
            snprintf(en, sizeof en, "%s/%s", path_en(), up);
            struct stat st;
            if (stat(en, &st) == 0) snprintf(out, cap, "%s", en);
        }
    } else if (tmp[1] == ':') {
        rest = tmp + 2;
        if (!strncmp(rest, "/PERSONA/", 9) || !strncmp(rest, "/persona/", 9)) rest += 9;
        else if (*rest == '/') rest++;
        const char *slash = strrchr(rest, '/');
        snprintf(out, cap, "%s/%s", save_root, slash ? slash + 1 : rest);
    } else {
        snprintf(out, cap, "%s/%s", save_root, tmp[0] == '/' ? tmp + 1 : tmp);
    }
    return 1;
}

int files_map(const char *guest, char *host, size_t cap) {
    int on_cd;
    return map_path(guest, host, cap, &on_cd);
}

struct gfile { FILE *f; int console; };

DEF(CreateFileA) {
    const char *g = gstr(a[0]);
    char host[1024]; int on_cd;
    map_path(g, host, sizeof host, &on_cd);
    uint32_t access = a[1], disp = a[4];
    const char *mode;
    int writing = (access & 0x40000000u) != 0;
    if (on_cd && writing) { last_error = 5; return INVALID_HANDLE; }
    struct stat st;
    int exists = stat(host, &st) == 0;
    switch (disp) {
    case 1: if (exists) { last_error = 80; return INVALID_HANDLE; } mode = "w+b"; break;  // CREATE_NEW
    case 2: mode = "w+b"; break;                                                          // CREATE_ALWAYS
    case 3: if (!exists) { last_error = ERROR_FILE_NOT_FOUND; goto fail; } mode = writing ? "r+b" : "rb"; break;
    case 4: mode = exists ? (writing ? "r+b" : "rb") : "w+b"; break;                       // OPEN_ALWAYS
    case 5: if (!exists) { last_error = ERROR_FILE_NOT_FOUND; goto fail; } mode = "w+b"; break;
    default: last_error = ERROR_INVALID_PARAMETER; return INVALID_HANDLE;
    }
    FILE *f = fopen(host, mode);
    if (!f) { last_error = ERROR_FILE_NOT_FOUND; goto fail; }
    struct gfile *gf = calloc(1, sizeof *gf);
    gf->f = f;
    if (rt_trace) fprintf(stderr, "CreateFileA(\"%s\") -> %s\n", g, host);
    last_error = (disp == 4 || disp == 2) && exists ? ERROR_ALREADY_EXISTS : 0;
    return handle_new(H_FILE, gf);
fail:
    if (rt_trace) fprintf(stderr, "CreateFileA(\"%s\") -> %s: not found\n", g, host);
    return INVALID_HANDLE;
}

static struct gfile std_files[3];
DEF(GetStdHandle) {
    int k = a[0] == 0xfffffff6u ? 0 : a[0] == 0xfffffff5u ? 1 : a[0] == 0xfffffff4u ? 2 : -1;
    if (k < 0) return INVALID_HANDLE;
    static uint32_t h[3];
    if (!h[k]) { std_files[k].console = 1; std_files[k].f = k == 0 ? stdin : k == 1 ? stdout : stderr; h[k] = handle_new(H_FILE, &std_files[k]); }
    return h[k];
}
DEF(SetStdHandle) { UNUSED_ARGS; return 1; }
DEF(GetFileType) { struct gfile *f = handle_get(a[0], H_FILE); return !f ? 0 : f->console ? 2 : 1; }
DEF(SetHandleCount) { return a[0]; }

DEF(ReadFile) {
    struct gfile *f = handle_get(a[0], H_FILE);
    if (!f) { last_error = ERROR_INVALID_HANDLE; return 0; }
    if (a[2] && (a[1] + a[2] > MEM_SIZE || a[1] + a[2] < a[1])) rt_fatal("ReadFile into bad buffer %08x+%x", a[1], a[2]);
    size_t n = a[2] ? fread(MEM + a[1], 1, a[2], f->f) : 0;
    if (a[3]) WR32(a[3], (uint32_t)n);
    return 1;
}
DEF(WriteFile) {
    struct gfile *f = handle_get(a[0], H_FILE);
    if (!f) { last_error = ERROR_INVALID_HANDLE; return 0; }
    size_t n = fwrite(MEM + a[1], 1, a[2], f->f);
    if (a[3]) WR32(a[3], (uint32_t)n);
    return 1;
}
DEF(SetFilePointer) {
    struct gfile *f = handle_get(a[0], H_FILE);
    if (!f) { last_error = ERROR_INVALID_HANDLE; return 0xffffffffu; }
    int64_t off = (int32_t)a[1];
    if (a[2]) off = (int64_t)(((uint64_t)RD32(a[2]) << 32) | a[1]);
    int whence = a[3] == 0 ? SEEK_SET : a[3] == 1 ? SEEK_CUR : SEEK_END;
    if (fseek(f->f, (long)off, whence)) { last_error = 131; return 0xffffffffu; }
    long pos = ftell(f->f);
    if (a[2]) WR32(a[2], 0);
    return (uint32_t)pos;
}
DEF(SetEndOfFile) {
    struct gfile *f = handle_get(a[0], H_FILE);
    if (!f) return 0;
    fflush(f->f);
#ifdef _WIN32
    return _chsize(_fileno(f->f), ftell(f->f)) == 0;
#else
    return ftruncate(fileno(f->f), ftell(f->f)) == 0;
#endif
}
DEF(FlushFileBuffers) { struct gfile *f = handle_get(a[0], H_FILE); if (f) fflush(f->f); return 1; }
int thread_close(uint32_t h);
DEF(CloseHandle) {
    struct gfile *f = handle_get(a[0], H_FILE);
    if (f) { if (!f->console) { fclose(f->f); free(f); } handle_close(a[0]); return 1; }
    if (thread_close(a[0])) return 1;
    if (handle_get(a[0], H_MODULE)) { handle_close(a[0]); return 1; }
    last_error = ERROR_INVALID_HANDLE;
    return 0;
}
DEF(GetFileAttributesA) {
    char host[1024]; int on_cd;
    map_path(gstr(a[0]), host, sizeof host, &on_cd);
    struct stat st;
    if (stat(host, &st)) { last_error = ERROR_FILE_NOT_FOUND; return 0xffffffffu; }
    uint32_t attr = (st.st_mode & S_IFDIR) ? 0x10u : 0x20u;
    if (on_cd) attr |= 1u;     // read-only
    return attr;
}
DEF(DeleteFileA) {
    char host[1024]; int on_cd;
    map_path(gstr(a[0]), host, sizeof host, &on_cd);
    if (on_cd) { last_error = 5; return 0; }
    return remove(host) == 0;
}

// ---------------------------------------------------------------- drives
static int drive_of(uint32_t p) {
    if (!p) return 'C';
    int c = RD8(p);
    return c >= 'a' && c <= 'z' ? c - 32 : c;
}
DEF(GetDriveTypeA) {
    int d = drive_of(a[0]);
    if (d == CD_LETTER) return 5;        // DRIVE_CDROM
    if (d == 'C') return 3;              // DRIVE_FIXED
    return 1;                            // DRIVE_NO_ROOT_DIR
}
DEF(GetVolumeInformationA) {
    int d = drive_of(a[0]);
    if (d != CD_LETTER && d != 'C') { last_error = 21; return 0; }   // ERROR_NOT_READY
    if (a[1]) gstrcpy(a[1], d == CD_LETTER ? "Persona" : "SYSTEM", a[2]);
    if (a[3]) WR32(a[3], 0x19990226u);
    if (a[4]) WR32(a[4], 255);
    if (a[5]) WR32(a[5], 0);
    if (a[6]) gstrcpy(a[6], d == CD_LETTER ? "CDFS" : "NTFS", a[7]);
    return 1;
}

const struct impl FILES_IMPL[] = {
#define K(name, n) API("KERNEL32.DLL", name, n)
    K(CreateFileA, 7), K(GetStdHandle, 1), K(SetStdHandle, 2), K(GetFileType, 1), K(SetHandleCount, 1),
    K(ReadFile, 5), K(WriteFile, 5), K(SetFilePointer, 4), K(SetEndOfFile, 1), K(FlushFileBuffers, 1),
    K(CloseHandle, 1), K(GetFileAttributesA, 1), K(DeleteFileA, 1), K(GetDriveTypeA, 1),
    K(GetVolumeInformationA, 8),
#undef K
    { 0 }
};
