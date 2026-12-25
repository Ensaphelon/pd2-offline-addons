#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* The bottom of the screen in another arrangement: Options > ADDON OPTIONS > HUD SETTINGS > STYLE.
 * See docs/hud.md. A style is a row of `styles`; the first is the game's own.
 *
 * D2Client draws its control bar in +0x29250, a list of calls: the stone, the life orb, the mana orb,
 * the experience, the run button, the stamina, the small arrow, the belt, the two skills, a skill's
 * tooltip. Each of those calls comes through here. In a style of ours the stone, the orbs and the
 * small things are left out; the belt and the skills are the game's own drawing, moved and sized by
 * the stretch ui_zoom.c has; life, mana and experience are drawn here as bars. PD2's rows of buffs
 * (+0x2ECB70) and of the pad's skills (+0x2ECE30) are moved a picture at a time, each with what is
 * drawn on it.
 *
 * With a panel open the game's own bar is back: the panels are made to stand on it. */

int hud_style_get(void);                 /* text_size.c, which keeps the settings */
BOOL text_point_call(BYTE *site, const void *to);
BOOL ui_zoom_stretch_box(float s, float from_x, float from_y, float to_x, float to_y);
void ui_zoom_stretch_end(void);

/* --- The styles ----------------------------------------------------------------------------------
 * Lengths are in the game's pixels, up from the screen's bottom and out from its middle. */

struct bar { int bottom, height; };
struct style {
    const char *key;                     /* in text-size.cfg */
    const wchar_t *name;                 /* in the menu */
    BOOL ours;
    int bars_half;                       /* the bars reach this far from the middle */
    struct bar life, mana, experience;
    float belt; int belt_bottom;         /* its scale; it is centred */
    float skill; int skill_out, skill_bottom;            /* the left and right skill, from the belt out */
    float pad; int pad_out, pad_bottom, pad_step;        /* the pad's skills, half to each side; 0: none */
    int stock;                           /* the marks of how many potions there are: this far down from the potions' place */
    int dps_left, dps_bottom;            /* PD2's DPS meter */
    BOOL map_corner;                     /* the corner map up to the screen's edge, its text on the other side */
    int points_out, points_bottom;       /* the buttons for points to spend, on each side of the bars */
    float buff; int buff_right, buff_bottom, buff_step, buff_across, buff_column;    /* up from the right corner */
};
static const struct style styles[] = {
    { .key = "classic", .name = L"CLASSIC" },
    { .key = "mobile", .name = L"MOBILE", .ours = TRUE, .bars_half = 129,
      .life = { 89, 13 }, .mana = { 73, 13 }, .experience = { 59, 11 },
      .belt = 1.3f, .belt_bottom = 15, .stock = 59, .points_out = 135, .points_bottom = 59,
      .skill = 0.9f, .skill_out = 86, .skill_bottom = 4,
      .dps_left = 6, .dps_bottom = 4, .map_corner = TRUE,
      .buff = 1.5f, .buff_right = 8, .buff_bottom = 8, .buff_step = 46, .buff_across = 42, .buff_column = 6 },
};
#define STYLES (int)(sizeof styles / sizeof styles[0])

int hud_styles(void) { return STYLES; }
const char *hud_style_key(int i) { return styles[i].key; }
const wchar_t *hud_style_name(int i) { return styles[i < 0 || i >= STYLES ? 0 : i].name; }

/* --- The game ------------------------------------------------------------------------------------ */

#define D2C_SCREEN_W     0xDBC48
#define D2C_SCREEN_H     0xDBC4C
#define D2C_PANELS_OPEN  0x11C414
#define D2C_PLAYER       0x11BBFC
#define D2C_LIFE_SHOWN   0x11C4B0        /* the player has the numbers over the orbs on */
#define D2C_MANA_SHOWN   0x11C4B4

