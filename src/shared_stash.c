#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "log.h"
#include "craft.h"

/* Shared stash: the item menu's line that puts an item from the inventory on a page of the shared
 * stash, wherever the player is.
 *
 * The user (2026-12-12): put the item in the first free place on the shared stash's pages, leaving
 * alone the pages pd2-holy-inventory's setting "Shared-stash pages Sort should always ignore" names,
 * and never on the character's own page.
 *
 * How PD2 keeps its stash pages, read out of ProjectDiablo.dll (season 14):
 *
 *   * Every page is on the player's unit at once. The page showing is inventory page 4, as in the
 *     game without PD2. The others lie on page 5, a big hidden grid (Inventory.txt row 10) cut
 *     into rectangles one page in size (row 12). +0x3827A0(n) gives page n's rectangle's corner,
 *     and +0x382850(x, y) the page a cell of page 5 belongs to.
 *   * Page 0 is the character's own, pages 1..9 the shared stash. Before a save (+0x36EAC0), every
 *     item on page 5 gets its page number in ItemData+0x44. The save writes it where an item's
 *     body slot goes, and pd2-holy-inventory reads it back as "Page n". So its page numbers and
 *     these are the same.
 *   * Player data +0x1B4 is the page showing: 0..16, where 12..16 are the material tabs and 10 and
 *     11 the compendium's. +0x382670(player, page + 1, from_client) changes it in two steps:
 *       - +0x382450 moves page 4's items into the showing page's rectangle;
 *       - +0x382540 moves the new page's items out of its rectangle onto page 4.
 *     A page of 10 or more moves page 9's rectangle, so on a material tab page 4 holds page 9.
 *     On the server it sets +0x1B8, "a change is on its way", and tells the client (packet 0x2D).
 *     The client's handler (+0x393C10) does the same to its own copy and answers with packet 0x5A,
 *     whose handler (+0x396F70) clears +0x1B8. A click on a tab only asks the server (packet 0x55,
 *     +0x2AADD0), and the server's handler (+0x396E50) does nothing while +0x1B8 is set. So an
 *     answer that never comes leaves every tab button dead until the game ends.
 *   * PD2 replaces D2Game's handler for putting the cursor's item down (packet 0x18) with its own
 *     (+0x3944D0). For the stash it asks two things: +0x34C370 must not refuse, and the player must
 *     be in town (#10331, #10057). Then it does what D2Game's handler does: #10012 sets the item's
 *     page and D2Game +0xD76A0 places it. +0x34C2D0 follows.
 *
 * The move goes as a player does it, a step at a time, each once the client has seen the last
 * (see "The move" below for why):
 *   1. find the first shared page, in order, that is not skipped and has room for the item. Its
 *      items are page 4's if it is the one showing, otherwise page 5's inside its rectangle. Show
 *      that page (+0x382670);
 *   2. the client clicks the item (packet 0x19);
 *   3. the client clicks the cell (packet 0x18), which is placed here as PD2's handler does it,
 *      without the town;
 *   4. show the page that was showing, and say where the item is.
 *
 * Pages to skip: shared-stash.txt beside the DLL, a line "skip 8 9 10". pd2-holy-inventory writes
 * it from its setting; without the file no page is skipped. It is read each time, so a change in
 * the setting counts at once. */

/* ProjectDiablo.dll, season 14. */
#define PD2_SHOW_PAGE    0x382670  /* void __fastcall(player, page + 1, from_client), ret 4 */
#define PD2_PAGE_CORNER  0x3827A0  /* DWORD *__fastcall(page): {x, y}, new'd; NULL past the grid */
#define PD2_PAGE_AT      0x382850  /* int __fastcall(x, y): the page a cell of page 5 is on */
#define PD2_DELETE       0x3B799C  /* void __cdecl(pointer, size) */
#define PD2_BEFORE_PUT   0x34C370  /* int __fastcall(game, player): not 0 = refused */
#define PD2_AFTER_PUT    0x34C2D0  /* void __fastcall(game, player) */
#define PD2_CLIENT_SEND  0x5E07EC  /* PD2's pointer to the client's packet send (its +0x3A1CC0 calls it) */

/* D2Game.dll, 1.13c. */
#define D2GAME_ON_PUT    0xCF0E0   /* 0x18, 17 bytes: cursor -> buffer, here only for the inventory */
#define D2GAME_PLACE     0xD76A0   /* BOOL __fastcall(file, line, game, player, id, x, y, 0, 1, 0) */

/* D2Client.dll, 1.13c. Its packet send (+0x143E0, ebx = size; PD2 sends through it too) drops a
   packet the same as the last one it sent within 200 ms (50 for a few kinds). */
#define D2CLIENT_SENT_AT 0x14446   /* sub eax, [the time the last packet went]; the same at -11 */
#define PDATA_PAGE_COMING 0x1B8    /* the server's: a page change is on its way to the client */
#define PAGE_ANSWER      0x5A      /* the client's answer to a page change, one byte */

/* D2Common.dll, 1.13c. */
#define D2COMMON_SET_PAGE  10012   /* void __stdcall(item, page): ItemData+0x45 */
#define D2COMMON_ITEM_TEXT 10695
#define D2COMMON_IS_TYPE   10744   /* BOOL __stdcall(item, ItemTypes row), with the type's parents */

#define UNIT_TXT       0x04
#define UNIT_ID        0x0C
#define UNIT_MODE      0x10
#define UNIT_DATA      0x14
#define UNIT_PATH      0x2C
#define UNIT_INVENTORY 0x60
#define DATA_PAGE      0x45
#define DATA_NEXT      0x64
#define PATH_X         0x0C
#define PATH_Y         0x10
#define INV_FIRST      0x0C
#define INV_CURSOR     0x20
#define TXT_INV_WIDTH  0x10F
#define TXT_INV_HEIGHT 0x110
#define PDATA_PAGE     0x1B4
#define PDATA_SWAPPED  0x1C8       /* page 4 is already in its rectangle: +0x382450 does nothing */
#define INVTXT_PAGE    0xB40       /* Inventory.txt row 12: one stash page */
#define INVTXT_GRID_W  0x10
#define INVTXT_GRID_H  0x11

#define PAGE_INVENTORY 0
#define PAGE_STASH     4
#define PAGE_STORED    5
#define FIRST_SHARED   1
#define LAST_SHARED    9
#define ITEM_ON_CURSOR 4           /* unit mode */
#define PDATA_PD2_CHARMS 0x269     /* PD2's pick (+0x3946B0): when set, a charm below the inventory's */
#define TYPE_CHARM     13          /*   fourth row does not come off (craft.c's sale has the same rule) */

