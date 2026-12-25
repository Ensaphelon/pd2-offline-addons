#include <windows.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* The pad's Inventory tab as two, each larger: what is worn, and what is carried. And PD2's list of
 * the pad's buttons beside the panels, which can be hidden. See docs/inventory-tabs.md.
 *
 * In pad mode PD2 draws a strip of seven tabs over the panels (ProjectDiablo.dll +0x2ED720) and LB
 * and RB step through them (+0x29AAF8): Party, Quest, Character, Inventory, Skills, Hireling,
 * Hotkeys. The fourth is D2's inventory panel, with the equipment over the grid. Here that tab has
 * two halves of the panel to show, one at a time, and the step from one to the other is taken from
 * PD2's: the panel stays open, so an item in hand stays there. ui_zoom.c draws the half and turns
 * the mouse back; D2 and PD2 know nothing of it. The other tabs, and the inventory beside a stash, a
 * cube or a vendor, are as they were.
 *
 * PD2's pad cursor goes over the whole panel by D2's own coordinates. When it crosses from the half
 * shown into the other, the view follows it. */

#define PD2_PAD_MODE       0x4AC2FE  /* byte: 1 while the pad is in charge */
#define PD2_STEP_SOUND     0x29AB25  /* call +0x2C7100 on a step, the new tab's number in ebx */
#define PD2_SOUND          0x2C7100
#define PD2_STEP_DONE      0x29AC02  /* mov al, 1 and out of the function */
#define PD2_CURSOR_MOVE    0x2964E0  /* fastcall (x, y): D2's cursor, by D2's own handlers */
#define TAB_INVENTORY      4

/* In the strip's drawing. The three functions drawn with are PD2's ways to D2Gfx and D2Win. */
#define PD2_STRIP_LEFT     0x2ED968  /* the left end */
#define PD2_STRIP_LB       0x2ED97B
#define PD2_STRIP_TAB      0x2EDAC0  /* a tab: picture 2 the open one, 3 another */
#define PD2_STRIP_NAME     0x2EDAF1
#define PD2_STRIP_RIGHT    0x2EDB1A
#define PD2_STRIP_RB       0x2EDB2B
#define PD2_TEXT_WIDTH     0x3248D0
#define PD2_HINTS_CALL     0x2EDB36  /* the list of buttons beside the panels, and PD2's help */
#define PD2_HINTS          0x296D30
#define TAB_X              0xC0      /* the first tab */
#define TAB_STEP           0x62
#define TAB_NAME_X         0x31      /* a name's middle in its tab */
#define SPLIT_TAB          3         /* Inventory, from 0 */
#define PIC_OPEN           2
#define PIC_OTHER          3
#define COLOUR_OPEN        4
#define COLOUR_OTHER       0
#define OPEN_LOWER         2         /* the open tab's name is this much lower */

#define D2C_SCREEN_W       0xDBC48
#define D2C_SCREEN_H       0xDBC4C
#define D2C_PANEL_DX       0x11B9A0
#define D2C_PANEL_DY       0x11B9A4
#define D2C_PANELS_OPEN    0x11C414  /* 1: a panel on the right, 2: on the left, 3: both */
#define D2C_UI_VARS        0xFAD80
#define D2C_MOUSE_X        0x11B828
#define D2C_MOUSE_Y        0x11B824
#define D2C_PLAYER         0x11BBFC
#define UI_INVENTORY       1

/* The panel's halves, from its 640x480 block: x from its middle, y from its top (60 at 1068x600).
   The grid's cells start at 189 (y 249), the row of gloves, belt and boots ends at 183. */
#define HALF_W             318
#define WORN_TOP           (-34)
#define BETWEEN            186
#define CARRIED_BOTTOM     464
/* Where the half goes: as high as there is room between the strip and the control bar, so that nothing
   black is left over, and from the screen's right edge, or the list of buttons, as far left as that
   makes it, over the world. */
#define ROOM_TOP           30        /* below the strip, at 600 */
#define ROOM_BELOW         66        /* the control bar */
#define HINTS_W            134
#define WORLD_LEFT         4         /* a quarter of the screen stays the world's */

enum { WORN, CARRIED };

typedef void (__fastcall *cursor_move_fn)(int x, int y);
typedef void (__stdcall *cell_fn)(DWORD *context, int x, int y, int light, int mode, int remap);
typedef void (__fastcall *text_fn)(const wchar_t *text, int x, int y, DWORD colour, DWORD last);
typedef int (__fastcall *width_fn)(const wchar_t *text);
typedef void (__fastcall *hints_fn)(void *player);

static BYTE *pd2;
static cursor_move_fn cursor_move;
static cell_fn real_cell;
static text_fn real_text;
static width_fn text_width;
static hints_fn real_hints;
static BOOL steps, strip;                /* the two parts that make the tab two */