/* Where the game puts what is moved. */
#define BELT_LEFT        22              /* right of the screen's middle */
#define BELT_WIDTH       124
#define BELT_BOTTOM      3               /* above the screen's bottom */
#define SKILL_SIZE       48
#define LEFT_SKILL_X     0x75
#define RIGHT_SKILL_X    0xA5            /* from the right edge */
#define POINTS_SIZE      32              /* the buttons for new points */
#define LEFT_POINTS_X    0xC2            /* left of the middle */
#define RIGHT_POINTS_X   0xA3            /* right of it */
#define POINTS_BOTTOM    8
#define SMALL_SIZE       24              /* PD2's buffs and pad skills */
#define SMALL_BOTTOM     0x34
#define BUFF_X           0x74            /* the first; each next 24 to the right */
#define PAD_X            0x8C            /* from the right edge, the first; each next 24 to the left */

#define STAT_LIFE        6
#define STAT_MANA        8
#define STAT_LEVEL       12
#define STAT_EXPERIENCE  13
#define STATE_POISON     2

typedef void (__stdcall *rect_fn)(int x0, int y0, int x1, int y1, DWORD colour, DWORD mode);
typedef DWORD (__stdcall *stat_fn)(void *unit, int stat, int layer);
typedef int (__stdcall *of_unit_fn)(void *unit);
typedef BOOL (__stdcall *state_fn)(void *unit, int state);
typedef DWORD (__stdcall *experience_fn)(int player_class, int level);
typedef BYTE (__stdcall *colour_fn)(int r, int g, int b);
typedef DWORD (__fastcall *set_font_fn)(DWORD font);
typedef void (__fastcall *draw_text_fn)(const wchar_t *text, int x, int y, DWORD colour, DWORD centred);
typedef DWORD (__fastcall *text_width_fn)(const wchar_t *text);
typedef void (__stdcall *cell_fn)(DWORD *context, int x, int y, int light, int mode, int remap);
typedef void (__cdecl *plain_fn)(void);
typedef void (__fastcall *of_player_fn)(void *player);

static rect_fn rect;
static stat_fn stat_of;
static of_unit_fn max_life, max_mana, max_level;
static state_fn has_state;
static experience_fn experience_at;
static colour_fn colour_of;
static set_font_fn set_font;
static draw_text_fn draw_text;
static text_width_fn text_width;

/* Read by the jumps below: a style of ours is on, for the frame being drawn. */
int hud_on;
static const struct style *now = &styles[0];
static BOOL moved;                       /* a stretch of ours is open */

static int screen_w(void) { return *D2CLIENT_VAR(int, D2C_SCREEN_W); }
static int screen_h(void) { return *D2CLIENT_VAR(int, D2C_SCREEN_H); }

static void end_piece(void)
{
    if (moved) ui_zoom_stretch_end();
    moved = FALSE;
}

static void begin_piece(float s, float from_x, float from_y, float to_x, float to_y)
{
    end_piece();
    moved = ui_zoom_stretch_box(s, from_x, from_y, to_x, to_y);
}

/* --- Bars ---------------------------------------------------------------------------------------- */

/* D2GL takes rectangles of colour 0 for its own layer, which is over the text. */
static DWORD shade_of(int r, int g, int b)
{
    DWORD c = colour_of(r, g, b);
    return c ? c : 1;
}

static void draw_bar(const struct bar *at, float full, DWORD colour, DWORD light)
{
    int x0 = screen_w() / 2 - now->bars_half, x1 = screen_w() / 2 + now->bars_half;
    int y1 = screen_h() - at->bottom, y0 = y1 - at->height;
    if (!(full > 0.0f)) full = 0.0f;
    if (full > 1.0f) full = 1.0f;
    int to = x0 + 1 + (int)((float)(x1 - x0 - 2) * full + 0.5f);
    rect(x0, y0, x1, y1, shade_of(8, 8, 8), 2);
    if (to <= x0 + 1) return;
    rect(x0 + 1, y0 + 1, to, y1 - 1, colour, 5);
    rect(x0 + 1, y0 + 1, to, y0 + 3, light, 5);
}

