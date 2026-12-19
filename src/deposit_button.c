#include <windows.h>
#include <xinput.h>
#include <stdio.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* PD2's "deposit" button, wherever the inventory is open (user, 2026-11-26: "the button shows only
 * at the stash — just show it always").
 *
 * What the button is, read out of ProjectDiablo.dll (season 14):
 *
 *   * It sends client packet 0x5C, PD2's command packet: 13 bytes, [0x5C][DWORD 6][8 zeros]
 *     (+0x2A9A30 on a click, +0x2BCB14 from its hotkey), at most once in 600 ms, and plays
 *     sound 4 through +0x2C7100.
 *   * The server's handler for 0x5C (+0x396F90) does, for command 6: each item in the inventory
 *     grid that is a material with a slot in the material tab goes into it, by the same routine
 *     (+0x3963D0) a ctrl-click uses; then the gold carried goes into the stash, up to 25,000,000.
 *     It asks only that nothing is on the cursor, and that the game was not started with -plugy
 *     (+0x5B1C44). It does not ask for the stash to be open.
 *   * The button itself is drawn by PD2's stash panel code (+0x2A7290, from +0x2EE36D), which is
 *     why it shows only there — but where it sits is the inventory panel's bottom right:
 *     DATA\GLOBAL\ui\PANEL\compendium_btn, frame 8 (9 while held), with its bottom-left at
 *     (screen width - D2Client+0x11B9A0 - 0x84, screen height + D2Client+0x11B9A4 - 0x15). The
 *     mouse is over it inside the 24x20 box +0x2A6C60 tests.
 *
 * So the same picture is drawn at the same place while the inventory is open and the stash is not
 * (with the stash open PD2 draws its own), and a click on it sends the same packet. PD2's pad
 * clicks go straight to PD2's own handlers and never reach the window, so in pad mode A over the
 * button is caught from the pad's state instead. PD2's hotkey for the button deposits wherever the
 * button shows, too (see on_hotkey), and the button is drawn with PD2's panels (see on_panels). */

#define D2C_SCREEN_W   0xDBC48
#define D2C_SCREEN_H   0xDBC4C
#define D2C_PANEL_DX   0x11B9A0
#define D2C_PANEL_DY   0x11B9A4
#define D2C_MOUSE_X    0x11B828
#define D2C_MOUSE_Y    0x11B824
#define D2C_UI_VARS    0xFAD80
#define UI_INVENTORY   0x01
#define UI_CHAT        0x05
#define UI_STASH       0x19

#define PD2_PLAY_SOUND 0x2C7100   /* __stdcall(sound, 0, 0, 0, 0) */
#define PD2_STRING     0x37F420   /* __fastcall(key) -> its text; a jmp to +0x323B40 */
#define PD2_PLUGY      0x5B1C44   /* set when the command line has -plugy */
#define SOUND_BUTTON   4
#define COOLDOWN_MS    600

typedef void (__fastcall *draw_text_fn)(const wchar_t *text, int x, int y, DWORD colour, DWORD unused);
typedef DWORD (__fastcall *set_font_fn)(DWORD font);
typedef DWORD (__fastcall *text_size_fn)(const wchar_t *text, DWORD *width, DWORD *file);
typedef void (__stdcall *rect_fn)(int x1, int y1, int x2, int y2, DWORD colour, DWORD blend);
typedef HWND (__stdcall *get_hwnd_fn)(void);
typedef void *(__fastcall *load_cells_fn)(const char *path, int type);
typedef void (__stdcall *draw_cell_fn)(void *context, int x, int y, int light, int trans, int colour);
typedef void (__stdcall *send_fn)(DWORD len, DWORD flags, const BYTE *pkt);
typedef void (__stdcall *pd2_sound_fn)(int sound, int a, int b, int c, int d);
typedef const wchar_t *(__fastcall *pd2_string_fn)(const char *key);