typedef int (__fastcall *packet_fn)(void *game, void *player, const BYTE *pkt, DWORD size);
typedef void (__fastcall *show_page_fn)(BYTE *player, DWORD page_plus_one, DWORD from_client);
typedef DWORD *(__fastcall *page_corner_fn)(DWORD page);
typedef int (__fastcall *page_at_fn)(DWORD x, DWORD y);
typedef void (__cdecl *delete_fn)(void *p, DWORD size);
typedef int (__fastcall *before_put_fn)(void *game, void *player);
typedef void (__fastcall *after_put_fn)(void *game, void *player);
typedef BOOL (__fastcall *place_fn)(const char *file, int line, void *game, void *player, DWORD id,
                                    DWORD x, DWORD y, DWORD a, DWORD b, DWORD c);
typedef void (__stdcall *set_page_fn)(BYTE *item, DWORD page);
typedef BYTE *(__stdcall *item_text_fn)(DWORD index);
typedef BOOL (__stdcall *is_type_fn)(BYTE *item, DWORD type);

static show_page_fn show_page;
static page_corner_fn page_corner;
static page_at_fn page_at;
static delete_fn pd2_delete;
static before_put_fn before_put;
static after_put_fn after_put;
static place_fn place;
static set_page_fn set_page;
static item_text_fn item_text;
static is_type_fn is_type;
static packet_fn on_put;
static BYTE ***inventory_txt;      /* PD2's own variable: **inventory_txt is Inventory.txt's first row */
static BOOL ready;

/* --- Reading units ---------------------------------------------------------------------------- */

static BYTE *data_of(BYTE *item) { return *(BYTE **)(item + UNIT_DATA); }
static int page_of(BYTE *item) { return data_of(item)[DATA_PAGE]; }
static int x_of(BYTE *item) { return (int)*(DWORD *)(*(BYTE **)(item + UNIT_PATH) + PATH_X); }
static int y_of(BYTE *item) { return (int)*(DWORD *)(*(BYTE **)(item + UNIT_PATH) + PATH_Y); }
static DWORD id_of(BYTE *item) { return *(DWORD *)(item + UNIT_ID); }

static BYTE *first_item(BYTE *player)
{
    BYTE *inv = *(BYTE **)(player + UNIT_INVENTORY);
    return inv ? *(BYTE **)(inv + INV_FIRST) : NULL;
}

static BYTE *next_item(BYTE *item) { return *(BYTE **)(data_of(item) + DATA_NEXT); }

static BYTE *cursor_item(BYTE *player)
{
    BYTE *inv = *(BYTE **)(player + UNIT_INVENTORY);
    return inv ? *(BYTE **)(inv + INV_CURSOR) : NULL;
}

static BYTE *player_data(BYTE *player) { return *(BYTE **)(player + UNIT_DATA); }

static void size_of(BYTE *item, int *w, int *h)
{
    BYTE *txt = item_text(*(DWORD *)(item + UNIT_TXT));
    *w = txt ? txt[TXT_INV_WIDTH] : 1;
    *h = txt ? txt[TXT_INV_HEIGHT] : 1;
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
}

static void code_of(BYTE *item, char out[5])
{
    BYTE *txt = item_text(*(DWORD *)(item + UNIT_TXT));
    memcpy(out, txt ? txt + 0x80 : (const BYTE *)"?   ", 4);
    out[4] = '\0';
    for (int i = 3; i >= 0 && out[i] == ' '; i--) out[i] = '\0';
}

/* --- shared-stash.txt ----------------------------------------------------------------------------- */

static BOOL read_skipped(BOOL skip[LAST_SHARED + 1])
{
    memset(skip, 0, sizeof(BOOL) * (LAST_SHARED + 1));
    char path[MAX_PATH];
    _snprintf(path, sizeof path, "%sshared-stash.txt", log_dir());
    path[sizeof path - 1] = '\0';
    FILE *f = fopen(path, "rb");
    if (!f) return FALSE;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (_strnicmp(p, "skip", 4) != 0) continue;
        p += 4;
        for (;;) {
            char *end;
            long n = strtol(p, &end, 10);
            if (end == p) break;
            if (n >= FIRST_SHARED && n <= LAST_SHARED) skip[n] = TRUE;
            p = end;
            while (*p == ' ' || *p == '\t' || *p == ',') p++;
        }
    }
    fclose(f);
    return TRUE;
}

/* --- Where it goes ---------------------------------------------------------------------------- */

typedef struct { int page, x, y; } spot;

#define MAX_GRID 32

/* A page's rectangle on page 5, through PD2's own routine; FALSE for a page past the grid. */
static BOOL corner_of(int page, int *x, int *y)
{
    DWORD *c = page_corner((DWORD)page);
    if (!c) return FALSE;
    *x = (int)c[0];
    *y = (int)c[1];
    pd2_delete(c, 8);
    return TRUE;
}

static BOOL page_size(int *w, int *h)
{
    BYTE *rows = inventory_txt && *inventory_txt ? **inventory_txt : NULL;
    if (!rows) return FALSE;
    *w = rows[INVTXT_PAGE + INVTXT_GRID_W];
    *h = rows[INVTXT_PAGE + INVTXT_GRID_H];
    return *w >= 1 && *h >= 1 && *w <= MAX_GRID && *h <= MAX_GRID;
}

/* The first page, in order, with room for the item: column by column, each from the top, as the
   pages are laid out now. */
static BOOL find_spot(BYTE *player, BYTE *item, spot *out, char *why, size_t n)
{
    BYTE *pdata = player_data(player);
    int w, h, iw, ih;
    if (!pdata || !page_size(&w, &h)) { _snprintf(why, n, "the stash is not readable"); return FALSE; }
    size_of(item, &iw, &ih);
    BOOL skip[LAST_SHARED + 1];
    read_skipped(skip);
    int showing = (int)*(DWORD *)(pdata + PDATA_PAGE);
    int live = showing < 10 ? showing : LAST_SHARED;  /* the page on page 4: +0x382540's rule */
    int tried = 0;
    for (int page = FIRST_SHARED; page <= LAST_SHARED; page++) {
        int ox, oy;
        if (skip[page] || !corner_of(page, &ox, &oy)) continue;
        tried++;
        BYTE used[MAX_GRID][MAX_GRID];
        memset(used, 0, sizeof used);
        for (BYTE *it = first_item(player); it; it = next_item(it)) {
            int pg = page_of(it), x, y;
            if (page == live && pg == PAGE_STASH) {
                x = x_of(it);
                y = y_of(it);
            } else if (pg == PAGE_STORED && page_at((DWORD)x_of(it), (DWORD)y_of(it)) == page) {
                x = x_of(it) - ox;
                y = y_of(it) - oy;
            } else {
                continue;
            }
            int a, b;
            size_of(it, &a, &b);
            for (int i = x; i < x + a; i++)
                for (int j = y; j < y + b; j++)
                    if (i >= 0 && j >= 0 && i < w && j < h) used[i][j] = 1;
        }
        for (int x = 0; x + iw <= w; x++)
            for (int y = 0; y + ih <= h; y++) {
                BOOL free = TRUE;
                for (int i = x; i < x + iw && free; i++)
                    for (int j = y; j < y + ih && free; j++)
                        if (used[i][j]) free = FALSE;
                if (free) {
                    out->page = page;
                    out->x = x;
                    out->y = y;
                    return TRUE;
                }
            }
    }
    if (tried) _snprintf(why, n, "no room on the shared pages");
    else _snprintf(why, n, "every shared page is skipped");
    why[n - 1] = '\0';
    return FALSE;
}