static void write_on(const struct bar *at, int have, int most)
{
    wchar_t text[32];
    _snwprintf(text, 32, L"%d / %d", have, most);
    text[31] = 0;
    int y = screen_h() - at->bottom;
    draw_text(text, screen_w() / 2 - (int)text_width(text) / 2, y + 1, 0, 0);
}

/* How far into its level the player is. */
static float experience_part(BYTE *player)
{
    int player_class = *(int *)(player + 4), level = (int)stat_of(player, STAT_LEVEL, 0);
    if (level >= max_level((void *)(UINT_PTR)player_class)) return 1.0f;
    DWORD have = stat_of(player, STAT_EXPERIENCE, 0);
    DWORD from = level > 1 ? experience_at(player_class, level - 1) : 0, to = experience_at(player_class, level);
    return have > from && to > from ? (float)((double)(have - from) / (double)(to - from)) : 0.0f;
}

static void draw_bars(void)
{
    BYTE *player = *D2CLIENT_VAR(BYTE *, D2C_PLAYER);
    if (!player) return;
    int life = (int)stat_of(player, STAT_LIFE, 0) >> 8, life_max = max_life(player) >> 8;
    int mana = (int)stat_of(player, STAT_MANA, 0) >> 8, mana_max = max_mana(player) >> 8;
    BOOL poisoned = has_state(player, STATE_POISON);
    draw_bar(&now->life, life_max > 0 ? (float)life / (float)life_max : 0.0f,
             poisoned ? shade_of(40, 120, 24) : shade_of(160, 12, 12), poisoned ? shade_of(90, 180, 60) : shade_of(220, 70, 60));
    draw_bar(&now->mana, mana_max > 0 ? (float)mana / (float)mana_max : 0.0f, shade_of(24, 40, 170), shade_of(90, 110, 230));
    draw_bar(&now->experience, experience_part(player), shade_of(150, 120, 40), shade_of(210, 180, 90));
    DWORD font = set_font(0);
    if (*D2CLIENT_VAR(int, D2C_LIFE_SHOWN)) write_on(&now->life, life < 0 ? 0 : life, life_max);
    if (*D2CLIENT_VAR(int, D2C_MANA_SHOWN)) write_on(&now->mana, mana < 0 ? 0 : mana, mana_max);
    set_font(font);
}

/* BH's line about the experience ("63.12% (+0.00%) [+0.00/s]") stands over the bar's middle; here it
   goes on the experience's own bar. From ui_zoom.c, for every text drawn: moved, TRUE. */
#define BH_LINE_Y        59              /* above the bottom, give or take */
static DWORD bh_from, bh_to;

static DWORD dps_caller;                 /* PD2's drawing of the DPS meter returns here */
static BOOL text_left;                   /* the map's text goes to the left, for this frame */
static int text_low;                     /* how far down it reached */

#define D2C_PORTRAITS    0xFADCC         /* the party's and the hireling's pictures, in the left corner */
#define PORTRAITS_H      66
#define MAP_TEXT_X       10

void hud_text(DWORD caller, const wchar_t *text, int *x, int *y)
{
    if (!hud_on || moved || !text) return;
    if (caller == dps_caller) {
        *x = now->dps_left;
        *y = screen_h() - now->dps_bottom;
        return;
    }
    if (caller < bh_from || caller >= bh_to) return;
    /* BH's lines about the area: each ends at the right edge, so each is brought to one beginning. */
    if (text_left && *y < 130 && *x > screen_w() / 2 && *x + (int)text_width(text) > screen_w() - 40) {
        *x = MAP_TEXT_X;
        if (*D2CLIENT_VAR(int, D2C_PORTRAITS)) *y += PORTRAITS_H;
        if (*y > text_low) text_low = *y;
        return;
    }
    int from_bottom = screen_h() - *y;
    if (from_bottom < BH_LINE_Y - 12 || from_bottom > BH_LINE_Y + 14 || !wcschr(text, L'%')) return;
    *x = screen_w() / 2 - (int)text_width(text) / 2;
    *y = screen_h() - now->experience.bottom + 1;
}

