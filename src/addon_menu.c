#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* Options > ADDON OPTIONS: this project's own settings, in the game's own menu. See docs/addon-menu.md.
 *
 * The Options menu is one of ProjectDiablo.dll's static ones, installed the same way as the ESC menu
 * (menu.c, d2.h). It is copied here with one more line after PD2 Options, and PD2's code is pointed
 * at the copy. The menus behind that line are ours alone. D2Client runs them like any other: moving,
 * clicking, dragging a slider, Escape for the last line.
 *
 * A line's label is a picture D2 loads by name, and there are none for ours. So D2Client's two calls
 * that draw labels come through here, and a line of ours is drawn as text instead, with the fonts
 * D2GL writes the other lines in (3 for large ones, 2 for small ones). */

/* ProjectDiablo.dll, season 14, the build d2.h's offsets are from. */
#define PD2_OPT_MENU      0x479CA0
#define PD2_OPT_ENTRIES   0x479CE8
#define PD2_OPT_COUNT     6
#define PD2_ESCAPE_LINE   0x4AF9E4   /* int: the line Escape activates */
#define PD2_SWITCH        0x2C3630   /* __stdcall(0, which): goes to one of PD2's menus */
#define PD2_MENU_OPTIONS  1
static const DWORD menu_sites[]  = { 0x2C32F7, 0x2C34B8, 0x2C3A3E };            /* load, release, open */
static const DWORD entry_sites[] = { 0x2C32F2, 0x2C34BD, 0x2C3A44, 0x2C0259 };  /* the same, and Escape */
#define COUNT(a) (int)(sizeof (a) / sizeof (a)[0])

/* D2Client's calls to D2Win 10138 (picture, x, y, align, look, -1) in its menu drawing (+0x65230). */
#define D2C_DRAW_CENTRED  0x653AE    /* a title or a plain line */
#define D2C_DRAW_SWITCH   0x653D7    /* a switch's label, 230 left of the middle ... */
#define D2C_DRAW_STATE    0x6540D    /* ... and its state, ending 230 right of it */
#define D2C_DRAW_SLIDER   0x6543F    /* a slider's label, 230 left of the middle */
#define SLIDER_VALUE_X    530        /* from the label's x to the number: right of the marks by the line */

enum { TITLE = -1, LINE = 0, SWITCH = 1, SLIDER = 2 };

typedef BOOL (__fastcall *press_fn)(d2_menu_entry *, void *);
typedef void (__fastcall *draw_label_fn)(void *picture, int x, int y, DWORD align, DWORD look, DWORD last);
typedef void (__stdcall *switch_fn)(int close, int which);
typedef DWORD (__fastcall *set_font_fn)(DWORD font);
typedef void (__fastcall *draw_text_fn)(const wchar_t *text, int x, int y, DWORD colour, DWORD centred);
typedef DWORD (__fastcall *text_width_fn)(const wchar_t *text);

static draw_label_fn real_draw_centred, real_draw_slider, real_draw_switch, real_draw_state;
static switch_fn pd2_switch;
static set_font_fn set_font;
static draw_text_fn draw_text;
static text_width_fn text_width;

BOOL text_point_call(BYTE *site, const void *to);            /* text_size.c */
void *text_call_to_d2win(BYTE *site, WORD ordinal);
int text_size_get(int kind);
void text_size_set(int kind, int percent);
BOOL text_columns_get(void);
void text_columns_set(BOOL on);

/* --- The menus ---------------------------------------------------------------------------------- */

#define OUR_LINE (PD2_OPT_COUNT - 1)       /* after PD2 Options, before Previous Menu */
static d2_menu options_menu;
static d2_menu_entry options[PD2_OPT_COUNT + 1];

static d2_menu addons_menu = { 4, 45, 34, 49, 36, 0 };       /* as PD2's own small menus */
static d2_menu_entry addons[4];
static d2_menu fonts_menu = { 5, 45, 34, 49, 36, 0 };
static d2_menu_entry fonts[5];
static d2_menu tooltips_menu = { 3, 45, 34, 49, 36, 0 };
static d2_menu_entry tooltips[3];

