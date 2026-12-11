#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"

/* HD item pictures (test, 2026-12-05). See docs/hd-items.md; the research behind it is
 * docs/hd-item-icons-research.md.
 *
 * An item picture with an upscaled copy in `hd-items\` beside the DLL is drawn from that copy at
 * the window's resolution. A picture without one is drawn as the game draws it.
 *
 * Why it has to be drawn this way. D2GL draws every Glide sprite into one framebuffer at the
 * game's size (1068x800) and upscales that to the window, so a 28x28 gem can never hold more than
 * 28x28 pixels there. After the upscale, D2GL draws its own objects at the window's resolution in
 * one call: HD text, the HD cursor, item quantities and HD tooltip boxes (the "mod layer"). The HD
 * pictures are drawn just before that call, on D2GL's render thread, so tooltips, text and the
 * cursor stay on top of them.
 *
 * The parts:
 *   - Game thread (ui_zoom.c's thunks and vertex hooks call in here). An image call from the
 *     interface is looked up by a key: an FNV-1a hash of its DC6 frame (width, height, length and
 *     the encoded bytes, which D2 keeps in memory as they are in the file) and, for a recoloured
 *     item, of the 256-byte colour remap passed with the call. A hit becomes an entry in the
 *     frame's list, with the box its vertices are drawn at. When the same picture was drawn at the
 *     same place the frame before and nothing was drawn over it, its own vertices are not handed to
 *     D2GL, so no low-resolution edge shows around the HD copy. Anything else drawn after the first
 *     entry is kept as a box too: something that may cover an earlier picture.
 *   - The frame's list is handed over at the buffer swap. D2GL's game thread then releases the
 *     semaphore of the command buffer the frame went into, and its render thread waits on that
 *     semaphore before drawing the frame. Both calls go through glide3x's imports, so the list is
 *     tied to the semaphore on release and picked up on the wait: the render thread draws exactly
 *     the list of the frame it draws.
 *   - Render thread. glide3x's glDrawElements import is hooked. When the program in use is D2GL's
 *     mod program (it has u_FontTexture), the frame's pictures are drawn first, with a program,
 *     vertex array and textures of our own, through the mod program's u_MVP (game coordinates to
 *     the window). Every piece of GL state touched is put back.
 *
 * Off unless aspect.cfg says `hd_items = on` (or `dump`, which also writes each item picture
 * without an HD copy to hd-items\seen\ for the offline tool). */

typedef unsigned long long u64;

#define MAX_W          128          /* larger images are not item pictures */
#define MAX_H          160
#define LIST_SLOTS     8
#define MAX_ENTRIES    2048
#define CELL_CACHE     1024         /* a power of two */
#define SEEN_SIZE      4096         /* a power of two */
#define MAX_DUMPS      2000
#define SEM_MAP        8
#define DRAWMODE_NORMAL 5

#define FNV_OFFSET     0xcbf29ce484222325ULL
#define FNV_PRIME      0x100000001b3ULL

void **redirect_import(HMODULE module, const char *dll, const char *symbol, void *with,
                       void **out_original);

/* --- The setting --------------------------------------------------------------------------------- */

static volatile LONG wanted;        /* 0 off, 1 on, 2 on and dump */
/* aspect.cfg's other hd_items_* lines, all on unless turned off:
     hd_items_translucent  pictures the game draws see-through (ethereal items, the socket frame)
                           are drawn in HD the same way
     hd_items_covers       a picture drawn over an HD picture (an icon on a belt potion) is drawn
                           again over the HD copy, instead of the HD copy being given up
     hd_items_shots        a few screenshots for the test, in hd-items\shots\
     hd_items_gamma        the game's gamma (D2GL's u_Gamma table) applied to the HD pictures too */
static volatile BOOL opt_translucent = TRUE, opt_covers = TRUE, opt_shots = TRUE, opt_gamma = TRUE;

/* `value`: bits 0-1 the mode; bit 2 hd_items_translucent = off, bit 3 hd_items_covers = off,
   bit 4 hd_items_shots = off, bit 5 hd_items_gamma = off (aspect.c). */
void hd_items_set_wanted(int value)
{
    static const char *const names[] = { "off", "on", "dump" };
    static int told = -1;
    int mode = value & 3;
    if (mode > 2) mode = 0;
    opt_translucent = !(value & 4);
    opt_covers = !(value & 8);
    opt_shots = !(value & 16);
    opt_gamma = !(value & 32);
    if (value != told) {
        told = value;
        log_line("hd items: aspect.cfg says hd_items = %s, translucent %s, covers %s, shots %s, gamma %s", names[mode],
                 opt_translucent ? "on" : "off", opt_covers ? "redrawn" : "left to the game", opt_shots ? "on" : "off",
                 opt_gamma ? "the game's" : "none");
    }
    InterlockedExchange(&wanted, mode);
}

int hd_items_wanted(void) { return (int)wanted; }

/* --- The pictures ---------------------------------------------------------------------------------- */

struct pic {
    u64 key;
    int src_w, src_h;               /* the game's picture */
    int w, h;                       /* the HD copy */
    unsigned tex;                   /* render thread: its texture, 0 until uploaded */
    volatile LONG ready;            /* set by the render thread once uploaded: only then are the
                                       game's own pixels held back for it */
    BOOL failed;                    /* render thread: its file could not be read */
};
static struct pic *pics;
static int npics;
static volatile BOOL active;        /* the pictures are loaded and the hooks are in */

static int cmp_pic(const void *a, const void *b)
{
    u64 x = ((const struct pic *)a)->key, y = ((const struct pic *)b)->key;
    return x < y ? -1 : x > y;
}

static int find_pic(u64 key)
{
    int lo = 0, hi = npics - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (pics[mid].key == key) return mid;
        if (pics[mid].key < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return -1;
}

static BOOL parse_key(const char *name, u64 *key)
{
    u64 k = 0;
    for (int i = 0; i < 16; i++) {
        char c = name[i];
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
              : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) return FALSE;
        k = (k << 4) | (u64)v;
    }
    if (_stricmp(name + 16, ".rgba")) return FALSE;
    *key = k;
    return TRUE;
}

/* hd-items\<key>.rgba: "HDI1", the game picture's width and height, the copy's width and height
   (little-endian DWORDs), then the copy's pixels, RGBA, top row first. Only the headers are read
   here; the pixels are read on the render thread the first time a picture is drawn, and freed once
   uploaded (the whole set is some 100 MB, too much to keep in a 32-bit game). */
static BOOL pic_path(u64 key, char *path, size_t size)
{
    _snprintf(path, size, "%shd-items\\%016I64x.rgba", log_dir(), key);
    path[size - 1] = '\0';
    return TRUE;
}

static BYTE *read_pixels(const struct pic *p)
{
    char path[MAX_PATH];
    pic_path(p->key, path, sizeof path);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t size = (size_t)p->w * p->h * 4;
    BYTE *rgba = malloc(size);
    if (rgba && (fseek(f, 20, SEEK_SET) || fread(rgba, size, 1, f) != 1)) {
        free(rgba);
        rgba = NULL;
    }
    fclose(f);
    return rgba;
}

static int load_pictures(void)
{
    char pattern[MAX_PATH];
    _snprintf(pattern, sizeof pattern, "%shd-items\\*.rgba", log_dir());
    pattern[sizeof pattern - 1] = '\0';
    WIN32_FIND_DATAA fd;
    HANDLE find = FindFirstFileA(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    int cap = 0;
    size_t bytes = 0;
    do {
        u64 key;
        if (!parse_key(fd.cFileName, &key)) continue;
        char path[MAX_PATH];
        _snprintf(path, sizeof path, "%shd-items\\%s", log_dir(), fd.cFileName);
        path[sizeof path - 1] = '\0';
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        DWORD head[5];
        if (fread(head, sizeof head, 1, f) == 1 && head[0] == 0x31494448 /* "HDI1" */
            && head[1] && head[1] <= MAX_W && head[2] && head[2] <= MAX_H
            && head[3] && head[3] <= 1024 && head[4] && head[4] <= 1024
            && fd.nFileSizeLow >= 20 + head[3] * head[4] * 4) {
            if (npics == cap) {
                cap = cap ? cap * 2 : 1024;
                struct pic *grown = realloc(pics, cap * sizeof *pics);
                if (!grown) { fclose(f); break; }
                pics = grown;
            }
            struct pic *p = &pics[npics++];
            p->key = key;
            p->src_w = (int)head[1];
            p->src_h = (int)head[2];
            p->w = (int)head[3];
            p->h = (int)head[4];
            p->tex = 0;
            p->ready = 0;
            p->failed = FALSE;
            bytes += (size_t)head[3] * head[4] * 4;
        }
        fclose(f);
    } while (FindNextFileA(find, &fd));
    FindClose(find);
    if (npics) qsort(pics, npics, sizeof *pics, cmp_pic);
    log_line("hd items: %d picture(s) in hd-items\\, %lu KB of pixels, read when first drawn", npics,
             (unsigned long)(bytes / 1024));
    return npics;
}

/* --- Keys ---------------------------------------------------------------------------------------------- */

struct gfx_cell { DWORD flags, width, height, xoffs, yoffs, unknown, parent, length; };   /* the frame's bytes follow */
struct cell_file { DWORD version, flags, format, termination, numdirs, numcells; struct gfx_cell *cells[255]; };
#define CELL_DATA(g) ((const BYTE *)(g) + sizeof(struct gfx_cell))
#define CTX_CELL_NO   0x00          /* CellContext, 1.13c: the frame's number ... */
#define CTX_CELL_FILE 0x34          /* ... its CellFile ... */
#define CTX_CUR_CELL  0x3C          /* ... and the frame itself, when it is drawn without a CellFile */

static u64 fnv(u64 h, const BYTE *p, size_t n)
{
    while (n--) {
        h ^= *p++;
        h *= FNV_PRIME;
    }
    return h;
}

static struct { const struct gfx_cell *cell; DWORD w, h, len; BYTE head[8], tail[8]; u64 key; } cache[CELL_CACHE];

static u64 frame_key(const struct gfx_cell *g)
{
    DWORD len = g->length;
    unsigned slot = ((DWORD)(UINT_PTR)g >> 4) & (CELL_CACHE - 1);
    BYTE head[8] = { 0 }, tail[8] = { 0 };
    memcpy(head, CELL_DATA(g), len < 8 ? len : 8);
    if (len >= 8) memcpy(tail, CELL_DATA(g) + len - 8, 8);
    if (cache[slot].cell == g && cache[slot].w == g->width && cache[slot].h == g->height && cache[slot].len == len
        && !memcmp(cache[slot].head, head, 8) && !memcmp(cache[slot].tail, tail, 8))
        return cache[slot].key;
    DWORD dims[3] = { g->width, g->height, len };
    u64 k = fnv(FNV_OFFSET, (const BYTE *)dims, sizeof dims);
    k = fnv(k, CELL_DATA(g), len);
    cache[slot].cell = g;
    cache[slot].w = g->width;
    cache[slot].h = g->height;
    cache[slot].len = len;
    memcpy(cache[slot].head, head, 8);
    memcpy(cache[slot].tail, tail, 8);
    cache[slot].key = k;
    return k;
}

static BOOL is_identity(const BYTE *remap)
{
    for (int i = 0; i < 256; i++)
        if (remap[i] != i) return FALSE;
    return TRUE;
}

/* --- What was looked up and not found ------------------------------------------------------------------ */

static u64 seen[SEEN_SIZE];
static int nseen, ndumped, nlogged_misses;

static BOOL first_sight(u64 key)
{
    unsigned i = (unsigned)(key ^ (key >> 32)) & (SEEN_SIZE - 1);
    for (int n = 0; n < SEEN_SIZE; n++, i = (i + 1) & (SEEN_SIZE - 1)) {
        if (seen[i] == key) return FALSE;
        if (!seen[i]) {
            if (nseen >= SEEN_SIZE / 2) return FALSE;
            seen[i] = key;
            nseen++;
            return TRUE;
        }
    }
    return FALSE;
}

/* hd-items\seen\<key>.dc6f: "HDS2", width, height, length, whether a remap follows, the draw mode,
   the D2Gfx function (`how`, below) and its extra argument (the palette shift for "shifted", the
   palette index for "fast", else 0), then the encoded frame and the remap. The offline tool turns
   it into a picture to upscale. */
static void dump(u64 key, const struct gfx_cell *g, const BYTE *remap, int mode, int how, DWORD shift)
{
    if (ndumped >= MAX_DUMPS) return;
    char path[MAX_PATH];
    _snprintf(path, sizeof path, "%shd-items\\seen", log_dir());
    path[sizeof path - 1] = '\0';
    CreateDirectoryA(path, NULL);
    _snprintf(path, sizeof path, "%shd-items\\seen\\%016I64x.dc6f", log_dir(), key);
    path[sizeof path - 1] = '\0';
    if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    DWORD head[8] = { 0x32534448 /* "HDS2" */, g->width, g->height, g->length, remap ? 1u : 0u, (DWORD)mode,
                      (DWORD)how, shift };
    fwrite(head, sizeof head, 1, f);
    fwrite(CELL_DATA(g), g->length, 1, f);
    if (remap) fwrite(remap, 256, 1, f);
    fclose(f);
    ndumped++;
}

/* `how`: the D2Gfx function, numbered as ui_zoom.c's kinds. */
enum { H_IMAGE, H_SHIFTED, H_VCROP, H_CLIPPED, H_FAST, HOWS };
static const char *const how_names[HOWS] = { "image (10041)", "shifted (10019)", "vcrop (10074)",
                                             "clipped (10079)", "fast (10046)" };
#define STAGES 6
static const char *const stage_names[STAGES] = { "the world", "the interface", "the automap", "after the automap",
                                                 "the item on the cursor", "the cursor" };
static const char *stage_name(int stage) { return stage >= 0 && stage < STAGES ? stage_names[stage] : "?"; }

static void where(DWORD address, char *out, size_t size)
{
    HMODULE m = NULL;
    char path[MAX_PATH];
    if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      (LPCSTR)(UINT_PTR)address, &m) && m && GetModuleFileNameA(m, path, sizeof path)) {
        const char *slash = strrchr(path, '\\');
        _snprintf(out, size, "%s+0x%lX", slash ? slash + 1 : path, (unsigned long)(address - (DWORD)(UINT_PTR)m));
    } else {
        _snprintf(out, size, "%08lX", (unsigned long)address);
    }
    out[size - 1] = '\0';
}