static int half = CARRIED;
static BOOL was_split;
static int at_x[2], at_y[2];             /* where the cursor last was in each half */
static int name_tab;                     /* the strip's tab being drawn */

int inventory_tabs_get(void);            /* text_size.c, which keeps the settings */
int button_hints_get(void);
BOOL text_point_call(BYTE *site, const void *to);
BOOL aspect_hints_done(void);
void ui_zoom_strip(BOOL on);

/* --- Which half ---------------------------------------------------------------------------------- */

static BOOL split_now(void)
{
    if (!steps || !strip || !inventory_tabs_get() || !d2.d2client || !*D2CLIENT_VAR(void *, D2C_PLAYER)) return FALSE;
    return pd2[PD2_PAD_MODE] == 1 && *D2CLIENT_VAR(int, D2C_PANELS_OPEN) == 1
           && D2CLIENT_VAR(DWORD, D2C_UI_VARS)[UI_INVENTORY];
}

static int panel_left(void) { return *D2CLIENT_VAR(int, D2C_PANEL_DX) + 320; }
static int panel_top(void) { return -*D2CLIENT_VAR(int, D2C_PANEL_DY); }

/* The half D2's cursor is over, -1 neither. */
static int half_at(int x, int y)
{
    int left = panel_left(), top = panel_top();
    if (x < left || x >= left + HALF_W || y < top + WORN_TOP || y >= top + CARRIED_BOTTOM) return -1;
    return y < top + BETWEEN ? WORN : CARRIED;
}

static void cursor_into(int which)
{
    int left = panel_left(), top = panel_top();
    if (half_at(at_x[which], at_y[which]) != which) {        /* the first cell, or the middle of the armour */
        at_x[which] = left + (which == WORN ? 158 : 29);
        at_y[which] = top + (which == WORN ? 88 : 203);
    }
    cursor_move(at_x[which], at_y[which]);
}

/* From ui_zoom.c at the swap, after the frame's drawing: the view goes after the cursor. */
void inv_tabs_frame(void)
{
    BOOL split = split_now();
    if (!split) { was_split = FALSE; return; }
    int now = half_at(*D2CLIENT_VAR(int, D2C_MOUSE_X), *D2CLIENT_VAR(int, D2C_MOUSE_Y));
    if (!was_split) {
        was_split = TRUE;
        if (now >= 0 && now != half) { cursor_into(half); return; }      /* just opened: to the half shown */
    }
    if (now < 0) return;
    half = now;
    at_x[now] = *D2CLIENT_VAR(int, D2C_MOUSE_X);
    at_y[now] = *D2CLIENT_VAR(int, D2C_MOUSE_Y);
}

/* For ui_zoom.c: the half to draw, in D2's coordinates, and where it goes. FALSE: the panel as it is. */
BOOL inv_tabs_view(float from[4], float to[4])
{
    if (!split_now()) return FALSE;
    int w = *D2CLIENT_VAR(int, D2C_SCREEN_W), h = *D2CLIENT_VAR(int, D2C_SCREEN_H);
    int left = panel_left(), top = panel_top();
    int y0 = top + (half == WORN ? WORN_TOP : BETWEEN), y1 = top + (half == WORN ? BETWEEN : CARRIED_BOTTOM);
    float right = (float)(w - (button_hints_get() ? HINTS_W : 0)), room_w = right - (float)(w / WORLD_LEFT);
    float room_y = (float)(ROOM_TOP + (h - 600) / 2), room_h = (float)(h - ROOM_BELOW) - room_y;
    float s = room_h / (float)(y1 - y0);
    if (s * (float)HALF_W > room_w) s = room_w / (float)HALF_W;
    if (s < 1.02f) return FALSE;
    from[0] = (float)left;
    from[1] = (float)y0;
    from[2] = (float)(left + HALF_W);
    from[3] = (float)y1;
    to[0] = right - (float)HALF_W * s;
    to[1] = room_y;
    to[2] = right;
    to[3] = to[1] + (float)(y1 - y0) * s;
    return TRUE;
}

/* --- LB and RB ----------------------------------------------------------------------------------- */

/* PD2 has found LB or RB pressed and worked out the tab to go to: `tab` is the old one less or plus
   one, not yet wrapped around. `back`: it was LB. TRUE: the step was between the two halves. */
static BOOL __cdecl step(int tab, int back)
{
    int old = back ? tab + 1 : tab - 1;
    if (old == TAB_INVENTORY && split_now()) {
        if (half == (back ? CARRIED : WORN)) {
            half = back ? WORN : CARRIED;
            cursor_into(half);
            return TRUE;
        }
        return FALSE;
    }
    if (tab == TAB_INVENTORY) half = back ? CARRIED : WORN;
    return FALSE;
}