/* --- The control bar's calls --------------------------------------------------------------------- */

static plain_fn real_belt;

static void begin_belt(int lower)
{
    float w = (float)screen_w(), h = (float)screen_h(), s = now->belt;
    begin_piece(s, w / 2 + BELT_LEFT, h - BELT_BOTTOM, w / 2 - (float)BELT_WIDTH * s / 2, h - (float)(now->belt_bottom - lower));
}

static void __cdecl belt(void)
{
    if (!hud_on) { real_belt(); return; }
    draw_bars();
    begin_belt(0);
    real_belt();
    end_piece();
}

/* The buttons for stat and skill points to spend. Without any the game draws them grey: those are
   left out. */
static plain_fn real_stat_points, real_skill_points;

static void points(plain_fn real, BOOL right)
{
    if (hud_on) {
        float w = (float)screen_w(), h = (float)screen_h();
        begin_piece(1.0f, right ? w / 2 + RIGHT_POINTS_X : w / 2 - LEFT_POINTS_X, h - POINTS_BOTTOM,
                    right ? w / 2 + (float)now->points_out : w / 2 - (float)now->points_out - POINTS_SIZE,
                    h - (float)now->points_bottom);
    }
    real();
    end_piece();
}
static void __cdecl stat_points(void) { points(real_stat_points, FALSE); }
static void __cdecl skill_points(void) { points(real_skill_points, TRUE); }

static void __cdecl skill_begin(int right) __attribute__((used));
static void __cdecl skill_begin(int right)
{
    if (!hud_on) return;
    float w = (float)screen_w(), h = (float)screen_h(), s = now->skill;
    float to = right ? w / 2 + (float)now->skill_out : w / 2 - (float)now->skill_out - SKILL_SIZE * s;
    begin_piece(s, right ? w - RIGHT_SKILL_X : LEFT_SKILL_X, h, to, h - (float)now->skill_bottom);
}
static void __cdecl skill_end(void) __attribute__((used));
static void __cdecl skill_end(void) { end_piece(); }

/* Calls left out in a style of ours. Some take a register from their caller, so nothing is touched. */
enum { STONE, LIFE, MANA, EXPERIENCE, RUN, STAMINA, ARROW, SKILL_TIP, ARROW_TIP, NUMBERS, NO_STATS, NO_SKILLS, LEFT_OUT };
void *hud_left_out[LEFT_OUT];
#define JUMP(n, name) \
    ".globl _hud_" name "\n_hud_" name ":\n\t" \
    "cmpl $0, _hud_on\n\tjne 1f\n\tjmp *(_hud_left_out + 4 * " #n ")\n1:\tret\n"
void hud_stone(void); void hud_life(void); void hud_mana(void); void hud_experience(void); void hud_run(void);
void hud_stamina(void); void hud_arrow(void); void hud_skill_tip(void); void hud_arrow_tip(void); void hud_numbers(void); void hud_no_stats(void); void hud_no_skills(void);
__asm__(".text\n" JUMP(0, "stone") JUMP(1, "life") JUMP(2, "mana") JUMP(3, "experience") JUMP(4, "run")
        JUMP(5, "stamina") JUMP(6, "arrow") JUMP(7, "skill_tip") JUMP(8, "arrow_tip") JUMP(9, "numbers")
        JUMP(10, "no_stats") JUMP(11, "no_skills"));

/* One skill's picture: the player in eax, four arguments on the stack, which the callee takes off. */
void *hud_real_skill, *hud_return;
void hud_skill_left(void);
void hud_skill_right(void);
#define AROUND(name, which) \
    ".globl _hud_skill_" name "\n_hud_skill_" name ":\n\t" \
    "popl _hud_return\n\t" \
    "pushal\n\tpushl $" which "\n\tcall _skill_begin\n\taddl $4, %esp\n\tpopal\n\t" \
    "call *_hud_real_skill\n\t" \
    "pushal\n\tcall _skill_end\n\tpopal\n\t" \
    "pushl _hud_return\n\tret\n"