static void miss(u64 key, const struct gfx_cell *g, const BYTE *remap, int mode, int how, DWORD shift, int stage,
                 DWORD caller)
{
    if (!first_sight(key)) return;
    if (nlogged_misses < 150) {
        nlogged_misses++;
        char from[96];
        where(caller, from, sizeof from);
        log_line("hd items: no HD copy of %016I64x (%lux%lu, %s, %s, draw mode %d, extra %lu) -- %s, from %s", key,
                 (unsigned long)g->width, (unsigned long)g->height, how_names[how],
                 remap ? "recoloured" : "own colours", mode, (unsigned long)shift, stage_name(stage), from);
    }
    if (wanted == 2) dump(key, g, remap, mode, how, shift);
}

/* --- What the game draws its pictures with (diagnostics, for the test) ---------------------------------
 * The first test (2026-12-05) found no item picture among the calls looked at. So: which D2Gfx
 * function first draws in which stage and from where; why a call could not be looked up; item-sized
 * pictures drawn in the stages not looked at; and item-sized vertices drawn outside any call. */

static BYTE used[HOWS][STAGES];

static void first_use(int how, int stage, DWORD caller, const struct gfx_cell *g, int nested)
{
    if (stage < 0 || stage >= STAGES || used[how][stage]) return;
    used[how][stage] = 1;
    char from[96];
    where(caller, from, sizeof from);
    log_line("hd items: D2Gfx's %s function first draws in %s: %lux%lu, from %s%s", how_names[how],
             stage_name(stage), g ? (unsigned long)g->width : 0ul, g ? (unsigned long)g->height : 0ul, from,
             nested ? " (inside another drawing call)" : "");
}

enum { R_OK, R_NO_CTX, R_NO_FRAME, R_DIRS, R_RANGE, R_SIZE, R_CUT, REASONS };
static const char *const reason_names[REASONS] = {
    "", "no CellContext", "no frame in its CellContext", "a CellFile with more than one direction",
    "a frame number past its CellFile's end", "not an item picture's size", "only part of it drawn",
};
static BYTE told_reason[HOWS][REASONS];

static void rejected(int how, int reason, int stage, DWORD caller, DWORD a, DWORD b)
{
    if (told_reason[how][reason]) return;
    told_reason[how][reason] = 1;
    char from[96];
    where(caller, from, sizeof from);
    log_line("hd items: a picture drawn by D2Gfx's %s function is not looked up: %s (%lu, %lu) -- %s, from %s",
             how_names[how], reason_names[reason], (unsigned long)a, (unsigned long)b, stage_name(stage), from);
}

/* An item picture is 1 to 4 cells of about 28 pixels each way. */
static BOOL cells_long(DWORD v)
{
    for (DWORD n = 1; n <= 4; n++)
        if (v + 3 + n >= 28 * n && v <= 28 * n + 3 + n) return TRUE;
    return FALSE;
}

/* The frame a CellContext draws, or NULL with why not. */
static const struct gfx_cell *frame_of(const BYTE *ctx, int *reason, DWORD *a, DWORD *b)
{
    *a = *b = 0;
    if (!ctx) { *reason = R_NO_CTX; return NULL; }
    const struct cell_file *cf = *(const struct cell_file *const *)(ctx + CTX_CELL_FILE);
    const struct gfx_cell *g;
    if (cf) {
        DWORD no = *(const DWORD *)(ctx + CTX_CELL_NO);
        if (cf->numdirs != 1) { *reason = R_DIRS; *a = cf->numdirs; *b = cf->numcells; return NULL; }
        if (no >= cf->numcells || no >= 255) { *reason = R_RANGE; *a = no; *b = cf->numcells; return NULL; }
        g = cf->cells[no];
    } else {
        g = *(const struct gfx_cell *const *)(ctx + CTX_CUR_CELL);   /* D2Gfx draws this one itself */
        if ((UINT_PTR)g < 0x10000 || ((UINT_PTR)g & 3)) g = NULL;
    }
    if (!g) { *reason = R_NO_FRAME; return NULL; }
    if (!g->width || g->width > MAX_W || !g->height || g->height > MAX_H
        || g->length > g->width * g->height * 2 + g->height * 2 + 16) {
        *reason = R_SIZE; *a = g->width; *b = g->height;
        return NULL;
    }
    *reason = R_OK;
    return g;
}

/* From ui_zoom.c, for an image call in the world or the automap, which are not looked up. */
static u64 elsewhere_keys[32];
static int nelsewhere;

void hd_items_elsewhere(int how, const DWORD *regs, int stage)
{
    if (!active || how < 0 || how >= HOWS) return;
    if (stage >= 0 && stage < STAGES && used[how][stage] && nelsewhere >= 32) return;
    int reason;
    DWORD a, b;
    const struct gfx_cell *g = frame_of((const BYTE *)(UINT_PTR)regs[9], &reason, &a, &b);
    first_use(how, stage, regs[8], g, 0);
    if (!g || nelsewhere >= 32 || !cells_long(g->width) || !cells_long(g->height)) return;
    u64 key = frame_key(g);
    for (int i = 0; i < nelsewhere; i++) if (elsewhere_keys[i] == key) return;
    elsewhere_keys[nelsewhere++] = key;
    char from[96];
    where(regs[8], from, sizeof from);
    log_line("hd items: an item-sized picture %016I64x (%lux%lu)%s drawn by D2Gfx's %s function in %s, from %s"
             " -- not looked up there", key, (unsigned long)g->width, (unsigned long)g->height,
             find_pic(key) >= 0 ? ", which has an HD copy," : "", how_names[how], stage_name(stage), from);
}

/* From ui_zoom.c's vertex hooks: a batch drawn in the interface's stages outside any drawing call
   followed, i.e. by a D2Gfx function not followed. The item-sized ones are logged. */
static struct { int w, h; } unowned[24];
static int nunowned;

void hd_items_unowned(float x0, float y0, float x1, float y1, int stage)
{
    if (!active || nunowned >= 24) return;
    int w = (int)(x1 - x0 + 0.5f), h = (int)(y1 - y0 + 0.5f);
    if (w < 20 || h < 20 || w > 160 || h > 200) return;
    for (int i = 0; i < nunowned; i++) if (unowned[i].w == w && unowned[i].h == h) return;
    unowned[nunowned].w = w;
    unowned[nunowned].h = h;
    nunowned++;
    log_line("hd items: vertices %dx%d at %.0f,%.0f drawn in %s outside every drawing call followed", w, h,
             (double)x0, (double)y0, stage_name(stage));
}

/* --- The frame's list (game thread) ---------------------------------------------------------------------- */

enum { E_HD = 1, E_OVER = 2 };
#define F_VALID      1              /* its vertices came, at the picture's size */
#define F_SUPPRESSED 2              /* its vertices were not handed to D2GL: the HD copy must be drawn */
#define F_COVERED    4              /* something not drawn in HD was drawn over it afterwards */
#define F_BAD        8              /* more than one batch, or not the picture's size */
#define F_PICTURE   16              /* E_OVER: a picture this file can draw again (its overlay) */
#define F_REDRAW    32              /* E_OVER: drawn again over the HD pictures it covers */
#define F_CHECKED   64              /* E_OVER: whether something drawn later lies over it is known ... */
#define F_BLOCKED  128              /* ... and something does, which cannot be drawn again: so it is not */

/* How D2Glide had D2GL blend a batch (see glide_state below), as the HD copy is to be drawn. */
enum { B_ALPHA, B_ADD, B_MUL };

struct entry {
    u64 key;
    float x0, y0, x1, y1;
    int ax, ay;                     /* where it was asked to be drawn */
    short pic;                      /* E_HD: the picture; E_OVER: the overlay, -1 none */
    BYTE type, flags;
    DWORD caller;                   /* E_OVER: the drawing call's caller (0: outside any) ... */
    signed char kind;               /* ... and its kind (-1: none) */
    BYTE blend, alpha;              /* B_*, and the constant alpha (255: none) */
    DWORD tint;                     /* the vertices' colour, 0x00RRGGBB */
    signed char mode;               /* the D2 draw mode of a picture (-1: not a picture) */
};
struct list { int n, hd; struct entry e[MAX_ENTRIES]; };
static struct list lists[LIST_SLOTS];
static int writing;                 /* the slot this frame goes into */
static volatile LONG pending = -1;  /* the slot handed over at this swap, for the semaphore release */
/* When the render thread last drew HD pictures. A picture's own vertices are held back only while
   that is recent: if the render side stops, the game's pictures are drawn again, not lost. */
static volatile DWORD render_heartbeat;
#define HEARTBEAT_MS 500
/* Whether this frame's pictures hold their own pixels back: decided once a frame, at the swap
   before it, so that every picture of a frame goes the same way. The heartbeat is read once and
   its age taken as signed: the render thread sets it at any moment, so it may be a tick newer than
   the time it is compared with (seen 2026-12-05: read as 4294967295 ms old, in half the frames). */
static BOOL hold_back;

static BOOL render_alive(void)
{
    DWORD beat = render_heartbeat;
    return beat && (LONG)(GetTickCount() - beat) < HEARTBEAT_MS;
}
static DWORD game_thread;

static unsigned place_hash(u64 key, int x, int y)
{
    u64 h = key ^ ((u64)(unsigned)x * 0x9E3779B1u) ^ ((u64)(unsigned)y << 20);
    return (unsigned)(h ^ (h >> 29));
}

/* A picture covered by something drawn after it is drawn by the game, not in HD, so the cover
   stays on top. Which pictures were covered, and in which frame: a covered picture's own pixels
   are not held back in the frames after (COVER_HOLD of them), so the game draws it whole. */
#define COVER_HOLD  2
#define COVER_SIZE  4096            /* a power of two */
static struct { u64 key; int x, y; DWORD frame; } covers[COVER_SIZE];
static DWORD frame_no = COVER_HOLD + 1;

static BOOL covered_lately(const struct entry *e);
static void describe(const struct entry *o, char *out, size_t size);

/* How pictures with an HD copy are drawn, logged once for each way. */
static struct { int how, mode, stage; DWORD gamma; } modes_seen[32];
static int nmodes_seen;

static void note_mode(u64 key, int how, int mode, DWORD gamma, int stage, DWORD caller)
{
    for (int i = 0; i < nmodes_seen; i++)
        if (modes_seen[i].how == how && modes_seen[i].mode == mode && modes_seen[i].gamma == gamma
            && modes_seen[i].stage == stage)
            return;
    if (nmodes_seen == 32) return;
    modes_seen[nmodes_seen].how = how;
    modes_seen[nmodes_seen].mode = mode;
    modes_seen[nmodes_seen].gamma = gamma;
    modes_seen[nmodes_seen].stage = stage;
    nmodes_seen++;
    char from[96];
    where(caller, from, sizeof from);
    log_line("hd items: a picture with an HD copy (%016I64x) drawn by D2Gfx's %s function, draw mode %d, gamma"
             " 0x%08lX, in %s, from %s%s", key, how_names[how], mode, (unsigned long)gamma, stage_name(stage), from,
             mode == DRAWMODE_NORMAL ? "" : " -- left as the game draws it");
}

/* --- D2Glide's state (game thread) ------------------------------------------------------------------------
 * D2GL draws a batch with the blend D2Glide last asked for (D2GL's glide3x.cpp and pipeline.cpp):
 *   grAlphaBlendFunction's rgb_df: 0 replace, 2 multiply (dst * src), 4 add, 5 alpha blend;
 *   grAlphaCombine(LOCAL): the alpha is grConstantColorValue's low byte (0xRRGGBBAA), else 1;
 *   grColorCombine(LOCAL): a solid colour, not the texture;
 *   the vertices' colour (0xAARRGGBB) multiplies the palette colour.
 * Those calls are followed in D2Glide's imports, so an HD copy can be drawn the way its picture
 * is: the ethereal items and the socket frame are drawn see-through. grTexDownloadTable gives the
 * palette (0xAARRGGBB), for drawing again a picture laid over an HD copy. */