/* --- What the menu shows ---------------------------------------------------------------------- */

/* PD2's pick refuses it, so no move can start. */
static BOOL charm_kept(BYTE *player, BYTE *item)
{
    BYTE *pdata = player_data(player);
    return pdata && *(DWORD *)(pdata + PDATA_PD2_CHARMS) && page_of(item) == PAGE_INVENTORY && y_of(item) > 3
        && is_type(item, TYPE_CHARM);
}

BOOL shared_stash_option(BYTE *player, BYTE *item, craft_option *o)
{
    if (!ready || !player || !item || !data_of(item) || page_of(item) != PAGE_INVENTORY) return FALSE;
    memset(o, 0, sizeof *o);
    o->action = CRAFT_ACTION_STASH;
    _snprintf(o->family, sizeof o->family, "shared stash");
    spot s;
    if (cursor_item(player))
        _snprintf(o->why, sizeof o->why, "put down what is on the cursor");
    else if (charm_kept(player, item))
        _snprintf(o->why, sizeof o->why, "PD2 keeps this charm");
    else if (find_spot(player, item, &s, o->why, sizeof o->why))
        _snprintf(o->effect, sizeof o->effect, "to page %d", s.page);
    o->why[sizeof o->why - 1] = '\0';
    o->effect[sizeof o->effect - 1] = '\0';
    o->possible = o->effect[0] != '\0';
    return TRUE;
}

/* --- Watching what follows (a diagnostic) ------------------------------------------------------
 *
 * Reported 2026-12-12: after a move, the item could not be put back into the inventory. This watch
 * found why (see "The move" below), and stays for the moves made the new way. For three minutes
 * after each move:
 *   - on the server, an item packet the client sends (0x16..0x26) is logged when it names the item
 *     or changes where it is: its words, what the handler returned, and the item before and after;
 *   - on the client, whenever it changes: the client's cursor, the item in the client's list, and
 *     every grid cell of the client's inventory holding it.
 * A cell still holding the item where it no longer is, is the old place kept taken.
 *
 * The inventory's grids, as D2MOO has them: the inventory +0x14 an array of grids, +0x18 how many;
 * a grid is 0x10 bytes, +0x08 width and +0x09 height (bytes), +0x0C its cells (a unit pointer
 * each, row by row). Read with every pointer checked, since this is the first code here to use it. */

#define WATCH_MS        180000
#define INV_GRIDS       0x14
#define INV_GRID_COUNT  0x18
#define GRID_BYTES      0x10
#define GRID_W          0x08
#define GRID_H          0x09
#define GRID_CELLS      0x0C
#define D2GAME_PACKETS  0xFA078    /* {handler, flag} per client packet id (craft.c) */
#define D2CLIENT_PLAYER 0xA4D60    /* BYTE *__stdcall(void), NULL outside a game */
#define FIRST_WATCHED   0x16
#define LAST_WATCHED    0x26

static volatile DWORD watch_id, watch_until;
static BYTE *d2game_base;

static BOOL watching(void) { return watch_id && (LONG)(watch_until - GetTickCount()) > 0; }

static BOOL readable(const void *p, size_t n) { return p && !IsBadReadPtr(p, n); }

static void append(char *out, size_t n, const char *fmt, ...)
{
    size_t len = strlen(out);
    if (len + 1 >= n) return;
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(out + len, n - len, fmt, ap);
    va_end(ap);
    out[n - 1] = '\0';
}

/* Is this cell the item: the same unit, or another unit of the same id ("a copy"). */
static int cell_is(BYTE *cell, BYTE *item, DWORD id)
{
    if (!cell) return 0;
    if (cell == item) return 1;
    if (readable(cell, 0x10) && *(DWORD *)cell == 4 && *(DWORD *)(cell + UNIT_ID) == id) return 2;
    return 0;
}

static void describe_grids(BYTE *inv, BYTE *item, DWORD id, char *out, size_t n)
{
    if (!readable(inv, 0x24)) { append(out, n, " no inventory"); return; }
    BYTE *grids = *(BYTE **)(inv + INV_GRIDS);
    int count = *(int *)(inv + INV_GRID_COUNT);
    if (count < 1 || count > 32 || !readable(grids, (size_t)count * GRID_BYTES)) {
        append(out, n, " grids unreadable (%p, %d)", (void *)grids, count);
        return;
    }
    BOOL any = FALSE;
    for (int g = 0; g < count; g++) {
        BYTE *grid = grids + g * GRID_BYTES;
        int w = grid[GRID_W], h = grid[GRID_H];
        BYTE **cells = *(BYTE ***)(grid + GRID_CELLS);
        if (w < 1 || h < 1 || !readable(cells, (size_t)w * h * sizeof *cells)) continue;
        int same = 0, copy = 0, first = -1;
        BYTE *seen = NULL;
        int seen_k = 0;
        for (int i = 0; i < w * h; i++) {
            /* An item's cells sit side by side: ask once per run of the same unit. */
            if (cells[i] != seen) { seen = cells[i]; seen_k = cell_is(seen, item, id); }
            int k = seen_k;
            if (!k) continue;
            if (first < 0) first = i;
            if (k == 1) same++; else copy++;
        }
        if (!same && !copy) continue;
        any = TRUE;
        append(out, n, " grid %d (%dx%d): %d cell(s) from (%d,%d)", g, w, h, same + copy, first % w, first / w);
        if (copy) append(out, n, " [%d of another unit %p]", copy, (void *)cells[first]);
    }
    if (!any) append(out, n, " in no grid");
}

