#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* Open panels drawn larger (prototype, 2026-12-05). See docs/ui-zoom.md; the research it came out
 * of is docs/ui-zoom-research.md.
 *
 * While a panel is open (inventory, stash, character, cube, vendor, waypoints ...), the panels and
 * only they are drawn larger: x1.2 at 1068x800, about the point where the left and the right panel
 * meet at the top of their art. The world, the control bar, the frame around the panels and PD2's
 * pad hints beside and above them stay as they are. D2GL's HD text, HD cursor and item quantities
 * stay on: they move with the panels, at their own size.
 *
 * How, in short (the details are with each part):
 *   - D2GL detours the D2Gfx and D2Win functions everything is drawn with. Each detour's jump goes
 *     through a thunk here first, so every drawing call is seen with its caller, and the thunk
 *     sees it return too.
 *   - A call that draws at a point in an open panel's zone has its position arguments moved:
 *     p' = c + (p - c) * s. What D2GL draws from those arguments itself (HD text, item quantities,
 *     the black boxes behind text) moves with them. An image's vertices are then scaled by s about
 *     its new position, on their way from D2Glide to D2GL.
 *   - D2 keeps every position in its own, unscaled coordinates. The mouse is turned back on its way
 *     in (pad_cursor.c's window procedure asks ui_zoom_mouse) and forward on its way out
 *     (SetCursorPos, D2Client's own WM_MOUSEMOVE). D2GL draws its HD cursor from two pointers to
 *     D2's mouse; they point at a copy here, which holds where the cursor is on the screen.
 *
 * Off unless aspect.cfg says `panels = stretch`; nothing is hooked until it does. */

#define D2C_SCREEN_W     0xDBC48
#define D2C_SCREEN_H     0xDBC4C
#define D2C_PANEL_DX     0x11B9A0    /* the panels' 640x480 block: x of its left edge */
#define D2C_PANEL_DY     0x11B9A4    /* minus y of its top */
#define D2C_PANELS_OPEN  0x11C414    /* 1: a panel on the right (inventory ...), 2: on the left, 3: both */
#define D2C_MOUSE_X      0x11B828
#define D2C_MOUSE_Y      0x11B824
#define D2C_PLAYER       0x11BBFC    /* the player's unit; NULL outside a game */
#define D2C_UI_VARS      0xFAD80     /* one DWORD per panel and window, non-zero while open */
#define D2C_UI_COUNT     0x26

#define OPEN_RIGHT       1
#define OPEN_LEFT        2

#define D2C_BAR_SITE     0xC3B96     /* call +0x29250 in the interface draw +0xC39E0 */
#define D2C_BAR_FN       0x29250
static const DWORD cursor_sites[] = { 0x29D98, 0x43F0D, 0x4438D, 0x71AB6, 0x71B4F, 0x71BA4 };
#define CURSOR_SITES (int)(sizeof cursor_sites / sizeof cursor_sites[0])

/* PD2's pad-hint overlay, which draws the strip of panel tabs over the panels' top (y 74..138 at
   1068x800). Its own calls are left alone. See aspect.c's hint places for the function. */
#define PD2_OVERLAY_FROM 0x2ED720
#define PD2_OVERLAY_TO   0x2EDB4C

/* Where things are, from the census of 2026-12-05 at 1068x800 (block at 214,160). */
#define ART_ABOVE     35      /* PD2's panel art starts 35 above the block (y 125) ... */
#define ART_HEIGHT    502     /* ... and is 502 high (to 627) */
#define BAR_CLEAR     67      /* the art ends at least this far above the bottom: the bar is 64 high */
#define ZONE_LEFT     450     /* a left panel's parts reach 428 left of the seam (PD2's page buttons) */
#define ZONE_RIGHT    330     /* a right panel's, 320 right of it */
#define PART_ZONE     326     /* a panel's own parts, from its left edge; the frame beside it is further out */
#define ZONE_TOP      40      /* above: the hovered monster's name, buffs, messages */
#define ZONE_BELOW    480     /* below the block's bottom: the control bar */
#define BAR_MIDDLE    64      /* the control bar: 64 high in the middle ... */
#define BAR_ORBS      137     /* ... 137 at the orbs, */
#define ORB_LEFT      157     /* which end 157 from the left */
#define ORB_RIGHT     117     /* and start 117 from the right */
#define OFF_SCREEN    64      /* an image reaching further out than this is the frame around the panels */
#define MIN_SCALE     1.02f

#define VERTEX_READ 24               /* x, y, argb, q, s, t: what D2GL reads of a vertex */
#define MAX_VERTS   4096
#define DEPTH       64               /* drawing calls inside drawing calls */
#define BORDERS     4
#define SHOTS       12               /* screenshots a session, with panel_shots = on */

static enum { WAITING, ON, OFF } state = WAITING;
enum { MODE_NORMAL, MODE_STRETCH, MODE_CENSUS };
static volatile LONG wanted;         /* aspect.cfg's `panels`: MODE_* */
static volatile LONG scale_wanted = 120;   /* `panel_scale`, in hundredths */
static volatile LONG shots_wanted;   /* `panel_shots = on` */

/* The stretch of the frame being drawn, decided at its first drawing call (by then D2 has handled
   the input that opens or closes a panel), and of the frame on screen, which the mouse is on.
   p' = c + (p - c) * s, the same for both sides. */
struct box { float x0, y0, x1, y1; };
struct frame {
    BOOL on;
    float s, cx, cy;
    int w, h, open;
    BOOL part;              /* only a part of the right panel is shown (inv_tabs.c): D2's box of it, */
    struct box from, to;    /* and the box it takes on the screen */
};
static struct frame cur, shown;
static BOOL fresh = TRUE;            /* no drawing call yet since the last swap */
static DWORD draw_thread;
static void decide(void);
extern volatile LONG frame_serial;     /* frame.c */

/* inv_tabs.c: one half of the inventory shown alone, D2's box of it and the screen's. */
BOOL inv_tabs_view(float from[4], float to[4]);
void inv_tabs_frame(void);
/* hud.c: a text of BH's moved with the bar it belongs to; the next frame's style. */
void hud_text(DWORD caller, const wchar_t *text, int *x, int *y);
void hud_frame(void);
int hud_style_get(void);                 /* text_size.c */
extern int hud_on;
int inventory_tabs_get(void);            /* text_size.c */

/* hd_items.c: item pictures drawn from upscaled copies, which rides on the thunks and the vertex
   hooks here. */
BOOL hd_items_on(void);
int hd_items_wanted(void);
BOOL hd_items_install(HMODULE gl, HMODULE glide_user);
int hd_items_image(int how, const DWORD *regs, int stage, int nested, int *pw, int *ph);
void hd_items_elsewhere(int how, const DWORD *regs, int stage);
void hd_items_unowned(float x0, float y0, float x1, float y1, int stage);
BOOL hd_items_batch(int entry, float x0, float y0, float x1, float y1, float scale, DWORD caller, int kind,
                    int pw, int ph, float ax, float ay, DWORD argb);
void hd_items_frame(void);

/* Boxes, on the screen, of what was drawn stretched on each side (0 left, 1 right) and of PD2's
   strip of panel tabs: the mouse is turned back over the first two and not over the strip. */
static const struct box no_box = { 1e9f, 1e9f, -1e9f, -1e9f };
static struct box frame_box[2], shown_box[2], frame_strip, shown_strip;

static void grow(struct box *b, float x0, float y0, float x1, float y1)
{
    if (x0 < b->x0) b->x0 = x0;
    if (y0 < b->y0) b->y0 = y0;
    if (x1 > b->x1) b->x1 = x1;
    if (y1 > b->y1) b->y1 = y1;
}

static __inline BOOL in_box(const struct box *b, int x, int y)
{
    return (float)x >= b->x0 && (float)x < b->x1 && (float)y >= b->y0 && (float)y < b->y1;
}

/* --- The world nearer ------------------------------------------------------------------------------
 * text_size.c's `world_zoom`; see docs/world-zoom.md. D2 draws the world before the interface, which
 * D2GL's stage tells apart. While it is the world's, every vertex is taken z times further from the
 * point the character stands at: the screen's middle, or that of the half an open panel leaves. What
 * the interface draws for things in the world (names, the labels of dropped items) is only moved. */

int world_zoom_get(void);
static struct world { BOOL on; float z, tx, ty; } world;     /* p' = p * z + t; settled between frames */
static BOOL world_ready;                                     /* the calls that draw names are followed */
static volatile int in_world;                                /* inside one of them */

static void world_frame(void)
{
    int percent = world_zoom_get();
    BOOL was = world.on;
    world.on = world_ready && percent > 100 && d2.d2client && *D2CLIENT_VAR(void *, D2C_PLAYER);
    if (!world.on) return;
    int w = *D2CLIENT_VAR(int, D2C_SCREEN_W), h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
    int open = *D2CLIENT_VAR(int, D2C_PANELS_OPEN), x = w / 2;
    if (open == OPEN_RIGHT) x -= w / 4;
    if (open == OPEN_LEFT) x += w / 4;
    /* The hair more keeps a pixel's middle off the line between two of a texture's, where two tiles
       side by side could round apart: z is in twentieths, so it falls a quarter of a step beside. */
    world.z = (float)percent / 100.0f;
    world.tx = (float)x * (1.0f - world.z) + 0.0125f;
    world.ty = (float)(h / 2) * (1.0f - world.z) + 0.0125f;
    static BOOL told;
    if (!was && !told) {
        told = TRUE;
        log_line("ui zoom: the world x%.2f about %d,%d", world.z, x, h / 2);
    }
}

#define ENEMY_Y 0x20

static __inline void nearer(float *xy)
{
    xy[0] = xy[0] * world.z + world.tx;
    xy[1] = xy[1] * world.z + world.ty;
}

static __inline int round_i(float v) { return (int)floorf(v + 0.5f); }
static __inline float sx(float x) { return cur.cx + (x - cur.cx) * cur.s; }
static __inline float sy(float y) { return cur.cy + (y - cur.cy) * cur.s; }

/* --- D2GL ---------------------------------------------------------------------------------------
 * PD2's D2GL exports _d2glConfigQueryImpl@4, a switch over setting ids that reads each byte of its
 * App struct directly: movzx eax, byte [addr]; pop ebp; ret 4. Id 3 is HD text (0x102B1618 in the
 * build of 2026-10-24). It is only read here. Writing App's bytes is not safe: PD2 calls D2GL's
 * setter during play, and that saves all of App to d2gl.json (2026-12-05, see docs/ui-zoom.md). */

static const BYTE *gl_hd_text;

static BOOL find_d2gl_hd_text(HMODULE gl)
{
    BYTE *q = (BYTE *)GetProcAddress(gl, "_d2glConfigQueryImpl@4");
    if (!q) return FALSE;
    static const BYTE head[] = { 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0x83, 0xF8 };
    if (memcmp(q, head, sizeof head) || q[9] != 0x77 || q[11] != 0xFF || q[12] != 0x24 || q[13] != 0x85)
        return FALSE;
    if (q[8] < 3) return FALSE;                       /* the highest id it answers */
    BYTE *c = (*(BYTE ***)(q + 14))[3];
    if (c[0] != 0x0F || c[1] != 0xB6 || c[2] != 0x05 || c[7] != 0x5D || c[8] != 0xC2 || c[9] != 0x04)
        return FALSE;
    gl_hd_text = *(BYTE **)(c + 3);
    return TRUE;
}

/* For text_size.c, which may be on without anything here. */
const BYTE *ui_zoom_hd_text_switch(HMODULE gl)
{
    return gl_hd_text || find_d2gl_hd_text(gl) ? gl_hd_text : NULL;
}

static __inline BOOL hd_text(void) { return !gl_hd_text || *gl_hd_text; }

/* D2GL keeps which part of the frame D2 is drawing in App.game.draw_stage, a byte: 0 the world,
   1 the interface (from D2Client +0xC39E6), 2 the automap, 3 after the automap, 4 the item on the
   cursor, 5 the cursor. It sits 12 bytes after App.game.custom_size, which the exported
   _setCustomScreenSize@8 writes (0x102B150C, so 0x102B1518, in the build of 2026-10-24). Each
   stage is set by one `mov byte [stage], n` in D2GL's code; all five are looked for. */

static BYTE *gl_stage;

static BOOL find_d2gl_stage(HMODULE gl)
{
    BYTE *f = (BYTE *)GetProcAddress(gl, "_setCustomScreenSize@8");
    static const BYTE head[] = { 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08, 0xA3 };
    if (!f || memcmp(f, head, sizeof head) || f[11] != 0x8B || f[12] != 0x45 || f[13] != 0x0C || f[14] != 0xA3)
        return FALSE;
    BYTE *custom = *(BYTE **)(f + 7);
    if (*(BYTE **)(f + 15) != custom + 4) return FALSE;
    BYTE *stage = custom + 12;

    BYTE *base = (BYTE *)gl;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int found = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        BYTE *p = base + sec->VirtualAddress, *end = p + sec->Misc.VirtualSize - 7;
        for (; p < end; p++)
            if (p[0] == 0xC6 && p[1] == 0x05 && *(BYTE **)(p + 2) == stage && p[6] >= 1 && p[6] <= 5)
                found |= 1 << p[6];
    }
    if (found != 0x3E) return FALSE;
    gl_stage = stage;
    return TRUE;
}

/* D2GL reads D2's mouse through two pointers of its own (d2::mouse_x and d2::mouse_y, at
   0x102B16BC and 0x102B16C0 in the build of 2026-10-24): for its HD cursor, for where a tooltip
   goes, and for the position it puts in WM_MOUSEWHEEL. They are found as the one pair of
   neighbouring words in its data that hold D2Client +0x11B828 and +0x11B824, and pointed at
   vis_mouse, which is kept at where D2's cursor is on the screen. */

static int vis_mouse[2];
static int **gl_mouse;
static BOOL mouse_repointed;

static BOOL find_d2gl_mouse(HMODULE gl)
{
    int *mx = D2CLIENT_VAR(int, D2C_MOUSE_X), *my = D2CLIENT_VAR(int, D2C_MOUSE_Y);
    BYTE *base = (BYTE *)gl;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int **found = NULL, n = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_WRITE)) continue;
        BYTE *p = base + sec->VirtualAddress;
        for (DWORD off = 0; off + 8 <= sec->Misc.VirtualSize; off += 4) {
            int **q = (int **)(p + off);
            if (q[0] == mx && q[1] == my) { found = q; n++; }
        }
    }
    if (n != 1) return FALSE;
    gl_mouse = found;
    return TRUE;
}

