#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* The in-game picture fitted to the screen's shape: see docs/aspect.md.
 *
 * PD2's build of SGD2FreeRes plays at 1068x600 whatever SGD2FreeResolution.json says. Its list of
 * in-game resolutions is not read from the config: it is a static vector of one entry, built in
 * code from two immediates the first time it is asked for (+0x489E height, +0x48A7 width). Every
 * lookup reads a copy of that vector (+0x42FEC), refilled from it (+0x42F88) whenever the game
 * type changes. On a 4:3 screen the 16:9 picture is letterboxed: on an iPad at 2048x1536, 192
 * pixels of black above and below.
 *
 * This keeps the width at 1068 and sets the height from the shape of the monitor the game is on:
 * 1068 * height / width, rounded down to even, at least 600. 16:9 stays 1068x600; 4:3 is 1068x800.
 * The height goes into the immediate (for a list not built yet) and into both vectors (for one
 * that is). SGD2FreeRes reads the list again on each switch to the in-game resolution, where it
 * hands the size to D2GL (_setCustomScreenSize) and to D2Glide, so a change made in the menus
 * takes effect on the next game. It is only ever made outside a game: in one, SGD2FreeRes keeps
 * placing the screen's frame from the same list, and that has to match the screen being drawn.
 *
 * aspect.cfg beside the DLL can pin it: `height = 600` is PD2's own picture, `height = 800` is
 * 1068x800 on any screen, `height = auto` (or no file) follows the screen. When the picture is
 * taller than 600, the client also loads a second ring of rooms so the floor reaches the corners
 * (edge_rooms.c); `rooms = normal` turns that off. */

#define FR_MODULE          "SGD2FreeRes.dll"
#define FR_HEIGHT_MOV      0x489E   /* mov dword ptr [ebp-0x20], 600   C7 45 E0 imm32 */
#define FR_WIDTH_MOV       0x48A7   /* mov dword ptr [ebp-0x1C], 1068  C7 45 E4 imm32 */
#define FR_USED_LOAD       0x475E   /* mov ecx, offset used-list       B9 abs32 */
#define FR_LIST_READ       0x4768   /* mov edx, [list.begin]           8B 15 abs32 */
#define FR_LIST            0x42F88  /* std::vector<Resolution> {begin, end, capacity}: the forced list */
#define FR_USED            0x42FEC  /* the copy of it that GetIngameResolutionFromId reads */

/* A Resolution is MSVC's std::tuple<int, int>, which stores its elements last first: the height
   at +0, the width at +4. */
#define RES_HEIGHT 0
#define RES_WIDTH  1

#define OFF_GETPLAYERUNIT  0xA4D60  /* BH. void *__stdcall(void), NULL outside a game */

#define GAME_WIDTH   1068
#define BUILT_HEIGHT 600
#define MIN_HEIGHT   600
#define MAX_HEIGHT   900
#define CHECK_MS     500

typedef void *(__stdcall *get_player_unit_fn)(void);

static enum { WAITING, READY, OFF } state = WAITING;
static BYTE *fr;
static int applied = BUILT_HEIGHT;
static int last_screen_w, last_screen_h;

static BOOL install(void)
{
    HMODULE module = GetModuleHandleA(FR_MODULE);
    if (!module) return FALSE;
    BYTE *base = (BYTE *)module;

    static const BYTE height_mov[] = { 0xC7, 0x45, 0xE0, 0x58, 0x02, 0x00, 0x00 };
    static const BYTE width_mov[] = { 0xC7, 0x45, 0xE4, 0x2C, 0x04, 0x00, 0x00 };
    BOOL ok = memcmp(base + FR_HEIGHT_MOV, height_mov, sizeof height_mov) == 0
              && memcmp(base + FR_WIDTH_MOV, width_mov, sizeof width_mov) == 0
              && base[FR_USED_LOAD] == 0xB9
              && *(DWORD *)(base + FR_USED_LOAD + 1) == (DWORD)(UINT_PTR)(base + FR_USED)
              && base[FR_LIST_READ] == 0x8B && base[FR_LIST_READ + 1] == 0x15
              && *(DWORD *)(base + FR_LIST_READ + 2) == (DWORD)(UINT_PTR)(base + FR_LIST);
    if (!ok) {
        log_line("aspect: %s at %p is not the build this was read from -- the picture stays 1068x600",
                 FR_MODULE, (void *)base);
        state = OFF;
        return FALSE;
    }
    fr = base;
    state = READY;
    log_line("aspect: %s at %p, its forced 1068x600 found", FR_MODULE, (void *)base);
    return TRUE;
}