static draw_text_fn draw_text;
static set_font_fn set_font;
static text_size_fn text_size;
static rect_fn rect;
static get_hwnd_fn get_hwnd;
static load_cells_fn load_cells;
static draw_cell_fn draw_cell;
static send_fn send_packet;
static pd2_sound_fn pd2_sound;
static pd2_string_fn pd2_string;
static BYTE *pd2;

static void *cells;
static volatile LONG pending;     /* a press to act on, from the window or the pad */
static BOOL held, pad_held;       /* a press on the button not yet released */
static DWORD last_sent;
static WNDPROC next_proc;

#define VAR(type, off) (*(type *)((BYTE *)d2.d2client + (off)))

static BOOL cells_ok(void *c)
{
    if (!c || IsBadReadPtr(c, 0x1C)) return FALSE;
    BYTE *cell = *(BYTE **)((BYTE *)c + 0x18);
    if (!cell || IsBadReadPtr(cell, 0x0C)) return FALSE;
    DWORD w = *(DWORD *)(cell + 4), h = *(DWORD *)(cell + 8);
    return w >= 1 && w <= 256 && h >= 1 && h <= 256;
}

/* Shown: in a game, inventory open, stash closed, chat not being typed, not a -plugy game. */
static BOOL shown(void)
{
    if (!d2.d2client || !send_packet || !draw_cell) return FALSE;
    if (pd2 && pd2[PD2_PLUGY]) return FALSE;
    const DWORD *ui = &VAR(DWORD, D2C_UI_VARS);
    return ui[UI_INVENTORY] && !ui[UI_STASH] && !ui[UI_CHAT];
}

static void box(int *left, int *bottom)
{
    int sw = VAR(int, D2C_SCREEN_W), sh = VAR(int, D2C_SCREEN_H);
    *left = sw - VAR(int, D2C_PANEL_DX) - 0x7F;
    *bottom = sh + VAR(int, D2C_PANEL_DY) - 0x1A;
}

static BOOL over(void)
{
    int left, bottom, mx = VAR(int, D2C_MOUSE_X), my = VAR(int, D2C_MOUSE_Y);
    box(&left, &bottom);
    return left < mx && mx < left + 0x18 && bottom - 0x14 < my && my < bottom;
}

BOOL deposit_button_shown(void) { return shown(); }

/* The cursor, again, over the button: D2GL puts the game's own cursor under a picture drawn in
   the same frame, however early (see item_menu.c). calls.c hands over the cursor's own call. */
void deposit_button_cursor_again(void *context, int x, int y)
{
    if (context && draw_cell && shown() && over()) draw_cell(context, x, y, -1, 5, 4);
}

/* --- Pressing it ------------------------------------------------------------------------------ */

static LRESULT CALLBACK button_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_LBUTTONDOWN && shown() && over()) {
        held = TRUE;
        return 0;
    }
    if (msg == WM_LBUTTONUP && held) {
        held = FALSE;
        if (shown() && over()) InterlockedExchange(&pending, 1);
        return 0;
    }
    return CallWindowProcA(next_proc, window, msg, wp, lp);
}

/* From focus_input.c's XInput hook: A over the button presses it, and the game does not see that
   A. Returns TRUE when it took the A. */
BOOL deposit_button_pad(XINPUT_STATE *state)
{
    BOOL a = (state->Gamepad.wButtons & XINPUT_GAMEPAD_A) != 0;
    if (!a) { pad_held = FALSE; return FALSE; }
    if (!pad_held) {
        if (!shown() || !over()) return FALSE;
        pad_held = TRUE;
        InterlockedExchange(&pending, 1);
    }
    state->Gamepad.wButtons &= (WORD)~XINPUT_GAMEPAD_A;
    return TRUE;
}