/* --- The mouse --------------------------------------------------------------------------------- */

/* A point of the picture on screen, over a stretched panel: not on the control bar, not on PD2's
   strip of panel tabs. */
static BOOL on_stretched(int x, int y)
{
    if (!shown.on) return FALSE;
    if (shown.part) return in_box(&shown.to, x, y);
    if (y >= shown.h - BAR_MIDDLE || ((x < ORB_LEFT || x >= shown.w - ORB_RIGHT) && y >= shown.h - BAR_ORBS))
        return FALSE;
    if (in_box(&shown_strip, x, y)) return FALSE;
    return in_box(&shown_box[0], x, y) || in_box(&shown_box[1], x, y);
}

/* A window of an NPC's drawn larger (see Dialogs below), of the frame being drawn and of the one on
   screen: D2's box, and the box it takes on the screen. */
struct dialog { BOOL on; float s, cx, cy; struct box from, to; };
static struct dialog frame_dialog, shown_dialog;

/* Whether the mouse is on the world: no panel or window open, and above the control bar, as D2 has it. */
#define BAR_HEIGHT 47
static BOOL mouse_on_world(int y)
{
    static const BYTE windows[] = { 1, 2, 3, 4, 8, 9, 11, 12, 14, 15, 20, 22, 23, 24, 25, 26, 28, 29, 30, 33, 36, 37 };
    if (!world.on || !mouse_repointed || *D2CLIENT_VAR(int, D2C_PANELS_OPEN)) return FALSE;
    if (y >= *D2CLIENT_VAR(int, D2C_SCREEN_H) - BAR_HEIGHT) return FALSE;
    const DWORD *ui = D2CLIENT_VAR(DWORD, D2C_UI_VARS);
    for (int i = 0; i < (int)sizeof windows; i++) if (ui[windows[i]]) return FALSE;
    return TRUE;
}

/* Game coordinates of D2's to where they are on the screen, and back. */
static BOOL stretch_point(int *x, int *y)
{
    const struct dialog *d = &shown_dialog;
    if (d->on && in_box(&d->from, *x, *y)) {
        *x = (int)floorf(d->cx + ((float)*x + 0.5f - d->cx) * d->s);
        *y = (int)floorf(d->cy + ((float)*y + 0.5f - d->cy) * d->s);
        return TRUE;
    }
    if (world.on && mouse_on_world(*y)) {
        int wx = (int)floorf(((float)*x + 0.5f) * world.z + world.tx), wy = (int)floorf(((float)*y + 0.5f) * world.z + world.ty);
        if (!mouse_on_world(wy)) return FALSE;
        *x = wx;
        *y = wy;
        return TRUE;
    }
    if (!shown.on || (shown.part && !in_box(&shown.from, *x, *y))) return FALSE;
    int px = (int)floorf(shown.cx + ((float)*x + 0.5f - shown.cx) * shown.s);
    int py = (int)floorf(shown.cy + ((float)*y + 0.5f - shown.cy) * shown.s);
    if (!on_stretched(px, py)) return FALSE;
    *x = px;
    *y = py;
    return TRUE;
}

static void unstretch_point(int *x, int *y)
{
    const struct dialog *d = &shown_dialog;
    if (d->on && in_box(&d->to, *x, *y)) {
        *x = (int)floorf(d->cx + ((float)*x + 0.5f - d->cx) / d->s);
        *y = (int)floorf(d->cy + ((float)*y + 0.5f - d->cy) / d->s);
        return;
    }
    if (mouse_on_world(*y)) {
        *x = (int)floorf(((float)*x + 0.5f - world.tx) / world.z);
        *y = (int)floorf(((float)*y + 0.5f - world.ty) / world.z);
        return;
    }
    if (!on_stretched(*x, *y)) return;
    *x = (int)floorf(shown.cx + ((float)*x + 0.5f - shown.cx) / shown.s);
    *y = (int)floorf(shown.cy + ((float)*y + 0.5f - shown.cy) / shown.s);
}

/* For item_menu.c's list of runewords, which is drawn as it is rather than with a panel: where a
   point of D2's is on the screen. */
void ui_zoom_screen_point(int *x, int *y) { stretch_point(x, y); }

static void update_vis_mouse(void)
{
    if (!mouse_repointed) return;
    int x = *D2CLIENT_VAR(int, D2C_MOUSE_X), y = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
    stretch_point(&x, &y);
    vis_mouse[0] = x;
    vis_mouse[1] = y;
}

static BOOL own_message;                 /* D2Client's to itself, in its own coordinates */

/* From pad_cursor.c's window procedure, which sits under PD2's and so sees game coordinates. */
LPARAM ui_zoom_mouse(UINT msg, LPARAM lp)
{
    if (own_message || (!shown.on && !shown_dialog.on && !world.on)) return lp;
    switch (msg) {
    case WM_MOUSEMOVE: case WM_MOUSEHOVER:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        break;
    case WM_MOUSEWHEEL:              /* D2GL puts its own copy of the cursor here: vis_mouse */
        if (mouse_repointed) break;
        return lp;
    default:
        return lp;
    }
    int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
    unstretch_point(&x, &y);
    return MAKELPARAM(x, y);
}

typedef BOOL (WINAPI *set_cursor_pos_fn)(int, int);
typedef LRESULT (WINAPI *send_message_fn)(HWND, UINT, WPARAM, LPARAM);
static set_cursor_pos_fn real_set_cursor_pos[3];
static send_message_fn real_send_message;

/* Game coordinates in, as D2GL's own SetCursorPos detour expects; stretched on the way. */
static BOOL WINAPI set_cursor_pos_0(int x, int y) { stretch_point(&x, &y); return real_set_cursor_pos[0](x, y); }
static BOOL WINAPI set_cursor_pos_1(int x, int y) { stretch_point(&x, &y); return real_set_cursor_pos[1](x, y); }
static BOOL WINAPI set_cursor_pos_2(int x, int y) { stretch_point(&x, &y); return real_set_cursor_pos[2](x, y); }
static const set_cursor_pos_fn set_cursor_pos_hooks[3] = { set_cursor_pos_0, set_cursor_pos_1, set_cursor_pos_2 };

/* D2Client sends itself WM_MOUSEMOVE at its own cursor, so what is under it is looked at again. */
static LRESULT WINAPI our_send_message(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_MOUSEMOVE && !own_message && world.on && mouse_on_world(0)) {
        own_message = TRUE;
        LRESULT result = real_send_message(window, msg, wp, lp);
        own_message = FALSE;
        return result;
    }
    if (msg == WM_MOUSEMOVE && (shown.on || shown_dialog.on)) {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (stretch_point(&x, &y)) lp = MAKELPARAM(x, y);
    }
    return real_send_message(window, msg, wp, lp);
}

/* --- Drawing calls -------------------------------------------------------------------------------
 * D2GL detours the D2Gfx and D2Win functions everything draws the interface with: images, rects
 * and lines (D2Gfx ordinals 10041, 10019, 10074, 10079, 10046, 10014, 10010 in 1.13c) and text
 * (D2Win 10150, 10096, 10085, 10013). Each one's first instruction is a jump into glide3x.dll.
 * That jump is pointed at a thunk here instead. The thunk saves the registers and hands them and
 * the caller's stack to on_enter, which may change the call's arguments in place. Then, if
 * on_enter says so (in eax: no calling convention here passes anything in it), the thunk keeps the
 * caller's return address on a stack of its own, calls D2GL with the stack as the caller left it,
 * asks on_leave for the return address and returns there with D2GL's eax and edx. So the drawing
 * calls in progress are known, from the outermost, and the vertices D2Glide hands D2GL meanwhile
 * belong to the innermost. Calls from any thread but the one that draws go straight on. */

enum { K_IMAGE, K_SHIFTED, K_VCROP, K_CLIPPED, K_FAST, K_RECT, K_LINE, K_TEXT, K_TEXT_EX, K_FRAMED,
       K_RECT_TEXT, K_KINDS };