/* The unit of this id in `inv`'s list, or its cursor; NULL if neither. */
static BYTE *find_in(BYTE *inv, DWORD id, BOOL *on_cursor)
{
    *on_cursor = FALSE;
    if (!readable(inv, 0x24)) return NULL;
    BYTE *cursor = *(BYTE **)(inv + INV_CURSOR);
    if (readable(cursor, 0x30) && *(DWORD *)(cursor + UNIT_ID) == id) { *on_cursor = TRUE; return cursor; }
    int guard = 0;
    for (BYTE *it = *(BYTE **)(inv + INV_FIRST); readable(it, 0x30) && guard < 2000; guard++) {
        if (*(DWORD *)(it + UNIT_ID) == id) return it;
        BYTE *data = data_of(it);
        if (!readable(data, DATA_NEXT + 4)) break;
        it = *(BYTE **)(data + DATA_NEXT);
    }
    return NULL;
}

/* Where `id` is, as one line, from a player's inventory. */
static void describe_item(BYTE *player, DWORD id, char *out, size_t n)
{
    out[0] = '\0';
    BYTE *inv = readable(player, 0x64) ? *(BYTE **)(player + UNIT_INVENTORY) : NULL;
    if (!readable(inv, 0x24)) { append(out, n, "no inventory"); return; }
    BYTE *cursor = *(BYTE **)(inv + INV_CURSOR);
    append(out, n, "cursor %s", cursor ? "" : "empty");
    if (readable(cursor, 0x10)) append(out, n, "item %lu", (unsigned long)*(DWORD *)(cursor + UNIT_ID));
    BOOL on_cursor;
    BYTE *item = find_in(inv, id, &on_cursor);
    if (!item) append(out, n, "; item %lu in neither the list nor the cursor", (unsigned long)id);
    else {
        BYTE *data = data_of(item), *path = *(BYTE **)(item + UNIT_PATH);
        append(out, n, "; item %lu %s mode %lu page %d", (unsigned long)id, on_cursor ? "on the cursor," : "listed,",
            (unsigned long)*(DWORD *)(item + UNIT_MODE), readable(data, 0x48) ? data[DATA_PAGE] : -1);
        if (readable(path, 0x14)) append(out, n, " at (%lu,%lu)", (unsigned long)*(DWORD *)(path + PATH_X),
                                      (unsigned long)*(DWORD *)(path + PATH_Y));
    }
    append(out, n, ";");
    describe_grids(inv, item, id, out, n);
}

static packet_fn watched_handlers[LAST_WATCHED + 1];
static BOOL wrapped;

static int put_in_stash(void *game, BYTE *player);

static int __fastcall watched_packet(void *game, void *player, const BYTE *pkt, DWORD size);

/* Once, on the server thread before the first move: PD2 has long put its handlers in the table by
   then. The 0x18 entry is what step 3 of a move needs; the others are only watched. */
static BOOL wrap_packets(void)
{
    static BOOL tried;
    if (tried) return wrapped;
    tried = TRUE;
    if (!d2game_base) return FALSE;
    int n = 0;
    for (int k = FIRST_WATCHED; k <= LAST_WATCHED; k++) {
        void **slot = (void **)(d2game_base + D2GAME_PACKETS + k * 8);
        if (!*slot || *slot == (void *)watched_packet) continue;
        DWORD was;
        if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &was)) continue;
        watched_handlers[k] = (packet_fn)*slot;
        *slot = (void *)watched_packet;
        VirtualProtect(slot, sizeof *slot, was, &was);
        n++;
    }
    wrapped = watched_handlers[0x18] != NULL;
    log_line("shared stash: %d item packet(s) wrapped%s; each is logged for %d s after a move", n,
             wrapped ? "" : " -- NOT 0x18, so no moves", WATCH_MS / 1000);
    return wrapped;
}

static void watch(BYTE *player, DWORD id)
{
    char now[400];
    describe_item(player, id, now, sizeof now);
    log_line("shared stash (server): after the move: %s", now);
    watch_id = id;
    watch_until = GetTickCount() + WATCH_MS;
}

/* On the client's thread, every frame (item_menu.c). */
typedef BYTE *(__stdcall *player_fn)(void);
static player_fn client_player;

static BYTE *the_client_player(void)
{
    if (!client_player) {
        HMODULE client = GetModuleHandleA("D2Client.dll");
        if (!client) return NULL;
        client_player = (player_fn)(void *)((BYTE *)client + D2CLIENT_PLAYER);
    }
    BYTE *player = client_player();
    return readable(player, 0x64) ? player : NULL;
}

void shared_stash_client_watch(void)
{
    static char last[400];
    static DWORD last_id, last_look;
    if (!watching()) return;
    DWORD tick = GetTickCount();
    if (tick - last_look < 200) return;
    last_look = tick;
    BYTE *player = the_client_player();
    if (!player) return;
    char now[400];
    DWORD id = watch_id;
    describe_item(player, id, now, sizeof now);
    if (id == last_id && strcmp(now, last) == 0) return;
    last_id = id;
    strcpy(last, now);
    log_line("shared stash (client): %s", now);
}

/* --- The move ------------------------------------------------------------------------------------
 *
 * The first version (2026-12-12) did it all on the server within one tick: show the page, pick,
 * place, show the old page again. The client got the lot at once and went its own way. On
 * 2026-12-14 at 14:42:17 a 1x2 charm went from the inventory's (9,2) to page 1's (9,0), with a
 * material tab showing. The server had it right. The client kept its old cells at (9,2) taken and
 * had the charm at page 1's (9,4). So the item could not go back where it had been. Two minutes
 * later the client halted on a packet about an item that was not where its inventory had it:
 * "Unrecoverable internal error 6fb35460", line 3061 (D2Client +0x84FDC: #10646 did not find the
 * item in the inventory).
 *
 * So now it goes as a player does it, each step once the client has seen the last:
 *   1. the menu's button (server): the page and cell are chosen, and that page is shown
 *      (+0x382670) if another is;
 *   2. the client, once that page shows and its cursor is empty, sends packet 0x19: a click on the
 *      item;
 *   3. the client, once the item is on its cursor, sends packet 0x18 to the stash at the cell: a
 *      click there. PD2's handler for it wants town. So the 0x18 entry of D2Game's table is wrapped
 *      here, and for this one packet it does what PD2's handler does once its checks pass (#10012,
 *      D2Game +0xD76A0, +0x34C2D0), without the town check;
 *   4. the client, once the item is off its cursor, or after three seconds at any step, sends the
 *      button again (CRAFT_STASH_DONE). The server puts the item back into the inventory if it is
 *      still on the cursor, shows the page that was showing, and says where the item is.
 * Every packet the client gets is then one it gets when the same is done by hand.
 *
 * The second time (2026-12-14, 20:21 to 20:41): five moves went right, and after the first the
 * stash's tab buttons did nothing. Step 1 and step 4 each change the page, about 100 ms apart, and
 * the client answers each with the same one-byte packet 0x5A. D2Client's send dropped the second
 * as a repeat of the first, so the server's +0x1B8 stayed set and every tab click was ignored. By
 * hand the two changes are never that close. Now the client, as it asks for step 4, takes the
 * time off its last packet, so its answer goes; and after step 4 it looks at the server's +0x1B8
 * once the page shows on both sides, and if the server still waits half a second later, sends the
 * answer again itself. */