typedef void (__stdcall *gr_blend_fn)(DWORD, DWORD, DWORD, DWORD);
typedef void (__stdcall *gr_combine_fn)(DWORD, DWORD, DWORD, DWORD, DWORD);
typedef void (__stdcall *gr_colour_fn)(DWORD);
typedef void (__stdcall *gr_table_fn)(DWORD, void *);
static gr_blend_fn real_blend;
static gr_combine_fn real_alpha_combine, real_colour_combine;
static gr_colour_fn real_constant;
static gr_table_fn real_table;
static BOOL state_followed;         /* all four state calls are followed */
static DWORD gs_sf = 1, gs_df = 5, gs_constant = 0xFFFFFFFFu;
static BOOL gs_alpha_local, gs_colour_local;
static DWORD palette[256];
static volatile LONG palette_serial;
static u64 palette_hash;            /* of the palette in use, so overlays are made once per palette */

static void __stdcall our_blend(DWORD rgb_sf, DWORD rgb_df, DWORD alpha_sf, DWORD alpha_df)
{
    gs_sf = rgb_sf;
    gs_df = rgb_df;
    real_blend(rgb_sf, rgb_df, alpha_sf, alpha_df);
}

static void __stdcall our_alpha_combine(DWORD function, DWORD factor, DWORD local, DWORD other, DWORD invert)
{
    gs_alpha_local = function == 1;  /* GR_COMBINE_FUNCTION_LOCAL */
    real_alpha_combine(function, factor, local, other, invert);
}

static void __stdcall our_colour_combine(DWORD function, DWORD factor, DWORD local, DWORD other, DWORD invert)
{
    gs_colour_local = function == 1;
    real_colour_combine(function, factor, local, other, invert);
}

static void __stdcall our_constant(DWORD value)
{
    gs_constant = value;
    real_constant(value);
}

static void __stdcall our_table(DWORD type, void *data)
{
    static BOOL told_type;
    if (type != 2 /* GR_TEXTABLE_PALETTE */ && !told_type) {
        told_type = TRUE;
        log_line("hd items: D2Glide downloads a table of type %lu -- only palettes (2) are used", (unsigned long)type);
    }
    if (type == 2 && data && memcmp(palette, data, sizeof palette)) {
        memcpy(palette, data, sizeof palette);
        palette_hash = fnv(FNV_OFFSET, (const BYTE *)palette, sizeof palette);
        LONG n = InterlockedIncrement(&palette_serial);
        if (n <= 3 || n % 50 == 0)
            log_line("hd items: palette %ld from D2Glide (colour 1 %06lX, 255 %06lX)", n,
                     (unsigned long)(palette[1] & 0xFFFFFF), (unsigned long)(palette[255] & 0xFFFFFF));
    }
    real_table(type, data);
}

/* The blend of the batch being drawn: FALSE if an HD copy cannot be drawn the same way. */
static BOOL glide_state(BYTE *blend, BYTE *alpha)
{
    if (!state_followed) {           /* not known: only what is drawn as it is */
        *blend = B_ALPHA;
        *alpha = 255;
        return TRUE;
    }
    if (gs_colour_local) return FALSE;
    BYTE constant = gs_alpha_local ? (BYTE)(gs_constant & 0xFF) : 255;
    switch (gs_df) {
    case 0: *blend = B_ALPHA; *alpha = 255; return TRUE;                  /* replace */
    case 2: if (gs_sf) return FALSE;                                     /* dst * 2 src: not this */
            *blend = B_MUL; *alpha = 255; return TRUE;                   /* dst * src */
    case 4: *blend = B_ADD; *alpha = gs_sf == 1 ? constant : 255; return TRUE;   /* add */
    case 5: *blend = B_ALPHA; *alpha = constant; return TRUE;           /* alpha blend */
    }
    return FALSE;
}

/* Each D2 draw mode seen with an HD copy, how D2Glide drew it: once each (test). */
static void note_state(int mode, DWORD tint, BOOL ok, BYTE blend, BYTE alpha)
{
    static BYTE told[16];
    if (mode < 0 || mode >= 16 || told[mode]) return;
    told[mode] = 1;
    static const char *const blends[] = { "alpha", "add", "multiply" };
    log_line("hd items: draw mode %d drawn by D2Glide with blend %lu/%lu, alpha %s 0x%02lX, colour %s, vertex colour"
             " %06lX -- %s%s%s", mode, (unsigned long)gs_sf, (unsigned long)gs_df, gs_alpha_local ? "constant" : "none",
             (unsigned long)(gs_constant & 0xFF), gs_colour_local ? "solid" : "texture", (unsigned long)tint,
             ok ? "drawn in HD with " : "left to the game", ok ? blends[blend] : "", ok && alpha != 255 ? " and its alpha" : "");
}

/* --- Overlays: pictures laid over an HD copy, drawn again over it (game thread decodes) ------------------
 * A picture drawn after an HD picture and over it (PD2's icon on a belt potion, a socket's gem
 * frame) is drawn by the game under the HD copy, which is drawn later, on top of everything. So it
 * is drawn again, from its own pixels, just after that HD copy: decoded from its DC6 frame with
 * D2Glide's palette, nearest-filtered like the game's. */

#define MAX_OVLS 384
struct ovl { u64 key; int w, h; BYTE *rgba; unsigned tex; };
static struct ovl ovls[MAX_OVLS];
static volatile LONG novls;
static short ovl_index[1024];        /* key -> overlay + 1, open addressing */

static int find_ovl(u64 key)
{
    unsigned i = (unsigned)(key ^ (key >> 32)) & 1023;
    for (int n = 0; n < 1024; n++, i = (i + 1) & 1023) {
        if (!ovl_index[i]) return -1;
        if (ovls[ovl_index[i] - 1].key == key) return ovl_index[i] - 1;
    }
    return -1;
}

/* DC6 rows are stored bottom first: 0x80 ends a row, 0x80 | n skips n, n < 0x80 copies n. */
static BOOL decode_frame(const struct gfx_cell *g, const BYTE *remap, BYTE *rgba)
{
    int w = (int)g->width, h = (int)g->height, x = 0, y = h - 1;
    const BYTE *p = CELL_DATA(g), *end = p + g->length;
    memset(rgba, 0, (size_t)w * h * 4);
    while (p < end && y >= 0) {
        BYTE c = *p++;
        if (c == 0x80) { x = 0; y--; }
        else if (c & 0x80) x += c & 0x7F;
        else {
            if (p + c > end) return FALSE;
            for (int i = 0; i < c; i++, x++) {
                BYTE index = remap ? remap[p[i]] : p[i];
                if (x >= w || !index) continue;
                DWORD rgb = palette[index];
                BYTE *o = rgba + ((size_t)y * w + x) * 4;
                o[0] = (BYTE)(rgb >> 16); o[1] = (BYTE)(rgb >> 8); o[2] = (BYTE)rgb; o[3] = 255;
            }
            p += c;
        }
    }
    return TRUE;
}

static int make_ovl(u64 key, const struct gfx_cell *g, const BYTE *remap)
{
    key ^= palette_hash * 0x9E3779B97F4A7C15ULL;   /* another palette, another overlay */
    int found = find_ovl(key);
    if (found >= 0) return found;
    if (novls >= MAX_OVLS) {
        static BOOL told;
        if (!told) { told = TRUE; log_line("hd items: %d overlays made -- no more this session", MAX_OVLS); }
        return -1;
    }
    BYTE *rgba = malloc((size_t)g->width * g->height * 4);
    if (!rgba) return -1;
    if (!decode_frame(g, remap, rgba)) { free(rgba); return -1; }
    int n = (int)novls;
    ovls[n].key = key;
    ovls[n].w = (int)g->width;
    ovls[n].h = (int)g->height;
    ovls[n].rgba = rgba;
    ovls[n].tex = 0;
    unsigned i = (unsigned)(key ^ (key >> 32)) & 1023;
    while (ovl_index[i]) i = (i + 1) & 1023;
    ovl_index[i] = (short)(n + 1);
    InterlockedExchange(&novls, n + 1);
    return n;
}

/* Whether a picture drawn in HD this frame lies in the box. */
static BOOL near_hd(const struct list *l, float x0, float y0, float x1, float y1)
{
    for (int i = 0; i < l->n; i++) {
        const struct entry *e = &l->e[i];
        if (e->type == E_HD && (e->flags & F_VALID) && e->x0 < x1 && x0 < e->x1 && e->y0 < y1 && y0 < e->y1)
            return TRUE;
    }
    return FALSE;
}

BOOL hd_items_on(void) { return active; }

/* From ui_zoom.c's on_enter, on the drawing thread, for an image call in the interface's stages,
   after any stretch has moved its arguments. `how` (the D2Gfx function) and its arguments, regs[9]
   on, after the CellContext, x and y:
     H_IMAGE    10041  gamma, draw mode, colour remap
     H_SHIFTED  10019  gamma, draw mode, palette shift
     H_VCROP    10074  lines skipped, lines drawn, draw mode (looked up only when drawn whole)
     H_CLIPPED  10079  crop rectangle, draw mode
     H_FAST     10046  palette index
   `nested`: the kind + 1 of the drawing call it was made from, 0 for none. Returns the entry's
   number + 1 if the picture has an HD copy, else 0. *pw and *ph: the frame's size when it has no
   offsets (so it is drawn up and right from x, y), else 0, for the box it covers. */
int hd_items_image(int how, const DWORD *regs, int stage, int nested, int *pw, int *ph)
{
    *pw = *ph = 0;
    if (!active || how < 0 || how >= HOWS) return 0;
    DWORD caller = regs[8], a, b;
    int reason;
    const struct gfx_cell *g = frame_of((const BYTE *)(UINT_PTR)regs[9], &reason, &a, &b);
    first_use(how, stage, caller, g, nested);
    if (!g) {
        rejected(how, reason, stage, caller, a, b);
        return 0;
    }
    if (!g->xoffs && !g->yoffs && how != H_VCROP && how != H_CLIPPED) {
        *pw = (int)g->width;
        *ph = (int)g->height;
    }
    u64 key = frame_key(g);
    const BYTE *remap = NULL;
    DWORD extra = 0, gamma = 0xFFFFFFFFu;
    int mode = DRAWMODE_NORMAL;
    switch (how) {
    case H_IMAGE:   gamma = regs[12]; mode = (int)regs[13]; remap = (const BYTE *)(UINT_PTR)regs[14]; break;
    case H_SHIFTED: gamma = regs[12]; mode = (int)regs[13]; extra = regs[14]; break;
    case H_VCROP:
        mode = (int)regs[14];
        if (regs[12] != 0 || regs[13] < g->height) {
            rejected(how, R_CUT, stage, caller, regs[12], regs[13]);
            return 0;
        }
        break;
    case H_CLIPPED: mode = (int)regs[13]; break;
    case H_FAST:    extra = regs[12] & 0xFF; break;
    }
    if (remap && is_identity(remap)) remap = NULL;
    if (remap) key = fnv(key, remap, 256);
    if (extra) {                     /* what a shift or a palette index turns into is not known yet: its own key */
        static const BYTE shft[4] = { 'S', 'H', 'F', 'T' }, pidx[4] = { 'P', 'I', 'D', 'X' };
        key = fnv(fnv(key, how == H_FAST ? pidx : shft, 4), (const BYTE *)&extra, 4);
    }
    int p = find_pic(key);
    struct list *l = &lists[writing];
    BOOL hd = p >= 0;
    if (!hd) miss(key, g, remap, mode, how, extra, stage, caller);
    else note_mode(key, how, mode, gamma, stage, caller);
    if (hd && (pics[p].src_w != (int)g->width || pics[p].src_h != (int)g->height)) hd = FALSE;
    if (hd && mode != DRAWMODE_NORMAL && !(opt_translucent && state_followed)) hd = FALSE;
    if (l->n >= MAX_ENTRIES - 1) return 0;
    if (hd) {
        struct entry *e = &l->e[l->n++];
        e->key = key;
        e->pic = (short)p;
        e->type = E_HD;
        e->flags = 0;
        e->kind = (signed char)mode;     /* E_HD: the D2 draw mode */
        e->mode = (signed char)mode;
        e->caller = caller;
        e->blend = B_ALPHA;
        e->alpha = 255;
        e->tint = 0xFFFFFF;
        e->ax = (int)regs[10];
        e->ay = (int)regs[11];
        e->x0 = e->y0 = 1e9f;
        e->x1 = e->y1 = -1e9f;
        l->hd++;
        return l->n;
    }
    /* Drawn after an HD picture: maybe over it. One this file can draw again, near an HD picture
       (the stretch makes it at most some 1.5 times larger), is an overlay. */
    if (!l->hd || !opt_covers || !palette_serial || !*pw || extra) return 0;
    float ax = (float)(int)regs[10], ay = (float)(int)regs[11];
    if (!near_hd(l, ax - 2.0f, ay - 1.5f * (float)*ph - 2.0f, ax + 1.5f * (float)*pw + 2.0f, ay + 2.0f)) return 0;
    int o = make_ovl(key, g, remap);
    if (o < 0) return 0;
    struct entry *e = &l->e[l->n++];
    e->key = key;
    e->pic = (short)o;
    e->type = E_OVER;
    e->flags = F_PICTURE;
    e->caller = caller;
    e->kind = (signed char)how;
    e->mode = (signed char)mode;
    e->blend = B_ALPHA;
    e->alpha = 255;
    e->tint = 0xFFFFFF;
    e->ax = (int)regs[10];
    e->ay = (int)regs[11];
    e->x0 = e->y0 = 1e9f;
    e->x1 = e->y1 = -1e9f;
    return -l->n;
}

/* Where a picture of w x h asked at (ax, ay) lies, at a scale: D2 draws a frame without offsets
   up and to the right from the point it is given (its bottom-left corner). Its quad is the size of
   its texture, rounded up to powers of two (a 28x28 gem on a 32x32 quad, the picture at its
   bottom-left; seen 2026-12-05), the rest transparent. FALSE if the quad does not hold it so. */