/* aspect.cfg. `height` is 0 for auto, else the height asked for; `rooms_normal` is set by
   `rooms = normal`, which keeps D2's own reach for the floor (see edge_rooms.c). For ui_zoom.c:
   `panels` is 1 for `panels = stretch` and 2 for `panels = census`, else 0; `panel_scale` (1.2 by
   default) in hundredths; `panel_shots = on` for a screenshot of each new set of open panels.
   For hd_items.c: `hd_items` is 1 for `hd_items = on`, 2 for `hd_items = dump`, else 0, plus 4 for
   `hd_items_translucent = off`, 8 for `hd_items_covers = off`, 16 for `hd_items_shots = off` and 32 for
   `hd_items_gamma = off`.
   Re-read on every check made in the menus, so an edit takes effect on the next game. */
static void read_config(int *height, BOOL *rooms_normal, int *panels, int *panel_scale, BOOL *panel_shots,
                        int *hd_items)
{
    *height = 0;
    *rooms_normal = FALSE;
    *panels = 0;
    *panel_scale = 120;
    *panel_shots = FALSE;
    *hd_items = 0;
    char path[MAX_PATH];
    _snprintf(path, sizeof path, "%saspect.cfg", log_dir());
    path[sizeof path - 1] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char key[32], value[32];
        if (line[0] == '#' || line[0] == ';') continue;
        if (sscanf(line, " %31[a-z_] = %31s", key, value) != 2) continue;
        if (!strcmp(key, "height")) *height = strcmp(value, "auto") ? (int)strtol(value, NULL, 10) : 0;
        else if (!strcmp(key, "rooms")) *rooms_normal = !strcmp(value, "normal");
        else if (!strcmp(key, "panels"))
            *panels = !strcmp(value, "stretch") || !strcmp(value, "zoom") ? 1 : !strcmp(value, "census") ? 2 : 0;
        else if (!strcmp(key, "panel_scale")) *panel_scale = (int)(strtod(value, NULL) * 100.0 + 0.5);
        else if (!strcmp(key, "panel_shots")) *panel_shots = !strcmp(value, "on");
        else if (!strcmp(key, "hd_items"))
            *hd_items = (*hd_items & ~3) | (!strcmp(value, "on") ? 1 : !strcmp(value, "dump") ? 2 : 0);
        else if (!strcmp(key, "hd_items_translucent") && !strcmp(value, "off")) *hd_items |= 4;
        else if (!strcmp(key, "hd_items_covers") && !strcmp(value, "off")) *hd_items |= 8;
        else if (!strcmp(key, "hd_items_shots") && !strcmp(value, "off")) *hd_items |= 16;
        else if (!strcmp(key, "hd_items_gamma") && !strcmp(value, "off")) *hd_items |= 32;
    }
    fclose(f);
    if (*height && (*height < MIN_HEIGHT || *height > MAX_HEIGHT)) *height = 0;
}

static BOOL CALLBACK find_game_window(HWND wnd, LPARAM out)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(wnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(wnd) || GetWindow(wnd, GW_OWNER)) return TRUE;
    *(HWND *)out = wnd;
    return FALSE;
}

/* The monitor the game's window is on; the primary one before there is a window. */
static BOOL screen_size(int *width, int *height)
{
    HWND wnd = NULL;
    EnumWindows(find_game_window, (LPARAM)&wnd);
    POINT origin = { 0, 0 };
    HMONITOR monitor = wnd ? MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY)
                           : MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info;
    info.cbSize = sizeof info;
    if (!monitor || !GetMonitorInfoA(monitor, &info)) return FALSE;
    *width = info.rcMonitor.right - info.rcMonitor.left;
    *height = info.rcMonitor.bottom - info.rcMonitor.top;
    return *width > 0 && *height > 0;
}

static int height_for(int screen_w, int screen_h)
{
    int height = (int)((long long)GAME_WIDTH * screen_h / screen_w) & ~1;
    if (height < MIN_HEIGHT) height = MIN_HEIGHT;
    if (height > MAX_HEIGHT) height = MAX_HEIGHT;
    return height;
}