enum { MOVE_IDLE, MOVE_SHOWING, MOVE_PICKING, MOVE_PUTTING, MOVE_ENDING };
#define STEP_MS   3000
#define STALE_MS 15000

static struct {
    volatile LONG step;          /* written by both threads, always with InterlockedExchange */
    DWORD id, started;
    void *game;
    spot s;
    int showing, from_x, from_y;
    BOOL switched;
    char code[5];
    volatile LONG put;           /* step 3 on the server: 1 placed, 2 refused */
    char put_why[48];
} mv;

/* After step 4 the client is asked whether its copy of the item is where the server's is: the
   same page and cell, its cells in one grid and nowhere else. If not, the two copies of the
   character have come apart, the case that ended in the halt; the player is told to leave the
   game and come back, and the line refuses moves until they do (a new game). */
static struct {
    volatile LONG on;
    DWORD id, until;
    int page, x, y;
} check;
static volatile LONG apart;      /* set by the client's check; cleared by a move in another game */
static void *apart_game;

/* After step 4's page change: whether the server got the client's answer (see the second time
   above). The server's player data is read on the client's thread; offline both are this
   process. */
#define ANSWER_MS 500
#define ANSWER_GIVE_UP_MS 5000
static struct {
    volatile LONG on;
    BYTE *server_pdata;
    DWORD since, both_showing;
} answer;

/* D2Client's time of the last packet it sent, read out of its send; NULL if the code is not the
   one read. */
static DWORD *sent_at;
static BOOL sent_at_looked;

static DWORD *client_sent_at(void)
{
    if (sent_at_looked) return sent_at;
    HMODULE client = GetModuleHandleA("D2Client.dll");
    if (!client) return NULL;
    sent_at_looked = TRUE;
    BYTE *code = (BYTE *)client + D2CLIENT_SENT_AT;
    if (code[0] == 0x2B && code[1] == 0x05 && code[-11] == 0x2B && code[-10] == 0x05
        && *(DWORD *)(code + 2) == *(DWORD *)(code - 9) && readable(*(DWORD **)(code + 2), 4))
        sent_at = *(DWORD **)(code + 2);
    else
        log_line("shared stash: D2Client's packet send is not the code read -- its repeat check stays as it is");
    return sent_at;
}

static int put_back(void *game, BYTE *player, DWORD id, int x, int y)
{
    BYTE p[17] = { 0x18 };
    DWORD v[4] = { id, (DWORD)x, (DWORD)y, PAGE_INVENTORY };
    memcpy(p + 1, v, sizeof v);
    return on_put(game, player, p, sizeof p);
}

static BOOL show(BYTE *player, int page)
{
    show_page(player, (DWORD)page + 1, 0);
    return (int)*(DWORD *)(player_data(player) + PDATA_PAGE) == page;
}

static int __fastcall watched_packet(void *game, void *player, const BYTE *pkt, DWORD size)
{
    BYTE kind = pkt ? pkt[0] : 0;
    packet_fn handler = kind >= FIRST_WATCHED && kind <= LAST_WATCHED ? watched_handlers[kind] : NULL;
    if (!handler) return 3;
    if (kind == 0x18 && size == 17 && (mv.step == MOVE_PICKING || mv.step == MOVE_PUTTING)) {
        DWORD v[4];
        memcpy(v, pkt + 1, sizeof v);
        if (v[0] == mv.id && v[3] == PAGE_STASH && v[1] == (DWORD)mv.s.x && v[2] == (DWORD)mv.s.y)
            return put_in_stash(game, (BYTE *)player);
    }
    if (!watching()) return handler(game, player, pkt, size);
    char before[400], after[400], words[96] = "";
    BOOL names_it = FALSE;
    describe_item(player, watch_id, before, sizeof before);
    for (DWORD i = 1; i + 4 <= size && i < 1 + 4 * 6; i += 4) {
        DWORD word = *(const DWORD *)(pkt + i);
        if (word == watch_id) names_it = TRUE;
        append(words, sizeof words, " %lu", (unsigned long)word);
    }
    int result = handler(game, player, pkt, size);
    describe_item(player, watch_id, after, sizeof after);
    if (!names_it && strcmp(before, after) == 0) return result;   /* nothing to do with the item */
    log_line("shared stash (server): packet 0x%02X%s -> %d | before: %s | after: %s", kind, words, result, before, after);
    return result;
}

/* Step 3 on the server: the client's own 0x18, handled as PD2's handler does it once its checks
   pass. It returns 0 whatever comes of it: PD2's handler gives 3 when the place fails, a value
   D2Game's dispatcher hands on to its caller, and nothing here needs that. A refused item stays
   on the cursor, and step 4 puts it back into the inventory. */
static int put_in_stash(void *game, BYTE *player)
{
    BYTE *item = cursor_item(player);
    BYTE *pdata = player_data(player);
    const char *why = NULL;
    if (!item || id_of(item) != mv.id) why = "the item is not on the server's cursor";
    else if ((int)*(DWORD *)(pdata + PDATA_PAGE) != mv.s.page) why = "another page is showing";
    else if (before_put(game, player)) why = "PD2 refused the stash";
    else {
        BYTE was = data_of(item)[DATA_PAGE];
        set_page(item, PAGE_STASH);
        if (place("shared_stash.c", __LINE__, game, player, mv.id, (DWORD)mv.s.x, (DWORD)mv.s.y, 0, 1, 0)) {
            after_put(game, player);
        } else {
            set_page(item, was);
            why = "D2Game's place refused";
        }
    }
    _snprintf(mv.put_why, sizeof mv.put_why, "%s", why ? why : "");
    mv.put_why[sizeof mv.put_why - 1] = '\0';
    InterlockedExchange(&mv.put, why ? 2 : 1);
    log_line("shared stash: step 3, the client's put of item %lu at page %d (%d,%d): %s", (unsigned long)mv.id,
             mv.s.page, mv.s.x, mv.s.y, why ? why : "placed");
    return 0;
}