static BOOL picture_box(float ax, float ay, float w, float h, float x0, float y0, float x1, float y1, float *out)
{
    out[0] = ax;
    out[1] = ay - h;
    out[2] = ax + w;
    out[3] = ay;
    return out[0] > x0 - 1.5f && out[1] > y0 - 1.5f && out[2] < x1 + 1.5f && out[3] < y1 + 1.5f
           && x1 - x0 < 2.0f * w + 1.5f && y1 - y0 < 2.0f * h + 1.5f;
}

/* From ui_zoom.c's vertex hooks, on the drawing thread: a batch D2Glide hands D2GL, boxed where it
   is drawn (after any stretch). `entry` is the HD entry of the call it belongs to (0: none), and
   `scale` how much that call's image is drawn larger. TRUE: the batch is not to be handed on, the
   HD copy stands in for it. For a batch of no entry: its call's caller and kind (-1: none), and
   for a picture, its size and where it was asked to be drawn (pw 0: not known), so that only the
   picture, not its whole quad, counts as covering what was drawn before. */
BOOL hd_items_batch(int entry, float x0, float y0, float x1, float y1, float scale, DWORD caller, int kind,
                    int pw, int ph, float ax, float ay, DWORD argb)
{
    struct list *l = &lists[writing];
    if (entry < 0) {                         /* an overlay's picture */
        struct entry *e = &l->e[-entry - 1];
        if (e->x1 > e->x0) {                 /* a second batch: drawn as it is, covering */
            e->flags &= (BYTE)~F_PICTURE;
            if (x0 < e->x0) e->x0 = x0;
            if (y0 < e->y0) e->y0 = y0;
            if (x1 > e->x1) e->x1 = x1;
            if (y1 > e->y1) e->y1 = y1;
            return FALSE;
        }
        float pb[4];
        const struct ovl *v = &ovls[e->pic];
        e->tint = argb & 0xFFFFFF;
        BOOL same = glide_state(&e->blend, &e->alpha);
        if (e->mode == DRAWMODE_NORMAL) {        /* opaque, whatever D2Glide was found to do */
            e->blend = B_ALPHA;
            e->alpha = 255;
            same = TRUE;
        }
        if (picture_box((float)e->ax, (float)e->ay, (float)v->w * scale, (float)v->h * scale, x0, y0, x1, y1, pb)
            && same) {
            e->x0 = pb[0]; e->y0 = pb[1]; e->x1 = pb[2]; e->y1 = pb[3];
        } else {
            e->flags &= (BYTE)~F_PICTURE;
            e->x0 = x0; e->y0 = y0; e->x1 = x1; e->y1 = y1;
        }
        return FALSE;
    }
    if (!entry) {
        if (!l->hd) return FALSE;            /* drawn before any picture: covers none */
        float b[4] = { x0, y0, x1, y1 }, pb[4];
        if (pw && ph && picture_box(ax, ay, (float)pw * scale, (float)ph * scale, x0, y0, x1, y1, pb))
            memcpy(b, pb, sizeof b);
        struct entry *e;
        if (l->n < MAX_ENTRIES) {
            e = &l->e[l->n++];
            e->type = E_OVER;
            e->flags = 0;
            e->pic = -1;
            e->caller = caller;
            e->kind = (signed char)kind;
            e->mode = -1;
            e->blend = B_ALPHA;
            e->alpha = 255;
            e->tint = argb & 0xFFFFFF;
            e->x0 = b[0]; e->y0 = b[1]; e->x1 = b[2]; e->y1 = b[3];
        } else {                             /* full: the last box grows */
            e = &l->e[MAX_ENTRIES - 1];
            if (e->type != E_OVER) return FALSE;
            if (b[0] < e->x0) e->x0 = b[0];
            if (b[1] < e->y0) e->y0 = b[1];
            if (b[2] > e->x1) e->x1 = b[2];
            if (b[3] > e->y1) e->y1 = b[3];
        }
        return FALSE;
    }
    struct entry *e = &l->e[entry - 1];
    if (e->flags & (F_VALID | F_BAD)) {      /* a second batch for one picture */
        static BOOL told;
        if (!told) {
            told = TRUE;
            log_line("hd items: a picture came in more than one batch -- drawn as the game draws it");
        }
        e->flags = (BYTE)((e->flags & ~F_VALID) | F_BAD);
        return FALSE;
    }
    const struct pic *p = &pics[e->pic];
    float pb[4];
    BOOL fits = picture_box((float)e->ax, (float)e->ay, (float)p->src_w * scale, (float)p->src_h * scale,
                            x0, y0, x1, y1, pb);
    e->x0 = pb[0]; e->y0 = pb[1]; e->x1 = pb[2]; e->y1 = pb[3];
    static int checks;
    if (checks < 3) {
        checks++;
        log_line("hd items: picture %016I64x %dx%d asked at %d,%d, its quad %.1f,%.1f .. %.1f,%.1f (x%.3f): the"
                 " picture at %.1f,%.1f .. %.1f,%.1f", e->key, p->src_w, p->src_h, e->ax, e->ay, x0, y0, x1, y1,
                 scale, e->x0, e->y0, e->x1, e->y1);
    }
    if (!fits) {
        static BOOL told;
        if (!told) {
            told = TRUE;
            log_line("hd items: picture %016I64x %dx%d asked at %d,%d is not in its quad %.1f,%.1f .. %.1f,%.1f --"
                     " drawn as the game draws it", e->key, p->src_w, p->src_h, e->ax, e->ay, x0, y0, x1, y1);
        }
        e->flags |= F_BAD;
        return FALSE;
    }
    e->tint = argb & 0xFFFFFF;
    BOOL same = glide_state(&e->blend, &e->alpha);
    note_state(e->kind, e->tint, same || e->kind == DRAWMODE_NORMAL, e->blend, e->alpha);
    if (e->kind == DRAWMODE_NORMAL) {            /* opaque, as before: not left to the state followed */
        e->blend = B_ALPHA;
        e->alpha = 255;
    } else if (!same) {
        e->flags |= F_BAD;
        return FALSE;
    }
    if (e->tint != 0xFFFFFF) {
        static int told;
        if (told < 6) {
            told++;
            log_line("hd items: picture %016I64x (draw mode %d) drawn with vertex colour %06lX -- the HD copy too",
                     e->key, e->kind, (unsigned long)e->tint);
        }
    }
    e->flags |= F_VALID;
    /* Its own pixels are held back while the render thread draws HD pictures and its copy is
       uploaded, unless it was covered just before (then the game draws it whole until the cover
       has gone). Covered for the first time in this frame, it is drawn in HD anyway, once. */
    if (hold_back && pics[e->pic].ready && !covered_lately(e)) {
        e->flags |= F_SUPPRESSED;
        return TRUE;
    }
    return FALSE;
}

static __inline BOOL overlap(const struct entry *a, const struct entry *b)
{
    return a->x0 < b->x1 - 0.5f && b->x0 < a->x1 - 0.5f && a->y0 < b->y1 - 0.5f && b->y0 < a->y1 - 0.5f;
}

static DWORD stat_since, stat_frames, stat_hd, stat_valid, stat_suppressed, stat_covered, stat_translucent,
             stat_overlays, stat_redraws;
static volatile LONG stat_drawn, stat_redrawn;

static unsigned cover_slot(u64 key, int x, int y) { return place_hash(key, x, y) & (COVER_SIZE - 1); }

/* Covered in one of the COVER_HOLD frames before this one. */
static BOOL covered_lately(const struct entry *e)
{
    unsigned i = cover_slot(e->key, e->ax, e->ay);
    return covers[i].key == e->key && covers[i].x == e->ax && covers[i].y == e->ay
           && frame_no - covers[i].frame <= COVER_HOLD;
}

static void note_cover(const struct entry *e, const struct entry *o)
{
    unsigned i = cover_slot(e->key, e->ax, e->ay);
    covers[i].key = e->key;
    covers[i].x = e->ax;
    covers[i].y = e->ay;
    covers[i].frame = frame_no;
    /* What covers pictures, the first few of each kind (test). */
    static struct { DWORD caller; int w, h; } told[16];
    static int ntold;
    if (ntold == 16) return;
    int w = (int)(o->x1 - o->x0 + 0.5f), h = (int)(o->y1 - o->y0 + 0.5f);
    DWORD caller = o->type == E_OVER ? o->caller : 0;
    for (int k = 0; k < ntold; k++)
        if (told[k].caller == caller && told[k].w == w && told[k].h == h) return;
    told[ntold].caller = caller;
    told[ntold].w = w;
    told[ntold].h = h;
    ntold++;
    char from[128];
    describe(o, from, sizeof from);
    const char *why = o->type != E_OVER ? "" : !opt_covers ? ", hd_items_covers = off"
                    : !(o->flags & F_PICTURE) ? ", not a picture that can be drawn again"
                    : (o->flags & F_BLOCKED) ? ", something lies over it" : "";
    log_line("hd items: picture %016I64x at %.0f,%.0f .. %.0f,%.0f covered by %dx%d at %.0f,%.0f drawn after it (%s%s)",
             e->key, (double)e->x0, (double)e->y0, (double)e->x1, (double)e->y1, w, h, (double)o->x0, (double)o->y0,
             from, why);
}

/* What an E_OVER entry is, for the log. */
static void describe(const struct entry *o, char *out, size_t size)
{
    char at[80];
    if (o->type != E_OVER) _snprintf(out, size, "an HD picture not drawn in HD");
    else if (o->kind < 0) _snprintf(out, size, "vertices outside every drawing call followed");
    else {
        where(o->caller, at, sizeof at);
        if (o->kind < HOWS) _snprintf(out, size, "D2Gfx's %s, from %s", how_names[(int)o->kind], at);
        else _snprintf(out, size, "drawing call kind %d, from %s", o->kind, at);
    }
    out[size - 1] = '\0';
}

/* Whether overlay j can be drawn again over the HD pictures: only if nothing drawn after it and over
   it would end up under it (anything this file cannot draw again). Overlays over it are drawn
   again too, so the order holds. */
static BOOL redrawable(struct list *l, int j)
{
    struct entry *o = &l->e[j];
    if (o->type != E_OVER || !(o->flags & F_PICTURE) || !opt_covers) return FALSE;
    if (o->flags & F_CHECKED) return !(o->flags & F_BLOCKED);
    o->flags |= F_CHECKED;
    for (int k = j + 1; k < l->n; k++) {
        struct entry *m = &l->e[k];
        if (m->type == E_HD && (m->flags & F_VALID)) continue;
        if (!(m->x1 > m->x0) || !overlap(o, m)) continue;
        if (redrawable(l, k)) {
            m->flags |= F_REDRAW;
            continue;
        }
        o->flags |= F_BLOCKED;
        static int told;
        if (told < 8) {
            told++;
            char what[128], over[128];
            describe(o, what, sizeof what);
            describe(m, over, sizeof over);
            log_line("hd items: %016I64x %.0fx%.0f at %.0f,%.0f (%s) not drawn again over the HD pictures: %.0fx%.0f"
                     " at %.0f,%.0f drawn after it lies over it (%s)", o->key, (double)(o->x1 - o->x0),
                     (double)(o->y1 - o->y0), (double)o->x0, (double)o->y0, what, (double)(m->x1 - m->x0),
                     (double)(m->y1 - m->y0), (double)m->x0, (double)m->y0, over);
        }
        return FALSE;
    }
    return TRUE;
}

/* The first few kinds of picture drawn again over an HD picture (test). */
static void note_redraw(const struct entry *e, const struct entry *o)
{
    static struct { DWORD caller; int w, h; } told[24];
    static int ntold;
    int w = (int)(o->x1 - o->x0 + 0.5f), h = (int)(o->y1 - o->y0 + 0.5f);
    if (ntold == 24) return;
    for (int k = 0; k < ntold; k++)
        if (told[k].caller == o->caller && told[k].w == w && told[k].h == h) return;
    told[ntold].caller = o->caller;
    told[ntold].w = w;
    told[ntold].h = h;
    ntold++;
    char what[128];
    describe(o, what, sizeof what);
    log_line("hd items: picture %016I64x at %.0f,%.0f has %016I64x %dx%d at %.0f,%.0f drawn over it (%s, blend %d,"
             " alpha %d, colour %06lX) -- drawn again over the HD copy", e->key, (double)e->x0, (double)e->y0, o->key,
             w, h, (double)o->x0, (double)o->y0, what, o->blend, o->alpha, (unsigned long)o->tint);
}

/* A few frames in a row, logged once some 10 s after the first HD pictures (test): whether the
   game's own pictures are held back in every frame. */
static DWORD first_hd_frame;
static int frames_told;

static void tell_frame(const struct list *l)
{
    int hd = 0, valid = 0, held = 0, covered = 0, shown = 0;
    for (int i = 0; i < l->n; i++) {
        const struct entry *e = &l->e[i];
        if (e->type != E_HD) continue;
        hd++;
        if (!(e->flags & F_VALID)) continue;
        valid++;
        if (e->flags & F_SUPPRESSED) held++;
        if (e->flags & F_COVERED) covered++;
    }
    log_line("hd items: frame %lu: %d entries, %d pictures with an HD copy, %d at their size, %d held back,"
             " %d covered (now or just before)", (unsigned long)frame_no, l->n, hd, valid, held, covered);
    for (int i = 0; i < l->n && shown < 3; i++) {
        const struct entry *e = &l->e[i];
        if (e->type != E_HD || !(e->flags & F_VALID) || (e->flags & (F_SUPPRESSED | F_COVERED))) continue;
        shown++;
        DWORD beat = render_heartbeat;
        log_line("hd items:   %016I64x at %d,%d drawn by the game too: heartbeat %ld ms old, hold back %d", e->key,
                 e->ax, e->ay, beat ? (long)(GetTickCount() - beat) : -1L, hold_back);
    }
}