/* The entries of one of the two vectors, or -1 if it does not look like one. */
static int set_in_list(DWORD rva, int height)
{
    int **vector = (int **)(fr + rva);
    int *entry = vector[0], *end = vector[1];
    if (!entry) return 0;                              /* not built yet: the immediate covers it */
    if (end < entry || end - entry > 32 || (end - entry) % 2) return -1;
    int set = 0;
    for (; entry < end; entry += 2) {
        if (entry[RES_WIDTH] != GAME_WIDTH) continue;
        entry[RES_HEIGHT] = height;
        set++;
    }
    return set;
}

static BOOL apply(int height)
{
    BYTE *operand = fr + FR_HEIGHT_MOV + 3;
    DWORD previous;
    if (!VirtualProtect(operand, 4, PAGE_EXECUTE_READWRITE, &previous)) {
        log_line("aspect: VirtualProtect failed (%lu) -- left at 1068x%d", GetLastError(), applied);
        state = OFF;
        return FALSE;
    }
    *(int *)operand = height;
    VirtualProtect(operand, 4, previous, &previous);
    FlushInstructionCache(GetCurrentProcess(), operand, 4);

    int list = set_in_list(FR_LIST, height), used = set_in_list(FR_USED, height);
    if (list < 0 || used < 0) {
        log_line("aspect: a resolution list does not look like one (%d, %d) -- stopping", list, used);
        state = OFF;
        return FALSE;
    }
    applied = height;
    return TRUE;
}

/* --- PD2's pad hints --------------------------------------------------------------------------
 *
 * In pad mode PD2 draws button hints over the game's panels, and every y it gives them is a
 * constant for a 600-high screen. The game's panels, and the frame SGD2FreeRes draws beside them,
 * are centred instead, so on a taller screen they move down by (height - 600) / 2 and the hints
 * stay where they were. Four places in ProjectDiablo.dll draw them:
 *   +0x296D30  the buttons listed beside the inventory ("Left Click", "Open Cube", "Attack" ...)
 *              and PD2's help overlay: text at 0x4F, 0x67 ... 0x1E5, the overlay's frames at 0xF0
 *              and 0x133.
 *   +0x2ED720  the overlay on the panels. On the waypoint list, a button beside each row (y 145
 *              plus 36 a row, where the game draws the row's icon at about 89 + 36 a row less
 *              the panel shift) and LB/RB over the act tabs; LB/RB over a vendor's tabs; the bar
 *              of panels over the inventory, character, skill ... screens. It ends by calling
 *              +0x296D30.
 *   +0x2B75F3  LB/RB over the stash tabs (y 0x1C).
 *   +0x2B8A09  the same over the trade stash's tabs.
 * At 1068x800 the waypoint buttons sat three rows above the rows they pick (2026-12-05).
 *
 * Their drawing calls are pointed at small thunks that add (height - 600) / 2 to the call's y and
 * go on to the real function. The height is read from D2Client on every call, so at 600 the hints
 * are where PD2 put them. Three functions, each with y at a known stack slot:
 *   +0x324840 text    fastcall (text, x | y, colour, 0)       y at [esp+4]
 *   +0x296C80 button  (id, x | y, 0x14), caller cleans       y at [esp+4]
 *   +0x322180 cell    stdcall (context, x, y, -1, 5, 0)       y at [esp+0xC]
 * The bytes each place starts with and its count of calls of each kind are the check: a PD2
 * update that moves anything leaves that place alone. */

#define PD2_DRAW_TEXT      0x324840
#define PD2_DRAW_BUTTON    0x296C80
#define PD2_DRAW_CELL      0x322180
#define D2C_SCREEN_H       0xDBC4C
#define THUNK_SIZE         32
#define ANY                -1       /* a byte PD2's relocation may change */
#define MAX_SITES          128

enum { DRAW_TEXT, DRAW_BUTTON, DRAW_CELL, DRAW_KINDS };

static const struct { DWORD rva; BYTE y_slot; } draw_fn[DRAW_KINDS] = {
    { PD2_DRAW_TEXT, 4 }, { PD2_DRAW_BUTTON, 4 }, { PD2_DRAW_CELL, 0xC },
};