/* Step 1, on the server: the menu's button. Nothing is said when it starts; step 4 says how it went. */
void shared_stash_begin(void *game, BYTE *player, BYTE *item, char *said, size_t n)
{
    said[0] = '\0';
    if (mv.step != MOVE_IDLE && GetTickCount() - mv.started > STALE_MS) {
        log_line("shared stash: the move of item %lu never finished (step %ld) -- forgotten", (unsigned long)mv.id,
                 (long)mv.step);
        InterlockedExchange(&mv.step, MOVE_IDLE);
    }
    if (!ready || !game || !player || !item || !data_of(item) || !player_data(player) || !wrap_packets()) {
        _snprintf(said, n, "shared stash: not available");
        said[n - 1] = '\0';
        return;
    }
    char code[5];
    code_of(item, code);
    DWORD id = id_of(item);
    BYTE *pdata = player_data(player);
    spot s;
    char why[64] = "";
    if (apart && game == apart_game) {
        _snprintf(said, n, "shared stash: off until you leave the game and come back");
    } else if (mv.step != MOVE_IDLE) {
        _snprintf(said, n, "shared stash: still moving the last one");
    } else if (page_of(item) != PAGE_INVENTORY) {
        _snprintf(said, n, "shared stash: only from the inventory");
    } else if (cursor_item(player)) {
        _snprintf(said, n, "shared stash: put down what is on the cursor");
    } else if (charm_kept(player, item)) {
        _snprintf(said, n, "shared stash: PD2 keeps this charm");
    } else if (!find_spot(player, item, &s, why, sizeof why)) {
        _snprintf(said, n, "shared stash: %s", why);
    } else if (*(DWORD *)(pdata + PDATA_SWAPPED)) {
        _snprintf(said, n, "shared stash: the stash is between pages -- try again");
    } else if (before_put(game, player)) {
        _snprintf(said, n, "shared stash: PD2 refuses the stash right now");
    }
    if (said[0]) {
        said[n - 1] = '\0';
        log_line("%s ('%s', item %lu)", said, code, (unsigned long)id);
        return;
    }

    int showing = (int)*(DWORD *)(pdata + PDATA_PAGE);
    BOOL switched = showing != s.page;
    if (switched && !show(player, s.page)) {
        log_line("shared stash: page %d would not show (page %d is showing)", s.page,
                 (int)*(DWORD *)(pdata + PDATA_PAGE));
        _snprintf(said, n, "shared stash: page %d would not open", s.page);
        said[n - 1] = '\0';
        return;
    }
    InterlockedExchange(&apart, 0);
    mv.id = id;
    mv.game = game;
    mv.s = s;
    mv.showing = showing;
    mv.switched = switched;
    mv.from_x = x_of(item);
    mv.from_y = y_of(item);
    memcpy(mv.code, code, sizeof mv.code);
    mv.put = 0;
    mv.put_why[0] = '\0';
    mv.started = GetTickCount();
    InterlockedExchange(&mv.step, MOVE_SHOWING);
    log_line("shared stash: '%s' (item %lu) from the inventory (%d,%d) to page %d (%d,%d); page showing %d%s"
             " -- the client takes the steps", code, (unsigned long)id, mv.from_x, mv.from_y, s.page, s.x, s.y,
             showing, switched ? ", now shown" : "");
}

/* Step 4, on the server: CRAFT_STASH_DONE from the client. */
void shared_stash_finish(void *game, BYTE *player, BYTE *item, DWORD id, char *said, size_t n)
{
    said[0] = '\0';
    if (mv.step == MOVE_IDLE || id != mv.id || !player || !player_data(player)) {
        log_line("shared stash: a finish for item %lu with no move of it under way", (unsigned long)id);
        return;
    }
    BYTE *pdata = player_data(player);
    int back = -1;
    if (item && cursor_item(player) == item) back = put_back(game, player, id, mv.from_x, mv.from_y);
    BOOL returned = !mv.switched || show(player, mv.showing);

    int pg = -1, at_x = -1, at_y = -1, on = -1;
    if (item && data_of(item)) {
        pg = page_of(item);
        at_x = x_of(item);
        at_y = y_of(item);
        on = pg == PAGE_STASH ? (int)*(DWORD *)(pdata + PDATA_PAGE)
           : pg == PAGE_STORED ? page_at((DWORD)at_x, (DWORD)at_y) : -1;
    }
    BOOL stored = (pg == PAGE_STASH || pg == PAGE_STORED) && on == mv.s.page;
    log_line("shared stash: step 4 for '%s' (item %lu): put %s%s%s%s, %s -> now page %d (%d,%d), stash page %d",
             mv.code, (unsigned long)id, mv.put == 1 ? "placed" : mv.put == 2 ? "REFUSED: " : "never seen",
             mv.put == 2 ? mv.put_why : "",
             back >= 0 ? (back == 0 ? ", put back in the inventory" : ", put back REFUSED") : "",
             item ? "" : ", the item is gone",
             returned ? (mv.switched ? "page showing again" : "no page change") : "page showing NOT back",
             pg, at_x, at_y, on);

    if (stored) {
        _snprintf(said, n, "shared stash: page %d", mv.s.page);
        watch(player, id);
        check.id = id;
        check.page = pg;
        check.x = at_x;
        check.y = at_y;
        check.until = GetTickCount() + STEP_MS;
        InterlockedExchange(&check.on, 1);
    } else if (pg == PAGE_INVENTORY) {
        _snprintf(said, n, "shared stash: not moved, the item is in the inventory");
    } else if (item && cursor_item(player) == item) {
        _snprintf(said, n, "shared stash: not moved, the item is on the cursor");
    } else {
        _snprintf(said, n, "shared stash: not where meant -- see the log");
    }
    if (!returned) {
        size_t len = strlen(said);
        _snprintf(said + len, n - len, "; the stash shows page %d", (int)*(DWORD *)(pdata + PDATA_PAGE));
    }
    if (mv.switched) {
        answer.server_pdata = pdata;
        answer.since = GetTickCount();
        answer.both_showing = 0;
        InterlockedExchange(&answer.on, 1);
    }
    said[n - 1] = '\0';
    InterlockedExchange(&mv.step, MOVE_IDLE);
}

/* Steps 2 to 4, on the client's thread, every frame (item_menu.c). */
static void client_ends(const char *how, LONG step_now)
{
    log_line("shared stash (client): step %ld -> finishing: %s", (long)step_now, how);
    if (mv.switched) {
        /* Step 4 changes the page back; the client's answer to it must not be taken for a repeat
           of its answer to step 1's change. */
        DWORD *at = client_sent_at();
        if (at) *at = GetTickCount() - 1000;
    }
    InterlockedExchange(&mv.step, MOVE_ENDING);
    craft_send(mv.id, CRAFT_STASH_DONE);
}

/* The client's copy of the item against the server's (see `check`): NULL when they agree,
   otherwise what differs. */