/* PD2's hotkey for it (B, as the user has it bound): +0x2BCAE0, reached through PD2's hotkey
 * table — its entry at +0x46BD8C holds it twice (key down, key repeat) and a flag — and, for the
 * pad, from +0x29A633. With the stash open it sends command 6; with the stash closed the same key
 * does something else — with an NPC's dialogue open it sends packet 0x57 for that NPC, whose server
 * side (+0x396E90) wants the player interacting with it. So the table's entry is pointed here, and
 * the key deposits while the button is shown and no NPC's dialogue or shop is open (nor whatever
 * PD2 keeps at +0x4BD778, which stops its own deposit); anything else goes to PD2 as before. The
 * binding stays PD2's. */
#define PD2_HOTKEY       0x2BCAE0
#define PD2_HOTKEY_ENTRY 0x46BD8C
#define PD2_HOTKEY_BUSY  0x4BD778
#define UI_NPC_MENU      0x08
#define UI_NPC_SHOP      0x0C
typedef void (__cdecl *hotkey_fn)(void);
static hotkey_fn pd2_hotkey;

static void __cdecl on_hotkey(void)
{
    const DWORD *ui = &VAR(DWORD, D2C_UI_VARS);
    if (shown() && !ui[UI_NPC_MENU] && !ui[UI_NPC_SHOP] && !*(DWORD *)(pd2 + PD2_HOTKEY_BUSY)) {
        InterlockedExchange(&pending, 1);
        return;
    }
    pd2_hotkey();
}

static void hook_hotkey(void)
{
    static const BYTE HOTKEY_OPENS[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x1C, 0x53, 0x56, 0x57, 0x6A, 0x19, 0xE8 };
    DWORD *entry = (DWORD *)(pd2 + PD2_HOTKEY_ENTRY);
    DWORD fn = (DWORD)(UINT_PTR)(pd2 + PD2_HOTKEY);
    if (entry[0] != fn || entry[1] != fn || entry[2] != 1
        || memcmp(pd2 + PD2_HOTKEY, HOTKEY_OPENS, sizeof HOTKEY_OPENS) != 0) {
        log_line("deposit button: PD2's hotkey table is not the one read -- the key works at the stash only");
        return;
    }
    DWORD was;
    if (!VirtualProtect(entry, 8, PAGE_READWRITE, &was)) return;
    pd2_hotkey = (hotkey_fn)(void *)(pd2 + PD2_HOTKEY);
    InterlockedExchange((LONG *)&entry[0], (LONG)(UINT_PTR)on_hotkey);
    InterlockedExchange((LONG *)&entry[1], (LONG)(UINT_PTR)on_hotkey);
    VirtualProtect(entry, 8, was, &was);
    log_line("deposit button: PD2's hotkey deposits wherever the inventory is open");
}

/* --- Drawing it, with PD2's panels ------------------------------------------------------------
 *
 * Drawn at the frame's end, the button lay over the item tooltips (2026-11-26). PD2's own is drawn
 * with its panels: +0x2EDD50, __stdcall(1), which PD2 puts into D2Client's interface drawing as a
 * call at D2Client+0x9A6CE (and calls itself from +0x2B8C1D) — before the tooltips. Both calls are
 * pointed at on_panels, which draws PD2's panels and then the button. Until that is in place the
 * button is drawn at the frame's end, as before. */
#define D2C_PANELS_CALL  0x9A6CE
#define PD2_PANELS       0x2EDD50
#define PD2_PANELS_CALL  0x2B8C1D
typedef void (__stdcall *panels_fn)(DWORD);
static panels_fn pd2_panels;
static BOOL panels_hooked;

/* glide_guard.c. The button's picture is loaded once and kept, and it kept its slots in
   D2Glide's texture cache too, which is built anew on every leave and join: frame 8 was caught
   naming a free slot 2.6 seconds after a Quick Restart (2026-12-12 10:39:27). That is how the
   cache's books break, and the game halts with 6f8574ae (docs/glide-cache.md). So when the cache
   is new, the picture forgets its slots before it is drawn. */