/* From ui_zoom.c at the buffer swap, on the drawing thread, before the frame goes to D2GL: what
   covers what, and the list handed over. */
void hd_items_frame(void)
{
    if (!active) return;
    game_thread = GetCurrentThreadId();
    struct list *l = &lists[writing];
    for (int i = 0; i < l->n; i++) {
        struct entry *e = &l->e[i];
        if (e->type != E_HD) continue;
        stat_hd++;
        if (!(e->flags & F_VALID)) continue;
        stat_valid++;
        if (e->flags & F_SUPPRESSED) stat_suppressed++;
        if (e->kind != DRAWMODE_NORMAL) stat_translucent++;
        for (int j = i + 1; j < l->n; j++) {
            struct entry *o = &l->e[j];
            if (o->type == E_HD && (o->flags & F_VALID)) continue;   /* later HD pictures keep the order */
            if (!(o->x1 > o->x0) || !overlap(e, o)) continue;
            if (redrawable(l, j)) {                                  /* drawn again over the HD copy */
                if (!(o->flags & F_REDRAW)) {
                    o->flags |= F_REDRAW;
                    note_redraw(e, o);
                }
                continue;
            }
            e->flags |= F_COVERED;                                   /* anything else: the game draws it */
            note_cover(e, o);
            break;
        }
        if (!(e->flags & F_COVERED) && covered_lately(e)) e->flags |= F_COVERED;
        if (e->flags & F_COVERED) stat_covered++;
    }
    /* An HD picture under a later one that the game draws (covered) would hide it: the game draws
       both. From the last, so that it carries down. */
    for (int i = l->n - 1; i >= 0; i--) {
        struct entry *e = &l->e[i];
        if (e->type != E_HD || !(e->flags & F_VALID) || (e->flags & F_COVERED)) continue;
        for (int j = i + 1; j < l->n; j++) {
            const struct entry *o = &l->e[j];
            if (o->type == E_HD && (o->flags & F_VALID) && (o->flags & F_COVERED) && overlap(e, o)) {
                e->flags |= F_COVERED;
                note_cover(e, o);
                stat_covered++;
                break;
            }
        }
    }
    for (int i = 0; i < l->n; i++) {
        const struct entry *o = &l->e[i];
        if (o->type != E_OVER || !(o->flags & F_PICTURE)) continue;
        stat_overlays++;
        if (o->flags & F_REDRAW) stat_redraws++;
    }
    if (l->hd && !first_hd_frame) first_hd_frame = frame_no;
    if (first_hd_frame && frame_no - first_hd_frame >= 600 && frames_told < 6) {
        frames_told++;
        tell_frame(l);
    }
    InterlockedExchange(&pending, writing);
    hold_back = render_alive();             /* for the next frame */
    writing = (writing + 1) % LIST_SLOTS;
    lists[writing].n = lists[writing].hd = 0;

    stat_frames++;
    frame_no++;
    DWORD now = GetTickCount();
    if (!stat_since) stat_since = now;
    if (now - stat_since >= 30000 && stat_hd) {
        log_line("hd items: %lu frames in %lus: %lu pictures with an HD copy, %lu at their size (%lu see-through),"
                 " %lu stood in for the game's, %lu covered; %ld drawn in HD; %lu pictures laid over others, %lu of"
                 " them over HD copies, %ld drawn again", (unsigned long)stat_frames,
                 (unsigned long)((now - stat_since) / 1000), (unsigned long)stat_hd, (unsigned long)stat_valid,
                 (unsigned long)stat_translucent, (unsigned long)stat_suppressed, (unsigned long)stat_covered,
                 (long)stat_drawn, (unsigned long)stat_overlays, (unsigned long)stat_redraws, (long)stat_redrawn);
        stat_since = now;
        stat_frames = stat_hd = stat_valid = stat_suppressed = stat_covered = stat_translucent = 0;
        stat_overlays = stat_redraws = 0;
        InterlockedExchange(&stat_drawn, 0);
        InterlockedExchange(&stat_redrawn, 0);
    }
}

/* --- Handing the list to the render thread ---------------------------------------------------------------- */

static struct { HANDLE sem; LONG slot; } sem_map[SEM_MAP];
static int sem_next;
static DWORD render_thread;
static int render_slot = -1;        /* render thread: the list of the frame it is drawing */
static BOOL render_drawn;

typedef BOOL (WINAPI *release_fn)(HANDLE, LONG, LONG *);
typedef DWORD (WINAPI *wait_fn)(HANDLE, DWORD);
static release_fn real_release;
static wait_fn real_wait;

/* D2GL's game thread hands a frame's commands to the render thread by releasing that command
   buffer's semaphore, from inside the buffer swap. */
static BOOL WINAPI our_release(HANDLE sem, LONG count, LONG *previous)
{
    if (game_thread && GetCurrentThreadId() == game_thread) {
        LONG slot = InterlockedExchange(&pending, -1);
        int i;
        for (i = 0; i < SEM_MAP; i++)
            if (sem_map[i].sem == sem) break;
        if (i == SEM_MAP) {
            i = sem_next;
            sem_next = (sem_next + 1) % SEM_MAP;
            sem_map[i].sem = sem;
        }
        InterlockedExchange(&sem_map[i].slot, slot);
    }
    return real_release(sem, count, previous);
}

/* ... and the render thread waits on it before drawing that frame. */
static DWORD WINAPI our_wait(HANDLE object, DWORD ms)
{
    DWORD r = real_wait(object, ms);
    if (r == WAIT_OBJECT_0 && GetCurrentThreadId() != game_thread) {
        for (int i = 0; i < SEM_MAP; i++) {
            if (sem_map[i].sem == object) {
                static BOOL told;
                if (!told && sem_map[i].slot >= 0) {
                    told = TRUE;
                    log_line("hd items: D2GL's render thread picks up the frames' lists");
                }
                render_thread = GetCurrentThreadId();
                render_slot = (int)sem_map[i].slot;
                render_drawn = FALSE;
                break;
            }
        }
    }
    return r;
}

/* --- Drawing (render thread) --------------------------------------------------------------------------------- */

typedef unsigned GLenum, GLuint, GLbitfield;
typedef int GLint, GLsizei;
typedef float GLfloat;
typedef unsigned char GLboolean;
typedef char GLchar;
typedef ptrdiff_t GLsizeiptr, GLintptr;

#define GL_TRIANGLE_FAN                   0x0006
#define GL_BLEND                          0x0BE2
#define GL_UNPACK_ROW_LENGTH              0x0CF2
#define GL_UNPACK_ALIGNMENT               0x0CF5
#define GL_TEXTURE_2D                     0x0DE1
#define GL_UNSIGNED_BYTE                  0x1401
#define GL_FLOAT                          0x1406
#define GL_RGBA                           0x1908
#define GL_LINEAR                         0x2601
#define GL_LINEAR_MIPMAP_LINEAR           0x2703
#define GL_TEXTURE_MAG_FILTER             0x2800
#define GL_TEXTURE_MIN_FILTER             0x2801
#define GL_TEXTURE_WRAP_S                 0x2802
#define GL_TEXTURE_WRAP_T                 0x2803
#define GL_RGBA8                          0x8058
#define GL_TEXTURE_BINDING_2D             0x8069
#define GL_BLEND_DST_RGB                  0x80C8
#define GL_BLEND_SRC_RGB                  0x80C9
#define GL_BLEND_DST_ALPHA                0x80CA
#define GL_BLEND_SRC_ALPHA                0x80CB
#define GL_CLAMP_TO_EDGE                  0x812F
#define GL_TEXTURE0                       0x84C0
#define GL_ACTIVE_TEXTURE                 0x84E0
#define GL_VERTEX_ARRAY_BINDING           0x85B5
#define GL_ARRAY_BUFFER                   0x8892
#define GL_ARRAY_BUFFER_BINDING           0x8894
#define GL_DYNAMIC_DRAW                   0x88E8
#define GL_PIXEL_UNPACK_BUFFER            0x88EC
#define GL_PIXEL_UNPACK_BUFFER_BINDING    0x88EF
#define GL_SAMPLER_BINDING                0x8919
#define GL_FRAGMENT_SHADER                0x8B30
#define GL_VERTEX_SHADER                  0x8B31
#define GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS 0x8B4D
#define GL_COMPILE_STATUS                 0x8B81
#define GL_LINK_STATUS                    0x8B82
#define GL_CURRENT_PROGRAM                0x8B8D
#define GL_SRC_ALPHA                      0x0302
#define GL_ONE_MINUS_SRC_ALPHA            0x0303
#define GL_ONE                            1
#define GL_ZERO                           0
#define GL_DST_COLOR                      0x0306
#define GL_BACK                           0x0405
#define GL_VIEWPORT                       0x0BA2
#define GL_READ_BUFFER                    0x0C02
#define GL_PACK_ROW_LENGTH                0x0D02
#define GL_PACK_ALIGNMENT                 0x0D05
#define GL_NEAREST                        0x2600
#define GL_BGRA                           0x80E1
#define GL_PIXEL_PACK_BUFFER              0x88EB
#define GL_PIXEL_PACK_BUFFER_BINDING      0x88ED
#define GL_READ_FRAMEBUFFER               0x8CA8
#define GL_READ_FRAMEBUFFER_BINDING       0x8CAA
#define GL_UNIFORM_BUFFER_BINDING         0x8A28
#define GL_UNIFORM_BUFFER_START           0x8A29
#define GL_UNIFORM_BLOCK_BINDING          0x8A3F
#define GL_COPY_READ_BUFFER               0x8F36
#define GL_INVALID_INDEX                  0xFFFFFFFFu
#define GL_UNIFORM_BUFFER                 0x8A11
#define GL_MAX_UNIFORM_BUFFER_BINDINGS    0x8A2F
#define GL_STATIC_DRAW                    0x88E4

#define GLF(ret, name, args) typedef ret (WINAPI *name##_t) args; static name##_t p_##name;
GLF(void, glGetIntegerv, (GLenum, GLint *))
GLF(void, glBindTexture, (GLenum, GLuint))
GLF(void, glGenTextures, (GLsizei, GLuint *))
GLF(void, glTexImage2D, (GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *))
GLF(void, glTexParameteri, (GLenum, GLenum, GLint))
GLF(void, glPixelStorei, (GLenum, GLint))
GLF(void, glDrawArrays, (GLenum, GLint, GLsizei))
GLF(GLboolean, glIsEnabled, (GLenum))
GLF(void, glEnable, (GLenum))
GLF(void, glDisable, (GLenum))
GLF(void *, wglGetCurrentContext, (void))
GLF(void *, wglGetProcAddress, (const char *))
GLF(GLuint, glCreateShader, (GLenum))
GLF(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *))
GLF(void, glCompileShader, (GLuint))
GLF(void, glGetShaderiv, (GLuint, GLenum, GLint *))
GLF(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))
GLF(GLuint, glCreateProgram, (void))
GLF(void, glAttachShader, (GLuint, GLuint))
GLF(void, glLinkProgram, (GLuint))
GLF(void, glGetProgramiv, (GLuint, GLenum, GLint *))
GLF(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *))
GLF(void, glUseProgram, (GLuint))
GLF(GLint, glGetUniformLocation, (GLuint, const GLchar *))
GLF(void, glUniform1i, (GLint, GLint))
GLF(void, glUniformMatrix4fv, (GLint, GLsizei, GLboolean, const GLfloat *))
GLF(void, glGetUniformfv, (GLuint, GLint, GLfloat *))
GLF(void, glGenVertexArrays, (GLsizei, GLuint *))
GLF(void, glBindVertexArray, (GLuint))
GLF(void, glGenBuffers, (GLsizei, GLuint *))
GLF(void, glBindBuffer, (GLenum, GLuint))
GLF(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum))
GLF(void, glBufferSubData, (GLenum, GLintptr, GLsizeiptr, const void *))
GLF(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *))
GLF(void, glEnableVertexAttribArray, (GLuint))
GLF(void, glActiveTexture, (GLenum))
GLF(void, glGenerateMipmap, (GLenum))
GLF(void, glBindSampler, (GLuint, GLuint))
GLF(void, glBlendFuncSeparate, (GLenum, GLenum, GLenum, GLenum))
GLF(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *))
GLF(void, glReadBuffer, (GLenum))
GLF(void, glBindFramebuffer, (GLenum, GLuint))
GLF(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))
GLF(GLboolean, glIsProgram, (GLuint))
GLF(GLuint, glGetUniformBlockIndex, (GLuint, const GLchar *))
GLF(void, glGetActiveUniformBlockiv, (GLuint, GLuint, GLenum, GLint *))
GLF(void, glUniformBlockBinding, (GLuint, GLuint, GLuint))
GLF(void, glGetIntegeri_v, (GLenum, GLuint, GLint *))
GLF(void, glGetBufferSubData, (GLenum, GLintptr, GLsizeiptr, void *))
GLF(void, glBindBufferBase, (GLenum, GLuint, GLuint))

