#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* Text sizes by kind: the labels of items on the ground, and tooltips. See docs/text-size.md.
 *
 * D2GL has one size for all of its HD text, hd_text_scale, held to 0.8..1.2. But it draws each kind
 * of text with a font of its own, and each of those keeps the size it is drawn at. Here that size is
 * set per kind, as a multiple of what D2GL gives it: font 16 is the dropped items' labels, font 14
 * the tooltips. A tooltip too tall for the screen is tooltip.c's matter.
 *
 * Tooltips are measured by D2GL with the font they are drawn with, so their box follows. The labels
 * shown while Alt is held are laid out by the game instead: it measures each one with another font
 * and a fixed 18 to the line, keeps a table of the rectangles, moves them apart until none overlap,
 * and hits the mouse against them. So the one call that measures is made to answer larger; the
 * layout, the hover and the click then follow by themselves. The one call that draws has its position
 * moved so the larger text sits in the middle of its larger rectangle.
 *
 * PD2 has its own copy of D2Client's function for that (ProjectDiablo.dll +0x2B4120, for 48 labels
 * instead of 32), and calls it in the place of D2Client's (+0x58FB0). Both are followed. After it PD2
 * draws the pad's buttons beside the labels they pick up (+0x298A60, 20 square, left of a label and
 * at its middle); those are drawn as much larger as the labels, from the same edge. */

#define D2C_LABEL_MEASURE  0x591F0   /* call D2Win 10177 (text, &width, &height) */
#define D2C_LABEL_DRAW     0x5946E   /* call D2Win 10013 (text, x, y, rect, transparency, colour) */

#define PD2_LABEL_MEASURE  0x2B44E6  /* the same two calls in PD2's copy */
#define PD2_LABEL_DRAW     0x2B45DA
#define PD2_MEASURE        0x3417B0  /* its way to D2Win 10177 and 10013 */
#define PD2_DRAW           0x324E70
#define PD2_BUTTON_CALL    0x2ED70D  /* (which button, the label's rectangle) */
#define PD2_BUTTON_DRAW    0x298A60

/* D2GL's Font, as its constructor (+0x6F4D0) and updateFontSize (+0x2D290) lay it out. */
#define FONT_SCALE       0x20        /* the drawn size / 32, the size of the glyphs' atlas */
#define FONT_BASE        0x2C        /* the size it was made with */
#define FONT_DRAWN       0x30        /* base * hd_text_scale */
#define FONT_SMOOTHNESS  0x50        /* the same number again */

/* A node of its std::map<uint8_t, unique_ptr<Font>> (MSVC). */
#define NODE_LEFT        0x00
#define NODE_PARENT      0x04
#define NODE_RIGHT       0x08
#define NODE_IS_NIL      0x0D
#define NODE_KEY         0x10
#define NODE_FONT        0x14

#define MIN_PERCENT  50
#define MAX_PERCENT  300

enum { GROUND, TOOLTIP, DIALOG, ENEMY, SIZES };
static struct {
    const char *key;                 /* in text-size.cfg */
    BYTE font;                       /* D2GL's id for it; 0: ui_zoom.c's, not a font's */
    volatile LONG percent;           /* asked for */
    float now;                       /* in force, set on the drawing thread between frames */
    LONG applied;                    /* the same in per cent; 0: D2GL's own, never touched */
} sizes[SIZES] = {
    { "ground_items", 16, 100, 1.0f, 0 },
    { "tooltips", 14, 100, 1.0f, 0 },
    { "dialogs", 0, 100, 1.0f, 0 },
    { "enemy_info", 0, 100, 1.0f, 0 },           /* follow_enemy's */
};

static enum { WAITING, ON, OFF } state = WAITING;

typedef BYTE *(__cdecl *hd_text_instance_fn)(void);
static hd_text_instance_fn hd_text_instance;   /* HDText::Instance(); its first member is the map */
static const float *gl_scale;                  /* App.hd_text.scale.value */
static const BYTE *gl_active;                  /* App.hd_text.active */

const BYTE *ui_zoom_hd_text_switch(HMODULE gl);   /* ui_zoom.c: finds App.hd_text.active */

/* --- D2GL's fonts ------------------------------------------------------------------------------- */

/* The loop that gives every font its size when the slider in D2GL's menu moves. It holds all that is
   needed: the call to HDText::Instance() just before it, and the address of the scale. */
