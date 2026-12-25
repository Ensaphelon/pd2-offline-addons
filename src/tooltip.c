#include <windows.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* An item's tooltip in two columns, and tooltips too tall for the screen. See docs/tooltip.md.
 *
 * D2GL draws every tooltip in one function, from D2Win 10085. Its jump there is pointed at
 * tooltip_draw first. With `tooltip_columns = on` an item's tooltip is cut where its properties
 * begin, and D2GL is asked to draw it as two of the same height, side by side.
 *
 * A tooltip taller than the screen less 40 is drawn by D2GL with font 15, one small size whatever is
 * asked of font 14 (the user's, 2026-12-25: at 130% a long tooltip came out smaller than at 120%).
 * Here font 14 is made as large as still fits instead, for that one tooltip, unless that is smaller
 * than font 15. */

#define D2C_SCREEN_W     0xDBC48
#define D2C_SCREEN_H     0xDBC4C
#define D2C_MOUSE_X      0x11B828
#define D2C_MOUSE_Y      0x11B824
#define D2C_HOVERED_ITEM 0x11BC38

/* D2GL's HDText, as its framed-text size function reads and writes it (+0x71300). */
#define HD_FONT          0x10        /* the font in force */
#define HD_LAST_HEIGHT   0x14        /* what D2 was last told a framed text's size is; */
#define HD_LAST_WIDTH    0x18        /* a tooltip under the cursor is placed by the height */

#define FONT_SCALE       0x20        /* as in text_size.c */
#define FONT_DRAWN       0x30
#define FONT_SMOOTHNESS  0x50

#define FONT_TOOLTIP     14
#define FONT_SMALL       15
#define PAD_X            10          /* D2GL's, around a tooltip's text */
#define PAD_Y            5
#define EDGE             5           /* and how close to the screen's edge it goes */
#define SPARE            40          /* a tooltip's text is at most the screen's height less this */
#define CLEAR            40          /* kept between the cursor and a tooltip moved off it */

#define TEXT_MAX         4096
#define LINES_MAX        99          /* D2GL keeps 100 */
#define FEWEST_RIGHT     3           /* fewer properties than this are not worth a column */

typedef void (__fastcall *framed_fn)(const wchar_t *text, int x, int y, DWORD colour, DWORD centred);
typedef DWORD (__fastcall *measure_fn)(const wchar_t *text, int *width, int *height);
static framed_fn real_framed;
static measure_fn d2_measure;
static const BYTE *gl_active;

const BYTE *ui_zoom_hd_text_switch(HMODULE gl);
void ui_zoom_screen_point(int *x, int *y);
BOOL text_find_fonts(HMODULE gl);
BOOL text_point_call(BYTE *site, const void *to);
BYTE *text_hd_text(void);
BYTE *text_find_font(BYTE key);
int text_size_get(int kind);
BOOL text_columns_get(void);
BYTE *item_menu_hovered(void);

/* --- The cut ------------------------------------------------------------------------------------ */

/* D2 keeps a tooltip bottom line first, each line with its colour codes, and a colour lasts into the
   lines after it, which are the ones above. The properties are the blue lines and all below them.
   Looking from the top: a magic item's name is blue too, then come lines that are not, and the next
   blue one is the first property. `left` gets what is above it and `right` the rest, the shorter one
   with empty lines under it. */
static wchar_t left[TEXT_MAX + LINES_MAX + 8], right[TEXT_MAX + LINES_MAX + 8];

#define COLOUR_MARK 0xFF             /* y with two dots, then c, then the colour */
static BOOL is_code(const wchar_t *p) { return p[0] == COLOUR_MARK && p[1] == L'c' && p[2]; }

static void column(wchar_t *out, int empty, wchar_t colour, const wchar_t *text, int length)
{
    while (empty-- > 0) *out++ = L'\n';
    if (colour) { *out++ = COLOUR_MARK; *out++ = L'c'; *out++ = colour; }
    memcpy(out, text, (size_t)length * sizeof *out);
    out[length] = 0;
}

static BOOL split(const wchar_t *text, DWORD colour)
{
    int start[LINES_MAX], n = 0, length = 0;
    wchar_t before[LINES_MAX], first[LINES_MAX];    /* the colour a line starts in, and is seen in */
    wchar_t now = 0;
    const wchar_t *p = text;
    for (;;) {
        if (n == LINES_MAX) return FALSE;
        start[n] = (int)(p - text);
        before[n] = now;
        while (is_code(p)) { now = p[2]; p += 3; }
        first[n] = now ? now : (wchar_t)(L'0' + colour);
        while (*p && *p != L'\n') {
            if (is_code(p)) { now = p[2]; p += 3; }
            else p++;
        }
        n++;
        length = (int)(p - text);
        if (length > TEXT_MAX) return FALSE;
        if (!*p || !p[1]) break;                     /* a newline at the very end begins no line */
        p++;
    }
    int k = n - 1;
    while (k >= 0 && first[k] == L'3') k--;
    while (k >= 0 && first[k] != L'3') k--;
    int below = k + 1, above = n - below;
    if (below < FEWEST_RIGHT || above < 1) {
        static int told;
        if (n >= 8 && told < 5) {                    /* a long one is expected to have a place to cut */
            char colours[LINES_MAX + 1];
            for (int i = 0; i < n; i++) colours[i] = first[i] > L' ' && first[i] < 127 ? (char)first[i] : '?';
            colours[n] = 0;
            told++;
            log_line("tooltip: %d lines not cut in two; their colours from the bottom up: %s", n, colours);
        }
        return FALSE;
    }
    column(right, above - below, 0, text, start[below] - 1);
    column(left, below - above, before[below], text + start[below], length - start[below]);
    return TRUE;
}

/* --- Sizes -------------------------------------------------------------------------------------- */

static float drawn(const BYTE *font) { return *(const float *)(font + FONT_DRAWN); }

static void set_drawn(BYTE *font, float size)
{
    *(float *)(font + FONT_DRAWN) = size;
    *(float *)(font + FONT_SMOOTHNESS) = size;
    *(float *)(font + FONT_SCALE) = size / 32.0f;
}

/* A text's size in the tooltips' font, leaving D2GL as it was. */
static void measure(BYTE *hd, const wchar_t *text, int *width, int *height)
{
    DWORD font = *(DWORD *)(hd + HD_FONT), h = *(DWORD *)(hd + HD_LAST_HEIGHT), w = *(DWORD *)(hd + HD_LAST_WIDTH);
    *(DWORD *)(hd + HD_FONT) = FONT_TOOLTIP;
    d2_measure(text, width, height);
    *(DWORD *)(hd + HD_FONT) = font;
    *(DWORD *)(hd + HD_LAST_HEIGHT) = h;
    *(DWORD *)(hd + HD_LAST_WIDTH) = w;
    (*width)++;                                      /* it cuts the fractions off */
    (*height)++;
}

/* The size at which `width` by `height`, measured at `size`, is within the room. */
static float fitting(float size, int width, int height, int room_w, int room_h)
{
    float s = 1.0f;
    if (width > room_w) s = (float)room_w / (float)width;
    if (height > room_h && (float)room_h / (float)height < s) s = (float)room_h / (float)height;
    return s < 1.0f ? size * s * 0.995f : size;
}

/* --- Drawing ------------------------------------------------------------------------------------ */

static BOOL draw_columns(BYTE *hd, BYTE *font, float small, int x, int y, DWORD colour, int screen_w, int screen_h)
{
    int lw, lh, rw, rh, room_w = screen_w - 2 * EDGE - 4 * PAD_X, room_h = screen_h - SPARE - 1;
    measure(hd, left, &lw, &lh);
    measure(hd, right, &rw, &rh);
    float size = fitting(drawn(font), lw + rw, lh > rh ? lh : rh, room_w, room_h);
    if (size < small && size < drawn(font)) return FALSE;
    if (size != drawn(font)) {
        set_drawn(font, size);
        measure(hd, left, &lw, &lh);
        measure(hd, right, &rw, &rh);
    }

    int width = lw + rw + 4 * PAD_X, height = (lh > rh ? lh : rh) + 2 * PAD_Y;
    int mx = *D2CLIENT_VAR(int, D2C_MOUSE_X), my = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
    ui_zoom_screen_point(&mx, &my);

    /* Where D2GL would put it: above y, or from where the taller one D2 knew of began. */
    int x0 = x - width / 2, y0 = y - height;
    if (y0 + height / 2 > my) y0 = y - *(int *)(hd + HD_LAST_HEIGHT);
    if (x0 + width > screen_w - EDGE) x0 = screen_w - EDGE - width;
    if (x0 < EDGE) x0 = EDGE;
    if (y0 + height > screen_h - EDGE) y0 = screen_h - EDGE - height;
    if (y0 < EDGE) y0 = EDGE;
    /* One that had to cover the cursor for its height may not have to any more. */
    if (mx >= x0 && mx < x0 + width && my >= y0 && my < y0 + height) {
        if (my - CLEAR - height >= EDGE) y0 = my - CLEAR - height;
        else if (my + CLEAR + height <= screen_h - EDGE) y0 = my + CLEAR;
    }

    /* D2GL works the box's top out of y in one of two ways, by where the cursor is. With this as the
       last height both come to y0. */
    DWORD last = *(DWORD *)(hd + HD_LAST_HEIGHT);
    const BYTE *item = *D2CLIENT_VAR(BYTE *, D2C_HOVERED_ITEM);
    *(DWORD *)(hd + HD_LAST_HEIGHT) = (DWORD)(height + (item && *(const DWORD *)item == 4 ? 3 : 0));
    real_framed(left, x0 + PAD_X + lw / 2, y0 + height, colour, 1);
    real_framed(right, x0 + 2 * PAD_X + lw + PAD_X + rw / 2, y0 + height, colour, 1);
    *(DWORD *)(hd + HD_LAST_HEIGHT) = last;
    return TRUE;
}

/* In D2GL's place at D2Win 10085, after ui_zoom.c's thunk if there is one: x and y are the screen's. */
void __fastcall tooltip_draw(const wchar_t *text, int x, int y, DWORD colour, DWORD centred)
{
    BOOL columns = text_columns_get();
    if (!text || !*text || !*gl_active || (!columns && text_size_get(1) <= 100) || !*D2CLIENT_VAR(void *, 0x11BBFC)) {
        real_framed(text, x, y, colour, centred);
        return;
    }
    BYTE *hd = text_hd_text(), *font = text_find_font(FONT_TOOLTIP), *small_font = text_find_font(FONT_SMALL);
    if (!hd || !font || !small_font) {
        real_framed(text, x, y, colour, centred);
        return;
    }
    int screen_w = *D2CLIENT_VAR(int, D2C_SCREEN_W), screen_h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
    float was = drawn(font), small = drawn(small_font);

    if (!columns || !item_menu_hovered() || !split(text, colour)
        || !draw_columns(hd, font, small, x, y, colour, screen_w, screen_h)) {
        int w, h;
        measure(hd, text, &w, &h);
        float size = fitting(was, w, h, screen_w - 2 * EDGE - 2 * PAD_X, screen_h - SPARE - 1);
        if (size != was && size >= small) set_drawn(font, size);
        real_framed(text, x, y, colour, centred);
    }
    if (drawn(font) != was) set_drawn(font, was);
}

/* --- Installing --------------------------------------------------------------------------------- */

/* From bootstrap's loop until it returns TRUE, ahead of ui_zoom_install, whose thunk then goes to
   tooltip_draw. While neither columns nor larger tooltips are asked for, it only passes calls on. */
BOOL tooltip_install(void)
{
    HMODULE gl = GetModuleHandleA("glide3x.dll"), win = GetModuleHandleA("D2Win.dll");
    if (!gl || !win || !d2.d2client) return FALSE;
    BYTE *at = (BYTE *)GetProcAddress(win, MAKEINTRESOURCEA(10085));
    if (!at || at[0] != 0xE9) return FALSE;          /* D2GL has not taken it yet */

    BYTE *target = at + 5 + *(INT32 *)(at + 1), *base = (BYTE *)gl;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    gl_active = ui_zoom_hd_text_switch(gl);
    d2_measure = (measure_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10177));
    if (target < base || target >= base + nt->OptionalHeader.SizeOfImage || !gl_active || !d2_measure
        || !text_find_fonts(gl)) {
        log_line("tooltip: D2GL's framed text is not as read (%p) -- tooltips stay as they are", (void *)target);
        return TRUE;
    }
    real_framed = (framed_fn)(void *)target;
    if (!text_point_call(at, (void *)tooltip_draw)) {
        log_line("tooltip: VirtualProtect failed (%lu) -- tooltips stay as they are", GetLastError());
        return TRUE;
    }
    log_line("tooltip: D2GL's framed text followed");
    return TRUE;
}