BOOL glide_cache_rebuilt(LONG *seen);
int glide_forget(void *cell_file);
static LONG cache_seen;

static void draw_button(void)
{
    if (!shown()) return;
    if (glide_cache_rebuilt(&cache_seen) && cells_ok(cells))
        log_line("deposit button: the renderer's cache is new -- %d frame(s) forgot their slots",
                 glide_forget(cells));
    if (!cells_ok(cells)) {
        cells = load_cells ? load_cells("DATA\\GLOBAL\\ui\\PANEL\\compendium_btn", 0) : NULL;
        if (!cells_ok(cells)) {
            static int told;
            if (told++ < 3) log_line("deposit button: no picture (%p)", cells);
            cells = NULL;
            return;
        }
    }
    int sw = VAR(int, D2C_SCREEN_W), sh = VAR(int, D2C_SCREEN_H);
    int x = sw - VAR(int, D2C_PANEL_DX) - 0x84, y = sh + VAR(int, D2C_PANEL_DY) - 0x15;
    DWORD context[64];
    memset(context, 0, sizeof context);
    context[0] = (held || pad_held) ? 9 : 8;          /* the frame, as PD2 picks it */
    context[0x34 / 4] = (DWORD)(UINT_PTR)cells;
    draw_cell(context, x, y, -1, 5, 0);

    /* PD2's own words for it, above the button. */
    if (over() && draw_text && set_font && text_size && rect) {
        const wchar_t *text = pd2_string ? pd2_string("CompendiumDeposit") : NULL;
        if (!text || IsBadReadPtr(text, 2) || !text[0]) text = L"Deposit materials and gold";
        DWORD old = set_font(0), w = 0, file = 0;
        text_size(text, &w, &file);
        int left, bottom;
        box(&left, &bottom);
        int tx = left + 12 - (int)w / 2, ty = bottom - 0x14 - 24;
        if (tx + (int)w + 6 > sw) tx = sw - (int)w - 6;
        if (tx < 4) tx = 4;
        rect(tx - 4, ty, tx + (int)w + 4, ty + 20, 0, 1);
        rect(tx - 4, ty, tx + (int)w + 4, ty + 20, 0, 1);
        draw_text(text, tx, ty + 16, 0, 0);
        set_font(old);
    }
}

static void __stdcall on_panels(DWORD a)
{
    pd2_panels(a);
    draw_button();
}

/* A call rel32 at `site` to PD2's panels, pointed at on_panels. */
static BOOL redirect(BYTE *site)
{
    if (site[0] != 0xE8 || site + 5 + *(LONG *)(site + 1) != pd2 + PD2_PANELS) return FALSE;
    DWORD was;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
    LONG rel = (LONG)((BYTE *)(void *)on_panels - (site + 5));
    memcpy(site + 1, &rel, 4);
    VirtualProtect(site, 5, was, &was);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return TRUE;
}

static void hook_panels(void)
{
    static int tries;
    static const BYTE PANELS_OPENS[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8, 0x81, 0xEC, 0xBC, 0x03, 0x00, 0x00 };
    if (panels_hooked || tries > 600) return;
    tries++;
    if (memcmp(pd2 + PD2_PANELS, PANELS_OPENS, sizeof PANELS_OPENS) != 0) {
        log_line("deposit button: PD2's panels are not the ones read -- drawn at the frame's end");
        tries = 601;
        return;
    }
    pd2_panels = (panels_fn)(void *)(pd2 + PD2_PANELS);
    /* D2Client's call is PD2's patch, made when PD2 starts: looked for each frame until it is. */
    if (!redirect((BYTE *)d2.d2client + D2C_PANELS_CALL)) {
        if (tries == 600) log_line("deposit button: no PD2 panels call in D2Client -- drawn at the frame's end");
        return;
    }
    redirect(pd2 + PD2_PANELS_CALL);
    panels_hooked = TRUE;
    log_line("deposit button: drawn with PD2's panels, under the tooltips");
}