BOOL text_find_fonts(HMODULE gl)
{
    if (hd_text_instance) return TRUE;
    static const BYTE loop[] = { 0x8B, 0x48, 0x14, 0xF3, 0x0F, 0x10, 0x49, 0x2C, 0xF3, 0x0F, 0x59, 0x0D };
    static const BYTE after[] = { 0x0F, 0x28, 0xC1, 0xF3, 0x0F, 0x11, 0x49, 0x30, 0xF3, 0x0F, 0x59, 0xC2,
                                  0xF3, 0x0F, 0x11, 0x49, 0x50, 0xF3, 0x0F, 0x11, 0x41, 0x20 };
    static const BYTE begin[] = { 0x8B, 0x00, 0x8B, 0x00, 0x80, 0x78, 0x0D, 0x00 };
    BYTE *base = (BYTE *)gl, *found = NULL;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
    int n = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) || sec->Misc.VirtualSize < 0x100) continue;
        BYTE *p = base + sec->VirtualAddress + 0x27, *end = p + sec->Misc.VirtualSize - 0x27 - 0x26;
        for (; p < end; p++)
            if (p[0] == 0x8B && !memcmp(p, loop, sizeof loop) && !memcmp(p + 16, after, sizeof after)) {
                found = p;
                n++;
            }
    }
    if (n != 1 || found[-0x27] != 0xE8 || memcmp(found - 0x22, begin, sizeof begin)) return FALSE;
    hd_text_instance = (hd_text_instance_fn)(void *)(found - 0x22 + *(INT32 *)(found - 0x26));
    gl_scale = *(const float **)(found + 12);
    return TRUE;
}

/* HDText itself, for tooltip.c. */
BYTE *text_hd_text(void) { return hd_text_instance ? hd_text_instance() : NULL; }

BYTE *text_find_font(BYTE key)
{
    BYTE *head = *(BYTE **)hd_text_instance();
    if (!head) return NULL;
    BYTE *node = *(BYTE **)(head + NODE_PARENT);     /* the root */
    for (int depth = 0; node && !node[NODE_IS_NIL] && depth < 32; depth++) {
        if (node[NODE_KEY] == key) return *(BYTE **)(node + NODE_FONT);
        node = *(BYTE **)(node + (key < node[NODE_KEY] ? NODE_LEFT : NODE_RIGHT));
    }
    return NULL;
}

static void size_font(int k)
{
    LONG percent = sizes[k].percent;
    if (percent == 100 && !sizes[k].applied) return;   /* never asked for: D2GL's own, untouched */
    float want = (float)percent / 100.0f;
    BYTE *font = text_find_font(sizes[k].font);
    if (!font) return;
    float base = *(float *)(font + FONT_BASE);
    if (!(base > 1.0f && base < 100.0f)) return;
    float drawn = base * *gl_scale * want;
    if (*(float *)(font + FONT_DRAWN) != drawn) {    /* the first time, or D2GL has set it again */
        *(float *)(font + FONT_DRAWN) = drawn;
        *(float *)(font + FONT_SMOOTHNESS) = drawn;
        *(float *)(font + FONT_SCALE) = drawn / 32.0f;
    }
    if (sizes[k].applied != percent)
        log_line("text size: %s x%.2f -- font %d drawn at %.1f (made at %.1f, D2GL's own scale %.2f)",
                 sizes[k].key, want, sizes[k].font, drawn, base, *gl_scale);
    sizes[k].now = want;
    sizes[k].applied = percent;
}

/* --- The labels' layout ------------------------------------------------------------------------- */

typedef DWORD (__fastcall *measure_fn)(const wchar_t *text, int *width, int *height);
typedef DWORD (__fastcall *draw_fn)(const wchar_t *text, int x, int y, DWORD rect, DWORD transparency, DWORD colour);
static measure_fn real_measure;
static draw_fn real_draw;

static int round_i(float v) { return (int)(v < 0.0f ? v - 0.5f : v + 0.5f); }

/* Lines as D2GL counts them: a newline that ends the text does not begin another. */
static int lines_of(const wchar_t *text)
{
    int n = 1;
    for (; *text; text++) if (*text == L'\n' && text[1]) n++;
    return n;
}

/* D2Client adds 8 to the width it is given: the whole of the rectangle is made s times larger. */
static DWORD __fastcall label_measure(const wchar_t *text, int *width, int *height)
{
    DWORD result = real_measure(text, width, height);
    float s = sizes[GROUND].now;
    if (s != 1.0f && *gl_active) {
        *width = round_i((float)(*width + 8) * s) - 8;
        *height = round_i((float)*height * s);
    }
    return result;
}