/* In the place of the sound's function, with PD2's frame in ebp: [ebp-0x2F] is 1 for LB. After a step
   between the halves the sound returns to the end of PD2's function, past the change of panels. */
void *inv_tabs_sound, *inv_tabs_done;
void inv_tabs_step(void);
static BOOL __cdecl step_from_pd2(int tab, int back) __attribute__((used));
static BOOL __cdecl step_from_pd2(int tab, int back) { return step(tab, back); }
__asm__(
    ".text\n"
    ".globl _inv_tabs_step\n"
    "_inv_tabs_step:\n\t"
    "pushal\n\t"
    "movzbl -0x2F(%ebp), %eax\n\t"
    "pushl %eax\n\t"
    "pushl %ebx\n\t"
    "call _step_from_pd2\n\t"
    "addl $8, %esp\n\t"
    "testl %eax, %eax\n\t"
    "popal\n\t"                           /* leaves the flags */
    "jz 1f\n\t"
    "pushl _inv_tabs_done\n\t"
    "popl (%esp)\n"
    "1:\n\t"
    "jmp *_inv_tabs_sound\n");

/* --- The strip ----------------------------------------------------------------------------------- */

static BOOL two_tabs(void) { return steps && strip && inventory_tabs_get(); }

/* Eight tabs instead of seven, about the same middle. */
static int strip_shift(int x)
{
    if (!two_tabs()) return 0;
    return x < TAB_X + SPLIT_TAB * TAB_STEP ? -TAB_STEP / 2 : TAB_STEP / 2;
}

static void __stdcall strip_cell(DWORD *context, int x, int y, int light, int mode, int remap)
{
    ui_zoom_strip(TRUE);
    real_cell(context, x + strip_shift(x), y, light, mode, remap);
    ui_zoom_strip(FALSE);
}

static void __stdcall strip_tab(DWORD *context, int x, int y, int light, int mode, int remap)
{
    name_tab = (x - TAB_X) / TAB_STEP;
    ui_zoom_strip(TRUE);
    if (name_tab == SPLIT_TAB && two_tabs()) {
        DWORD picture = context[0];
        BOOL one = picture == PIC_OPEN && split_now();       /* beside a stash or a cube both are shown */
        if (one) context[0] = half == WORN ? PIC_OPEN : PIC_OTHER;
        real_cell(context, x - TAB_STEP / 2, y, light, mode, remap);
        if (one) context[0] = half == CARRIED ? PIC_OPEN : PIC_OTHER;
        real_cell(context, x + TAB_STEP / 2, y, light, mode, remap);
        context[0] = picture;
    } else {
        real_cell(context, x + strip_shift(x), y, light, mode, remap);
    }
    ui_zoom_strip(FALSE);
}

static void __fastcall strip_name(const wchar_t *text, int x, int y, DWORD colour, DWORD last)
{
    ui_zoom_strip(TRUE);
    if (name_tab == SPLIT_TAB && two_tabs()) {
        static const wchar_t worn[] = L"Equipment";
        int middle = TAB_X + SPLIT_TAB * TAB_STEP + TAB_NAME_X;
        BOOL open = colour == COLOUR_OPEN, one = open && split_now();
        int plain = open ? y - OPEN_LOWER : y;
        BOOL a = one ? half == WORN : open, b = one ? half == CARRIED : open;
        real_text(worn, middle - TAB_STEP / 2 - text_width(worn) / 2, plain + (a ? OPEN_LOWER : 0),
                  a ? COLOUR_OPEN : COLOUR_OTHER, last);
        real_text(text, x + TAB_STEP / 2, plain + (b ? OPEN_LOWER : 0), b ? COLOUR_OPEN : COLOUR_OTHER, last);
    } else {
        real_text(text, x + (two_tabs() ? name_tab < SPLIT_TAB ? -TAB_STEP / 2 : TAB_STEP / 2 : 0), y, colour, last);
    }
    ui_zoom_strip(FALSE);
}

/* LB and RB at the strip's ends: x is in edx, and the rest stays as it is for PD2's function. */
void *inv_tabs_button;
void inv_tabs_lb(void);
void inv_tabs_rb(void);
static int __cdecl end_shift(void) __attribute__((used));
static int __cdecl end_shift(void) { return two_tabs() ? TAB_STEP / 2 : 0; }
#define END_BUTTON(name, op) \
    ".globl _" name "\n_" name ":\n\t" \
    "pushl %ecx\n\tpushl %edx\n\tcall _end_shift\n\tpopl %edx\n\tpopl %ecx\n\t" \
    op " %eax, %edx\n\tjmp *_inv_tabs_button\n"