static const char *client_differs(BYTE *player, DWORD id, int page, int x, int y)
{
    BYTE *inv = *(BYTE **)(player + UNIT_INVENTORY);
    BOOL on_cursor;
    BYTE *item = find_in(inv, id, &on_cursor);
    if (!item) return "not in the client's inventory";
    if (on_cursor) return "on the client's cursor";
    if (!readable(data_of(item), DATA_PAGE + 1) || !readable(*(BYTE **)(item + UNIT_PATH), PATH_Y + 4))
        return "unreadable on the client";
    if (page_of(item) != page || x_of(item) != x || y_of(item) != y) return "at another place on the client";
    BYTE *grids = *(BYTE **)(inv + INV_GRIDS);
    int count = *(int *)(inv + INV_GRID_COUNT);
    if (count < 1 || count > 32 || !readable(grids, (size_t)count * GRID_BYTES)) return NULL;   /* cannot tell */
    int w, h, cells = 0, in_grids = 0;
    size_of(item, &w, &h);
    for (int g = 0; g < count; g++) {
        BYTE *grid = grids + g * GRID_BYTES;
        int gw = grid[GRID_W], gh = grid[GRID_H], here = 0;
        BYTE **cell = *(BYTE ***)(grid + GRID_CELLS);
        if (gw < 1 || gh < 1 || !readable(cell, (size_t)gw * gh * sizeof *cell)) continue;
        for (int i = 0; i < gw * gh; i++) if (cell_is(cell[i], item, id)) here++;
        if (here) { cells += here; in_grids++; }
    }
    if (in_grids > 1) return "in more than one grid on the client";
    if (cells != w * h) return "taking the wrong number of cells on the client";
    return NULL;
}

static void client_check(BYTE *player)
{
    if (!check.on) return;
    const char *differs = client_differs(player, check.id, check.page, check.x, check.y);
    char now[400];
    if (!differs) {
        describe_item(player, check.id, now, sizeof now);
        log_line("shared stash (client): agrees with the server: %s", now);
        InterlockedExchange(&check.on, 0);
    } else if ((LONG)(GetTickCount() - check.until) > 0) {
        describe_item(player, check.id, now, sizeof now);
        log_line("shared stash (client): DISAGREES with the server, item %lu %s (server: page %d at (%d,%d)) -- client: %s",
                 (unsigned long)check.id, differs, check.page, check.x, check.y, now);
        apart_game = mv.game;
        InterlockedExchange(&apart, 1);
        InterlockedExchange(&check.on, 0);
        craft_say("shared stash: something went wrong -- leave the game and come back now");
    }
}

static void client_answer(void)
{
    DWORD now = GetTickCount();
    BYTE *player = the_client_player();
    BYTE *pdata = player ? player_data(player) : NULL;
    BYTE *server = answer.server_pdata;
    if (!readable(pdata, PDATA_PAGE + 4) || !readable(server, PDATA_PAGE_COMING + 4)) {
        InterlockedExchange(&answer.on, 0);
        return;
    }
    int page = (int)*(DWORD *)(pdata + PDATA_PAGE), server_page = (int)*(DWORD *)(server + PDATA_PAGE);
    DWORD coming = *(DWORD *)(server + PDATA_PAGE_COMING);
    if (page == server_page && !coming) {
        log_line("shared stash (client): page %d on both sides, the server got the answer to the change", page);
        InterlockedExchange(&answer.on, 0);
    } else if (page != server_page) {
        answer.both_showing = 0;
        if (now - answer.since > ANSWER_GIVE_UP_MS) {
            log_line("shared stash (client): page %d here, %d on the server, still after %d ms -- not looked at again",
                     page, server_page, ANSWER_GIVE_UP_MS);
            InterlockedExchange(&answer.on, 0);
        }
    } else if (!answer.both_showing) {
        answer.both_showing = now ? now : 1;
    } else if (now - answer.both_showing >= ANSWER_MS) {
        BYTE p[1] = { PAGE_ANSWER };
        craft_send_packet(p, sizeof p);
        log_line("shared stash (client): page %d on both sides, and the server still waited for the client's answer"
                 " %lu ms later -- sent it again (packet 0x5A); without it the stash's tab buttons do nothing", page,
                 (unsigned long)(now - answer.both_showing));
        InterlockedExchange(&answer.on, 0);
    }
}

void shared_stash_client_tick(void)
{
    static LONG seen_step;
    static DWORD since;
    if (check.on) {
        BYTE *player = the_client_player();
        if (player) client_check(player);
    }
    if (answer.on) client_answer();
    LONG step = mv.step;
    if (step == MOVE_IDLE) { seen_step = MOVE_IDLE; return; }
    DWORD now = GetTickCount();
    if (step != seen_step) { seen_step = step; since = now; }
    BOOL late = now - since > STEP_MS;
    BYTE *player = the_client_player();
    if (!player) {
        if (late && step != MOVE_ENDING) client_ends("no player on the client", step);
        return;
    }
    BYTE *inv = *(BYTE **)(player + UNIT_INVENTORY);
    BYTE *cursor = readable(inv, 0x24) ? *(BYTE **)(inv + INV_CURSOR) : NULL;
    DWORD cursor_id = readable(cursor, 0x10) ? id_of(cursor) : 0;
    BYTE *pdata = player_data(player);
    int page = readable(pdata, PDATA_PAGE + 4) ? (int)*(DWORD *)(pdata + PDATA_PAGE) : -1;

    switch (step) {
    case MOVE_SHOWING:
        if (!cursor && (!mv.switched || page == mv.s.page)) {
            BYTE p[5] = { 0x19 };
            memcpy(p + 1, &mv.id, 4);
            InterlockedExchange(&mv.step, MOVE_PICKING);
            craft_send_packet(p, sizeof p);
            log_line("shared stash (client): step 2, page %d showing -- the item onto the cursor", page);
        } else if (late) {
            char how[80];
            _snprintf(how, sizeof how, "page %d did not show (page %d, cursor %s)", mv.s.page, page,
                      cursor ? "busy" : "empty");
            how[sizeof how - 1] = '\0';
            client_ends(how, step);
        }
        break;
    case MOVE_PICKING:
        if (cursor_id == mv.id) {
            BYTE p[17] = { 0x18 };
            DWORD v[4] = { mv.id, (DWORD)mv.s.x, (DWORD)mv.s.y, PAGE_STASH };
            memcpy(p + 1, v, sizeof v);
            InterlockedExchange(&mv.step, MOVE_PUTTING);
            craft_send_packet(p, sizeof p);
            log_line("shared stash (client): step 3, the item is on the cursor -- into page %d (%d,%d)",
                     mv.s.page, mv.s.x, mv.s.y);
        } else if (late) {
            client_ends("the item did not come onto the cursor", step);
        }
        break;
    case MOVE_PUTTING:
        if (mv.put && cursor_id != mv.id) client_ends(mv.put == 1 ? "placed" : "refused", step);
        else if (late) client_ends(mv.put ? "the item stayed on the cursor" : "the server never saw the put", step);
        break;
    default:   /* MOVE_ENDING: the server's step 4 sets it back to idle */
        if (now - since > STALE_MS) {
            log_line("shared stash (client): the server never finished the move of item %lu", (unsigned long)mv.id);
            InterlockedExchange(&mv.step, MOVE_IDLE);
        }
        break;
    }
}