typedef void (WINAPI *draw_elements_fn)(GLenum, GLsizei, GLenum, const void *);
typedef BOOL (WINAPI *swap_buffers_fn)(HDC);
static draw_elements_fn real_draw_elements, real_draw_elements_glad;
static swap_buffers_fn real_swap_buffers;

static enum { GL_NOT_YET, GL_READY, GL_FAILED } gl_state;
static int gl_loaded;                /* 1: the functions are there, -1: some are not */
static void *gl_context;
static GLuint program, vao, vbo, mod_program;
static GLint loc_mvp, loc_tint, loc_mode, loc_gamma, unit;
static GLuint colors_block = GL_INVALID_INDEX;   /* our program's ubo_Colors */
static int colors_binding = -1;      /* D2GL's binding point for it, once found; -1 not yet, -2 not there */
static GLuint own_ubo;               /* ours, read until D2GL's is found, so the block always has a buffer */
static GLint viewport[4];           /* D2GL's, when its mod layer is drawn: for the shots' notes */
static GLuint not_mod[16];
static int nnot_mod;
static GLfloat mvp[16];
static BOOL have_mvp;

#define MAX_QUADS 1024
static GLfloat quad_data[MAX_QUADS * 16];
static short quad_entry[MAX_QUADS];

static BOOL load_gl_once(void);
static BOOL load_gl(void)
{
    if (!gl_loaded) gl_loaded = load_gl_once() ? 1 : -1;
    return gl_loaded > 0;
}

static BOOL load_gl_once(void)
{
    HMODULE gl = GetModuleHandleA("opengl32.dll");
    if (!gl) return FALSE;
#define CORE(name) if (!(p_##name = (name##_t)(void *)GetProcAddress(gl, #name))) return FALSE;
#define EXT(name) if (!(p_##name = (name##_t)p_wglGetProcAddress(#name))) return FALSE;
    CORE(glGetIntegerv) CORE(glBindTexture) CORE(glGenTextures) CORE(glTexImage2D) CORE(glTexParameteri)
    CORE(glPixelStorei) CORE(glDrawArrays) CORE(glIsEnabled) CORE(glEnable) CORE(glDisable)
    CORE(wglGetCurrentContext) CORE(wglGetProcAddress) CORE(glReadPixels) CORE(glReadBuffer)
    EXT(glCreateShader) EXT(glShaderSource) EXT(glCompileShader) EXT(glGetShaderiv) EXT(glGetShaderInfoLog)
    EXT(glCreateProgram) EXT(glAttachShader) EXT(glLinkProgram) EXT(glGetProgramiv) EXT(glGetProgramInfoLog)
    EXT(glUseProgram) EXT(glGetUniformLocation) EXT(glUniform1i) EXT(glUniformMatrix4fv) EXT(glGetUniformfv)
    EXT(glGenVertexArrays) EXT(glBindVertexArray) EXT(glGenBuffers) EXT(glBindBuffer) EXT(glBufferData)
    EXT(glBufferSubData) EXT(glVertexAttribPointer) EXT(glEnableVertexAttribArray) EXT(glActiveTexture)
    EXT(glGenerateMipmap) EXT(glBindSampler) EXT(glBlendFuncSeparate) EXT(glBindFramebuffer) EXT(glUniform4f)
    EXT(glIsProgram) EXT(glGetUniformBlockIndex) EXT(glGetActiveUniformBlockiv) EXT(glUniformBlockBinding)
    EXT(glGetIntegeri_v) EXT(glGetBufferSubData) EXT(glBindBufferBase)
#undef CORE
#undef EXT
    return TRUE;
}

static const char *const vs_src =
    "#version 330 core\n"
    "layout(location = 0) in vec2 a_pos;\n"
    "layout(location = 1) in vec2 a_uv;\n"
    "uniform mat4 u_mvp;\n"
    "out vec2 v_uv;\n"
    "void main() { gl_Position = u_mvp * vec4(a_pos, 0.0, 1.0); v_uv = a_uv; }\n";
/* u_tint: the vertices' colour, and in .a the constant alpha D2Glide drew the picture with.
   u_mode 2 (multiply): what is not covered stays as it is (white).
   u_gamma 1: the colour goes through D2GL's gamma table, as every pixel D2GL draws for the game does
   (its game shader: FragColor.x = u_Gamma[int(FragColor.x * 255)].x, and so on). The table is the
   game's brightness setting; it lifted the game's pictures some 48% above their palette colours on
   2026-12-09, while the HD copies, drawn without it, showed darker than the pictures they replace.
   The block is D2GL's own buffer, bound to our program at its binding point, so the table is
   always the one in use. Between entries it is interpolated (the HD copies' colours are not the
   palette's). */
static const char *const fs_src =
    "#version 330 core\n"
    "in vec2 v_uv;\n"
    "uniform sampler2D u_tex;\n"
    "uniform vec4 u_tint;\n"
    "uniform int u_mode;\n"
    "uniform int u_gamma;\n"
    "layout(std140) uniform ubo_Colors { vec4 u_Palette[256]; vec4 u_Gamma[256]; };\n"
    "out vec4 o_color;\n"
    "vec3 gamma(vec3 c) {\n"
    "    vec3 x = clamp(c, 0.0, 1.0) * 255.0;\n"
    "    ivec3 i = ivec3(x);\n"
    "    ivec3 j = min(i + 1, ivec3(255));\n"
    "    vec3 f = x - vec3(i);\n"
    "    return vec3(mix(u_Gamma[i.x].x, u_Gamma[j.x].x, f.x), mix(u_Gamma[i.y].y, u_Gamma[j.y].y, f.y),\n"
    "                mix(u_Gamma[i.z].z, u_Gamma[j.z].z, f.z));\n"
    "}\n"
    "void main() {\n"
    "    vec4 c = texture(u_tex, v_uv) * u_tint;\n"
    "    if (u_gamma == 1) c.rgb = gamma(c.rgb);\n"
    "    o_color = u_mode == 2 ? vec4(mix(vec3(1.0), c.rgb, c.a), 1.0) : c;\n"
    "}\n";

static GLuint compile(GLenum kind, const char *src)
{
    GLuint s = p_glCreateShader(kind);
    p_glShaderSource(s, 1, &src, NULL);
    p_glCompileShader(s);
    GLint ok = 0;
    p_glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char text[512] = "";
        p_glGetShaderInfoLog(s, sizeof text, NULL, text);
        log_line("hd items: shader not compiled: %s", text);
        return 0;
    }
    return s;
}

/* Our program, vertex array and buffer, in the context current on the render thread. Every
   binding changed here is put back before returning. */
static BOOL gl_init(void)
{
    if (!load_gl()) {
        log_line("hd items: OpenGL functions not found -- pictures drawn as the game draws them");
        return FALSE;
    }
    GLuint vs = compile(GL_VERTEX_SHADER, vs_src), fs = compile(GL_FRAGMENT_SHADER, fs_src);
    if (!vs || !fs) return FALSE;
    GLint was_program = 0, was_vao = 0, was_vbo = 0, max_units = 0;
    p_glGetIntegerv(GL_CURRENT_PROGRAM, &was_program);
    p_glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &was_vao);
    p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &was_vbo);
    p_glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &max_units);
    program = p_glCreateProgram();
    p_glAttachShader(program, vs);
    p_glAttachShader(program, fs);
    p_glLinkProgram(program);
    GLint ok = 0;
    p_glGetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char text[512] = "";
        p_glGetProgramInfoLog(program, sizeof text, NULL, text);
        log_line("hd items: program not linked: %s", text);
        return FALSE;
    }
    unit = max_units > 16 ? max_units - 1 : 15;
    loc_mvp = p_glGetUniformLocation(program, "u_mvp");
    loc_tint = p_glGetUniformLocation(program, "u_tint");
    loc_mode = p_glGetUniformLocation(program, "u_mode");
    loc_gamma = p_glGetUniformLocation(program, "u_gamma");
    colors_block = p_glGetUniformBlockIndex(program, "ubo_Colors");
    colors_binding = -1;
    if (colors_block != GL_INVALID_INDEX) {
        /* Until D2GL's block is found our program reads this one (u_gamma is 0 then, but a block
           with no buffer behind it is undefined behaviour): an identity table, at the last binding
           point, which D2GL does not use. */
        static GLfloat identity[2 * 256 * 4];
        for (int i = 0; i < 256; i++)
            for (int c = 0; c < 4; c++) identity[(256 + i) * 4 + c] = (GLfloat)i / 255.0f;
        GLint max_bindings = 0, was_ubo = 0;
        p_glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS, &max_bindings);
        p_glGetIntegerv(GL_UNIFORM_BUFFER_BINDING, &was_ubo);
        GLuint own_binding = max_bindings > 1 ? (GLuint)max_bindings - 1 : 0;
        p_glGenBuffers(1, &own_ubo);
        p_glBindBuffer(GL_UNIFORM_BUFFER, own_ubo);
        p_glBufferData(GL_UNIFORM_BUFFER, sizeof identity, identity, GL_STATIC_DRAW);
        p_glBindBufferBase(GL_UNIFORM_BUFFER, own_binding, own_ubo);
        p_glBindBuffer(GL_UNIFORM_BUFFER, (GLuint)was_ubo);
        p_glUniformBlockBinding(program, colors_block, own_binding);
    }
    p_glUseProgram(program);
    p_glUniform1i(p_glGetUniformLocation(program, "u_tex"), unit);
    p_glGenVertexArrays(1, &vao);
    p_glGenBuffers(1, &vbo);
    p_glBindVertexArray(vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glBufferData(GL_ARRAY_BUFFER, sizeof quad_data, NULL, GL_DYNAMIC_DRAW);
    p_glVertexAttribPointer(0, 2, GL_FLOAT, 0, 16, (const void *)0);
    p_glEnableVertexAttribArray(0);
    p_glVertexAttribPointer(1, 2, GL_FLOAT, 0, 16, (const void *)8);
    p_glEnableVertexAttribArray(1);
    p_glBindVertexArray((GLuint)was_vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)was_vbo);
    p_glUseProgram((GLuint)was_program);
    gl_context = p_wglGetCurrentContext();
    log_line("hd items: drawing on D2GL's render thread (texture unit %d of %d)", unit, max_units);
    return TRUE;
}

static BOOL is_mod_program(GLuint p)
{
    if (!p) return FALSE;
    if (p == mod_program) return TRUE;
    for (int i = 0; i < nnot_mod; i++)
        if (not_mod[i] == p) return FALSE;
    if (p_glGetUniformLocation(p, "u_FontTexture") >= 0 && p_glGetUniformLocation(p, "u_CursorTexture") >= 0) {
        mod_program = p;
        log_line("hd items: D2GL's mod program is %u", p);
        return TRUE;
    }
    if (nnot_mod < 16) not_mod[nnot_mod++] = p;
    else nnot_mod = 0;
    return FALSE;
}

/* D2GL's ubo_Colors (u_Palette, u_Gamma): the binding point its game program reads it from. Found
   by asking each linked program for the block; checked by reading the buffer back once, for the
   log: its palette must be D2Glide's. Tried again every few seconds until found. */
static void find_colors(void)
{
    static DWORD last_try;
    static int tries;
    if (colors_binding != -1 || colors_block == GL_INVALID_INDEX) return;
    DWORD now = GetTickCount();
    if (last_try && now - last_try < 3000) return;
    last_try = now;
    for (GLuint p = 1; p < 1024; p++) {
        if (p == program || !p_glIsProgram(p)) continue;
        GLint linked = 0;
        p_glGetProgramiv(p, GL_LINK_STATUS, &linked);
        if (!linked) continue;
        GLuint index = p_glGetUniformBlockIndex(p, "ubo_Colors");
        if (index == GL_INVALID_INDEX) continue;
        GLint binding = -1, buffer = 0, start = 0;
        p_glGetActiveUniformBlockiv(p, index, GL_UNIFORM_BLOCK_BINDING, &binding);
        if (binding < 0) continue;
        p_glGetIntegeri_v(GL_UNIFORM_BUFFER_BINDING, (GLuint)binding, &buffer);
        p_glGetIntegeri_v(GL_UNIFORM_BUFFER_START, (GLuint)binding, &start);
        if (!buffer) continue;
        /* What is in it, for the log. */
        static GLfloat block[2 * 256 * 4];
        GLint was_copy = 0;
        p_glGetIntegerv(GL_COPY_READ_BUFFER, &was_copy);
        p_glBindBuffer(GL_COPY_READ_BUFFER, (GLuint)buffer);
        p_glGetBufferSubData(GL_COPY_READ_BUFFER, start, sizeof block, block);
        p_glBindBuffer(GL_COPY_READ_BUFFER, (GLuint)was_copy);
        const GLfloat *pal = block, *gam = block + 256 * 4;
        /* A gamma table rises from about 0 to about 1 in each channel. */
        BOOL rising = gam[0] > -0.01f && gam[255 * 4] > gam[0] + 0.25f;
        for (int i = 1; i < 256 && rising; i++)
            for (int c = 0; c < 3; c++)
                if (gam[i * 4 + c] < gam[(i - 1) * 4 + c] - 0.0001f || gam[i * 4 + c] > 1.01f) rising = FALSE;
        /* Its palette is D2Glide's (in either channel order), once D2Glide has handed one over. */
        DWORD ours = palette[1];
        int r = (int)((ours >> 16) & 0xFF), g = (int)((ours >> 8) & 0xFF), b = (int)(ours & 0xFF);
        int p0 = (int)(pal[4] * 255.0f + 0.5f), p1 = (int)(pal[5] * 255.0f + 0.5f), p2 = (int)(pal[6] * 255.0f + 0.5f);
        BOOL same = palette_serial && ((p0 == r && p1 == g && p2 == b) || (p0 == b && p1 == g && p2 == r));
        if (!rising || (palette_serial && !same)) {
            if (tries == 0)
                log_line("hd items: ubo_Colors of program %u (binding %d) does not look right yet: gamma 0 %.3f,"
                         " 255 %.3f, palette 1 = %d,%d,%d -- tried again", p, binding, gam[0], gam[255 * 4], p0, p1, p2);
            continue;
        }
        colors_binding = binding;
        p_glUniformBlockBinding(program, colors_block, (GLuint)binding);
        log_line("hd items: D2GL's ubo_Colors (program %u, binding %d, buffer %d at %d): gamma 16 -> %.0f, 32 -> %.0f,"
                 " 64 -> %.0f, 128 -> %.0f, 192 -> %.0f, 255 -> %.0f; palette 1 = %.0f,%.0f,%.0f (%s D2Glide's) --"
                 " the HD pictures %s", p, binding, buffer, start, gam[16 * 4] * 255.0f, gam[32 * 4] * 255.0f,
                 gam[64 * 4] * 255.0f, gam[128 * 4] * 255.0f, gam[192 * 4] * 255.0f, gam[255 * 4] * 255.0f,
                 pal[4] * 255.0f, pal[5] * 255.0f, pal[6] * 255.0f, same ? "as" : "not yet compared with",
                 opt_gamma ? "go through it" : "do not (hd_items_gamma = off)");
        return;
    }
    if (++tries == 20) {
        colors_binding = -2;
        log_line("hd items: D2GL's ubo_Colors not found in 20 tries -- the HD pictures are drawn without the game's gamma");
    }
}