/* 50% to 300% of D2GL's size, in tens. */
#define FIRST_PERCENT 50
#define STEP_PERCENT  10
#define STEPS         26

static struct line {
    d2_menu_entry *entry;
    const wchar_t *text;
    BYTE font;
    signed char size;                      /* a slider's kind in text_size.c, else -1 */
} lines[] = {
    { &options[OUR_LINE], L"ADDON OPTIONS", 3, -1 },
    { &addons[0], L"ADDON OPTIONS", 3, -1 },
    { &addons[1], L"FONT SETTINGS", 2, -1 },
    { &addons[2], L"TOOLTIP SETTINGS", 2, -1 },
    { &addons[3], L"PREVIOUS MENU", 2, -1 },
    { &fonts[0], L"FONT SETTINGS", 3, -1 },
    { &fonts[1], L"DROPS", 2, 0 },
    { &fonts[2], L"TOOLTIPS", 2, 1 },
    { &fonts[3], L"DIALOGS", 2, 2 },
    { &fonts[4], L"PREVIOUS MENU", 2, -1 },
    { &tooltips[0], L"TOOLTIP SETTINGS", 3, -1 },
    { &tooltips[1], L"SPLIT TOOLTIPS", 2, -1 },
    { &tooltips[2], L"PREVIOUS MENU", 2, -1 },
};

static void open_menu(d2_menu *menu, d2_menu_entry *entries)
{
    /* Through Options, for whatever else PD2 does on the way from one menu to another. */
    pd2_switch(0, PD2_MENU_OPTIONS);
    /* A slider with no picture is drawn wider and without a label. Nothing draws this one. */
    for (DWORD i = 0; i < menu->entry_count; i++) entries[i].graphic = options[OUR_LINE].graphic;
    *D2CLIENT_VAR(d2_menu *, OFF_D2CLIENT_MENU) = menu;
    *D2CLIENT_VAR(d2_menu_entry *, OFF_D2CLIENT_MENUENTRIES) = entries;
    *D2CLIENT_VAR(int, OFF_D2CLIENT_SELECTEDMENU) = 1;       /* the first line under the title */
    *(int *)PD2MOD_PTR(PD2_ESCAPE_LINE) = (int)menu->entry_count - 1;
}

static BOOL __fastcall open_options(d2_menu_entry *entry, void *msg)
{
    (void)entry; (void)msg;
    pd2_switch(0, PD2_MENU_OPTIONS);
    return TRUE;
}

static BOOL __fastcall open_addons(d2_menu_entry *entry, void *msg)
{
    (void)entry; (void)msg;
    open_menu(&addons_menu, addons);
    return TRUE;
}

static BOOL __fastcall open_fonts(d2_menu_entry *entry, void *msg)
{
    (void)entry; (void)msg;
    for (int i = 0; i < COUNT(lines); i++) {
        if (lines[i].size < 0) continue;
        int at = (text_size_get(lines[i].size) - FIRST_PERCENT + STEP_PERCENT / 2) / STEP_PERCENT;
        lines[i].entry->current_value = (DWORD)(at < 0 ? 0 : at >= STEPS ? STEPS - 1 : at);
    }
    open_menu(&fonts_menu, fonts);
    return TRUE;
}

static BOOL __fastcall open_tooltips(d2_menu_entry *entry, void *msg)
{
    (void)entry; (void)msg;
    tooltips[1].current_value = text_columns_get() ? 1 : 0;
    open_menu(&tooltips_menu, tooltips);
    return TRUE;
}

/* D2Client calls this when the slider has moved, on every step of a drag. */
static BOOL __fastcall slider_moved(d2_menu_entry *entry, void *msg)
{
    (void)msg;
    for (int i = 0; i < COUNT(lines); i++)
        if (lines[i].entry == entry && lines[i].size >= 0)
            text_size_set(lines[i].size, FIRST_PERCENT + STEP_PERCENT * (int)entry->current_value);
    return TRUE;
}

static BOOL __fastcall columns_switched(d2_menu_entry *entry, void *msg)
{
    (void)msg;
    text_columns_set(entry->current_value != 0);
    return TRUE;
}