static const short frame_5c[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x5C };   /* push ebp ... sub esp, 0x5C */
static const short frame_6c[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x6C };
static const short lb_rb[] = { 0xA1, ANY, ANY, ANY, ANY,                   /* mov eax, [panel x] */
                               0xB9, 0x08, 0x00, 0x00, 0x00,               /* mov ecx, 8 (LB) */
                               0x6A, 0x14, 0x6A, 0x1C };                   /* push 0x14; push 0x1C */

static const struct hint_place {
    const char *name;
    DWORD from, to;
    const short *start;
    int start_len;
    int calls[DRAW_KINDS];
} hint_places[] = {
    { "hints beside the inventory", 0x296D30, 0x29766C, frame_5c, 6, { 28, 41, 4 } },
    { "overlay on the waypoint list and the panels", 0x2ED720, 0x2EDB4C, frame_6c, 6, { 1, 8, 3 } },
    { "LB/RB over the stash tabs", 0x2B75F3, 0x2B7629, lb_rb, 14, { 0, 2, 0 } },
    { "LB/RB over the trade stash tabs", 0x2B8A09, 0x2B8A3F, lb_rb, 14, { 0, 2, 0 } },
};
#define HINT_PLACES (int)(sizeof hint_places / sizeof hint_places[0])

static enum { HELP_WAITING, HELP_DONE } help_state = HELP_WAITING;

/* --- PD2's stash pages -------------------------------------------------------------------------
 *
 * The game's panel shift (D2Client +0x11B9A4) is -(height / 2 - 240): -60 at 600, -160 at 800.
 * PD2 reads it in 95 places. Nearly everywhere it adds it to the screen height (height + shift - c,
 * from the panel's bottom) or takes it from a constant (c - shift, from the panel's top), and both
 * follow the panels down. Five places add it to a constant instead. That is the base of the
 * compendium's Uniques and Sets pages and of the Maps page in PD2's stash: (panel x + 0xF,
 * shift + 0x64). At 600 it is y 40, as meant; at 800 it is -60, so the pages went 100 up while
 * the stash went 100 down (2026-12-05).
 *   +0x29F0C8  Uniques/Sets: the base the page is drawn from
 *   +0x2A10FB  Uniques/Sets: the same base, for the mouse
 *   +0x2A125D  Uniques/Sets: the same base, for the mouse
 *   +0x2A939D  Maps: the base the page is drawn from
 *   +0x2A999F  Maps: the same base, for the mouse
 * Each reads the shift through a pointer of PD2's (mov eax, [pointer]; mov reg, [eax];
 * add reg, 0x64). The pointer in those five instructions is changed to one of ours, whose value
 * is shift + height - 600: the shift itself at 600, -160 + 200 = 40 at 800. aspect_tick keeps it
 * up to date.
 *
 * A sixth place uses the same wrong base without reading it. PD2's hit test for the pages of its
 * materials stash (+0x2A7660, called with the click's position) measures y from the panel's
 * bottom: rel = y - (height + shift - 0x1EC), which is right. Its Maps branch (+0x2A7A80, picked
 * by the jump table at +0x2A7BBC) then adds height - 0x250 to rel, with the height still in ecx.
 * The height cancels out: y - shift - 0x64, measured from the old base. So after the five above
 * the Maps page was drawn in the right place and clicked 200 pixels higher (seen 2026-12-05).
 * Its add ecx, -0x250 becomes mov ecx, 8, which leaves y - (height + shift - 500): the same
 * number at 600, and at 800 the base the page is now drawn from.
 *
 * Drawing and mouse move together, so all six are changed or none. */

#define D2C_PANEL_DY       0x11B9A4

static volatile int stash_base_dy;                 /* shift + height - 600 */
static volatile int *stash_base_ptr = &stash_base_dy;

static const struct { DWORD rva, pointer; } stash_sites[] = {
    { 0x29F0C8, 0x5D7080 }, { 0x2A10FB, 0x5D7080 }, { 0x2A125D, 0x5D7080 },
    { 0x2A939D, 0x5D72DC }, { 0x2A999F, 0x5D72DC },
};
#define STASH_SITES (int)(sizeof stash_sites / sizeof stash_sites[0])