#define IS_IMAGE(k) ((k) <= K_FAST)
static const struct { const char *dll; WORD ordinal; const char *name; } entries[K_KINDS] = {
    { "D2Gfx.dll", 10041, "image" }, { "D2Gfx.dll", 10019, "shifted" }, { "D2Gfx.dll", 10074, "vcrop" },
    { "D2Gfx.dll", 10079, "clipped" }, { "D2Gfx.dll", 10046, "fast" }, { "D2Gfx.dll", 10014, "rect" },
    { "D2Gfx.dll", 10010, "line" }, { "D2Win.dll", 10150, "text" }, { "D2Win.dll", 10096, "text-ex" },
    { "D2Win.dll", 10085, "framed" }, { "D2Win.dll", 10013, "rect-text" },
};
#define ENTRY_THUNK 48

/* What a drawing call gets. */
enum {
    M_NONE,     /* drawn as given */
    M_SCALE,    /* its position moved; its vertices scaled by s about (ax, ay) */
    M_ARGS,     /* every position it was given moved; its vertices as they come */
    M_AWAY,     /* not in the part of the panel that is shown: its vertices are not handed on */
    M_UNDO,     /* found to be the frame around the panels after its position was moved: moved back */
};
enum { BOX_NONE, BOX_PANEL, BOX_STRIP };

struct call {
    DWORD ret;
    BYTE kind, mode, box, side;
    BYTE cut;                   /* M_SCALE: cut to the part of the panel that is shown */
    int hd;                     /* hd_items.c's entry for its picture, + 1; 0: none; below 0: the entry,
                                   negated, of a picture it may draw again over HD ones */
    int pw, ph;                 /* hd_items.c: its picture's size, when known (else 0), ... */
    int x, y;                   /* ... and where it was asked to be drawn, after any stretch */
    float ax, ay;               /* M_SCALE: where its vertices are scaled about */
    float dx, dy;               /* how far its position was moved */
    RECT clip;                  /* K_CLIPPED: its crop rectangle, moved with it */
    BYTE *font;                 /* D2GL's font drawn larger for a dialog's text, and its size before */
    float font_was;
};
static struct call calls[DEPTH];
static int depth;

static BOOL census_on;
static void census_text(int kind, DWORD caller, int x, int y);

static BOOL in_strip;                      /* inv_tabs.c draws PD2's strip of tabs */
static volatile int in_bar, in_cursor;     /* inside the control bar's call, the cursor's */
static BOOL cursor_stretched;              /* D2's cursor is over a stretched panel this frame */
static DWORD overlay_from, overlay_to;     /* PD2's pad-hint overlay */
static DWORD self_from, self_to;           /* this DLL */
static DWORD borders[BORDERS];             /* callers found drawing the frame around the panels */
static int nborders;

typedef DWORD (__fastcall *text_width_fn)(const wchar_t *text);
typedef WORD (__fastcall *font_height_fn)(void);
typedef void (__fastcall *screenshot_fn)(void);
static text_width_fn text_width;           /* D2Win 10028 and 10083, D2GL's HD measures when on */
static font_height_fn font_height;
static screenshot_fn take_screenshot;      /* D2Win 10187, which D2GL turns into ScreenshotNNN.png */

static BOOL is_border(DWORD caller)
{
    for (int i = 0; i < nborders; i++) if (borders[i] == caller) return TRUE;
    return FALSE;
}

static void name_of(DWORD address, char *out, size_t size)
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

/* Which side's zone a point is in: 0 left, 1 right, -1 neither (or that side is closed). Tooltips
   are centred on what they are for and kept on the screen, so for them the whole half counts. */
static int side_at(int x, int y, BOOL half)
{
    if (cur.part) return in_box(&cur.from, x, y) ? 1 : -1;
    if (y < ZONE_TOP || (float)y > cur.cy + ART_ABOVE + ZONE_BELOW) return -1;
    if ((float)x >= cur.cx)
        return (cur.open & OPEN_RIGHT) && (half || (float)x <= cur.cx + ZONE_RIGHT) ? 1 : -1;
    return (cur.open & OPEN_LEFT) && (half || (float)x >= cur.cx - ZONE_LEFT) ? 0 : -1;
}

/* What place does with an image, or with text D2 draws itself: its position moved, its vertices to be
   scaled about it. */
static void move_picture(struct call *c, DWORD *regs, int *px, int *py)
{
    int x0 = *px, y0 = *py;
    *px = round_i(sx((float)x0));
    *py = round_i(sy((float)y0));
    /* D2 draws text through D2Gfx unless D2GL draws it in HD; then nothing else is drawn for it. */
    c->mode = IS_IMAGE(c->kind) || !hd_text() ? M_SCALE : M_ARGS;
    c->ax = (float)*px;
    c->ay = (float)*py;
    c->dx = (float)(*px - x0);
    c->dy = (float)(*py - y0);
    if (c->kind == K_CLIPPED && regs[12]) {          /* the crop rectangle moves with the image */
        const RECT *r = (const RECT *)regs[12];
        c->clip.left = r->left + (LONG)c->dx;
        c->clip.right = r->right + (LONG)c->dx;
        c->clip.top = r->top + (LONG)c->dy;
        c->clip.bottom = r->bottom + (LONG)c->dy;
        regs[12] = (DWORD)(UINT_PTR)&c->clip;
    }
}

static BOOL in_dialog;
static void place_in_dialog(struct call *c, DWORD *regs);
static void place_in_part(struct call *c, DWORD *regs, BOOL ours);

/* A call no other drawing call made: whether it is a panel's, and if so its arguments moved. */
static void place(struct call *c, DWORD caller, DWORD *regs)
{
    if (in_dialog) { place_in_dialog(c, regs); return; }
    BYTE stage = *gl_stage;
    if (in_bar || stage == 0 || stage == 2) return;
    if (in_strip || (caller >= overlay_from && caller < overlay_to)) {
        c->box = BOX_STRIP;
        return;
    }
    if (is_border(caller)) return;

    int *px, *py;                                  /* the call's position */
    if (IS_IMAGE(c->kind)) { px = (int *)&regs[10]; py = (int *)&regs[11]; }        /* (cell, x, y ...) */
    else if (c->kind <= K_LINE) { px = (int *)&regs[9]; py = (int *)&regs[10]; }   /* (x0, y0, x1, y1 ...) */
    else { px = (int *)&regs[5]; py = (int *)&regs[9]; }   /* fastcall (text, x, y ...): edx, the stack */

    BOOL ours = caller >= self_from && caller < self_to;
    if (cur.part && !in_cursor) { place_in_part(c, regs, ours); return; }
    int side;
    if (in_cursor && !ours) side = cursor_stretched ? 2 : -1;    /* follows the cursor */
    else side = side_at(*px, *py, c->kind == K_FRAMED);
    if (side < 0) return;
    if (side < 2 && in_box(&shown_strip, *px, *py)) return;   /* a hint on the strip */
    c->side = (BYTE)(side & 1);
    c->box = side < 2 ? BOX_PANEL : BOX_NONE;

    if (c->kind == K_RECT || c->kind == K_LINE) {
        int *a = (int *)&regs[9];
        for (int i = 0; i < 4; i += 2) {
            a[i] = round_i(sx((float)a[i]));
            a[i + 1] = round_i(sy((float)a[i + 1]));
        }
        c->mode = M_ARGS;
        if (c->kind == K_RECT && c->box == BOX_PANEL)
            grow(&frame_box[c->side], (float)a[0], (float)a[1], (float)a[2], (float)a[3]);
        return;
    }

    int x0 = *px, y0 = *py;
    if ((c->kind == K_TEXT || c->kind == K_TEXT_EX) && hd_text() && text_width && font_height) {
        /* D2GL draws it at its own size, so it keeps its centre where the stretched panel has it. */
        const wchar_t *text = (const wchar_t *)regs[6];
        float w = text ? (float)text_width(text) : 0.0f, h = (float)font_height();
        *px = round_i(sx((float)x0 + w / 2) - w / 2);
        *py = round_i(sy((float)y0 - h / 2) + h / 2);
        c->mode = M_ARGS;
        return;
    }
    move_picture(c, regs, px, py);
}

/* Out of sight, for what D2GL draws from the call's arguments itself. */
#define AWAY (-20000)

/* A call while only a part of the right panel is shown: what is in the part goes with it, cut at its
   edges (see cut_to_part); the rest of the panel is not drawn, nor is text that others put where the
   part now is (the level's name, the game's time). */
static void place_in_part(struct call *c, DWORD *regs, BOOL ours)
{
    const struct box *f = &cur.from, *t = &cur.to;
    int *px, *py;
    if (IS_IMAGE(c->kind)) { px = (int *)&regs[10]; py = (int *)&regs[11]; }
    else if (c->kind <= K_LINE) { px = (int *)&regs[9]; py = (int *)&regs[10]; }
    else { px = (int *)&regs[5]; py = (int *)&regs[9]; }
    float x = (float)*px, y = (float)*py;
    BOOL panel = x >= f->x0 - 2.0f && x <= f->x0 + PART_ZONE && y > (float)(-*D2CLIENT_VAR(int, D2C_PANEL_DY) - ART_ABOVE + 5)
                 && y < (float)(cur.h - BAR_CLEAR);

    if (c->kind == K_FRAMED) {                        /* a tooltip: beside what it is for */
        if (x < f->x0 || x > f->x0 + PART_ZONE) return;
        *px = round_i(sx(x));
        *py = round_i(sy(y < f->y0 ? f->y0 : y > f->y1 ? f->y1 : y));
        c->mode = M_ARGS;
        return;
    }
    if (!panel) {
        if (!IS_IMAGE(c->kind) && c->kind > K_LINE && !ours && x >= t->x0 && x < t->x1 && y >= t->y0 && y < t->y1 - 4.0f)
            *px = AWAY;
        return;
    }
    c->side = 1;
    c->box = BOX_PANEL;
    if (IS_IMAGE(c->kind)) {
        move_picture(c, regs, px, py);
        c->cut = TRUE;
    } else if (c->kind == K_RECT || c->kind == K_LINE) {
        int *a = (int *)&regs[9];
        float r[4];
        for (int i = 0; i < 4; i += 2) {
            r[i] = sx((float)a[i]);
            r[i + 1] = sy((float)a[i + 1]);
            r[i] = r[i] < t->x0 ? t->x0 : r[i] > t->x1 ? t->x1 : r[i];
            r[i + 1] = r[i + 1] < t->y0 ? t->y0 : r[i + 1] > t->y1 ? t->y1 : r[i + 1];
        }
        BOOL gone = c->kind == K_RECT ? r[0] == r[2] || r[1] == r[3] : r[0] == r[2] && r[1] == r[3];
        for (int i = 0; i < 4; i++) a[i] = gone ? AWAY : round_i(r[i]);
        c->mode = M_ARGS;
    } else if (y <= f->y0 || y > f->y1 + 2.0f) {     /* text stands on its y */
        *px = AWAY;
        c->mode = hd_text() ? M_ARGS : M_AWAY;
    } else {
        place_in_dialog(c, regs);
        c->cut = c->mode == M_SCALE;
    }
}