static void make(d2_menu_entry *entry, int type, press_fn press)
{
    memset(entry, 0, sizeof *entry);
    entry->menu_type = (DWORD)type;
    entry->on_press = press;
    if (type == SLIDER) entry->max_value = STEPS;
    if (type == SWITCH) entry->max_value = 2;
}

/* --- Drawing ------------------------------------------------------------------------------------ */

/* The line D2Client is drawing: it has just put the line's top into y_offset, and asks for the label
   text_height below that. NULL when it is not one of ours. */
static const struct line *line_at(int y)
{
    const d2_menu *menu = *D2CLIENT_VAR(d2_menu *, OFF_D2CLIENT_MENU);
    const d2_menu_entry *entries = *D2CLIENT_VAR(d2_menu_entry *, OFF_D2CLIENT_MENUENTRIES);
    if (!menu || (entries != options && entries != addons && entries != fonts && entries != tooltips)) return NULL;
    for (int i = 0; i < COUNT(lines); i++) {
        const d2_menu_entry *e = lines[i].entry;
        if (e >= entries && e < entries + menu->entry_count && (int)(e->y_offset + menu->text_height) == y)
            return &lines[i];
    }
    return NULL;
}

static void __fastcall draw_centred(void *picture, int x, int y, DWORD align, DWORD look, DWORD last)
{
    const struct line *l = line_at(y);
    if (!l) { real_draw_centred(picture, x, y, align, look, last); return; }
    DWORD font = set_font(l->font);
    draw_text(l->text, x - (int)text_width(l->text) / 2, y, 0, 0);
    set_font(font);
}

static void __fastcall draw_slider(void *picture, int x, int y, DWORD align, DWORD look, DWORD last)
{
    const struct line *l = line_at(y);
    if (!l) { real_draw_slider(picture, x, y, align, look, last); return; }
    wchar_t value[16];
    _snwprintf(value, 16, L"%d%%", FIRST_PERCENT + STEP_PERCENT * (int)l->entry->current_value);
    value[15] = 0;
    DWORD font = set_font(l->font);
    draw_text(l->text, x, y, 0, 0);
    draw_text(value, x + SLIDER_VALUE_X, y, 0, 0);
    set_font(font);
}

static void __fastcall draw_switch(void *picture, int x, int y, DWORD align, DWORD look, DWORD last)
{
    const struct line *l = line_at(y);
    if (!l) { real_draw_switch(picture, x, y, align, look, last); return; }
    DWORD font = set_font(l->font);
    draw_text(l->text, x, y, 0, 0);
    set_font(font);
}

static void __fastcall draw_state(void *picture, int x, int y, DWORD align, DWORD look, DWORD last)
{
    const struct line *l = line_at(y);
    if (!l) { real_draw_state(picture, x, y, align, look, last); return; }
    const wchar_t *state = l->entry->current_value ? L"ON" : L"OFF";
    DWORD font = set_font(l->font);
    draw_text(state, x - (int)text_width(state), y, 0, 0);
    set_font(font);
}

/* --- Installing --------------------------------------------------------------------------------- */

static BOOL write_pointer(BYTE *at, const void *value)
{
    DWORD was;
    if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
    memcpy(at, &value, 4);
    VirtualProtect(at, 4, was, &was);
    FlushInstructionCache(GetCurrentProcess(), at, 4);
    return TRUE;
}

/* From bootstrap, once, after menu_install: before PD2 loads the labels, as there. Everything is
   checked before anything is written. */