/* ui_zoom.c: how far a thing drawn at this point goes with the world when that is drawn nearer. */
BOOL ui_zoom_world_shift(int x, int y, int *dx, int *dy);

/* D2GL starts the text 5 right of x, and centres it on a height of 18 a line and 2 that ends at y. */
static DWORD __fastcall label_draw(const wchar_t *text, int x, int y, DWORD rect, DWORD transparency, DWORD colour)
{
    float s = sizes[GROUND].now;
    int width, height, dx, dy;
    if (text && real_measure && ui_zoom_world_shift(x, y, &dx, &dy)) {     /* by the middle of its lower edge, as the button beside it */
        label_measure(text, &width, &height);
        ui_zoom_world_shift(x + (width + 8) / 2, y, &dx, &dy);
        x += dx;
        y += dy;
    }
    if (s != 1.0f && *gl_active && text) {
        x += round_i(5.0f * (s - 1.0f));
        y -= round_i((float)(lines_of(text) * 18 + 2) / 2.0f * (s - 1.0f));
    }
    return real_draw(text, x, y, rect, transparency, colour);
}

/* The button beside a label, larger about the middle of the label's left edge, where it touches it. */
typedef void (__fastcall *button_fn)(int button, const int *label);
static button_fn real_button;
BOOL ui_zoom_stretch_box(float s, float from_x, float from_y, float to_x, float to_y);   /* ui_zoom.c: what is drawn until the end is stretched */
void ui_zoom_stretch_end(void);

static void __fastcall label_button(int button, const int *label)
{
    float s = *gl_active ? sizes[GROUND].now : 1.0f;
    int dx = 0, dy = 0;
    if (label) ui_zoom_world_shift((label[0] + label[2]) / 2, label[3], &dx, &dy);
    BOOL larger = FALSE;
    if (label && (s != 1.0f || dx || dy)) {
        float x = (float)label[0], y = (float)label[1] + (float)((label[3] - label[1]) / 2);
        larger = ui_zoom_stretch_box(s, x, y, x + (float)dx, y + (float)dy);
    }
    real_button(button, label);
    if (larger) ui_zoom_stretch_end();
}

/* --- What is written under an enemy's name -------------------------------------------------------
 * Its kind and what it is immune to: D2Client draws them at the top of the screen in font 6, from two
 * calls, and measures them in the same font. Others use that font too, so it is made larger for
 * those two calls alone; the font in force before them gives the height of the first line. */

#define FONT_ENEMY 6
static const struct { DWORD site, to; } enemy_calls[2] = { { 0xC3D96, 0xC1A20 }, { 0xC3DA0, 0xC19B0 } };
static void (__cdecl *real_enemy[2])(void);

static void multiply_font(BYTE *font, float by)
{
    float drawn = *(float *)(font + FONT_DRAWN) * by;
    *(float *)(font + FONT_DRAWN) = drawn;
    *(float *)(font + FONT_SMOOTHNESS) = drawn;
    *(float *)(font + FONT_SCALE) = drawn / 32.0f;
}

static void draw_enemy(int i)
{
    LONG percent = sizes[ENEMY].percent;
    BYTE *hd = percent != 100 && *gl_active ? text_hd_text() : NULL;
    BYTE *font[2] = { NULL, NULL };
    float was[2] = { 0.0f, 0.0f };
    if (hd) {
        font[0] = text_find_font(FONT_ENEMY);
        font[1] = text_find_font((BYTE)*(DWORD *)(hd + 0x10));      /* HDText: the font in force */
        if (font[1] == font[0]) font[1] = NULL;
    }
    for (int k = 0; k < 2; k++) if (font[k]) {
        was[k] = *(float *)(font[k] + FONT_DRAWN);
        multiply_font(font[k], (float)percent / 100.0f);
    }
    real_enemy[i]();
    for (int k = 0; k < 2; k++) if (font[k]) {
        *(float *)(font[k] + FONT_DRAWN) = was[k];
        multiply_font(font[k], 1.0f);
    }
}
static void __cdecl enemy_kind(void) { draw_enemy(0); }
static void __cdecl enemy_more(void) { draw_enemy(1); }

/* --- Configuration ------------------------------------------------------------------------------ */

/* Set from the menu (addon_menu.c), on the game's thread; written to the file by the next reload. */
static volatile LONG menu_changes, menu_saved;