/* The Maps branch of the materials hit test. */
#define MAPS_HIT_FN        0x2A7660
#define MAPS_HIT_HEIGHT    0x2A767B     /* mov eax, [PD2's pointer to the height] */
#define MAPS_HIT_ECX       0x2A7687     /* mov ecx, [eax]; sub edx, ecx; mov eax, [pointer to shift] */
#define MAPS_HIT_TABLE     0x2A7BBC     /* jump table on the stash page, 0xC..0x10; Maps is 0xE */
#define MAPS_HIT_BRANCH    0x2A7A80
#define PD2_HEIGHT_PTR     0x5D7314     /* PD2's pointers to D2Client's height and panel shift */
#define PD2_SHIFT_PTR      0x5D72DC
static const BYTE maps_hit_old[] = { 0x81, 0xC1, 0xB0, 0xFD, 0xFF, 0xFF, 0x47, 0x03, 0xCE };
static const BYTE maps_hit_new[] = { 0xB9, 0x08, 0x00, 0x00, 0x00, 0x90 };   /* mov ecx, 8; nop */

static void stash_base_update(void)
{
    if (!d2.d2client) return;
    stash_base_dy = *D2CLIENT_VAR(int, D2C_PANEL_DY) + *D2CLIENT_VAR(int, D2C_SCREEN_H) - BUILT_HEIGHT;
}

/* mov eax, [PD2's pointer to the shift], then add r32, 0x64 within the next ten bytes. */
static BOOL stash_site_matches(BYTE *pd2, int i)
{
    BYTE *p = pd2 + stash_sites[i].rva;
    if (p[0] != 0xA1 || *(DWORD *)(p + 1) != (DWORD)(UINT_PTR)(pd2 + stash_sites[i].pointer)) return FALSE;
    for (BYTE *q = p + 5; q + 3 <= p + 15; q++)
        if (q[0] == 0x83 && (q[1] & 0xF8) == 0xC0 && q[2] == 0x64) return TRUE;
    return FALSE;
}

/* ecx holds the height when the Maps branch starts, and the branch is the one PD2 jumps to for 0xE. */
static BOOL maps_hit_matches(BYTE *pd2)
{
    BYTE *h = pd2 + MAPS_HIT_HEIGHT, *c = pd2 + MAPS_HIT_ECX;
    if (h[0] != 0xA1 || *(DWORD *)(h + 1) != (DWORD)(UINT_PTR)(pd2 + PD2_HEIGHT_PTR)) return FALSE;
    if (c[0] != 0x8B || c[1] != 0x08 || c[2] != 0x2B || c[3] != 0xD1 || c[4] != 0xA1) return FALSE;
    if (*(DWORD *)(c + 5) != (DWORD)(UINT_PTR)(pd2 + PD2_SHIFT_PTR)) return FALSE;
    if (*(DWORD *)(pd2 + MAPS_HIT_TABLE + 2 * 4) != (DWORD)(UINT_PTR)(pd2 + MAPS_HIT_BRANCH)) return FALSE;
    return memcmp(pd2 + MAPS_HIT_BRANCH, maps_hit_old, sizeof maps_hit_old) == 0;
}

/* One change of PD2's code: the bytes at `at` become `new`, `old` is kept to put back. */
struct stash_edit { BYTE *at; BYTE old[6], new[6]; int len; };

static BOOL stash_edit_write(BYTE *at, const BYTE *bytes, int len)
{
    DWORD previous;
    if (!VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &previous)) return FALSE;
    memcpy(at, bytes, len);
    VirtualProtect(at, len, previous, &previous);
    FlushInstructionCache(GetCurrentProcess(), at, len);
    return TRUE;
}