/* regs: what pushad left -- [0] edi .. [5] edx, [6] ecx, [7] eax -- then the caller's return
   address at [8] and its stack arguments from [9]. */
static void __cdecl on_enter(int kind, DWORD *regs)
{
    regs[7] = 0;                                     /* eax: 0, straight on to D2GL */
    if (GetCurrentThreadId() != draw_thread) return;
    if (fresh) decide();
    if (kind == K_TEXT || kind == K_TEXT_EX) hud_text(regs[8], (const wchar_t *)regs[6], (int *)&regs[5], (int *)&regs[9]);
    BOOL followed = FALSE;                           /* moved with the world: what it draws in turn is not */
    if (world.on && kind >= K_TEXT && (in_world || *gl_stage == 0)) {
        /* A name in the world: D2 keeps what it is given for the end of the frame. */
        int *x = (int *)&regs[5], *y = (int *)&regs[9];
        /* The enemy's name at the top of the screen: D2GL knows it, and fills its bar, by this very height. */
        if (*y == ENEMY_Y) x = NULL;
        if (kind == K_RECT_TEXT || (*gl_stage == 0 && !hd_text())) x = NULL;
        if (x && !depth) {
            followed = TRUE;
            *x = round_i((float)*x * world.z + world.tx);
            *y = round_i((float)*y * world.z + world.ty);
        }
    }
    BOOL hd = hd_items_on();
    /* Pictures in the world and the automap are not looked up; item-sized ones are logged (test). */
    if (hd && IS_IMAGE(kind) && (*gl_stage == 0 || *gl_stage == 2)) hd_items_elsewhere(kind, regs, *gl_stage);
    if ((!cur.on && !census_on && !hd && !followed) || depth == DEPTH) return;
    /* HD pictures alone need no call of the world's or the automap's followed. */
    if (!cur.on && !census_on && !followed && (*gl_stage == 0 || *gl_stage == 2)) return;
    regs[7] = 1;
    struct call *parent = depth ? &calls[depth - 1] : NULL;
    struct call *c = &calls[depth++];
    c->ret = regs[8];
    c->kind = (BYTE)kind;
    c->mode = M_NONE;
    c->box = BOX_NONE;
    c->side = 0;
    c->dx = c->dy = 0.0f;
    c->hd = 0;
    c->pw = c->ph = 0;
    c->font = NULL;
    c->cut = FALSE;
    if (census_on && kind >= K_TEXT) census_text(kind, regs[8], (int)regs[5], (int)regs[9]);
    if (cur.on && !followed) {
        if (parent) {                                /* drawn for another drawing call: as that one */
            c->cut = parent->cut;
            if (parent->mode == M_AWAY) c->mode = M_AWAY;
            if (parent->mode == M_SCALE) {
                c->mode = M_SCALE;
                c->dx = parent->dx;
                c->dy = parent->dy;
                c->ax = parent->ax;
                c->ay = parent->ay;
            }
        } else {
            place(c, regs[8], regs);
        }
    }
    /* After any stretch has moved its arguments: a picture with an HD copy (hd_items.c). */
    if (hd && IS_IMAGE(kind) && *gl_stage != 0 && *gl_stage != 2) {
        c->x = (int)regs[10];
        c->y = (int)regs[11];
        c->hd = hd_items_image(kind, regs, *gl_stage, parent ? parent->kind + 1 : 0, &c->pw, &c->ph);
    }
}

static void set_font_drawn(BYTE *font, float size);

static DWORD __cdecl on_leave(void)
{
    struct call *c = &calls[--depth];
    if (c->font) set_font_drawn(c->font, c->font_was);
    return c->ret;
}

static void put_rel32(BYTE *at, const void *target) { *(INT32 *)at = (INT32)((BYTE *)target - (at + 4)); }

static void make_entry_thunk(BYTE *t, int k, BYTE *target)
{
    BYTE *p = t;
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0x54;                                                     /* push esp */
    *p++ = 0x6A; *p++ = (BYTE)k;                                     /* push k */
    *p++ = 0xE8; put_rel32(p, (void *)on_enter); p += 4;             /* call on_enter */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x08;                           /* add esp, 8 */
    *p++ = 0x61;                                                     /* popad: eax = followed */
    *p++ = 0x85; *p++ = 0xC0;                                        /* test eax, eax */
    *p++ = 0x74; BYTE *skip = p++;                                   /* jz straight */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                           /* add esp, 4: return address kept */
    *p++ = 0xE8; put_rel32(p, target); p += 4;                       /* call D2GL */
    *p++ = 0x83; *p++ = 0xEC; *p++ = 0x04;                           /* sub esp, 4: room for it */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0xE8; put_rel32(p, (void *)on_leave); p += 4;             /* call on_leave */
    *p++ = 0x89; *p++ = 0x44; *p++ = 0x24; *p++ = 0x20;              /* mov [esp+32], eax */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xC3;                                                     /* ret */
    *skip = (BYTE)(p - (skip + 1));
    *p++ = 0xE9; put_rel32(p, target);                               /* straight: jmp D2GL */
}

static BYTE *gl_base, *gl_end;

static BOOL in_gl(const BYTE *p) { return p >= gl_base && p < gl_end; }

/* tooltip.c, which takes D2GL's place at framed text before this is installed. */
void __fastcall tooltip_draw(const wchar_t *text, int x, int y, DWORD colour, DWORD centred);

static int chain_entries(BOOL *images)
{
    BYTE *thunks = VirtualAlloc(NULL, ENTRY_THUNK * K_KINDS, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!thunks) return 0;
    int chained = 0;
    for (int k = 0; k < K_KINDS; k++) {
        HMODULE m = GetModuleHandleA(entries[k].dll);
        BYTE *at = m ? (BYTE *)GetProcAddress(m, MAKEINTRESOURCEA(entries[k].ordinal)) : NULL;
        if (!at || at[0] != 0xE9) {
            log_line("ui zoom: %s #%u (%s) is not detoured as read -- its calls are drawn as they are",
                     entries[k].dll, entries[k].ordinal, entries[k].name);
            continue;
        }
        BYTE *target = at + 5 + *(INT32 *)(at + 1);
        if (!in_gl(target) && target != (BYTE *)(void *)tooltip_draw) {
            log_line("ui zoom: %s #%u (%s) jumps outside D2GL (%p) -- its calls are drawn as they are",
                     entries[k].dll, entries[k].ordinal, entries[k].name, (void *)target);
            continue;
        }
        BYTE *t = thunks + ENTRY_THUNK * k;
        make_entry_thunk(t, k, target);
        DWORD was;
        if (!VirtualProtect(at + 1, 4, PAGE_EXECUTE_READWRITE, &was)) continue;
        put_rel32(at + 1, t);
        VirtualProtect(at + 1, 4, was, &was);
        FlushInstructionCache(GetCurrentProcess(), at, 5);
        chained++;
        if (k == K_IMAGE) *images = TRUE;
    }
    return chained;
}

/* A D2Win function D2GL detours, to call: its HD version when HD text is on. */
static void *d2gl_win_fn(WORD ordinal)
{
    HMODULE win = GetModuleHandleA("D2Win.dll");
    BYTE *at = win ? (BYTE *)GetProcAddress(win, MAKEINTRESOURCEA(ordinal)) : NULL;
    if (!at || at[0] != 0xE9 || !in_gl(at + 5 + *(INT32 *)(at + 1))) return NULL;
    return at;
}

/* --- The census --------------------------------------------------------------------------------
 * `panels = census`: where the interface is drawn, measured. The first frame after the open panels
 * settle on a set not seen yet this session, every drawing call from the interface on (stage 1
 * and later) is put in a group by its stage, its caller and the D2Gfx / D2Win function, and each
 * group's box is logged -- the box of the vertices for images, rects and lines, the box of the
 * positions asked for, for text (D2GL draws HD text itself, so it has no vertices here). With
 * `panel_shots = on` a screenshot is taken of that frame too. */

#define CENSUS_GROUPS 256
#define CENSUS_KEYS   32

struct census_group { BYTE stage; signed char kind; DWORD caller; int count, first; float x0, y0, x1, y1; };
static struct census_group groups[CENSUS_GROUPS];
static int ngroups, ndraws, census_dropped;

static void census_group_add(int kind, DWORD caller, float x0, float y0, float x1, float y1)
{
    BYTE stage = *gl_stage;
    if (stage == 0) return;
    int order = ndraws++;
    struct census_group *g = NULL;
    for (int i = 0; i < ngroups; i++)
        if (groups[i].stage == stage && groups[i].caller == caller && groups[i].kind == kind) { g = &groups[i]; break; }
    if (!g) {
        if (ngroups == CENSUS_GROUPS) { census_dropped++; return; }
        g = &groups[ngroups++];
        g->stage = stage;
        g->kind = (signed char)kind;
        g->caller = caller;
        g->count = 0;
        g->first = order;
        g->x0 = x0; g->y0 = y0; g->x1 = x1; g->y1 = y1;
    }
    g->count++;
    if (x0 < g->x0) g->x0 = x0;
    if (y0 < g->y0) g->y0 = y0;
    if (x1 > g->x1) g->x1 = x1;
    if (y1 > g->y1) g->y1 = y1;
}

static void census_text(int kind, DWORD caller, int x, int y)
{
    census_group_add(kind, caller, (float)x, (float)y, (float)x, (float)y);
}

static ULONGLONG ui_key(void)
{
    const DWORD *ui = D2CLIENT_VAR(DWORD, D2C_UI_VARS);
    ULONGLONG key = 0;
    for (int i = 0; i < D2C_UI_COUNT; i++) if (ui[i]) key |= 1ULL << i;
    return key | ((ULONGLONG)*D2CLIENT_VAR(int, D2C_PANELS_OPEN) << 40);
}

static void census_report(ULONGLONG key)
{
    log_line("ui census: open UIs 0x%llX, panels %d, screen %dx%d, PanelDX %d, PanelDY %d -- %d drawing calls"
             " from stage 1 on, %d groups%s", key & 0xFFFFFFFFFFULL, (int)(key >> 40),
             *D2CLIENT_VAR(int, D2C_SCREEN_W), *D2CLIENT_VAR(int, D2C_SCREEN_H),
             *D2CLIENT_VAR(int, D2C_PANEL_DX), *D2CLIENT_VAR(int, D2C_PANEL_DY), ndraws, ngroups,
             census_dropped ? " (some dropped: too many groups)" : "");
    for (int i = 0; i < ngroups; i++) {
        struct census_group *g = &groups[i];
        char who[64];
        name_of(g->caller, who, sizeof who);
        log_line("ui census:   #%-4d stage %d  %-30s %-9s x%-4d  %5.0f..%-5.0f x %5.0f..%-5.0f", g->first, g->stage,
                 who, g->kind >= 0 ? entries[(int)g->kind].name : "-", g->count, g->x0, g->x1, g->y0, g->y1);
    }
}

/* At the swap: once the open panels have stayed the same for three frames, TRUE the first time
   this session they are these. */
