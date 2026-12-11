#include <windows.h>
#include "d2.h"
#include "log.h"

/* While the pad drives the cursor, the mouse does not move it.
 *
 * Two bugs of the user's, both with the Xbox pad (2026-11-26), turned out to be one:
 *
 *   * The cursor jumps. Pad trace caught two, at 18:59:31 and 19:00:12, both to (487..491, 0),
 *     the top edge — exactly where the Windows pointer was lying, (1753,2) in the 3840x2160
 *     window scaled to the 1068x600 game screen. In both, a WM_MOUSEMOVE at that point reached
 *     the window with the mouse not moving: Windows sends one on its own after an input device
 *     change, after a click on a stash tab, and in a burst when a game is joined. D2's handler
 *     puts its cursor where the message says; PD2's stick code (+0x299578) then carries on from
 *     there.
 *   * Skills stop casting. At 19:05 every LT+X and LT+Y had PD2 put the skill in the right slot
 *     (packet 0x3C) and take it back 200 ms later with no cast in between, while D2's cursor sat
 *     at (0,583), on the control panel by the life orb. The mouse had been pushed into that
 *     corner 13 s before: 13 moves, short of the 40 that switch PD2 to mouse mode, so the pad
 *     stayed in charge and D2's cursor stayed on the panel. A cast there is a click on the panel.
 *     Moving the mouse "fixed" it by moving the cursor off.
 *
 * In a game, PD2's own cursor moves in pad mode never come through the window — they are handed to
 * D2's handlers directly (+0x2964E0). So in a game in pad mode (ProjectDiablo.dll +0x4AC2FE = 1) a
 * WM_MOUSEMOVE that would take D2's cursor somewhere else is kept from D2; one to where the cursor
 * already is goes through (see at_cursor). Not in the menus: there the stick moves the cursor
 * through the window. PD2 still sees it first and counts it — its window procedure
 * (+0x2EBDB0) forwards with CallWindowProcA to the procedure it kept at +0x5D5AF0, and this one is
 * put there, right under PD2's, whatever order the two were installed in — so 40 real moves still
 * switch to mouse mode, after which moves go through. A mouse button pressed before that (PD2
 * switches on it too) gets the last move first, so the click lands where the mouse is. */

#define PD2_INPUT_MODE  0x4AC2FE   /* 1 controller, 0 mouse */
#define PD2_NEXT_PROC   0x5D5AF0   /* where PD2 keeps the procedure it forwards to */
#define PD2_KEEPS_PROC  0x344CC3   /* mov ds:[+0x5D5AF0], eax — after GetWindowLongW */
#define D2C_PLAYER      0x11BBFC   /* the player's unit; NULL outside a game */

static BYTE *pd2;
static WNDPROC next_proc;
static LONG dropped;
static LPARAM dropped_at;
static WPARAM dropped_keys;

/* Only in a game: in the menus (the character screen) PD2 moves the cursor with the stick through
   the window, by moving the Windows pointer, and keeping those moves froze it there (2026-11-26). */
static BOOL in_game(void)
{
    return d2.d2client && *D2CLIENT_VAR(void *, D2C_PLAYER) != NULL;
}

/* A move to where D2's cursor already is — give or take the rounding of the window's scale, a
   pixel or two — moves nothing. The game sends itself one after the pad sends an item to the stash
   (packet 0x4C, then WM_MOUSEMOVE at (421,403) with the cursor at (422,403) in the 19:05 trace), so
   that what is under the cursor is looked at again; kept back, the tooltip of the item that had
   gone stayed up (user, 2026-11-26). */
#define D2C_MOUSE_X 0x11B828
#define D2C_MOUSE_Y 0x11B824
#define NEAR_PX     3

static BOOL at_cursor(LPARAM lp)
{
    int x = (int)(short)LOWORD(lp), y = (int)(short)HIWORD(lp);
    int cx = *D2CLIENT_VAR(int, D2C_MOUSE_X), cy = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
    return x - cx <= NEAR_PX && cx - x <= NEAR_PX && y - cy <= NEAR_PX && cy - y <= NEAR_PX;
}

LPARAM ui_zoom_mouse(UINT msg, LPARAM lp);

static LRESULT CALLBACK cursor_proc(HWND window, UINT msg, WPARAM wp, LPARAM lp)
{
    /* While ui_zoom.c draws the panels larger, D2GL hands over where the pointer is on them; D2
       and everything below here must get D2's own coordinates. First, so at_cursor compares like
       with like. */
    lp = ui_zoom_mouse(msg, lp);
    if (msg == WM_MOUSEMOVE && pd2[PD2_INPUT_MODE] == 1 && in_game()) {
        if (at_cursor(lp)) return CallWindowProcA(next_proc, window, msg, wp, lp);
        dropped++;
        dropped_at = lp;
        dropped_keys = wp;
        return 0;
    }
    if (dropped && (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN
                    || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN)) {
        log_line("pad cursor: kept %ld mouse move(s) from D2's cursor in pad mode, the last at (%d,%d)",
                 dropped, (int)(short)LOWORD(dropped_at), (int)(short)HIWORD(dropped_at));
        dropped = 0;
        if (msg != WM_MOUSEMOVE) CallWindowProcA(next_proc, window, WM_MOUSEMOVE, dropped_keys, dropped_at);
    }
    return CallWindowProcA(next_proc, window, msg, wp, lp);
}

static BOOL insert(void)
{
    WNDPROC *slot = (WNDPROC *)(pd2 + PD2_NEXT_PROC);
    WNDPROC kept = *slot;
    if (!kept || kept == cursor_proc) return kept == cursor_proc;
    next_proc = kept;
    InterlockedExchangePointer((void **)slot, (void *)cursor_proc);
    return TRUE;
}

/* For ui_zoom.c, which stretches the panels only while the mouse can be turned back here. */
BOOL pad_cursor_in_place(void)
{
    return pd2 && next_proc && *(WNDPROC *)(pd2 + PD2_NEXT_PROC) == cursor_proc;
}

/* From bootstrap's loop until it returns TRUE: needs PD2's window procedure in place. */
BOOL pad_cursor_install(void)
{
    if (!pd2) {
        HMODULE mod = GetModuleHandleA("ProjectDiablo.dll");
        if (!mod) return FALSE;
        BYTE *at = (BYTE *)mod + PD2_KEEPS_PROC;
        if (at[0] != 0xA3 || *(DWORD *)(at + 1) != (DWORD)(UINT_PTR)((BYTE *)mod + PD2_NEXT_PROC)) {
            log_line("pad cursor: ProjectDiablo.dll is not the build this was read from -- off");
            return TRUE;
        }
        pd2 = (BYTE *)mod;
    }
    if (!insert()) return FALSE;
    log_line("pad cursor: on -- in pad mode the mouse does not move D2's cursor until PD2 switches to it");
    return TRUE;
}

/* From bootstrap's loop: if PD2 put its procedure in again, go back under it. */
void pad_cursor_tick(void)
{
    if (!pd2 || !next_proc) return;
    if (*(WNDPROC *)(pd2 + PD2_NEXT_PROC) != cursor_proc && insert())
        log_line("pad cursor: PD2's window procedure was put in again -- back under it");
}