__asm__(".text\n" END_BUTTON("inv_tabs_lb", "subl") END_BUTTON("inv_tabs_rb", "addl"));

/* --- The list of buttons ------------------------------------------------------------------------- */

static void __fastcall hints(void *player)
{
    /* With no panel on the right this draws PD2's help instead, which stays. */
    int open = *D2CLIENT_VAR(int, D2C_PANELS_OPEN);
    if (!button_hints_get() && (open == 1 || open == 3)) return;
    real_hints(player);
}

/* --- Installing ---------------------------------------------------------------------------------- */

static BYTE *target_of(DWORD rva)
{
    BYTE *site = pd2 + rva;
    return site[0] == 0xE8 ? site + 5 + *(INT32 *)(site + 1) : NULL;
}

/* From bootstrap's loop until it returns TRUE. After aspect.c, which moves the strip's drawing calls
   on a taller screen: what they go to by then is gone on to. */
BOOL inv_tabs_install(void)
{
    if (!aspect_hints_done() || !d2.d2client) return FALSE;
    pd2 = (BYTE *)GetModuleHandleA("ProjectDiablo.dll");
    if (!pd2) return FALSE;

    if (target_of(PD2_HINTS_CALL) == pd2 + PD2_HINTS) {
        real_hints = (hints_fn)(void *)(pd2 + PD2_HINTS);
        if (!text_point_call(pd2 + PD2_HINTS_CALL, (void *)hints)) real_hints = NULL;
    }

    static const BYTE move_start[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8 };
    static const BYTE done[] = { 0xB0, 0x01, 0x5F, 0x5E, 0x5B };                     /* mov al, 1; pops */
    static const BYTE before[] = { 0xC6, 0x45, 0xD1, 0x01, 0x4B, 0xEB, 0x1C };       /* [ebp-0x2F] = 1; dec ebx */
    static const BYTE after[] = { 0xC6, 0x45, 0xD2, 0x01, 0x43 };                    /* [ebp-0x2E] = 1; inc ebx */
    BYTE *cell = target_of(PD2_STRIP_TAB), *button = target_of(PD2_STRIP_LB), *text = target_of(PD2_STRIP_NAME);
    BOOL ok = target_of(PD2_STEP_SOUND) == pd2 + PD2_SOUND && (pd2[PD2_CURSOR_MOVE] == 0xE9          /* pad_trace.c's */
                  || !memcmp(pd2 + PD2_CURSOR_MOVE, move_start, sizeof move_start))
              && !memcmp(pd2 + PD2_STEP_DONE, done, sizeof done) && !memcmp(pd2 + 0x29AAF8, before, sizeof before)
              && !memcmp(pd2 + 0x29AB16, after, sizeof after)
              && cell && button && text && target_of(PD2_STRIP_LEFT) == cell && target_of(PD2_STRIP_RIGHT) == cell
              && target_of(PD2_STRIP_RB) == button
              && pd2[PD2_TEXT_WIDTH] == 0x83 && pd2[PD2_TEXT_WIDTH + 1] == 0x3D;
    if (!ok) {
        log_line("inventory tabs: PD2's strip of tabs is not as read -- the inventory stays one tab; its list of"
                 " buttons %s", real_hints ? "can be hidden" : "cannot be hidden either");
        return TRUE;
    }
    cursor_move = (cursor_move_fn)(void *)(pd2 + PD2_CURSOR_MOVE);
    text_width = (width_fn)(void *)(pd2 + PD2_TEXT_WIDTH);
    real_cell = (cell_fn)(void *)cell;
    real_text = (text_fn)(void *)text;
    inv_tabs_button = button;
    inv_tabs_sound = pd2 + PD2_SOUND;
    inv_tabs_done = pd2 + PD2_STEP_DONE;
    ok = text_point_call(pd2 + PD2_STRIP_LEFT, (void *)strip_cell) && text_point_call(pd2 + PD2_STRIP_RIGHT, (void *)strip_cell)
         && text_point_call(pd2 + PD2_STRIP_TAB, (void *)strip_tab) && text_point_call(pd2 + PD2_STRIP_NAME, (void *)strip_name)
         && text_point_call(pd2 + PD2_STRIP_LB, (void *)inv_tabs_lb) && text_point_call(pd2 + PD2_STRIP_RB, (void *)inv_tabs_rb)
         && text_point_call(pd2 + PD2_STEP_SOUND, (void *)inv_tabs_step);
    if (ok) steps = strip = TRUE;
    log_line("inventory tabs: %s; PD2's list of buttons %s", ok ? "on, LB and RB step between the two halves"
             : "VirtualProtect failed -- the inventory stays one tab", real_hints ? "can be hidden" : "is not as read");
    return TRUE;
}