__asm__(".text\n" AROUND("left", "0") AROUND("right", "1"));

/* --- PD2's rows ---------------------------------------------------------------------------------- */

static plain_fn real_buffs;
static of_player_fn real_pad_skills;
static cell_fn real_buff_cell, real_pad_cell;
static int pad_drawn, pad_before;        /* how many the row has, from the frame before */

/* How many potions of each kind the belt holds, a mark each. */
static of_player_fn real_stock;

static void __fastcall stock(void *player)
{
    if (hud_on) begin_belt(now->stock);
    real_stock(player);
    end_piece();
}

static void __stdcall buff_cell(DWORD *context, int x, int y, int light, int mode, int remap)
{
    if (hud_on) {
        int k = (x - BUFF_X) / SMALL_SIZE, row = k % now->buff_column, column = k / now->buff_column;
        float s = now->buff;
        begin_piece(s, (float)x, (float)y,
                    (float)(screen_w() - now->buff_right - column * now->buff_across) - SMALL_SIZE * s,
                    (float)(screen_h() - now->buff_bottom - row * now->buff_step));
    }
    real_buff_cell(context, x, y, light, mode, remap);
}

static void __cdecl buffs(void)
{
    real_buffs();
    end_piece();
}

static void __stdcall pad_cell(DWORD *context, int x, int y, int light, int mode, int remap)
{
    if (hud_on) {
        int k = pad_drawn++, left = (pad_before + 1) / 2, middle = screen_w() / 2;
        int to = k < left ? middle - now->pad_out - (left - k) * now->pad_step
                          : middle + now->pad_out + (k - left) * now->pad_step;
        begin_piece(now->pad, (float)x, (float)y, (float)to, (float)(screen_h() - now->pad_bottom));
    }
    real_pad_cell(context, x, y, light, mode, remap);
}

static void __fastcall pad_skills(void *player)
{
    if (hud_on && !(now->pad > 0)) return;
    pad_drawn = 0;
    real_pad_skills(player);
    end_piece();
    if (hud_on) pad_before = pad_drawn;
}

/* --- Installing ---------------------------------------------------------------------------------- */

/* --- The world down to the screen's edge ----------------------------------------------------------
 * The bar being there, D2Glide leaves out every tile that begins less than 47 above the bottom, and
 * D2Client's darkening of the world ends there: "screen height - 0x2F", in seven places. */

static const struct { BOOL client; DWORD at; BYTE reg; } edges[] = {
    { FALSE, 0x61E6, 0xC2 }, { FALSE, 0x629E, 0xC2 }, { FALSE, 0x6850, 0xC1 }, { FALSE, 0x6AAE, 0xC2 },
    { FALSE, 0x6EE6, 0xC7 }, { FALSE, 0xB504, 0xC1 }, { TRUE, 0x10EFB, 0xC3 },
};
#define EDGES (int)(sizeof edges / sizeof edges[0])
static BYTE *edge_at[EDGES];             /* the 0x2F's place in `add reg, -0x2F` */
static BOOL whole;

static BOOL find_edges(void)
{
    BYTE *glide = (BYTE *)GetModuleHandleA("D2Glide.dll"), *client = (BYTE *)d2.d2client;
    if (!glide) return FALSE;
    for (int i = 0; i < EDGES; i++) {
        BYTE *p = (edges[i].client ? client : glide) + edges[i].at;
        if (p[0] != 0x83 || p[1] != edges[i].reg || p[2] != 0xD1) return FALSE;
    }
    for (int i = 0; i < EDGES; i++) {
        DWORD was;
        BYTE *p = (edges[i].client ? client : glide) + edges[i].at + 2;
        if (!VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &was)) return FALSE;
        edge_at[i] = p;
    }
    return TRUE;
}