static void stash_pages_install(BYTE *pd2)
{
    struct stash_edit edit[STASH_SITES + 1];
    int edits = 0;
    for (int i = 0; i < STASH_SITES; i++) {
        if (stash_site_matches(pd2, i)) continue;
        log_line("aspect: PD2's stash page base at +0x%lX is not the build this was read from"
                 " -- the Uniques, Sets and Maps pages stay where PD2 puts them",
                 (unsigned long)stash_sites[i].rva);
        return;
    }
    if (!maps_hit_matches(pd2)) {
        log_line("aspect: PD2's hit test for the Maps page (+0x%lX) is not the build this was read from"
                 " -- the Uniques, Sets and Maps pages stay where PD2 puts them",
                 (unsigned long)MAPS_HIT_FN);
        return;
    }
    for (int i = 0; i < STASH_SITES; i++, edits++) {
        DWORD ours = (DWORD)(UINT_PTR)&stash_base_ptr;
        edit[edits].at = pd2 + stash_sites[i].rva + 1;
        edit[edits].len = 4;
        memcpy(edit[edits].old, edit[edits].at, 4);
        memcpy(edit[edits].new, &ours, 4);
    }
    edit[edits].at = pd2 + MAPS_HIT_BRANCH;
    edit[edits].len = sizeof maps_hit_new;
    memcpy(edit[edits].old, edit[edits].at, sizeof maps_hit_new);
    memcpy(edit[edits].new, maps_hit_new, sizeof maps_hit_new);
    edits++;

    stash_base_update();
    for (int i = 0; i < edits; i++) {
        if (stash_edit_write(edit[i].at, edit[i].new, edit[i].len)) continue;
        /* Undo what was done, so drawing and mouse still agree. */
        log_line("aspect: VirtualProtect failed (%lu) -- PD2's stash pages left alone", GetLastError());
        for (int j = 0; j < i; j++) stash_edit_write(edit[j].at, edit[j].old, edit[j].len);
        return;
    }
    log_line("aspect: PD2's Uniques, Sets and Maps pages follow the stash (%d places,"
             " and the Maps page's hit test)", STASH_SITES);
}

static BYTE *make_shift_thunk(BYTE *at, BYTE *target, BYTE y_slot)
{
    BYTE *p = at;
    *p++ = 0x50;                                              /* push eax */
    *p++ = 0xA1;                                              /* mov eax, [screen height] */
    *(DWORD *)p = (DWORD)(UINT_PTR)((BYTE *)d2.d2client + D2C_SCREEN_H); p += 4;
    *p++ = 0x2D; *(DWORD *)p = 600; p += 4;                   /* sub eax, 600 */
    *p++ = 0xD1; *p++ = 0xF8;                                 /* sar eax, 1 */
    *p++ = 0x01; *p++ = 0x44; *p++ = 0x24; *p++ = (BYTE)(y_slot + 4);   /* add [esp+slot], eax */
    *p++ = 0x58;                                              /* pop eax */
    *p++ = 0xE9;                                              /* jmp target */
    *(DWORD *)p = (DWORD)(target - (p + 4)); p += 4;
    return at;
}

/* The drawing calls of one place, or -1 if it is not the build this was read from. */
static int find_hint_calls(BYTE *pd2, const struct hint_place *place, BYTE **sites, int *site_kind)
{
    for (int i = 0; i < place->start_len; i++)
        if (place->start[i] != ANY && pd2[place->from + i] != (BYTE)place->start[i]) return -1;
    int found[DRAW_KINDS] = { 0 }, count = 0;
    for (BYTE *p = pd2 + place->from; p + 5 <= pd2 + place->to; p++) {
        if (*p != 0xE8) continue;
        BYTE *target = p + 5 + *(int *)(p + 1);
        for (int k = 0; k < DRAW_KINDS; k++) {
            if (target != pd2 + draw_fn[k].rva) continue;
            if (count == MAX_SITES) return -1;
            sites[count] = p;
            site_kind[count++] = k;
            found[k]++;
        }
    }
    for (int k = 0; k < DRAW_KINDS; k++)
        if (found[k] != place->calls[k]) return -1;
    return count;
}

/* TRUE once there is nothing more to do: patched, or found not to be the build this was read
   from. Each place is checked on its own, and one that does not match is left as PD2 has it. */