/* On the game's own thread, once a frame (calls.c): the hooks, the press, and — until PD2's panels
   are hooked — the picture. */
void deposit_button_frame(void)
{
    if (!next_proc && get_hwnd) {
        static BOOL tried;
        HWND window = tried ? NULL : get_hwnd();
        if (window) {
            tried = TRUE;
            next_proc = (WNDPROC)SetWindowLongPtrA(window, GWLP_WNDPROC, (LONG_PTR)button_proc);
            log_line("deposit button: %s", next_proc ? "on, wherever the inventory is open" : "NOT hooked");
        }
    }
    hook_panels();

    if (InterlockedExchange(&pending, 0) && shown()) {
        DWORD now = GetTickCount();
        if (now - last_sent >= COOLDOWN_MS) {
            last_sent = now;
            BYTE p[13] = { 0x5C, 6 };
            send_packet(sizeof p, 1, p);
            if (pd2_sound) pd2_sound(SOUND_BUTTON, 0, 0, 0, 0);
            log_line("deposit button: materials and gold to the stash (packet 0x5C, command 6)");
        }
    }
    if (!panels_hooked) draw_button();
}

/* --- Installing ------------------------------------------------------------------------------- */

BOOL deposit_button_install(void)
{
    HMODULE win = GetModuleHandleA("D2Win.dll");
    HMODULE gfx = GetModuleHandleA("D2gfx.dll");
    HMODULE net = GetModuleHandleA("D2Net.dll");
    HMODULE mod = GetModuleHandleA("ProjectDiablo.dll");
    if (!gfx) gfx = GetModuleHandleA("D2Gfx.dll");
    if (!win || !gfx || !net || !mod || !d2.d2client) return FALSE;
    pd2 = (BYTE *)mod;
    draw_text = (draw_text_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10150));
    set_font = (set_font_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10184));
    text_size = (text_size_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10177));
    load_cells = (load_cells_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10111));
    rect = (rect_fn)(void *)GetProcAddress(gfx, MAKEINTRESOURCEA(10014));
    get_hwnd = (get_hwnd_fn)(void *)GetProcAddress(gfx, MAKEINTRESOURCEA(10048));
    draw_cell = (draw_cell_fn)(void *)GetProcAddress(gfx, MAKEINTRESOURCEA(10019));

    /* The packet's handler is checked too: a PD2 that has moved it may have changed what command
       6 means, and then the button stays away. */
    static const BYTE HANDLER_OPENS[] = { 0x55, 0x8B, 0xEC, 0x51, 0x57, 0x8B, 0xFA, 0x89, 0x4D, 0xFC };
    static const BYTE SOUND_OPENS[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x18, 0xA1, 0xE8, 0x8C, 0x5D, 0x10 };
    if (memcmp(pd2 + 0x396F90, HANDLER_OPENS, sizeof HANDLER_OPENS) != 0) {
        log_line("deposit button: ProjectDiablo.dll is not the build this was read from -- off");
        return TRUE;
    }
    if (memcmp(pd2 + PD2_PLAY_SOUND, SOUND_OPENS, sizeof SOUND_OPENS) == 0)
        pd2_sound = (pd2_sound_fn)(void *)(pd2 + PD2_PLAY_SOUND);
    BYTE *s = pd2 + PD2_STRING;
    if (s[0] == 0xE9 && s + 5 + *(LONG *)(s + 1) == pd2 + 0x323B40)
        pd2_string = (pd2_string_fn)(void *)s;
    send_packet = (send_fn)(void *)GetProcAddress(net, MAKEINTRESOURCEA(10024));
    if (send_packet) hook_hotkey();
    log_line("deposit button: %s%s%s", send_packet && draw_cell && load_cells ? "ready" : "MISSING a D2 export",
             pd2_sound ? "" : " (silent)", pd2_string ? "" : " (own tooltip)");
    return TRUE;
}