void addon_menu_install(void)
{
    if (!d2.pd2mod || !d2.d2client) return;
    BYTE *pd2 = PD2MOD_PTR(0), *client = (BYTE *)d2.d2client;
    const d2_menu *menu = (const d2_menu *)(pd2 + PD2_OPT_MENU);
    const d2_menu_entry *source = (const d2_menu_entry *)(pd2 + PD2_OPT_ENTRIES);

    static const BYTE switch_start[] = { 0x55, 0x8B, 0xEC, 0x53, 0x56, 0x57, 0xE8 };
    BOOL ok = menu->entry_count == PD2_OPT_COUNT && !strcmp(source[4].cell_file, "PD2Options")
              && !strcmp(source[5].cell_file, "Previous") && !memcmp(pd2 + PD2_SWITCH, switch_start, sizeof switch_start)
              && *(DWORD *)(pd2 + 0x2C3BF3) == (DWORD)(UINT_PTR)(pd2 + PD2_ESCAPE_LINE);
    for (int i = 0; i < COUNT(menu_sites); i++) ok = ok && *(const void **)(pd2 + menu_sites[i]) == (const void *)menu;
    for (int i = 0; i < COUNT(entry_sites); i++) ok = ok && *(const void **)(pd2 + entry_sites[i]) == (const void *)source;
    if (!ok) {
        log_line("addon menu: ProjectDiablo.dll's Options menu is not as read -- no ADDON OPTIONS line");
        return;
    }
    if (source[0].graphic) {
        log_line("addon menu: PD2 has loaded its Options menu already -- no ADDON OPTIONS line this time");
        return;
    }

    HMODULE win = GetModuleHandleA("D2Win.dll");
    set_font = (set_font_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10184));
    draw_text = (draw_text_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10150));
    text_width = (text_width_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10028));
    pd2_switch = (switch_fn)(void *)(pd2 + PD2_SWITCH);
    real_draw_centred = (draw_label_fn)text_call_to_d2win(client + D2C_DRAW_CENTRED, 10138);
    real_draw_slider = (draw_label_fn)text_call_to_d2win(client + D2C_DRAW_SLIDER, 10138);
    real_draw_switch = (draw_label_fn)text_call_to_d2win(client + D2C_DRAW_SWITCH, 10138);
    real_draw_state = (draw_label_fn)text_call_to_d2win(client + D2C_DRAW_STATE, 10138);
    if (!real_draw_switch || !real_draw_state || !set_font || !draw_text || !text_width || !real_draw_centred || !real_draw_slider) {
        log_line("addon menu: D2Client's menu drawing is not as read -- no ADDON OPTIONS line");
        return;
    }

    options_menu = *menu;
    options_menu.entry_count = PD2_OPT_COUNT + 1;
    memcpy(options, source, sizeof(d2_menu_entry) * OUR_LINE);
    options[OUR_LINE] = source[4];         /* with PD2 Options' picture, which is loaded but not drawn */
    options[OUR_LINE].enable_check = NULL;
    options[OUR_LINE].on_press = open_addons;
    options[OUR_LINE + 1] = source[5];
    make(&addons[0], TITLE, NULL);
    make(&addons[1], LINE, open_fonts);
    make(&addons[2], LINE, open_tooltips);
    make(&addons[3], LINE, open_options);
    make(&fonts[0], TITLE, NULL);
    make(&fonts[1], SLIDER, slider_moved);
    make(&fonts[2], SLIDER, slider_moved);
    make(&fonts[3], SLIDER, slider_moved);
    make(&fonts[4], LINE, open_addons);
    make(&tooltips[0], TITLE, NULL);
    make(&tooltips[1], SWITCH, columns_switched);
    make(&tooltips[2], LINE, open_addons);

    /* The drawing first: with it alone in place nothing looks different. */
    ok = text_point_call(client + D2C_DRAW_CENTRED, (void *)draw_centred)
         && text_point_call(client + D2C_DRAW_SLIDER, (void *)draw_slider)
         && text_point_call(client + D2C_DRAW_SWITCH, (void *)draw_switch)
         && text_point_call(client + D2C_DRAW_STATE, (void *)draw_state);
    for (int i = 0; ok && i < COUNT(menu_sites); i++) ok = write_pointer(pd2 + menu_sites[i], &options_menu);
    for (int i = 0; ok && i < COUNT(entry_sites); i++) ok = write_pointer(pd2 + entry_sites[i], options);
    if (!ok) {
        for (int i = 0; i < COUNT(menu_sites); i++) write_pointer(pd2 + menu_sites[i], menu);
        for (int i = 0; i < COUNT(entry_sites); i++) write_pointer(pd2 + entry_sites[i], source);
        log_line("addon menu: VirtualProtect failed (%lu) -- no ADDON OPTIONS line", GetLastError());
        return;
    }
    log_line("addon menu: ADDON OPTIONS is in the Options menu, after PD2 Options");
}