/* --- Installing ------------------------------------------------------------------------------- */

/* Each against the bytes it was read from; an absolute address in the code is skipped (0xFF in the
   mask is a byte to compare), since it moves with the module. */
static BOOL opens_with(const BYTE *at, const BYTE *bytes, const BYTE *mask, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if ((!mask || mask[i]) && at[i] != bytes[i]) return FALSE;
    return TRUE;
}

BOOL shared_stash_install(void)
{
    HMODULE g = GetModuleHandleA("D2Game.dll");
    HMODULE mod = GetModuleHandleA("ProjectDiablo.dll");
    HMODULE common = GetModuleHandleA("D2Common.dll");
    if (!g || !mod || !common) return FALSE;
    BYTE *pd2 = (BYTE *)mod, *game = (BYTE *)g;

    static const BYTE SHOW[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x8B, 0xF1, 0x85, 0xF6, 0x0F, 0x84 };
    static const BYTE SHOW_READS[] = { 0x8B, 0x91, 0xB4, 0x01, 0x00, 0x00 };   /* +0x382697 */
    static const BYTE CORNER[] = { 0x55, 0x8B, 0xEC, 0xA1, 0, 0, 0, 0, 0x83, 0xEC, 0x0C, 0x83, 0xF9, 0x0A, 0x8B, 0x00 };
    static const BYTE CORNER_MASK[] = { 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1 };
    static const BYTE AT[] = { 0x55, 0x8B, 0xEC, 0xA1, 0, 0, 0, 0, 0x83, 0xEC, 0x08, 0x8B, 0x00, 0x53, 0x56, 0x57 };
    static const BYTE FREES[] = { 0x55, 0x8B, 0xEC, 0xFF, 0x75, 0x08, 0xE8 };
    static const BYTE BEFORE[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08, 0x56, 0x8B, 0xF1, 0x57, 0x8B, 0xFA, 0x85, 0xF6 };
    static const BYTE AFTER[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x0C, 0xA1 };
    static const BYTE PLACE[] = { 0x83, 0xEC, 0x08, 0x55, 0x8B, 0x6C, 0x24, 0x10, 0x85, 0xED, 0x56, 0x89, 0x54, 0x24, 0x08 };
    static const BYTE SET_PAGE[] = { 0x8B, 0x44, 0x24, 0x04, 0x85, 0xC0, 0x74, 0x13, 0x83, 0x38, 0x04 };

    BYTE *set = (BYTE *)(void *)GetProcAddress(common, (LPCSTR)(DWORD_PTR)D2COMMON_SET_PAGE);
    item_text = (item_text_fn)(void *)GetProcAddress(common, (LPCSTR)(DWORD_PTR)D2COMMON_ITEM_TEXT);
    is_type = (is_type_fn)(void *)GetProcAddress(common, (LPCSTR)(DWORD_PTR)D2COMMON_IS_TYPE);
    BYTE *corner = pd2 + PD2_PAGE_CORNER;
    if (!set || !item_text || !is_type
        || !opens_with(pd2 + PD2_SHOW_PAGE, SHOW, NULL, sizeof SHOW)
        || !opens_with(pd2 + PD2_SHOW_PAGE + 0x27, SHOW_READS, NULL, sizeof SHOW_READS)
        || !opens_with(corner, CORNER, CORNER_MASK, sizeof CORNER)
        || !opens_with(pd2 + PD2_PAGE_AT, AT, CORNER_MASK, sizeof AT)
        || *(DWORD *)(pd2 + PD2_PAGE_AT + 4) != *(DWORD *)(corner + 4)
        || !opens_with(pd2 + PD2_DELETE, FREES, NULL, sizeof FREES)
        || !opens_with(pd2 + PD2_BEFORE_PUT, BEFORE, NULL, sizeof BEFORE)
        || !opens_with(pd2 + PD2_AFTER_PUT, AFTER, NULL, sizeof AFTER)
        || !opens_with(game + D2GAME_PLACE, PLACE, NULL, sizeof PLACE)
        || !opens_with(set, SET_PAGE, NULL, sizeof SET_PAGE)) {
        log_line("shared stash: ProjectDiablo.dll or a D2 module is not the build this was read from -- off");
        return TRUE;
    }
    show_page = (show_page_fn)(void *)(pd2 + PD2_SHOW_PAGE);
    page_corner = (page_corner_fn)(void *)corner;
    page_at = (page_at_fn)(void *)(pd2 + PD2_PAGE_AT);
    pd2_delete = (delete_fn)(void *)(pd2 + PD2_DELETE);
    before_put = (before_put_fn)(void *)(pd2 + PD2_BEFORE_PUT);
    after_put = (after_put_fn)(void *)(pd2 + PD2_AFTER_PUT);
    place = (place_fn)(void *)(game + D2GAME_PLACE);
    set_page = (set_page_fn)(void *)set;
    on_put = (packet_fn)(void *)(game + D2GAME_ON_PUT);
    d2game_base = game;
    inventory_txt = *(BYTE ****)(corner + 4);
    ready = TRUE;

    BOOL skip[LAST_SHARED + 1];
    char skipped[64] = "";
    BOOL file = read_skipped(skip);
    for (int p = FIRST_SHARED; p <= LAST_SHARED; p++)
        if (skip[p]) _snprintf(skipped + strlen(skipped), sizeof skipped - strlen(skipped), " %d", p);
    log_line("shared stash: on -- pages %d..%d, %s%s", FIRST_SHARED, LAST_SHARED,
             file ? (skipped[0] ? "skipping" : "none skipped") : "no shared-stash.txt, none skipped",
             skipped);
    {
        /* Whether PD2's sends (its tab click, its answer to a page change) go through D2Client's,
           the one that drops repeats (see the second time, under "The move"). */
        HMODULE client = GetModuleHandleA("D2Client.dll");
        DWORD send = *(DWORD *)(pd2 + PD2_CLIENT_SEND);
        if (client && send - (DWORD)(DWORD_PTR)client < 0x200000)
            log_line("shared stash: PD2 sends packets through D2Client +0x%lX", (unsigned long)(send - (DWORD)(DWORD_PTR)client));
        else
            log_line("shared stash: PD2 sends packets through %08lX", (unsigned long)send);
    }
    return TRUE;
}