static BOOL help_install(void)
{
    HMODULE module = GetModuleHandleA("ProjectDiablo.dll");
    if (!module || !d2.d2client) return FALSE;
    BYTE *pd2 = (BYTE *)module;

    stash_pages_install(pd2);

    BYTE *thunks = VirtualAlloc(NULL, DRAW_KINDS * THUNK_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!thunks) {
        log_line("aspect: VirtualAlloc failed (%lu) -- PD2's pad hints left alone", GetLastError());
        return TRUE;
    }
    BYTE *thunk[DRAW_KINDS];
    for (int k = 0; k < DRAW_KINDS; k++)
        thunk[k] = make_shift_thunk(thunks + k * THUNK_SIZE, pd2 + draw_fn[k].rva, draw_fn[k].y_slot);

    int total = 0, places = 0;
    for (int i = 0; i < HINT_PLACES; i++) {
        const struct hint_place *place = &hint_places[i];
        BYTE *sites[MAX_SITES];
        int site_kind[MAX_SITES];
        int count = find_hint_calls(pd2, place, sites, site_kind);
        if (count < 0) {
            log_line("aspect: PD2's %s (+0x%lX) is not the build this was read from"
                     " -- left where PD2 puts it", place->name, (unsigned long)place->from);
            continue;
        }
        BYTE *from = pd2 + place->from;
        SIZE_T length = place->to - place->from;
        DWORD previous;
        if (!VirtualProtect(from, length, PAGE_EXECUTE_READWRITE, &previous)) {
            log_line("aspect: VirtualProtect failed (%lu) -- PD2's %s left alone", GetLastError(), place->name);
            continue;
        }
        for (int s = 0; s < count; s++)
            *(int *)(sites[s] + 1) = (int)(thunk[site_kind[s]] - (sites[s] + 5));
        VirtualProtect(from, length, previous, &previous);
        FlushInstructionCache(GetCurrentProcess(), from, length);
        total += count;
        places++;
    }
    if (places)
        log_line("aspect: PD2's pad hints follow the panels (%d drawing calls in %d of %d places)",
                 total, places, HINT_PLACES);
    return TRUE;
}

BOOL aspect_hints_done(void) { return help_state == HELP_DONE; }   /* for inv_tabs.c, which comes after */

/* --- Rooms at the edges: edge_rooms.c ------------------------------------------------------- */

BOOL edge_rooms_install(void);
void edge_rooms_set(BOOL wide);
void edge_rooms_report(void);

void ui_zoom_set_wanted(int mode, int scale, BOOL shots);   /* ui_zoom.c: `panels = stretch | census` */
void hd_items_set_wanted(int value);   /* hd_items.c: `hd_items = on | dump`, and its hd_items_* switches */

/* From bootstrap's loop. Cheap: a module lookup until SGD2FreeRes is there, then a check every
   half second, and only in the menus. The stash pages' base is refreshed on every call. */
void aspect_tick(void)
{
    static DWORD last;
    static BOOL rooms_done, was_in_game;
    stash_base_update();
    if (help_state == HELP_WAITING && help_install()) help_state = HELP_DONE;
    if (state == OFF) return;
    DWORD now = GetTickCount();
    if (now - last < CHECK_MS) return;
    last = now;

    if (state == WAITING && !install()) return;
    if (!d2.d2client) return;
    get_player_unit_fn get_player_unit = (get_player_unit_fn)((BYTE *)d2.d2client + OFF_GETPLAYERUNIT);
    if (get_player_unit()) {                           /* in a game: the next one gets it */
        was_in_game = TRUE;
        return;
    }
    if (was_in_game) {
        was_in_game = FALSE;
        edge_rooms_report();
    }
    if (!rooms_done) rooms_done = edge_rooms_install();

    int screen_w = 0, screen_h = 0;
    if (!screen_size(&screen_w, &screen_h)) return;
    int pinned;
    BOOL rooms_normal;
    int panels, panel_scale;
    BOOL panel_shots;
    int hd_items;
    read_config(&pinned, &rooms_normal, &panels, &panel_scale, &panel_shots, &hd_items);
    ui_zoom_set_wanted(panels, panel_scale, panel_shots);
    hd_items_set_wanted(hd_items);
    int height = pinned ? pinned : height_for(screen_w, screen_h);
    if (height != applied || screen_w != last_screen_w || screen_h != last_screen_h) {
        BOOL changed = height != applied;
        if (changed && !apply(height)) {
            edge_rooms_set(FALSE);
            return;
        }
        if (changed || !last_screen_w)
            log_line("aspect: screen %dx%d -> in-game 1068x%d%s", screen_w, screen_h, height,
                     pinned ? " (pinned by aspect.cfg)" : "");
        last_screen_w = screen_w;
        last_screen_h = screen_h;
    }
    /* The floor needs the second ring of rooms only when the picture is taller than PD2's. */
    edge_rooms_set(applied > BUILT_HEIGHT && !rooms_normal);
}