static volatile LONG columns;            /* tooltip_columns = on */

BOOL text_columns_get(void) { return columns != 0; }

static volatile LONG hud;                /* hud: hud.c's styles by number, their keys in the file */
int hud_styles(void);
const char *hud_style_key(int i);
int hud_style_get(void) { return (int)hud; }
static volatile LONG tabs = 1, hints;    /* inventory_tabs, button_hints: inv_tabs.c's */
int inventory_tabs_get(void) { return tabs != 0; }
int button_hints_get(void) { return hints != 0; }
static volatile LONG shade;              /* map_shade, in per cent: map_shade.c's */

int map_shade_get(void) { return (int)shade; }

void map_shade_set(int percent)
{
    InterlockedExchange(&shade, percent < 0 ? 0 : percent > 100 ? 100 : percent);
    InterlockedIncrement(&menu_changes);
}

static volatile LONG zoom = 100;         /* world_zoom, in per cent: ui_zoom.c's */
#define MAX_ZOOM 150

int world_zoom_get(void) { return (int)zoom; }

/* In fives, which ui_zoom.c counts on. */
static LONG zoom_of(int percent)
{
    percent = (percent + 2) / 5 * 5;
    return percent < 100 ? 100 : percent > MAX_ZOOM ? MAX_ZOOM : percent;
}

void world_zoom_set(int percent)
{
    InterlockedExchange(&zoom, zoom_of(percent));
    InterlockedIncrement(&menu_changes);
}

void hud_style_set(int i)
{
    InterlockedExchange(&hud, i < 0 || i >= hud_styles() ? 0 : i);
    InterlockedIncrement(&menu_changes);
}

void inventory_tabs_set(BOOL on)
{
    InterlockedExchange(&tabs, on ? 1 : 0);
    InterlockedIncrement(&menu_changes);
}

void button_hints_set(BOOL on)
{
    InterlockedExchange(&hints, on ? 1 : 0);
    InterlockedIncrement(&menu_changes);
}

void text_columns_set(BOOL on)
{
    InterlockedExchange(&columns, on ? 1 : 0);
    InterlockedIncrement(&menu_changes);
}

int text_size_get(int kind) { return (int)sizes[kind].percent; }

void text_size_set(int kind, int percent)
{
    percent = percent < MIN_PERCENT ? MIN_PERCENT : percent > MAX_PERCENT ? MAX_PERCENT : percent;
    InterlockedExchange(&sizes[kind].percent, percent);
    InterlockedIncrement(&menu_changes);
}

static BOOL save(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return FALSE;
    fprintf(f, "# pd2-offline-addons: see docs/text-size.md. Written by Options > Addon Options;\r\n"
               "# an edit here is picked up in about a second. Each is a multiple of D2GL's own size\r\n"
               "# (hd_text_scale in d2gl.json): 1.0 leaves it alone, 0.5 to 3.0.\r\n"
               "# map_shade is how dark the corner map's background is: 0 none, 1.0 black.\r\n"
               "# inventory_tabs: the pad's Inventory tab as two larger ones (docs/inventory-tabs.md).\r\n"
               "# button_hints: PD2's list of the pad's buttons beside the panels.\r\n"
               "# hud: the bottom of the screen, classic or mobile (docs/hud.md).\r\n"
               "# world_zoom: how near the world is, 1.0 to 1.5 (docs/world-zoom.md).\r\n");
    for (int k = 0; k < SIZES; k++)
        fprintf(f, "%s = %ld.%02ld\r\n", sizes[k].key, (long)sizes[k].percent / 100, (long)sizes[k].percent % 100);
    fprintf(f, "tooltip_columns = %s\r\n", columns ? "on" : "off");
    fprintf(f, "inventory_tabs = %s\r\nbutton_hints = %s\r\n", tabs ? "on" : "off", hints ? "on" : "off");
    fprintf(f, "hud = %s\r\n", hud_style_key((int)hud));
    fprintf(f, "map_shade = %ld.%02ld\r\n", (long)shade / 100, (long)shade % 100);
    fprintf(f, "world_zoom = %ld.%02ld\r\n", (long)zoom / 100, (long)zoom % 100);
    return fclose(f) == 0;
}

/* text-size.cfg beside the DLL, re-read about once a second while the game runs. Without it, or
   without a line for a kind, that kind keeps D2GL's own size. */