/* Between two frames, on the thread that draws. */
static void world_to_edge(BOOL on)
{
    if (on == whole || !edge_at[EDGES - 1]) return;
    whole = on;
    for (int i = 0; i < EDGES; i++) {
        *edge_at[i] = on ? 0x00 : 0xD1;
        FlushInstructionCache(GetCurrentProcess(), edge_at[i], 1);
    }
}

/* --- The map's corner -----------------------------------------------------------------------------
 * The map on the right begins 57 down, under BH's text. Two numbers in D2Client say so: where the map
 * is (+0x5FA6F) and what it is cut to (+0x604B5, which map_shade.c goes by too). The game's messages
 * in the left corner begin at +0x7B765, or lower when portraits are there; they go under the text. */

#define D2C_MAP_TOP      0x5FA6F         /* mov esi, 0x4E */
#define D2C_MAP_CUT      0x604B5         /* mov ecx, 0x39 */
#define D2C_MESSAGES     0x7B765         /* mov [esp+0x20], 0x14; je +8; mov [esp+0x20], 0x5F */
#define D2C_MAP_LEFT     0x11C248
#define D2C_MAP_WAS_LEFT 0x123470        /* when it is another, the map is put anew */
#define MAP_DOWN         57
static BYTE *map_top, *map_cut, *messages;
static BOOL cornered;

static BOOL writable(BYTE *p, int size)
{
    DWORD was;
    return VirtualProtect(p, size, PAGE_EXECUTE_READWRITE, &was);
}

static BOOL find_corner(void)
{
    static const BYTE top[] = { 0xBE, 0x4E, 0, 0, 0 }, cut[] = { 0xB9, 0x39, 0, 0, 0 },
                      message[] = { 0xC7, 0x44, 0x24, 0x20, 0x14, 0, 0, 0, 0x74, 0x08, 0xC7, 0x44, 0x24, 0x20, 0x5F, 0, 0, 0 };
    BYTE *client = (BYTE *)d2.d2client;
    if (memcmp(client + D2C_MAP_TOP, top, sizeof top) || memcmp(client + D2C_MAP_CUT, cut, sizeof cut)
        || memcmp(client + D2C_MESSAGES, message, sizeof message)) return FALSE;
    if (!writable(client + D2C_MAP_TOP, sizeof top) || !writable(client + D2C_MAP_CUT, sizeof cut)
        || !writable(client + D2C_MESSAGES, sizeof message)) return FALSE;
    map_top = client + D2C_MAP_TOP + 1;
    map_cut = client + D2C_MAP_CUT + 1;
    messages = client + D2C_MESSAGES;
    return TRUE;
}

static void put_number(BYTE *at, int number)
{
    if (*(int *)at == number) return;
    *(int *)at = number;
    FlushInstructionCache(GetCurrentProcess(), at, 4);
}

/* Between two frames, on the thread that draws. */
static void map_to_corner(BOOL on)
{
    if (!messages) return;
    if (on != cornered) {
        cornered = on;
        put_number(map_top, on ? 0x4E - MAP_DOWN : 0x4E);
        put_number(map_cut, on ? 0 : MAP_DOWN);
        *D2CLIENT_VAR(int, D2C_MAP_WAS_LEFT) = -1;
    }
    int under = on && text_low ? text_low + 18 : 0;
    put_number(messages + 4, under ? under : 0x14);
    put_number(messages + 14, under > 0x5F ? under : 0x5F);
    text_low = 0;
}

static BOOL installed;

/* From ui_zoom.c at the swap: the next frame's style. */
void hud_frame(void)
{
    end_piece();
    int i = hud_style_get();
    now = &styles[i < 0 || i >= STYLES ? 0 : i];
    world_to_edge(installed && now->ours);
    hud_on = installed && now->ours && *D2CLIENT_VAR(void *, D2C_PLAYER) && !*D2CLIENT_VAR(int, D2C_PANELS_OPEN);
    text_left = hud_on && now->map_corner && messages && !*D2CLIENT_VAR(int, D2C_MAP_LEFT);
    map_to_corner(text_left);
}