static BOOL settled_new(ULONGLONG *out)
{
    static ULONGLONG last_key = ~0ULL, seen[CENSUS_KEYS];
    static int settle, nseen;
    if (!d2.d2client || !*D2CLIENT_VAR(void *, D2C_PLAYER)) {
        last_key = ~0ULL;
        return FALSE;
    }
    ULONGLONG key = ui_key();
    if (key != last_key) {
        last_key = key;
        settle = 3;
        return FALSE;
    }
    if (!settle || --settle) return FALSE;
    for (int i = 0; i < nseen; i++) if (seen[i] == key) return FALSE;
    if (nseen == CENSUS_KEYS) return FALSE;
    seen[nseen++] = key;
    *out = key;
    return TRUE;
}

static void screenshot(void)
{
    static int taken;
    if (!shots_wanted || !take_screenshot || taken == SHOTS) return;
    taken++;
    take_screenshot();
}

static void census_frame(void)
{
    static ULONGLONG measured;
    if (census_on) {
        census_on = FALSE;
        census_report(measured);
        screenshot();
    }
    /* Once a session, some seconds into a style of hud.c's: what is drawn where, to find what was missed. */
    static int hud_frames;
    if (hud_on && hud_frames < 120 && ++hud_frames == 120) {
        measured = ui_key();
        ngroups = ndraws = census_dropped = 0;
        census_on = TRUE;
        return;
    }
    ULONGLONG key;
    if (wanted != MODE_CENSUS || !settled_new(&key)) return;
    measured = key;
    ngroups = ndraws = census_dropped = 0;
    census_on = TRUE;
}

static void format_box(const struct box *b, char *out, size_t size)
{
    if (b->x0 > b->x1) _snprintf(out, size, "-");
    else _snprintf(out, size, "%.0f..%.0f x %.0f..%.0f", b->x0, b->x1, b->y0, b->y1);
    out[size - 1] = '\0';
}

/* `panels = stretch`: a line for each set of open panels, the first time this session. */
static void stretch_report(void)
{
    ULONGLONG key;
    if (wanted != MODE_STRETCH || !settled_new(&key)) return;
    char left[48], right[48], strip[48];
    format_box(&shown_box[0], left, sizeof left);
    format_box(&shown_box[1], right, sizeof right);
    format_box(&shown_strip, strip, sizeof strip);
    if (!shown.on) {
        log_line("ui zoom: open UIs 0x%llX, panels %d -- not stretched", key & 0xFFFFFFFFFFULL, (int)(key >> 40));
        return;
    }
    log_line("ui zoom: open UIs 0x%llX, panels %d -- x%.3f about (%.0f,%.0f); left %s, right %s, pad-hint strip %s",
             key & 0xFFFFFFFFFFULL, (int)(key >> 40), shown.s, shown.cx, shown.cy, left, right, strip);
    screenshot();
}

/* --- The vertices ------------------------------------------------------------------------------- */

typedef void (__stdcall *draw_array_fn)(DWORD mode, DWORD count, void **pointers);
typedef void (__stdcall *draw_contiguous_fn)(DWORD mode, DWORD count, void *vertices, DWORD stride);
typedef void (__stdcall *draw_line_fn)(const void *a, const void *b);
typedef void (__stdcall *draw_point_fn)(const void *p);
static draw_array_fn real_draw_array;
static draw_contiguous_fn real_draw_contiguous;
static draw_line_fn real_draw_line;
static draw_point_fn real_draw_point;

static BYTE copies[MAX_VERTS * 64];
static void *copy_pointers[MAX_VERTS];

static void learn_border(DWORD caller)
{
    if (is_border(caller) || nborders == BORDERS) return;
    borders[nborders++] = caller;
    char who[64];
    name_of(caller, who, sizeof who);
    log_line("ui zoom: %s draws past the screen's edge while panels are open: the frame around them,"
             " drawn as it is from now on", who);
}

static BOOL away;                    /* batch's word on the last one: not handed on */

/* A batch of vertices, boxed as given: the call they belong to, if they are to be moved. */
static struct call *batch(float x0, float y0, float x1, float y1)
{
    if (census_on)
        census_group_add(depth ? calls[depth - 1].kind : -1, depth ? calls[depth - 1].ret : 0, x0, y0, x1, y1);
    away = FALSE;
    if (!cur.on || !depth || GetCurrentThreadId() != draw_thread) return NULL;
    struct call *c = &calls[depth - 1];
    away = c->mode == M_AWAY;
    if (c->box == BOX_STRIP) {
        grow(&frame_strip, x0, y0, x1, y1);
        return NULL;
    }
    if (c->mode == M_SCALE && depth == 1 && IS_IMAGE(c->kind) && c->box == BOX_PANEL
        && !(c->ret >= self_from && c->ret < self_to)
        && (x0 - c->dx < -OFF_SCREEN || x1 - c->dx > cur.w + OFF_SCREEN
            || y0 - c->dy < -OFF_SCREEN || y1 - c->dy > cur.h + OFF_SCREEN)) {
        learn_border(c->ret);
        c->mode = M_UNDO;
        c->box = BOX_NONE;
    }
    if (c->mode == M_UNDO || c->mode == M_AWAY) return c;
    if (c->mode != M_SCALE) return NULL;
    if (c->cut) {                    /* boxed where it is drawn: nothing of it in the part? */
        const struct box *t = &cur.to;
        if (c->ax + (x1 - c->ax) * cur.s <= t->x0 || c->ax + (x0 - c->ax) * cur.s >= t->x1
            || c->ay + (y1 - c->ay) * cur.s <= t->y0 || c->ay + (y0 - c->ay) * cur.s >= t->y1) {
            away = TRUE;
            return c;
        }
    }
    if (c->box == BOX_PANEL && depth == 1)
        grow(&frame_box[c->side], c->ax + (x0 - c->ax) * cur.s, c->ay + (y0 - c->ay) * cur.s,
             c->ax + (x1 - c->ax) * cur.s, c->ay + (y1 - c->ay) * cur.s);
    return c;
}

static __inline void move_xy(const struct call *c, BYTE *v)
{
    float *xy = (float *)v;
    if (c->mode == M_UNDO) {
        xy[0] -= c->dx;
        xy[1] -= c->dy;
    } else {
        xy[0] = c->ax + (xy[0] - c->ax) * cur.s;
        xy[1] = c->ay + (xy[1] - c->ay) * cur.s;
    }
}

/* A picture's four corners, moved, cut to the box the shown part of the panel takes: a corner is
   brought in to the edge and its place on the texture with it. D2 draws pictures upright, so each
   corner has one of two xs and one of two ys. */
static void cut_to_part(BYTE **v, DWORD count)
{
    const struct box *t = &cur.to;
    const float lo[2] = { t->x0, t->y0 }, hi[2] = { t->x1, t->y1 };
    for (int axis = 0; axis < 2; axis++) {
        float a = 1e9f, b = -1e9f, ta = 0.0f, tb = 0.0f;
        for (DWORD i = 0; i < count; i++) {
            const float *f = (const float *)v[i];
            if (f[axis] < a) { a = f[axis]; ta = f[4 + axis]; }
            if (f[axis] > b) { b = f[axis]; tb = f[4 + axis]; }
        }
        if (b <= a || (a >= lo[axis] && b <= hi[axis])) continue;
        for (DWORD i = 0; i < count; i++) {
            float *f = (float *)v[i];
            float to = f[axis] < lo[axis] ? lo[axis] : f[axis] > hi[axis] ? hi[axis] : f[axis];
            if (to == f[axis]) continue;
            f[4 + axis] = ta + (tb - ta) * (to - a) / (b - a);
            f[axis] = to;
        }
    }
}

static __inline void box_of(const float *xy, float *b)
{
    if (xy[0] < b[0]) b[0] = xy[0];
    if (xy[1] < b[1]) b[1] = xy[1];
    if (xy[0] > b[2]) b[2] = xy[0];
    if (xy[1] > b[3]) b[3] = xy[1];
}

/* A batch of the world's, on the thread that draws. */
static __inline BOOL of_world(void)
{
    return world.on && *gl_stage == 0 && GetCurrentThreadId() == draw_thread;
}

static __inline BOOL watching(void) { return cur.on || census_on || hd_items_on(); }

/* A batch's box where it is drawn, after move_xy. */
static void moved_box(const struct call *c, const float *b, float *out)
{
    if (!c) {
        memcpy(out, b, 4 * sizeof *out);
    } else if (c->mode == M_UNDO) {
        out[0] = b[0] - c->dx; out[1] = b[1] - c->dy; out[2] = b[2] - c->dx; out[3] = b[3] - c->dy;
    } else {
        out[0] = c->ax + (b[0] - c->ax) * cur.s; out[1] = c->ay + (b[1] - c->ay) * cur.s;
        out[2] = c->ax + (b[2] - c->ax) * cur.s; out[3] = c->ay + (b[3] - c->ay) * cur.s;
    }
}

/* hd_items.c's say on a batch: TRUE if its HD copy stands in for it, so it is not handed on.
   `argb`: its first vertex's colour. */
static BOOL hd_batch(const struct call *moved, const float *b, DWORD argb)
{
    if (!hd_items_on() || GetCurrentThreadId() != draw_thread) return FALSE;
    float m[4];
    moved_box(moved, b, m);
    const struct call *owner = depth ? &calls[depth - 1] : NULL;
    if (!owner && *gl_stage != 0 && *gl_stage != 2) hd_items_unowned(m[0], m[1], m[2], m[3], *gl_stage);
    int entry = owner ? owner->hd : 0;
    float scale = moved && moved == owner && moved->mode == M_SCALE ? cur.s : 1.0f;
    if (entry || !owner)
        return hd_items_batch(entry, m[0], m[1], m[2], m[3], scale, owner ? owner->ret : 0, owner ? owner->kind : -1,
                              0, 0, 0.0f, 0.0f, argb);
    return hd_items_batch(0, m[0], m[1], m[2], m[3], scale, owner->ret, owner->kind, owner->pw, owner->ph,
                          (float)owner->x, (float)owner->y, argb);
}