void text_size_reload(void)
{
    LONG asked[SIZES], asked_columns = 0, asked_shade = 0, asked_tabs = 1, asked_hints = 0, asked_hud = 0, asked_zoom = 100;
    for (int k = 0; k < SIZES; k++) asked[k] = 100;
    char path[MAX_PATH];
    _snprintf(path, sizeof path, "%stext-size.cfg", log_dir());
    path[sizeof path - 1] = '\0';
    LONG changes = menu_changes;
    if (changes != menu_saved) {
        if (!save(path)) log_line("text size: %s could not be written -- the sizes last until the game closes", path);
        menu_saved = changes;
        return;
    }
    FILE *f = fopen(path, "rb");
    if (!f && changes) return;       /* it could not be written: the menu's sizes stand */
    if (f) {
        char line[128];
        while (fgets(line, sizeof line, f)) {
            char key[32], value[32], *end;
            if (line[0] == '#' || line[0] == ';') continue;
            if (sscanf(line, " %31[a-z_] = %31s", key, value) != 2) continue;
            if (!strcmp(key, "tooltip_columns")) asked_columns = !strcmp(value, "on");
            if (!strcmp(key, "inventory_tabs")) asked_tabs = strcmp(value, "off") != 0;
            if (!strcmp(key, "button_hints")) asked_hints = !strcmp(value, "on");
            if (!strcmp(key, "hud"))
                for (int i = 0; i < hud_styles(); i++) if (!strcmp(value, hud_style_key(i))) asked_hud = i;
            if (!strcmp(key, "map_shade")) {
                double v = strtod(value, NULL);
                asked_shade = v > 0.0 ? v < 1.0 ? (LONG)(v * 100.0 + 0.5) : 100 : 0;
            }
            if (!strcmp(key, "world_zoom")) {
                double v = strtod(value, NULL);
                asked_zoom = v > 0.0 && v < 10.0 ? zoom_of((int)(v * 100.0 + 0.5)) : 100;
            }
            for (int k = 0; k < SIZES; k++) {
                if (strcmp(key, sizes[k].key)) continue;
                double v = strtod(value, &end);
                if (end == value || !(v > 0.0 && v < 100.0)) continue;
                LONG percent = (LONG)(v * 100.0 + 0.5);
                asked[k] = percent < MIN_PERCENT ? MIN_PERCENT : percent > MAX_PERCENT ? MAX_PERCENT : percent;
            }
        }
        fclose(f);
    }
    if (menu_changes != changes) return;   /* the menu moved on meanwhile */
    for (int k = 0; k < SIZES; k++) InterlockedExchange(&sizes[k].percent, asked[k]);
    InterlockedExchange(&columns, asked_columns);
    InterlockedExchange(&shade, asked_shade);
    InterlockedExchange(&tabs, asked_tabs);
    InterlockedExchange(&hints, asked_hints);
    InterlockedExchange(&hud, asked_hud);
    InterlockedExchange(&zoom, asked_zoom);
}

/* --- Installing --------------------------------------------------------------------------------- */