/* A texture from RGBA pixels, on the texture unit in use. `smooth`: an HD copy (mipmapped, linear);
   else an overlay, sampled nearest like the game's own pictures. */
static GLuint make_texture(int w, int h, const BYTE *rgba, BOOL smooth)
{
    GLint was_unpack = 0, was_align = 0, was_row = 0;
    p_glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &was_unpack);
    p_glGetIntegerv(GL_UNPACK_ALIGNMENT, &was_align);
    p_glGetIntegerv(GL_UNPACK_ROW_LENGTH, &was_row);
    if (was_unpack) p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    p_glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    GLuint tex = 0;
    p_glGenTextures(1, &tex);
    p_glBindTexture(GL_TEXTURE_2D, tex);
    p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    if (smooth) p_glGenerateMipmap(GL_TEXTURE_2D);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, smooth ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, smooth ? GL_LINEAR : GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, was_align);
    p_glPixelStorei(GL_UNPACK_ROW_LENGTH, was_row);
    if (was_unpack) p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, (GLuint)was_unpack);
    return tex;
}

/* An HD copy's pixels are read from its file the first time it is drawn, uploaded and freed: at
   most UPLOADS_PER_FRAME a frame, so opening the stash does not stall a frame. Until then the game
   draws the picture (its pixels are held back only once `ready` is set). */
#define UPLOADS_PER_FRAME 12
static int uploads_left;
static volatile LONG nuploaded;

static BOOL pic_texture(struct pic *p)
{
    if (p->tex) return TRUE;
    if (p->failed || uploads_left <= 0) return FALSE;
    uploads_left--;
    DWORD t0 = GetTickCount();
    BYTE *rgba = read_pixels(p);
    if (!rgba) {
        p->failed = TRUE;
        static int told;
        if (told < 8) {
            told++;
            log_line("hd items: hd-items\\%016I64x.rgba could not be read -- drawn as the game draws it", p->key);
        }
        return FALSE;
    }
    p->tex = make_texture(p->w, p->h, rgba, TRUE);
    free(rgba);
    InterlockedExchange(&p->ready, 1);
    LONG n = InterlockedIncrement(&nuploaded);
    if (n <= 3 || n % 100 == 0)
        log_line("hd items: %ld HD copies uploaded (%016I64x, %dx%d, in %lu ms)", n, p->key, p->w, p->h,
                 (unsigned long)(GetTickCount() - t0));
    return TRUE;
}

/* --- Screenshots for the test (hd_items_shots) -------------------------------------------------------------
 * A few, each once a condition has held for SHOT_STREAK frames in a row: many HD pictures (a panel
 * open), a see-through one, a picture drawn again over one, and many again a while after the first.
 * Each goes to hd-items\shots\ as a BMP of the window, with a .txt of the frame's list: every entry,
 * where it is in the game and in the window. Read back at the buffer swap; written by a thread of
 * its own so the frame does not wait on the disk. */
enum { SHOT_PANEL, SHOT_SEE_THROUGH, SHOT_REDRAWN, SHOT_PANEL_LATER, SHOT_KINDS };
static const char *const shot_names[SHOT_KINDS] = { "panel", "see-through", "drawn-again", "panel-later" };
#define MAX_SHOTS   4
#define SHOT_STREAK 30
static int shot_streak[SHOT_KINDS], nshots, shot_wanted = -1;
static BOOL shot_done[SHOT_KINDS];
static DWORD shot_panel_time;
static const struct list *shot_list;

struct shot_job { char path[MAX_PATH]; BYTE *data; DWORD size; };

static DWORD WINAPI write_shot(void *arg)
{
    struct shot_job *job = arg;
    FILE *f = fopen(job->path, "wb");
    BOOL ok = f && fwrite(job->data, job->size, 1, f) == 1;
    if (f) fclose(f);
    log_line("hd items: screenshot %s %s", job->path, ok ? "written" : "NOT written");
    free(job->data);
    free(job);
    return 0;
}

/* Game coordinates to the window's pixels (top row 0), through u_MVP and D2GL's viewport. */
static void to_window(float x, float y, int win_h, float *wx, float *wy)
{
    float cx = mvp[0] * x + mvp[4] * y + mvp[12], cy = mvp[1] * x + mvp[5] * y + mvp[13];
    float cw = mvp[3] * x + mvp[7] * y + mvp[15];
    if (cw == 0.0f) cw = 1.0f;
    *wx = (float)viewport[0] + (cx / cw * 0.5f + 0.5f) * (float)viewport[2];
    *wy = (float)win_h - ((float)viewport[1] + (cy / cw * 0.5f + 0.5f) * (float)viewport[3]);
}

static void shot_notes(const char *path, const struct list *l, int kind, int w, int h)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    static const char *const types[] = { "?", "hd", "over" };
    static const char *const blends[] = { "alpha", "add", "multiply" };
    fprintf(f, "shot %s, window %dx%d, D2GL viewport %d,%d %dx%d, frame list of %d entries (%d with an HD copy)\n",
            shot_names[kind], w, h, viewport[0], viewport[1], viewport[2], viewport[3], l->n, l->hd);
    fprintf(f, "flags: 1 at its size, 2 held back (HD stands in), 4 covered, 8 bad, 16 can be drawn again,"
               " 32 drawn again, 64 checked, 128 something over it\n");
    fprintf(f, "#    type key              game box                     window box               flags mode blend alpha colour  from\n");
    for (int i = 0; i < l->n; i++) {
        const struct entry *e = &l->e[i];
        if (!(e->x1 > e->x0)) continue;
        float wx0, wy0, wx1, wy1;
        to_window(e->x0, e->y0, h, &wx0, &wy1);
        to_window(e->x1, e->y1, h, &wx1, &wy0);
        if (wy0 > wy1) { float t = wy0; wy0 = wy1; wy1 = t; }
        char from[128] = "", key[24];
        if (e->type == E_OVER) describe(e, from, sizeof from);
        _snprintf(key, sizeof key, "%016I64x", e->key);   /* msvcrt's: fprintf here is MinGW's */
        key[sizeof key - 1] = '\0';
        fprintf(f, "%-4d %-4s %s %6.1f,%6.1f .. %6.1f,%6.1f  %5.0f,%5.0f .. %5.0f,%5.0f  %5d %4d %-8s %5d %06lX  %s\n",
                i, types[e->type < 3 ? e->type : 0], key, (double)e->x0, (double)e->y0, (double)e->x1, (double)e->y1,
                (double)wx0, (double)wy0, (double)wx1, (double)wy1, e->flags, e->type == E_HD ? e->kind : -1,
                (e->flags & F_VALID) || (e->flags & F_PICTURE) ? blends[e->blend < 3 ? e->blend : 0] : "-",
                e->alpha, (unsigned long)e->tint, from);
    }
    fclose(f);
}

static void take_shot(HDC dc)
{
    int kind = shot_wanted;
    shot_wanted = -1;
    if (kind < 0) return;
    shot_done[kind] = TRUE;
    nshots++;
    int w = 0, h = 0;
    RECT r;
    HWND wnd = dc ? WindowFromDC(dc) : NULL;
    if (wnd && GetClientRect(wnd, &r)) {
        w = r.right - r.left;
        h = r.bottom - r.top;
    } else {
        GLint vp[4] = { 0 };
        p_glGetIntegerv(GL_VIEWPORT, vp);
        w = vp[0] + vp[2];
        h = vp[1] + vp[3];
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        log_line("hd items: screenshot %s not taken: window %dx%d", shot_names[kind], w, h);
        return;
    }
    DWORD size = 54 + (DWORD)w * h * 4;
    struct shot_job *job = malloc(sizeof *job);
    BYTE *data = job ? malloc(size) : NULL;
    if (!data) {
        free(job);
        log_line("hd items: screenshot %s not taken: no memory for %lu bytes", shot_names[kind], (unsigned long)size);
        return;
    }
    GLint was_read_fb = 0, was_pack = 0, was_align = 0, was_row = 0, was_buffer = 0;
    p_glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &was_read_fb);
    p_glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &was_pack);
    p_glGetIntegerv(GL_PACK_ALIGNMENT, &was_align);
    p_glGetIntegerv(GL_PACK_ROW_LENGTH, &was_row);
    if (was_read_fb) p_glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    p_glGetIntegerv(GL_READ_BUFFER, &was_buffer);
    if (was_buffer != GL_BACK) p_glReadBuffer(GL_BACK);
    if (was_pack) p_glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
    p_glPixelStorei(GL_PACK_ALIGNMENT, 4);
    p_glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    p_glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, data + 54);   /* bottom row first, as a BMP */
    p_glPixelStorei(GL_PACK_ALIGNMENT, was_align);
    p_glPixelStorei(GL_PACK_ROW_LENGTH, was_row);
    if (was_pack) p_glBindBuffer(GL_PIXEL_PACK_BUFFER, (GLuint)was_pack);
    if (was_buffer != GL_BACK) p_glReadBuffer((GLenum)was_buffer);
    if (was_read_fb) p_glBindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)was_read_fb);

    memset(data, 0, 54);
    data[0] = 'B'; data[1] = 'M';
    *(DWORD *)(data + 2) = size;
    *(DWORD *)(data + 10) = 54;
    *(DWORD *)(data + 14) = 40;
    *(LONG *)(data + 18) = w;
    *(LONG *)(data + 22) = h;
    *(WORD *)(data + 26) = 1;
    *(WORD *)(data + 28) = 32;
    *(DWORD *)(data + 34) = (DWORD)w * h * 4;

    char dir[MAX_PATH], notes[MAX_PATH];
    _snprintf(dir, sizeof dir, "%shd-items\\shots", log_dir());
    dir[sizeof dir - 1] = '\0';
    CreateDirectoryA(dir, NULL);
    SYSTEMTIME t;
    GetLocalTime(&t);
    _snprintf(job->path, sizeof job->path, "%s\\%02d%02d%02d-%s.bmp", dir, t.wHour, t.wMinute, t.wSecond, shot_names[kind]);
    job->path[sizeof job->path - 1] = '\0';
    _snprintf(notes, sizeof notes, "%s\\%02d%02d%02d-%s.txt", dir, t.wHour, t.wMinute, t.wSecond, shot_names[kind]);
    notes[sizeof notes - 1] = '\0';
    if (shot_list) shot_notes(notes, shot_list, kind, w, h);
    job->data = data;
    job->size = size;
    HANDLE th = CreateThread(NULL, 0, write_shot, job, 0, NULL);
    if (th) CloseHandle(th);
    else write_shot(job);
}

static void shot_check(const struct list *l, int hd, int see_through, int redrawn)
{
    if (!opt_shots || nshots >= MAX_SHOTS || shot_wanted >= 0) return;
    BOOL now[SHOT_KINDS] = {
        hd >= 20,
        see_through > 0,
        redrawn > 0,
        hd >= 20 && shot_done[SHOT_PANEL] && GetTickCount() - shot_panel_time >= 90000,
    };
    for (int k = 0; k < SHOT_KINDS; k++) {
        if (shot_done[k]) continue;
        shot_streak[k] = now[k] ? shot_streak[k] + 1 : 0;
        if (shot_streak[k] >= SHOT_STREAK && shot_wanted < 0) {
            shot_wanted = k;
            shot_list = l;
            if (k == SHOT_PANEL) shot_panel_time = GetTickCount();
        }
    }
}

/* --- The frame's pictures ------------------------------------------------------------------------------------- */