#define TWO(a, b) ((void *)(a)), (b)
static const struct { DWORD site, to; void *ours; int left_out; } bar_calls[] = {
    { 0x29294, 0x27290, TWO(hud_stone, STONE) },       { 0x29299, 0x27BD0, TWO(hud_life, LIFE) },
    { 0x2929E, 0x27A90, TWO(hud_mana, MANA) },         { 0x292A3, 0x26970, TWO(hud_experience, EXPERIENCE) },
    { 0x292A8, 0x28320, TWO(hud_run, RUN) },           { 0x292AD, 0x278B0, TWO(hud_stamina, STAMINA) },
    { 0x292B2, 0x26880, TWO(hud_arrow, ARROW) },       { 0x292C1, 0x289A0, TWO(hud_skill_tip, SKILL_TIP) },
    { 0x292F7, 0x267B0, TWO(hud_arrow_tip, ARROW_TIP) }, { 0xC3C01, 0x27590, TWO(hud_numbers, NUMBERS) },
    { 0xC3BDB, 0x50100, TWO(hud_no_stats, NO_STATS) }, { 0xC3BEF, 0x50020, TWO(hud_no_skills, NO_SKILLS) },
};
#define BAR_CALLS (int)(sizeof bar_calls / sizeof bar_calls[0])
#define D2C_BELT_CALL    0x292B7         /* +0x28DC0 */
#define D2C_LEFT_CALL    0x28D49         /* +0x28BC0 */
#define D2C_RIGHT_CALL   0x28DB3
#define D2C_STATS_CALL   0xC3BD4         /* +0x50430: points to spend */
#define D2C_SKILLS_CALL  0xC3BE8         /* +0x501F0 */
#define PD2_STOCK_CALL   0x2EDBEB        /* +0x2EC900 */
#define PD2_DPS_TEXT     0x2EE5D1
#define PD2_BUFFS_CALL   0x2EDBA9        /* +0x2ECB70 */
#define PD2_BUFF_CELL    0x2ECC39        /* +0x322180 */
#define PD2_PAD_CALL     0x2EDBB0        /* +0x2ECE30 */
#define PD2_PAD_CELL     0x2ECFB8        /* +0x3221B0 */

static BYTE *target_of(BYTE *site)
{
    return site[0] == 0xE8 || site[0] == 0xE9 ? site + 5 + *(INT32 *)(site + 1) : NULL;
}