static void __stdcall our_draw_array(DWORD mode, DWORD count, void **pointers)
{
    if (of_world() && count && count <= MAX_VERTS) {
        for (DWORD i = 0; i < count; i++) {
            BYTE *copy = copies + i * 32;
            memcpy(copy, pointers[i], VERTEX_READ);
            nearer((float *)copy);
            copy_pointers[i] = copy;
        }
        real_draw_array(mode, count, copy_pointers);
        return;
    }
    if (watching() && count && count <= MAX_VERTS) {
        float b[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
        for (DWORD i = 0; i < count; i++) box_of((const float *)pointers[i], b);
        const struct call *c = batch(b[0], b[1], b[2], b[3]);
        if (away) return;
        if (hd_batch(c, b, ((const DWORD *)pointers[0])[2])) return;
        if (c) {
            for (DWORD i = 0; i < count; i++) {
                BYTE *copy = copies + i * 32;
                memcpy(copy, pointers[i], VERTEX_READ);
                move_xy(c, copy);
                copy_pointers[i] = copy;
            }
            if (c->cut) cut_to_part((BYTE **)copy_pointers, count);
            pointers = copy_pointers;
        }
    }
    real_draw_array(mode, count, pointers);
}

static void __stdcall our_draw_contiguous(DWORD mode, DWORD count, void *vertices, DWORD stride)
{
    if (of_world() && count && count <= MAX_VERTS && stride >= VERTEX_READ && stride <= 64) {
        memcpy(copies, vertices, count * stride);
        for (DWORD i = 0; i < count; i++) nearer((float *)(copies + i * stride));
        real_draw_contiguous(mode, count, copies, stride);
        return;
    }
    if (watching() && count && count <= MAX_VERTS && stride >= VERTEX_READ && stride <= 64) {
        float b[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
        for (DWORD i = 0; i < count; i++) box_of((const float *)((BYTE *)vertices + i * stride), b);
        const struct call *c = batch(b[0], b[1], b[2], b[3]);
        if (away) return;
        if (hd_batch(c, b, *(const DWORD *)((const BYTE *)vertices + 8))) return;
        if (c) {
            memcpy(copies, vertices, count * stride);
            for (DWORD i = 0; i < count; i++) {
                move_xy(c, copies + i * stride);
                copy_pointers[i] = copies + i * stride;
            }
            if (c->cut) cut_to_part((BYTE **)copy_pointers, count);
            vertices = copies;
        }
    }
    real_draw_contiguous(mode, count, vertices, stride);
}

static void __stdcall our_draw_line(const void *a, const void *b)
{
    if (of_world()) {
        memcpy(copies, a, VERTEX_READ);
        memcpy(copies + 32, b, VERTEX_READ);
        nearer((float *)copies);
        nearer((float *)(copies + 32));
        real_draw_line(copies, copies + 32);
        return;
    }
    if (watching()) {
        float bb[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
        box_of(a, bb);
        box_of(b, bb);
        const struct call *c = batch(bb[0], bb[1], bb[2], bb[3]);
        if (away) return;
        if (hd_batch(c, bb, ((const DWORD *)a)[2])) return;
        if (c) {
            memcpy(copies, a, VERTEX_READ);
            memcpy(copies + 32, b, VERTEX_READ);
            move_xy(c, copies);
            move_xy(c, copies + 32);
            a = copies;
            b = copies + 32;
        }
    }
    real_draw_line(a, b);
}

static void __stdcall our_draw_point(const void *p)
{
    if (of_world()) {
        memcpy(copies, p, VERTEX_READ);
        nearer((float *)copies);
        real_draw_point(copies);
        return;
    }
    if (watching()) {
        const float *xy = p;
        const struct call *c = batch(xy[0], xy[1], xy[0], xy[1]);
        if (away) return;
        const float pb[4] = { xy[0], xy[1], xy[0], xy[1] };
        if (hd_batch(c, pb, ((const DWORD *)p)[2])) return;
        if (c) {
            memcpy(copies, p, VERTEX_READ);   /* D2GL steps x and y on the vertex it is given */
            move_xy(c, copies);
            p = copies;
        }
    }
    real_draw_point(p);
}

/* --- The control bar and the cursor -------------------------------------------------------------
 * A thunk per call site, for any calling convention: it takes the return address off the stack,
 * tells wrap_enter, calls the real function with the stack as the caller left it, tells
 * wrap_leave, and returns to the caller. pushad/popad keep the registers the callee takes and the
 * one it returns. Neither function calls itself, so one slot per site holds the return address.
 * Inside the bar's call nothing is moved: it draws the bar and its pop-ups (skills, the belt).
 * Inside the cursor's, D2's own drawing follows the cursor: moved while it is over a stretched
 * panel. This DLL's item menu and deposit button are drawn from in there too; they go by their
 * own place. */

enum { WRAP_BAR, WRAP_CURSOR, WRAP_WORLD, WRAP_KINDS };

static void __cdecl wrap_enter(int kind)
{
    if (GetCurrentThreadId() != draw_thread) return;
    if (kind == WRAP_BAR) in_bar++;
    else if (kind == WRAP_WORLD) in_world++;
    else in_cursor++;
}

static void __cdecl wrap_leave(int kind)
{
    if (GetCurrentThreadId() != draw_thread) return;
    if (kind == WRAP_BAR) { if (in_bar) in_bar--; }
    else if (kind == WRAP_WORLD) { if (in_world) in_world--; }
    else if (in_cursor) in_cursor--;
}

#define WRAP_SIZE 48
static DWORD return_slots[1 + CURSOR_SITES];

static void make_wrap(BYTE *t, int kind, BYTE *target, DWORD *slot)
{
    BYTE *p = t;
    *p++ = 0x8F; *p++ = 0x05; *(DWORD **)p = slot; p += 4;          /* pop [slot] */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0x6A; *p++ = (BYTE)kind;                                  /* push kind */
    *p++ = 0xE8; put_rel32(p, (void *)wrap_enter); p += 4;           /* call wrap_enter */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                           /* add esp, 4 */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xE8; put_rel32(p, target); p += 4;                       /* call target */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0x6A; *p++ = (BYTE)kind;                                  /* push kind */
    *p++ = 0xE8; put_rel32(p, (void *)wrap_leave); p += 4;           /* call wrap_leave */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                           /* add esp, 4 */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xFF; *p++ = 0x35; *(DWORD **)p = slot; p += 4;          /* push [slot] */
    *p++ = 0xC3;                                                     /* ret */
}

static BOOL is_call_to(BYTE *site, BYTE *target)
{
    return site[0] == 0xE8 && site + 5 + *(INT32 *)(site + 1) == target;
}

static BOOL point_call(BYTE *site, BYTE *to)
{
    DWORD was;
    if (!VirtualProtect(site + 1, 4, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
    put_rel32(site + 1, to);
    VirtualProtect(site + 1, 4, was, &was);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return TRUE;
}

/* D2Client's two calls that draw a name at a thing's place in the world: the one the mouse or the pad
   is on, and another player's. */
static const struct { DWORD site, to; } name_calls[] = { { 0xC3A57, 0xC0D30 }, { 0xC3A64, 0xC1340 } };
#define NAME_CALLS 2

static BOOL world_install(void)
{
    static DWORD slots[NAME_CALLS];
    BYTE *client = (BYTE *)d2.d2client;
    for (int i = 0; i < NAME_CALLS; i++) if (client[name_calls[i].site] != 0xE8) return FALSE;
    BYTE *t = VirtualAlloc(NULL, WRAP_SIZE * NAME_CALLS, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return FALSE;
    for (int i = 0; i < NAME_CALLS; i++, t += WRAP_SIZE) {
        BYTE *site = client + name_calls[i].site, *target = site + 5 + *(INT32 *)(site + 1);
        if (target != client + name_calls[i].to)
            log_line("ui zoom: D2Client's names at +0x%lX are drawn by another (%p), followed all the same",
                     (unsigned long)name_calls[i].site, (void *)target);
        make_wrap(t, WRAP_WORLD, target, &slots[i]);
        if (!point_call(site, t)) return FALSE;
    }
    return TRUE;
}

/* For text_size.c's labels: how far a thing drawn at x,y goes with the world. FALSE: it is where it was. */
BOOL ui_zoom_world_shift(int x, int y, int *dx, int *dy)
{
    *dx = *dy = 0;
    if (!world.on || GetCurrentThreadId() != draw_thread) return FALSE;
    *dx = round_i((float)x * world.z + world.tx) - x;
    *dy = round_i((float)y * world.z + world.ty) - y;
    return TRUE;
}

/* --- Dialogs --------------------------------------------------------------------------------------
 * The windows an NPC opens, drawn larger by text_size.c's `dialogs`: D2Client's one widget for them
 * (draw +0xA3840, esi: the window; the talk, trade, hire and resurrect menus, and the hirelings'
 * list inside the hire window), and the speech that scrolls (+0x7BB40). While one of them draws,
 * `cur` is a stretch of its own, about its middle and kept on the screen, and every drawing call is
 * moved by it. D2 lays them out and hits the mouse against them at their own size; the mouse is
 * turned back as over a panel. D2GL's HD text is drawn with its font made larger for the one call,
 * so D2's measures of it stay as they were. D2GL draws a window's HD border from D2's rectangle in
 * memory, so that is moved for the call that draws the border. */

#define D2C_MENU_DRAW     0xA3840    /* sub esp, 0x68; push ebp; xor ebp, ebp */
#define MENU_X            0x2C       /* and y, width, height */
#define D2C_SPEECH_CALL   0x7E9B0
#define D2C_SPEECH_DRAW   0x7BB40
#define D2C_SPEECH_X      0x11EC38
#define D2C_SPEECH_Y      0xE1384
#define SPEECH_W          0x146
#define SPEECH_H          0x7A
#define SPEECH_ABOVE      5
#define D2C_BORDER_DRAW   0xBE4C0    /* eax: the rectangle */
static const DWORD border_sites[] = { 0xA38E3, 0x68010, 0x7BC53 };   /* the widget's, the list's, the speech's */
#define BORDER_SITES (int)(sizeof border_sites / sizeof border_sites[0])

#define DIALOG_EDGE       5
#define DIALOG_BELOW      64         /* the control bar's middle */
#define DIALOG_KIND       2          /* text_size.c's */
#define FONT_BASE         0x2C       /* D2GL's Font, as in text_size.c */
#define FONT_DRAWN        0x30
#define HD_FONT           0x10       /* HDText: the font in force */

int text_size_get(int kind);
BOOL text_find_fonts(HMODULE gl);
BYTE *text_hd_text(void);
BYTE *text_find_font(BYTE key);

static BOOL dialogs_ready;
static BOOL entries_ready;
static struct frame outside;         /* `cur` around a dialog's drawing */
static RECT *border_rect, border_was;

BOOL pad_cursor_in_place(void);   /* pad_cursor.c: its window procedure, which turns the mouse back */

static void set_font_drawn(BYTE *font, float size)
{
    *(float *)(font + FONT_DRAWN) = size;
    *(float *)(font + 0x50) = size;
    *(float *)(font + 0x20) = size / 32.0f;
}

static void repoint_mouse(void)
{
    if (mouse_repointed || !gl_mouse) return;
    vis_mouse[0] = *D2CLIENT_VAR(int, D2C_MOUSE_X);
    vis_mouse[1] = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
    InterlockedExchangePointer((void **)&gl_mouse[0], &vis_mouse[0]);
    InterlockedExchangePointer((void **)&gl_mouse[1], &vis_mouse[1]);
    mouse_repointed = TRUE;
}

static float at_most(float v, float most) { return v < most ? v : most; }
static float at_least(float v, float least) { return v > least ? v : least; }

static void dialog_begin(int x, int y, int width, int height, BOOL takes_mouse)
{
    int percent = text_size_get(DIALOG_KIND);
    if (!dialogs_ready || percent == 100 || in_dialog || GetCurrentThreadId() != draw_thread) return;
    if (fresh) decide();
    int w = *D2CLIENT_VAR(int, D2C_SCREEN_W), h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
    if (width < 8 || height < 8 || width > w || height > h || x < -width || y < -height || x > w || y > h) return;
    if (takes_mouse) {
        repoint_mouse();
        if (!mouse_repointed || !pad_cursor_in_place()) return;
    }
    float s = (float)percent / 100.0f;
    s = at_most(s, (float)(w - 2 * DIALOG_EDGE) / (float)width);
    s = at_most(s, (float)(h - DIALOG_EDGE - DIALOG_BELOW) / (float)height);
    if (s > 0.98f && s < MIN_SCALE) return;

    float to_w = (float)width * s, to_h = (float)height * s;
    float to_x = (float)x + ((float)width - to_w) / 2, to_y = (float)y + ((float)height - to_h) / 2;
    to_x = at_least(at_most(to_x, (float)(w - DIALOG_EDGE) - to_w), DIALOG_EDGE);
    to_y = at_least(at_most(to_y, (float)(h - DIALOG_BELOW) - to_h), DIALOG_EDGE);

    outside = cur;
    cur.on = TRUE;
    cur.s = s;
    cur.cx = (to_x - (float)x * s) / (1.0f - s);     /* the point that stays where it is */
    cur.cy = (to_y - (float)y * s) / (1.0f - s);
    cur.w = w;
    cur.h = h;
    cur.open = 0;
    in_dialog = TRUE;
    if (takes_mouse) {
        frame_dialog.on = TRUE;
        frame_dialog.s = s;
        frame_dialog.cx = cur.cx;
        frame_dialog.cy = cur.cy;
        frame_dialog.from = (struct box){ (float)x, (float)y, (float)(x + width), (float)(y + height) };
        frame_dialog.to = (struct box){ to_x, to_y, to_x + to_w, to_y + to_h };
    }
    static int told;
    if (told != percent) {
        told = percent;
        log_line("ui zoom: a dialog at %d,%d %dx%d drawn x%.2f at %.0f,%.0f", x, y, width, height, s, to_x, to_y);
    }
}

static void __cdecl menu_enter(const DWORD *regs)    /* pushad's: esi is regs[1] */
{
    const BYTE *menu = (const BYTE *)(UINT_PTR)regs[1];
    if (!menu) return;                               /* D2Client's own business */
    const int *box = (const int *)(menu + MENU_X);
    dialog_begin(box[0], box[1], box[2], box[3], TRUE);
}

static void __cdecl speech_enter(const DWORD *regs)
{
    (void)regs;
    dialog_begin(*D2CLIENT_VAR(int, D2C_SPEECH_X), *D2CLIENT_VAR(int, D2C_SPEECH_Y) - SPEECH_ABOVE, SPEECH_W, SPEECH_H,
                 FALSE);
}

static void __cdecl dialog_leave(void)
{
    if (!in_dialog || GetCurrentThreadId() != draw_thread) return;
    cur = outside;
    in_dialog = FALSE;
}

/* For text_size.c and item_menu.c, on the drawing thread: what is drawn until the end is made s times
   larger about a point of the screen, whatever is done to the panels. FALSE, and nothing to end, when it cannot be. */
BOOL ui_zoom_stretch_begin(float s, float x, float y)
{
    if (state != ON || !entries_ready || in_dialog || GetCurrentThreadId() != draw_thread) return FALSE;
    if (fresh) decide();
    outside = cur;
    cur.on = TRUE;
    cur.part = FALSE;
    cur.s = s;
    cur.cx = x;
    cur.cy = y;
    cur.w = *D2CLIENT_VAR(int, D2C_SCREEN_W);
    cur.h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
    cur.open = 0;
    in_dialog = TRUE;
    return TRUE;
}

/* The same for hud.c, as "this point goes there". */
BOOL ui_zoom_stretch_box(float s, float from_x, float from_y, float to_x, float to_y)
{
    if (fabsf(s - 1.0f) < 0.001f) s = 1.001f;        /* the point that stays has to be somewhere */
    return ui_zoom_stretch_begin(s, (to_x - from_x * s) / (1.0f - s), (to_y - from_y * s) / (1.0f - s));
}

void ui_zoom_stretch_end(void) { dialog_leave(); }

static void place_in_dialog(struct call *c, DWORD *regs)
{
    if (IS_IMAGE(c->kind)) {
        move_picture(c, regs, (int *)&regs[10], (int *)&regs[11]);
    } else if (c->kind <= K_LINE) {
        int *a = (int *)&regs[9];
        for (int i = 0; i < 4; i += 2) {
            a[i] = round_i(sx((float)a[i]));
            a[i + 1] = round_i(sy((float)a[i + 1]));
        }
        c->mode = M_ARGS;
    } else if (c->kind == K_TEXT || c->kind == K_TEXT_EX) {
        int *px = (int *)&regs[5], *py = (int *)&regs[9];
        BYTE *hd = hd_text() ? text_hd_text() : NULL;
        BYTE *font = hd ? text_find_font((BYTE)*(DWORD *)(hd + HD_FONT)) : NULL;
        if (!font) {
            move_picture(c, regs, px, py);
            return;
        }
        /* D2GL puts text half of what its font has grown by lower. */
        float base = *(float *)(font + FONT_BASE);
        *px = round_i(sx((float)*px));
        *py = round_i(sy((float)*py) - base * (cur.s - 1.0f) / 2);
        c->mode = M_ARGS;
        c->font = font;
        c->font_was = *(float *)(font + FONT_DRAWN);
        set_font_drawn(font, c->font_was * cur.s);
    }
}

static void __cdecl border_enter(RECT *r)
{
    border_rect = NULL;
    if (!in_dialog || !r || !hd_text() || GetCurrentThreadId() != draw_thread) return;
    border_rect = r;
    border_was = *r;
    r->left = round_i(sx((float)r->left));
    r->top = round_i(sy((float)r->top));
    r->right = round_i(sx((float)r->right));
    r->bottom = round_i(sy((float)r->bottom));
}

static void __cdecl border_leave(void)
{
    if (!border_rect || GetCurrentThreadId() != draw_thread) return;
    *border_rect = border_was;
    border_rect = NULL;
}

/* As make_wrap, but `enter` is given the registers. */
static BYTE *make_dialog_wrap(BYTE *p, void *enter, const BYTE *target, DWORD *slot)
{
    *p++ = 0x8F; *p++ = 0x05; *(DWORD **)p = slot; p += 4;          /* pop [slot] */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0x54;                                                     /* push esp */
    *p++ = 0xE8; put_rel32(p, enter); p += 4;                        /* call enter */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                           /* add esp, 4 */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xE8; put_rel32(p, target); p += 4;                       /* call target */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0xE8; put_rel32(p, (void *)dialog_leave); p += 4;         /* call dialog_leave */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xFF; *p++ = 0x35; *(DWORD **)p = slot; p += 4;          /* push [slot] */
    *p++ = 0xC3;                                                     /* ret */
    return p;
}

/* From ui_zoom_install, once the drawing calls are followed. */
static BOOL dialogs_install(HMODULE gl)
{
    static const BYTE start[] = { 0x83, 0xEC, 0x68, 0x55, 0x33, 0xED };
    static DWORD menu_slot, speech_slot;
    BYTE *client = (BYTE *)d2.d2client, *menu = client + D2C_MENU_DRAW, *speech = client + D2C_SPEECH_CALL;
    if (memcmp(menu, start, sizeof start) || !is_call_to(speech, client + D2C_SPEECH_DRAW)) return FALSE;
    for (int i = 0; i < BORDER_SITES; i++)
        if (!is_call_to(client + border_sites[i], client + D2C_BORDER_DRAW)) return FALSE;
    if (!text_find_fonts(gl)) return FALSE;
    BYTE *t = VirtualAlloc(NULL, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return FALSE;

    BYTE *p = t, *original = p;                      /* the menu's drawing, past the jump put on it */
    memcpy(p, start, sizeof start); p += sizeof start;
    *p++ = 0xE9; put_rel32(p, menu + sizeof start); p += 4;
    BYTE *menu_wrap = p;
    p = make_dialog_wrap(p, (void *)menu_enter, original, &menu_slot);
    BYTE *speech_wrap = p;
    p = make_dialog_wrap(p, (void *)speech_enter, client + D2C_SPEECH_DRAW, &speech_slot);
    BYTE *border = p;
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0x50;                                                     /* push eax */
    *p++ = 0xE8; put_rel32(p, (void *)border_enter); p += 4;         /* call border_enter */
    *p++ = 0x83; *p++ = 0xC4; *p++ = 0x04;                           /* add esp, 4 */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xE8; put_rel32(p, client + D2C_BORDER_DRAW); p += 4;     /* call the border's drawing */
    *p++ = 0x60;                                                     /* pushad */
    *p++ = 0xE8; put_rel32(p, (void *)border_leave); p += 4;         /* call border_leave */
    *p++ = 0x61;                                                     /* popad */
    *p++ = 0xC3;                                                     /* ret */

    for (int i = 0; i < BORDER_SITES; i++) if (!point_call(client + border_sites[i], border)) return FALSE;
    if (!point_call(speech, speech_wrap)) return FALSE;
    BYTE jump[sizeof start] = { 0xE9, 0, 0, 0, 0, 0x90 };
    *(INT32 *)(jump + 1) = (INT32)(menu_wrap - (menu + 5));
    DWORD was;
    if (!VirtualProtect(menu, sizeof jump, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
    memcpy(menu, jump, sizeof jump);
    VirtualProtect(menu, sizeof jump, was, &was);
    FlushInstructionCache(GetCurrentProcess(), menu, sizeof jump);
    return TRUE;
}

void **redirect_import(HMODULE module, const char *dll, const char *symbol, void *with,
                       void **out_original);

/* --- Installing --------------------------------------------------------------------------------- */

/* From aspect.c, each time it reads aspect.cfg in the menus: MODE_*, panel_scale in hundredths,
   panel_shots. */
void ui_zoom_set_wanted(int mode, int scale, BOOL shots)
{
    static const char *const names[] = { "normal", "stretch", "census" };
    if (mode < MODE_NORMAL || mode > MODE_CENSUS) mode = MODE_NORMAL;
    if (scale < 100 || scale > 200) scale = 120;
    if (mode != wanted || scale != scale_wanted || (LONG)shots != shots_wanted)
        log_line("ui zoom: aspect.cfg says panels = %s, panel_scale = %d.%02d, panel_shots = %s", names[mode],
                 scale / 100, scale % 100, shots ? "on" : "off");
    InterlockedExchange(&scale_wanted, scale);
    InterlockedExchange(&shots_wanted, shots ? 1 : 0);
    InterlockedExchange(&wanted, mode);
}

void ui_zoom_strip(BOOL on) { in_strip = on; }

/* From bootstrap's loop until it returns TRUE. Nothing is touched until aspect.cfg asks for it. */
BOOL ui_zoom_install(void)
{
    if (state != WAITING) return TRUE;
    if (!wanted && !hd_items_wanted() && text_size_get(DIALOG_KIND) == 100 && text_size_get(0) == 100
        && !inventory_tabs_get() && !hud_style_get() && world_zoom_get() == 100) return FALSE;
    HMODULE glide_user = GetModuleHandleA("D2Glide.dll"), gl = GetModuleHandleA("glide3x.dll");
    if (!glide_user || !gl || !d2.d2client) return FALSE;
    /* D2GL puts its detours in with its first frame, which is a while off when the game starts behind
       another window. */
    const BYTE *image = (const BYTE *)GetProcAddress(GetModuleHandleA("D2Gfx.dll"), MAKEINTRESOURCEA(10041));
    if (image && image[0] != 0xE9 && !frame_serial) return FALSE;
    BYTE *client = (BYTE *)d2.d2client;
    gl_base = (BYTE *)gl;
    gl_end = gl_base + ((IMAGE_NT_HEADERS *)(gl_base + ((IMAGE_DOS_HEADER *)gl_base)->e_lfanew))->OptionalHeader.SizeOfImage;

    if (!find_d2gl_stage(gl)) {
        log_line("ui zoom: glide3x.dll is not PD2's D2GL as read on 2026-12-05 -- panels stay as they are");
        state = OFF;
        return TRUE;
    }
    BOOL hd_found = find_d2gl_hd_text(gl);
    BOOL mouse_found = find_d2gl_mouse(gl);
    BYTE *bar_site = client + D2C_BAR_SITE;
    if (!is_call_to(bar_site, client + D2C_BAR_FN)) {
        log_line("ui zoom: D2Client's call to the control bar (+0x%X) is not as read -- panels stay as they are",
                 D2C_BAR_SITE);
        state = OFF;
        return TRUE;
    }

    BYTE *thunks = VirtualAlloc(NULL, WRAP_SIZE * (1 + CURSOR_SITES), MEM_COMMIT | MEM_RESERVE,
                                PAGE_EXECUTE_READWRITE);
    if (!thunks) {
        log_line("ui zoom: no memory for the thunks (%lu)", GetLastError());
        state = OFF;
        return TRUE;
    }

    void *was;
    struct { const char *name; void *ours; void **real; } draws[] = {
        { "_grDrawVertexArray@12", (void *)our_draw_array, (void **)&real_draw_array },
        { "_grDrawVertexArrayContiguous@16", (void *)our_draw_contiguous, (void **)&real_draw_contiguous },
        { "_grDrawLine@8", (void *)our_draw_line, (void **)&real_draw_line },
        { "_grDrawPoint@4", (void *)our_draw_point, (void **)&real_draw_point },
    };
    for (int i = 0; i < 4; i++) {
        if (redirect_import(glide_user, "glide3x.dll", draws[i].name, draws[i].ours, &was)) {
            *draws[i].real = was;
            continue;
        }
        log_line("ui zoom: D2Glide does not import %s -- panels stay as they are", draws[i].name);
        for (int j = 0; j < i; j++) redirect_import(glide_user, "glide3x.dll", draws[j].name, *draws[j].real, &was);
        state = OFF;
        return TRUE;
    }

    make_wrap(thunks, WRAP_BAR, client + D2C_BAR_FN, &return_slots[0]);
    if (!point_call(bar_site, thunks)) {
        log_line("ui zoom: VirtualProtect failed on the control bar's call (%lu) -- panels stay as they are",
                 GetLastError());
        for (int j = 0; j < 4; j++) redirect_import(glide_user, "glide3x.dll", draws[j].name, *draws[j].real, &was);
        state = OFF;
        return TRUE;
    }

    HMODULE self = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)on_enter, &self) && self) {
        BYTE *b = (BYTE *)self;
        self_from = (DWORD)(UINT_PTR)b;
        self_to = self_from + ((IMAGE_NT_HEADERS *)(b + ((IMAGE_DOS_HEADER *)b)->e_lfanew))->OptionalHeader.SizeOfImage;
    }

    BOOL strip = FALSE;
    BYTE *pd2 = (BYTE *)GetModuleHandleA("ProjectDiablo.dll");
    static const BYTE overlay_start[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x6C };   /* push ebp ... sub esp, 0x6C */
    if (pd2 && !memcmp(pd2 + PD2_OVERLAY_FROM, overlay_start, sizeof overlay_start)) {
        overlay_from = (DWORD)(UINT_PTR)(pd2 + PD2_OVERLAY_FROM);
        overlay_to = (DWORD)(UINT_PTR)(pd2 + PD2_OVERLAY_TO);
        strip = TRUE;
    }

    text_width = (text_width_fn)d2gl_win_fn(10028);
    font_height = (font_height_fn)d2gl_win_fn(10083);
    take_screenshot = (screenshot_fn)d2gl_win_fn(10187);

    frame_box[0] = frame_box[1] = shown_box[0] = shown_box[1] = frame_strip = shown_strip = no_box;
    int chained = chain_entries(&entries_ready);

    int cursors = 0;
    for (int i = 0; i < CURSOR_SITES; i++) {
        BYTE *site = client + cursor_sites[i], *thunk = thunks + WRAP_SIZE * (1 + i);
        BYTE *target = site[0] == 0xE8 ? site + 5 + *(INT32 *)(site + 1) : NULL;
        if (!target) {
            log_line("ui zoom: cursor call at D2Client +0x%lX is not a call (%02X %02X %02X %02X %02X) -- the"
                     " cursor drawn from there goes by its own place", (unsigned long)cursor_sites[i],
                     site[0], site[1], site[2], site[3], site[4]);
            continue;
        }
        make_wrap(thunk, WRAP_CURSOR, target, &return_slots[1 + i]);
        if (point_call(site, thunk)) cursors++;
    }

    static const char *const cursor_users[3] = { "ProjectDiablo.dll", "D2Client.dll", "D2Win.dll" };
    int movers = 0;
    for (int i = 0; i < 3; i++) {
        HMODULE m = GetModuleHandleA(cursor_users[i]);
        if (m && redirect_import(m, "USER32.dll", "SetCursorPos", (void *)set_cursor_pos_hooks[i], &was)) {
            real_set_cursor_pos[i] = (set_cursor_pos_fn)was;
            movers++;
        }
    }
    BOOL sends = FALSE;
    if (redirect_import(d2.d2client, "USER32.dll", "SendMessageA", (void *)our_send_message, &was)) {
        real_send_message = (send_message_fn)was;
        sends = TRUE;
    }

    state = ON;
    dialogs_ready = entries_ready && dialogs_install(gl);
    world_ready = entries_ready && world_install();
    log_line("ui zoom: the world %s", world_ready ? "can be drawn nearer" : "stays as far as it is: D2Client is not as read");
    log_line("ui zoom: an NPC's windows %s", dialogs_ready ? "can be drawn larger" : "are not as read -- they keep their size");
    if (hd_items_wanted() && entries_ready) hd_items_install(gl, glide_user);
    log_line("ui zoom: on -- %d of %d D2Gfx/D2Win drawing functions followed, control bar kept, cursor at %d of %d"
             " places, SetCursorPos in %d of 3 modules, D2Client's SendMessageA %s; D2GL's HD text switch %s,"
             " its mouse pointers %s, its text measures %s, screenshots %s; PD2's pad-hint strip %s",
             chained, K_KINDS, cursors, CURSOR_SITES, movers, sends ? "too" : "NOT hooked",
             hd_found ? "found" : "NOT found (taken as on)", mouse_found ? "found" : "NOT found",
             text_width && font_height ? "found" : "NOT found", take_screenshot ? "found" : "NOT found",
             strip ? "known" : "NOT known (it would be stretched)");
    if (!entries_ready) log_line("ui zoom: D2Gfx's image function is not followed -- panels are not stretched");
    if (!mouse_found) log_line("ui zoom: D2GL's mouse pointers not found -- panels are not stretched");
    return TRUE;
}

/* At the frame's first drawing call: whether, and how much, it stretches. */
static void decide(void)
{
    static BOOL told_no_mouse, logged;
    fresh = FALSE;
    struct frame f;
    memset(&f, 0, sizeof f);
    float from[4], to[4];
    if (state == ON && entries_ready && gl_mouse && d2.d2client && pad_cursor_in_place() && inv_tabs_view(from, to)) {
        repoint_mouse();
        f.on = f.part = TRUE;
        f.from = (struct box){ from[0], from[1], from[2], from[3] };
        f.to = (struct box){ to[0], to[1], to[2], to[3] };
        f.s = (to[2] - to[0]) / (from[2] - from[0]);
        f.cx = (to[0] - from[0] * f.s) / (1.0f - f.s);      /* the point that stays where it is */
        f.cy = (to[1] - from[1] * f.s) / (1.0f - f.s);
        f.w = *D2CLIENT_VAR(int, D2C_SCREEN_W);
        f.h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
        f.open = OPEN_RIGHT;
    } else if (state == ON && wanted == MODE_STRETCH && entries_ready && gl_mouse && d2.d2client
        && *D2CLIENT_VAR(void *, D2C_PLAYER)) {
        int open = *D2CLIENT_VAR(int, D2C_PANELS_OPEN) & (OPEN_LEFT | OPEN_RIGHT);
        repoint_mouse();
        if (open && !pad_cursor_in_place()) {
            if (!told_no_mouse) {
                told_no_mouse = TRUE;
                log_line("ui zoom: pad_cursor.c's window procedure is not in place, so the mouse could not be"
                         " turned back -- not stretching");
            }
        } else if (open) {
            int w = *D2CLIENT_VAR(int, D2C_SCREEN_W), h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
            int left = *D2CLIENT_VAR(int, D2C_PANEL_DX), top = -*D2CLIENT_VAR(int, D2C_PANEL_DY);
            float cy = (float)(top - ART_ABOVE);
            float fit = ((float)(h - BAR_CLEAR) - cy) / ART_HEIGHT;
            float asked = (float)scale_wanted / 100.0f;
            float s = asked < fit ? asked : fit;
            if (s >= MIN_SCALE && left >= 0 && cy >= 0) {
                f.on = TRUE;
                f.s = s;
                f.cx = (float)(left + 320);
                f.cy = cy;
                f.w = w;
                f.h = h;
                f.open = open;
            }
            if (!logged) {
                logged = TRUE;
                log_line("ui zoom: first panel open, %dx%d: %s x%.3f about (%d,%.0f) (asked x%.2f, room for x%.3f)",
                         w, h, f.on ? "stretched" : "NOT stretched, too little room:", s, left + 320, cy, asked, fit);
            }
        }
    }
    if (world.on && gl_mouse && pad_cursor_in_place()) repoint_mouse();
    cur = f;
    cursor_stretched = FALSE;
    if (cur.part) {
        cursor_stretched = in_box(&cur.from, *D2CLIENT_VAR(int, D2C_MOUSE_X), *D2CLIENT_VAR(int, D2C_MOUSE_Y));
    } else if (cur.on) {
        int x = *D2CLIENT_VAR(int, D2C_MOUSE_X), y = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
        cursor_stretched = stretch_point(&x, &y);
    }
    update_vis_mouse();
}

/* From frame.c's buffer swap, after the frame's last drawing call: the frame goes on screen, and
   the next one decides afresh. */
void ui_zoom_frame(void)
{
    if (!draw_thread) draw_thread = GetCurrentThreadId();
    if (state != ON) return;
    if (fresh) decide();
    if (depth) {
        static BOOL told;
        if (!told) {
            told = TRUE;
            log_line("ui zoom: %d drawing call(s) still open at the swap -- forgotten", depth);
        }
        depth = 0;
    }
    census_frame();
    inv_tabs_frame();
    hud_frame();
    world_frame();
    shown = cur;
    shown_dialog = frame_dialog;
    frame_dialog.on = FALSE;
    shown_box[0] = frame_box[0];
    shown_box[1] = frame_box[1];
    shown_strip = frame_strip;
    frame_box[0] = frame_box[1] = frame_strip = no_box;
    stretch_report();
    hd_items_frame();
    fresh = TRUE;
    update_vis_mouse();
}