static void forget_textures(void)
{
    for (int i = 0; i < npics; i++) {
        pics[i].tex = 0;
        InterlockedExchange(&pics[i].ready, 0);
    }
    for (int i = 0; i < (int)novls; i++) ovls[i].tex = 0;
}

static void set_blend(int blend)
{
    switch (blend) {
    case B_ADD: p_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE); break;
    case B_MUL: p_glBlendFuncSeparate(GL_DST_COLOR, GL_ZERO, GL_ZERO, GL_ONE); break;
    default:    p_glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA); break;
    }
}

/* In the list's order: the HD copies, and over them the pictures laid over them, drawn again. */
static void draw_list(const struct list *l)
{
    if (gl_state == GL_FAILED) return;
    if (gl_state == GL_READY && p_wglGetCurrentContext() != gl_context) {
        log_line("hd items: D2GL's context changed -- set up again");
        forget_textures();
        colors_binding = -1;
        mod_program = 0;
        nnot_mod = 0;
        gl_state = GL_NOT_YET;
    }
    if (gl_state == GL_NOT_YET) gl_state = gl_init() ? GL_READY : GL_FAILED;
    if (gl_state != GL_READY || !have_mvp) return;

    int n = 0;
    for (int i = 0; i < l->n && n < MAX_QUADS; i++) {
        const struct entry *e = &l->e[i];
        if (e->type == E_HD) {
            if (!(e->flags & F_VALID) || pics[e->pic].failed) continue;
            if ((e->flags & F_COVERED) && !(e->flags & F_SUPPRESSED)) continue;
        } else if (e->type == E_OVER) {
            if ((e->flags & (F_PICTURE | F_REDRAW)) != (F_PICTURE | F_REDRAW) || e->pic < 0 || e->pic >= (int)novls)
                continue;
        } else {
            continue;
        }
        GLfloat *q = &quad_data[n * 16];
        q[0] = e->x0; q[1] = e->y0; q[2] = 0.0f; q[3] = 0.0f;
        q[4] = e->x1; q[5] = e->y0; q[6] = 1.0f; q[7] = 0.0f;
        q[8] = e->x1; q[9] = e->y1; q[10] = 1.0f; q[11] = 1.0f;
        q[12] = e->x0; q[13] = e->y1; q[14] = 0.0f; q[15] = 1.0f;
        quad_entry[n++] = (short)i;
    }
    if (!n) return;

    GLint was_program = 0, was_vao = 0, was_vbo = 0, was_active = 0, was_tex = 0, was_sampler = 0;
    GLint src_rgb = 0, dst_rgb = 0, src_a = 0, dst_a = 0;
    p_glGetIntegerv(GL_CURRENT_PROGRAM, &was_program);
    p_glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &was_vao);
    p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &was_vbo);
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &was_active);
    p_glGetIntegerv(GL_BLEND_SRC_RGB, &src_rgb);
    p_glGetIntegerv(GL_BLEND_DST_RGB, &dst_rgb);
    p_glGetIntegerv(GL_BLEND_SRC_ALPHA, &src_a);
    p_glGetIntegerv(GL_BLEND_DST_ALPHA, &dst_a);
    GLboolean blend = p_glIsEnabled(GL_BLEND);
    p_glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
    p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &was_tex);
    p_glGetIntegerv(GL_SAMPLER_BINDING, &was_sampler);
    if (was_sampler) p_glBindSampler((GLuint)unit, 0);

    p_glUseProgram(program);
    find_colors();
    p_glUniform1i(loc_gamma, opt_gamma && colors_binding >= 0 ? 1 : 0);
    p_glUniformMatrix4fv(loc_mvp, 1, 0, mvp);
    p_glBindVertexArray(vao);
    p_glBindBuffer(GL_ARRAY_BUFFER, vbo);
    p_glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)(n * 16 * sizeof(GLfloat)), quad_data);
    if (!blend) p_glEnable(GL_BLEND);
    uploads_left = UPLOADS_PER_FRAME;
    int hd = 0, see_through = 0, redrawn = 0, blend_set = -1, mode_set = -1;
    for (int i = 0; i < n; i++) {
        const struct entry *e = &l->e[quad_entry[i]];
        GLuint tex;
        if (e->type == E_HD) {
            struct pic *p = &pics[e->pic];
            if (!pic_texture(p)) continue;
            tex = p->tex;
            hd++;
            if (e->kind != DRAWMODE_NORMAL) see_through++;
        } else {
            struct ovl *v = &ovls[e->pic];
            if (!v->tex) v->tex = make_texture(v->w, v->h, v->rgba, FALSE);
            tex = v->tex;
            redrawn++;
        }
        if (e->blend != blend_set) {
            blend_set = e->blend;
            set_blend(blend_set);
            int mode = blend_set == B_MUL ? 2 : blend_set == B_ADD ? 1 : 0;
            if (mode != mode_set) {
                mode_set = mode;
                p_glUniform1i(loc_mode, mode);
            }
        }
        DWORD tint = e->tint ? e->tint : 0xFFFFFF;   /* no colour seen: as it is */
        p_glUniform4f(loc_tint, (GLfloat)((tint >> 16) & 0xFF) / 255.0f, (GLfloat)((tint >> 8) & 0xFF) / 255.0f,
                      (GLfloat)(tint & 0xFF) / 255.0f, (GLfloat)e->alpha / 255.0f);
        p_glBindTexture(GL_TEXTURE_2D, tex);
        p_glDrawArrays(GL_TRIANGLE_FAN, i * 4, 4);
    }
    p_glBlendFuncSeparate((GLenum)src_rgb, (GLenum)dst_rgb, (GLenum)src_a, (GLenum)dst_a);
    if (!blend) p_glDisable(GL_BLEND);
    p_glBindTexture(GL_TEXTURE_2D, (GLuint)was_tex);
    if (was_sampler) p_glBindSampler((GLuint)unit, (GLuint)was_sampler);
    p_glActiveTexture((GLenum)was_active);
    p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)was_vbo);
    p_glBindVertexArray((GLuint)was_vao);
    p_glUseProgram((GLuint)was_program);
    InterlockedExchangeAdd(&stat_drawn, hd);
    InterlockedExchangeAdd(&stat_redrawn, redrawn);
    render_heartbeat = GetTickCount() | 1;

    static BOOL told, told_see_through, told_redrawn;
    if (!told) {
        told = TRUE;
        log_line("hd items: first frame with HD pictures: %d drawn", hd);
    }
    if (see_through && !told_see_through) {
        told_see_through = TRUE;
        log_line("hd items: first frame with see-through HD pictures: %d of %d", see_through, hd);
    }
    if (redrawn && !told_redrawn) {
        told_redrawn = TRUE;
        log_line("hd items: first frame with pictures drawn again over HD copies: %d", redrawn);
    }
    shot_check(l, hd, see_through, redrawn);
}

static BOOL swap_hooked;

static void before_draw(BOOL at_swap)
{
    if (render_drawn || render_slot < 0 || GetCurrentThreadId() != render_thread) return;
    if (!at_swap) {
        if (gl_state == GL_FAILED) return;
        if (!load_gl()) {
            gl_state = GL_FAILED;
            log_line("hd items: OpenGL functions not found -- pictures drawn as the game draws them");
            return;
        }
        GLint current = 0;
        p_glGetIntegerv(GL_CURRENT_PROGRAM, &current);
        if (!is_mod_program((GLuint)current)) return;
        GLint loc = p_glGetUniformLocation((GLuint)current, "u_MVP");
        if (loc < 0) return;
        p_glGetUniformfv((GLuint)current, loc, mvp);
        p_glGetIntegerv(GL_VIEWPORT, viewport);
        have_mvp = TRUE;
    }
    render_drawn = TRUE;
    draw_list(&lists[render_slot]);
    if (!swap_hooked && shot_wanted >= 0) take_shot(NULL);   /* no swap to wait for: before the mod layer */
}

static void WINAPI our_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    before_draw(FALSE);
    real_draw_elements(mode, count, type, indices);
}

static void WINAPI our_draw_elements_glad(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    before_draw(FALSE);
    real_draw_elements_glad(mode, count, type, indices);
}

/* A frame drawn without D2GL's mod layer still gets its pictures, at the end. A shot is read back
   here, once D2GL has drawn everything. */
static BOOL WINAPI our_swap_buffers(HDC dc)
{
    before_draw(TRUE);
    if (GetCurrentThreadId() == render_thread) {
        if (shot_wanted >= 0 && gl_state == GL_READY) take_shot(dc);
        render_slot = -1;
    }
    return real_swap_buffers(dc);
}

/* --- Installing --------------------------------------------------------------------------------------------------- */

/* A function pointer D2GL keeps for glDrawElements besides its import, if any: the one word in its
   writable data holding opengl32's address. */
static void **find_glad_pointer(HMODULE gl, void *value)
{
    BYTE *base = (BYTE *)gl;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    void **found = NULL;
    int hits = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        if (!(s->Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
        void **p = (void **)(base + s->VirtualAddress), **end = (void **)(base + s->VirtualAddress + s->Misc.VirtualSize);
        for (; p < end; p++)
            if (*p == value) { found = p; hits++; }
    }
    return hits == 1 ? found : NULL;
}

/* D2Glide's blend calls and its palette, followed in its imports from glide3x. */
static void follow_state(HMODULE glide_user)
{
    if (!glide_user) {
        log_line("hd items: no D2Glide -- see-through pictures and pictures laid over others left to the game");
        return;
    }
    void *was;
    struct { const char *name; void *ours; void **real; } calls[] = {
        { "_grAlphaBlendFunction@16", (void *)our_blend, (void **)&real_blend },
        { "_grAlphaCombine@20", (void *)our_alpha_combine, (void **)&real_alpha_combine },
        { "_grColorCombine@20", (void *)our_colour_combine, (void **)&real_colour_combine },
        { "_grConstantColorValue@4", (void *)our_constant, (void **)&real_constant },
    };
    int i;
    for (i = 0; i < 4; i++) {
        if (!redirect_import(glide_user, "glide3x.dll", calls[i].name, calls[i].ours, &was)) break;
        *calls[i].real = was;
    }
    if (i < 4) {
        log_line("hd items: D2Glide does not import %s -- see-through pictures left to the game", calls[i].name);
        for (int j = 0; j < i; j++) redirect_import(glide_user, "glide3x.dll", calls[j].name, *calls[j].real, &was);
    } else {
        state_followed = TRUE;
    }
    if (redirect_import(glide_user, "glide3x.dll", "_grTexDownloadTable@8", (void *)our_table, &was))
        real_table = (gr_table_fn)was;
    else
        log_line("hd items: D2Glide does not import _grTexDownloadTable@8 -- pictures laid over HD copies left to the game");
}

/* From ui_zoom.c's install, once glide3x.dll is there. */
BOOL hd_items_install(HMODULE gl, HMODULE glide_user)
{
    if (active || !wanted) return active;
    if (!load_pictures() && wanted != 2) {
        log_line("hd items: no pictures in hd-items\\ -- nothing to draw");
        return FALSE;
    }
    void *was;
    if (!redirect_import(gl, "KERNEL32.dll", "ReleaseSemaphore", (void *)our_release, &was)) {
        log_line("hd items: glide3x does not import ReleaseSemaphore -- off");
        return FALSE;
    }
    real_release = (release_fn)was;
    if (!redirect_import(gl, "KERNEL32.dll", "WaitForSingleObject", (void *)our_wait, &was)) {
        redirect_import(gl, "KERNEL32.dll", "ReleaseSemaphore", (void *)real_release, &was);
        log_line("hd items: glide3x does not import WaitForSingleObject -- off");
        return FALSE;
    }
    real_wait = (wait_fn)was;
    if (!redirect_import(gl, "OPENGL32.dll", "glDrawElements", (void *)our_draw_elements, &was)) {
        redirect_import(gl, "KERNEL32.dll", "ReleaseSemaphore", (void *)real_release, &was);
        redirect_import(gl, "KERNEL32.dll", "WaitForSingleObject", (void *)real_wait, &was);
        log_line("hd items: glide3x does not import glDrawElements -- off");
        return FALSE;
    }
    real_draw_elements = (draw_elements_fn)was;
    BOOL swap = FALSE;
    if (redirect_import(gl, "GDI32.dll", "SwapBuffers", (void *)our_swap_buffers, &was)) {
        real_swap_buffers = (swap_buffers_fn)was;
        swap = TRUE;
        swap_hooked = TRUE;
    }
    BOOL glad = FALSE;
    void **slot = find_glad_pointer(gl, (void *)real_draw_elements);
    if (slot) {
        real_draw_elements_glad = (draw_elements_fn)*slot;
        InterlockedExchangePointer(slot, (void *)our_draw_elements_glad);
        glad = TRUE;
    }
    follow_state(glide_user);
    active = TRUE;
    log_line("hd items: on -- glide3x's semaphores and glDrawElements followed%s%s; D2Glide's blend %s, its palette %s;"
             " see-through pictures %s, pictures laid over HD copies %s, screenshots %s; %s",
             glad ? ", and its own pointer to it" : "", swap ? ", SwapBuffers too" : "",
             state_followed ? "followed" : "NOT followed", real_table ? "followed" : "NOT followed",
             opt_translucent && state_followed ? "in HD" : "left to the game",
             opt_covers && real_table ? "drawn again" : "left to the game", opt_shots ? "on (at most 4)" : "off",
             wanted == 2 ? "item pictures without an HD copy go to hd-items\\seen\\" : "");
    return TRUE;
}