/* From bootstrap's loop until it returns TRUE. Nothing is touched until a style of ours is chosen. */
BOOL hud_install(void)
{
    if (hud_style_get() <= 0) return FALSE;
    HMODULE common = GetModuleHandleA("D2Common.dll"), win = GetModuleHandleA("D2Win.dll"),
            gfx = GetModuleHandleA("D2Gfx.dll"), bh = GetModuleHandleA("BH.dll");
    BYTE *pd2 = (BYTE *)GetModuleHandleA("ProjectDiablo.dll"), *client = (BYTE *)d2.d2client;
    if (!common || !win || !gfx || !pd2 || !client) return FALSE;

    rect = (rect_fn)(void *)GetProcAddress(gfx, MAKEINTRESOURCEA(10014));
    stat_of = (stat_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10973));
    max_life = (of_unit_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10913));
    max_mana = (of_unit_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10186));
    max_level = (of_unit_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10066));
    has_state = (state_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10494));
    experience_at = (experience_fn)(void *)GetProcAddress(common, MAKEINTRESOURCEA(10399));
    colour_of = (colour_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10190));
    set_font = (set_font_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10184));
    draw_text = (draw_text_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10150));
    text_width = (text_width_fn)(void *)GetProcAddress(win, MAKEINTRESOURCEA(10028));

    /* The targets are taken as they are now: SGD2FreeRes and PD2 may have theirs in some. */
    BYTE *belt_to = target_of(client + D2C_BELT_CALL), *left_to = target_of(client + D2C_LEFT_CALL),
         *right_to = target_of(client + D2C_RIGHT_CALL), *stats_to = target_of(client + D2C_STATS_CALL),
         *skills_to = target_of(client + D2C_SKILLS_CALL);
    BOOL ok = rect && stat_of && max_life && max_mana && max_level && has_state && experience_at && colour_of && set_font
              && draw_text && text_width && belt_to && left_to && left_to == right_to && stats_to && skills_to;
    for (int i = 0; ok && i < BAR_CALLS; i++) {
        BYTE *to = target_of(client + bar_calls[i].site);
        ok = to != NULL;
        if (to && to != client + bar_calls[i].to)
            log_line("hud: D2Client +0x%lX goes to %p, not to D2Client's own", (unsigned long)bar_calls[i].site, (void *)to);
    }
    if (!ok) {
        log_line("hud: D2Client's control bar is not as read -- it stays as it is");
        return TRUE;
    }
    BOOL rows = target_of(pd2 + PD2_BUFFS_CALL) == pd2 + 0x2ECB70 && target_of(pd2 + PD2_BUFF_CELL) == pd2 + 0x322180
                && target_of(pd2 + PD2_PAD_CALL) == pd2 + 0x2ECE30 && target_of(pd2 + PD2_PAD_CELL) == pd2 + 0x3221B0
                && target_of(pd2 + PD2_STOCK_CALL) == pd2 + 0x2EC900;
    if (rows) {
        real_buffs = (plain_fn)(void *)(pd2 + 0x2ECB70);
        real_buff_cell = (cell_fn)(void *)(pd2 + 0x322180);
        real_pad_skills = (of_player_fn)(void *)(pd2 + 0x2ECE30);
        real_pad_cell = (cell_fn)(void *)(pd2 + 0x3221B0);
        real_stock = (of_player_fn)(void *)(pd2 + 0x2EC900);
        dps_caller = (DWORD)(pd2 + PD2_DPS_TEXT);
        rows = text_point_call(pd2 + PD2_STOCK_CALL, (void *)stock) && text_point_call(pd2 + PD2_BUFF_CELL, (void *)buff_cell) && text_point_call(pd2 + PD2_BUFFS_CALL, (void *)buffs)
               && text_point_call(pd2 + PD2_PAD_CELL, (void *)pad_cell) && text_point_call(pd2 + PD2_PAD_CALL, (void *)pad_skills);
    }
    if (bh) {
        bh_from = (DWORD)(UINT_PTR)bh;
        bh_to = bh_from + ((IMAGE_NT_HEADERS *)((BYTE *)bh + ((IMAGE_DOS_HEADER *)bh)->e_lfanew))->OptionalHeader.SizeOfImage;
    }
    real_belt = (plain_fn)(void *)belt_to;
    hud_real_skill = left_to;
    real_stat_points = (plain_fn)(void *)stats_to;
    real_skill_points = (plain_fn)(void *)skills_to;
    BOOL world = find_edges(), corner = find_corner();
    ok = text_point_call(client + D2C_BELT_CALL, (void *)belt) && text_point_call(client + D2C_LEFT_CALL, (void *)hud_skill_left)
         && text_point_call(client + D2C_RIGHT_CALL, (void *)hud_skill_right)
         && text_point_call(client + D2C_STATS_CALL, (void *)stat_points)
         && text_point_call(client + D2C_SKILLS_CALL, (void *)skill_points);
    for (int i = 0; ok && i < BAR_CALLS; i++) {
        hud_left_out[bar_calls[i].left_out] = target_of(client + bar_calls[i].site);
        ok = text_point_call(client + bar_calls[i].site, bar_calls[i].ours);
    }
    installed = ok;
    log_line("hud: %s; PD2's buffs, pad skills and potion marks %s; the world %s; the map %s", ok ? "the control bar's calls followed"
             : "VirtualProtect failed -- the control bar stays as it is", rows ? "too" : "NOT as read, they stay where they are",
             world ? "drawn to the screen's edge" : "ends where the bar was: D2Glide is not as read",
             corner ? "up in its corner" : "where it was: D2Client is not as read");
    return TRUE;
}