/* These two are addon_menu.c's as well. */
BOOL text_point_call(BYTE *site, const void *to)
{
    DWORD was;
    if (!VirtualProtect(site + 1, 4, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
    InterlockedExchange((volatile LONG *)(void *)(site + 1), (LONG)((const BYTE *)to - (site + 5)));
    VirtualProtect(site + 1, 4, was, &was);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return TRUE;
}

/* The function a call goes to when it is D2Client's own jump to `ordinal` of D2Win, else NULL. */
void *text_call_to_d2win(BYTE *site, WORD ordinal)
{
    if (site[0] != 0xE8) return NULL;
    BYTE *stub = site + 5 + *(INT32 *)(site + 1), *client = (BYTE *)d2.d2client;
    if (stub < client || stub >= client + 0xD0000 || stub[0] != 0xFF || stub[1] != 0x25) return NULL;
    void *to = **(void ***)(stub + 2);
    return to && to == (void *)GetProcAddress(GetModuleHandleA("D2Win.dll"), MAKEINTRESOURCEA(ordinal)) ? stub : NULL;
}

static BOOL calls(const BYTE *site, const BYTE *target)
{
    return site[0] == 0xE8 && site + 5 + *(const INT32 *)(site + 1) == target;
}

/* PD2's own copy of the labels' layout, and the pad's buttons on them. */
static void follow_pd2(void)
{
    BYTE *pd2 = (BYTE *)GetModuleHandleA("ProjectDiablo.dll");
    if (!pd2) return;
    if (!calls(pd2 + PD2_LABEL_MEASURE, pd2 + PD2_MEASURE) || !calls(pd2 + PD2_LABEL_DRAW, pd2 + PD2_DRAW)) {
        log_line("text size: PD2's own layout of the ground labels is not as read -- larger ones may overlap");
        return;
    }
    if (!text_point_call(pd2 + PD2_LABEL_MEASURE, (void *)label_measure)
        || !text_point_call(pd2 + PD2_LABEL_DRAW, (void *)label_draw)) {
        log_line("text size: VirtualProtect failed on PD2's layout (%lu) -- larger labels may overlap", GetLastError());
        return;
    }
    real_button = (button_fn)(void *)(pd2 + PD2_BUTTON_DRAW);
    BOOL buttons = calls(pd2 + PD2_BUTTON_CALL, pd2 + PD2_BUTTON_DRAW)
                   && text_point_call(pd2 + PD2_BUTTON_CALL, (void *)label_button);
    log_line("text size: PD2's own layout of the ground labels followed, the pad's buttons on them %s",
             buttons ? "too" : "NOT as read, they keep their size");
}

static void follow_enemy(void)
{
    BYTE *client = (BYTE *)d2.d2client;
    static void (__cdecl *const ours[2])(void) = { enemy_kind, enemy_more };
    BOOL ok = TRUE;
    for (int i = 0; i < 2; i++) {
        BYTE *site = client + enemy_calls[i].site;
        if (site[0] != 0xE8) { ok = FALSE; continue; }
        BYTE *to = site + 5 + *(INT32 *)(site + 1);
        if (to != client + enemy_calls[i].to)
            log_line("text size: the call at D2Client +0x%lX goes to %p, followed all the same", enemy_calls[i].site, (void *)to);
        real_enemy[i] = (void (__cdecl *)(void))(void *)to;
        if (!text_point_call(site, (void *)ours[i])) ok = FALSE;
    }
    log_line("text size: what is written under an enemy's name %s", ok ? "followed" : "is NOT as read, it keeps its size");
}

/* From bootstrap's loop until it returns TRUE. Nothing is touched until text-size.cfg asks. */
BOOL text_size_install(void)
{
    if (state != WAITING) return TRUE;
    BOOL asked = zoom != 100;                /* the labels go with the world */
    for (int k = 0; k < SIZES; k++) if ((sizes[k].font || k == ENEMY) && sizes[k].percent != 100) asked = TRUE;
    HMODULE gl = GetModuleHandleA("glide3x.dll");
    if (!asked || !gl || !d2.d2client || !GetModuleHandleA("D2Win.dll")) return FALSE;

    gl_active = ui_zoom_hd_text_switch(gl);
    if (!gl_active || !text_find_fonts(gl)) {
        log_line("text size: glide3x.dll is not the D2GL this was read from -- text keeps its size");
        state = OFF;
        return TRUE;
    }
    BYTE *measure_site = (BYTE *)d2.d2client + D2C_LABEL_MEASURE, *draw_site = (BYTE *)d2.d2client + D2C_LABEL_DRAW;
    real_measure = (measure_fn)text_call_to_d2win(measure_site, 10177);
    real_draw = (draw_fn)text_call_to_d2win(draw_site, 10013);
    if (!real_measure || !real_draw) {
        log_line("text size: D2Client's calls for the ground labels are not as read -- text keeps its size");
        state = OFF;
        return TRUE;
    }
    if (!text_point_call(measure_site, (void *)label_measure)) {
        log_line("text size: VirtualProtect failed (%lu) -- text keeps its size", GetLastError());
        state = OFF;
        return TRUE;
    }
    if (!text_point_call(draw_site, (void *)label_draw)) {
        log_line("text size: VirtualProtect failed (%lu) -- text keeps its size", GetLastError());
        text_point_call(measure_site, (void *)real_measure);
        state = OFF;
        return TRUE;
    }
    follow_pd2();
    follow_enemy();
    state = ON;
    log_line("text size: on -- D2GL's fonts found, the ground labels' layout followed");
    return TRUE;
}

/* From frame.c's buffer swap: the drawing thread, between frames, so a label is measured and drawn
   at one size. In a game only; by then D2GL has made its fonts. */
void text_size_frame(void)
{
    if (state != ON || !*D2CLIENT_VAR(void *, 0x11BBFC)) return;
    for (int k = 0; k < SIZES; k++) if (sizes[k].font) size_font(k);
}
