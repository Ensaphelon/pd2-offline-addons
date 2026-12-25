#include <windows.h>
#include "d2.h"
#include "log.h"

/* A dark, see-through background under the corner map, so its lines stand out from the ground they
 * lie over. See docs/map-shade.md.
 *
 * D2Client draws the automap in +0x62680: where it goes (+0x5F9F0), its lines (+0x60C40), then the
 * players and the names on it. The call that draws the lines comes through here, and the background
 * is drawn first: exactly the rectangle every picture of the lines is cut to (+0x60489).
 *
 * D2Gfx's rectangles know four strengths. For any other, the one Glide call in which D2Glide says a
 * rectangle's colour and alpha is answered here while ours is drawn. It is asked for in a colour
 * other than 0: D2GL takes the 0 ones for its own HD layer, which goes over the whole game picture,
 * the map's lines too. */

#define D2C_MAP_LINES_CALL 0x626A3
#define D2C_MAP_LINES      0x60C40
#define D2C_MAP_MINI       0x11C1B0  /* 1: the corner map, 0: across the screen */
#define D2C_MAP_LAYER      0x11C1C4  /* what has been seen of this level; NULL: nothing is drawn */
#define D2C_MAP_LEFT       0x11C248  /* the player's choice of corner: 0 right, else left */
#define D2C_PANELS_OPEN    0x11C414  /* 1: a panel on the right, 2: on the left, 3: both */
#define D2C_MAP_LOW        0x11C284  /* 2: a left map starts at the top */
#define D2C_SCREEN_W       0xDBC48

#define MAP_W       279              /* the cut, both edges in it */
#define MAP_H       225
#define RIGHT_X     281              /* left of the screen's right edge */
#define D2C_MAP_CUT 0x604B5              /* mov ecx, 57: how far down it begins; hud.c makes it 0 */
#define LEFT_Y      75               /* or 96 higher */

typedef void (__cdecl *map_lines_fn)(void);
typedef void (__stdcall *rect_fn)(int x0, int y0, int x1, int y1, DWORD colour, DWORD mode);
typedef void (__stdcall *constant_fn)(DWORD rgba);
static map_lines_fn real_map_lines;
static rect_fn rect;
static constant_fn real_constant;
static BOOL shading;
static DWORD shade_rgba;

int map_shade_get(void);             /* text_size.c, which keeps the settings */
BOOL text_point_call(BYTE *site, const void *to);
void **redirect_import(HMODULE module, const char *dll, const char *symbol, void *with, void **out_original);

static void __stdcall our_constant(DWORD rgba)
{
    real_constant(shading ? shade_rgba : rgba);
}

static void draw_shade(int percent)
{
    int w = *D2CLIENT_VAR(int, D2C_SCREEN_W), x = 0, y = *(const int *)((const BYTE *)d2.d2client + D2C_MAP_CUT + 1), x1;
    /* The lines' drawing moves the map off an open panel before it draws, so this goes by the same. */
    int panels = *D2CLIENT_VAR(int, D2C_PANELS_OPEN);
    BOOL left = panels == 1 || (panels != 2 && *D2CLIENT_VAR(int, D2C_MAP_LEFT));
    if (left) {
        y = *D2CLIENT_VAR(int, D2C_MAP_LOW) == 2 ? LEFT_Y - 96 : LEFT_Y;
        x1 = MAP_W + 1;
    } else {
        x = w - RIGHT_X;
        x1 = w;
    }
    int y1 = y + MAP_H + 1;
    if (y < 0) y = 0;
    shade_rgba = (DWORD)(percent * 255 / 100);       /* 0xRRGGBBAA: black */
    shading = TRUE;
    rect(x, y, x1, y1, 1, 0);
    shading = FALSE;
}

static void __cdecl our_map_lines(void)
{
    int percent = map_shade_get();
    if (percent > 0 && *D2CLIENT_VAR(int, D2C_MAP_MINI) == 1 && *D2CLIENT_VAR(void *, D2C_MAP_LAYER)) draw_shade(percent);
    real_map_lines();
}

/* From bootstrap's loop until it returns TRUE. Nothing is touched until a shade is asked for. */
BOOL map_shade_install(void)
{
    HMODULE glide_user = GetModuleHandleA("D2Glide.dll"), gfx = GetModuleHandleA("D2Gfx.dll");
    if (!map_shade_get() || !glide_user || !gfx || !d2.d2client) return FALSE;
    BYTE *site = (BYTE *)d2.d2client + D2C_MAP_LINES_CALL, *lines = (BYTE *)d2.d2client + D2C_MAP_LINES;
    rect = (rect_fn)(void *)GetProcAddress(gfx, MAKEINTRESOURCEA(10014));
    if (!rect || site[0] != 0xE8 || site + 5 + *(INT32 *)(site + 1) != lines) {
        log_line("map shade: D2Client's drawing of the map is not as read -- no background under it");
        return TRUE;
    }
    /* The game may draw between the redirection and the line after it. */
    real_constant = (constant_fn)(void *)GetProcAddress(GetModuleHandleA("glide3x.dll"), "_grConstantColorValue@4");
    if (!real_constant) return FALSE;
    void *was;
    if (!redirect_import(glide_user, "glide3x.dll", "_grConstantColorValue@4", (void *)our_constant, &was)) {
        log_line("map shade: D2Glide does not import grConstantColorValue -- no background under the map");
        return TRUE;
    }
    real_constant = (constant_fn)was;
    real_map_lines = (map_lines_fn)(void *)lines;
    if (!text_point_call(site, (void *)our_map_lines)) {
        log_line("map shade: VirtualProtect failed (%lu) -- no background under the map", GetLastError());
        return TRUE;
    }
    log_line("map shade: on, %d%%", map_shade_get());
    return TRUE;
}
