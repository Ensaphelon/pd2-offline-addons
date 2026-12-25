#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "d2.h"
#include "log.h"
#include "craft.h"

/* An item put into the game that is running: see docs/give.md.
 *
 * tools/give_item.py takes an item's record out of a mule's .d2s and leaves it in give.txt beside the
 * DLL. The client sees the file and asks the server (button packet, as craft.c); the server reads the
 * record with the routine that reads a character's own items at a join, D2Game +0x54810, into a free
 * cell of the inventory. If asked, it is then put on by PD2's own quick equip: one packet, sent once the
 * client has the item. At the end the client's picture of every item is held against the server's.
 * What came of it goes to give-result.txt, which the tool waits for before it takes the item off the mule.
 * It is an ordinary item of the character's from then on.
 *
 * And back: the same file can ask for an item worn or in the inventory ("take look", then "take out"). A worn
 * one first comes off as the player's two clicks do it, each sent once the client has what the last one did.
 * The server
 * writes its record with the routine a save is written with, D2Common #10987, and with "out" removes the
 * item as a sale does; the record goes to the tool, which puts it on the mule. */

#define D2GAME_READ_ITEMS  0x54810   /* eax: "JM", count, records; ecx: the game; (player, save version, bytes, 0, &read) */
#define D2COMMON_WRITE_ITEM 10987    /* DWORD __stdcall(item, to, room, 1 "JM", 1 and its sockets, 0): bytes */
#define D2C_ITEM_NAME      0x914F0   /* __stdcall (item, to, room): the lines over an item, the lowest first */
#define D2C_PLAYER         0x11BBFC
#define SAVE_VERSION       0x60

#define UNIT_ID        0x0C
#define UNIT_MODE      0x10
#define UNIT_DATA      0x14
#define UNIT_INVENTORY 0x60
#define MODE_STORED    0
#define MODE_WORN      1
#define BODY_LAST      10            /* 11 and 12: the other set of weapons */
#define UNIT_PATH      0x2C
#define PATH_X         0x0C
#define PATH_Y         0x10
#define UNIT_GUID      0x28          /* what the save calls the item's id: D2Common writes it from here (+0x273FF) */
#define DATA_PAGE      0x45
#define PAGE_INVENTORY 0
#define PAGE_CUBE      3
#define DATA_BODY      0x44
#define DATA_NEXT      0x64
#define INV_FIRST      0x0C
#define INV_GRIDS      0x14
#define INV_GRID_COUNT 0x18
#define INV_CURSOR     0x20
#define GRID_INVENTORY 2
#define GRID_SIZE      0x10

/* In the record, counted from its "JM": the cell, four bits each. */
#define BIT_X          65
#define BIT_Y          69

#define ITEM_MAX       2048
#define STALE_MS       60000
#define LATE_MS        3000

typedef DWORD (__stdcall *write_item_fn)(void *item, BYTE *to, DWORD room, BOOL jm, BOOL sockets, BOOL simple);
static BYTE *d2game;
static write_item_fn write_item;
static BOOL ready, name_ok;

struct order {
    char character[20], guid[16], name[64], mule[24];
    char say[96];                /* nothing to do but this on the screen: the tool, once the mule is written */
    int take;                    /* 0 the item is given; 1 only its record is asked for, 2 and the item out of the game */
    int wear, width, height;     /* wear: 0 no, 6 the item's first place, 7 its second, 1 a ring where there is room */
    DWORD bytes;
    BYTE item[ITEM_MAX];         /* the record, and those of what is in its sockets */
};
static struct order order;       /* the server's thread only */
static volatile DWORD given;     /* the item */
static int worn_before;          /* bit 0: a ring on the first finger, bit 1: on the second */
static int worn_where;           /* where the item to be taken off is worn */
enum { IDLE, SHOWING, WEARING, TAKING_OFF, LIFTED, PUT_DOWN, COMPARING };
static volatile LONG step;       /* set by the server when the item is there, then the client's */

/* --- What moved where, on the screen (user, 2026-12-25: to see that it works) ------------------------
 *
 * In the top right corner, one line for each thing moved, until SHOWN_MS after the last. The lines are the
 * client's; what the server has to say waits in "passed" for the client's next frame. */
#define SHOWN_MS       8000
static char lines[GIVE_LINES][GIVE_LINE];
static int line_count;
static DWORD line_at;
static char passed[GIVE_LINE];
static volatile LONG passed_count;

static void tell(const char *fmt, ...)
{
    DWORD now = GetTickCount();
    if (now - line_at > SHOWN_MS) line_count = 0;
    if (line_count == GIVE_LINES) memmove(lines[0], lines[1], sizeof lines[0] * --line_count);
    va_list args;
    va_start(args, fmt);
    _vsnprintf(lines[line_count], GIVE_LINE, fmt, args);
    va_end(args);
    lines[line_count][GIVE_LINE - 1] = '\0';
    log_line("give (shown): %s", lines[line_count++]);
    line_at = now ? now : 1;
}

int give_lines(const char **out)
{
    if (!line_count || GetTickCount() - line_at > SHOWN_MS) return 0;
    for (int i = 0; i < line_count; i++) out[i] = lines[i];
    return line_count;
}

static void pass_on(const char *text)
{
    _snprintf(passed, sizeof passed - 1, "%s", text);
    InterlockedIncrement(&passed_count);
}

/* As the inventory window has them: the character's right hand is on the left. */
static const char *place_name(int body)
{
    static const char *const names[] = { "?", "head", "neck", "armor", "left weapon", "right weapon", "left ring",
                                         "right ring", "belt", "boots", "gloves", "other weapon", "other weapon" };
    return names[body > 0 && body < 13 ? body : 0];
}

/* The name over an item: the last line, without its colours. */
static void item_name(BYTE *item, char *out, size_t size)
{
    static wchar_t text[1024];
    memset(text, 0, sizeof text);
    typedef void (__stdcall *name_fn)(void *item, wchar_t *to, DWORD room);
    if (name_ok) ((name_fn)(void *)D2CLIENT_VAR(BYTE, D2C_ITEM_NAME))(item, text, 512);
    text[1023] = 0;
    size_t n = 0;
    for (const wchar_t *p = text; *p; p++) {
        if (*p == 0xFF && p[1] && p[2]) { p += 2; continue; }
        if (*p == '\n') { if (p[1]) n = 0; continue; }
        if (n + 1 < size) out[n++] = *p < 0x7F && *p >= ' ' ? (char)*p : '?';
    }
    out[n] = '\0';
    if (!n) _snprintf(out, size, "what was there");
}

static void path_of(const char *name, char out[MAX_PATH])
{
    _snprintf(out, MAX_PATH, "%s%s", log_dir(), name);
    out[MAX_PATH - 1] = '\0';
}

static void answer(const char *how, const char *text)
{
    char path[MAX_PATH], part[MAX_PATH];
    path_of("give-result.txt", path);
    path_of("give-result.tmp", part);
    FILE *f = fopen(part, "wb");
    if (f) {
        fprintf(f, "guid %s\r\nresult %s\r\ntext %s\r\n", order.guid, how, text);
        if (order.take && order.bytes) {
            fprintf(f, "item ");
            for (DWORD i = 0; i < order.bytes; i++) fprintf(f, "%02x", order.item[i]);
            fprintf(f, "\r\n");
        }
        fprintf(f, "end\r\n");
        fclose(f);
        DeleteFileA(path);
        MoveFileA(part, path);
    }
    log_line("give: %s (%s, guid %s): %s", how, order.name, order.guid, text);
    if (!strcmp(how, "refused") || !strcmp(how, "unsure")) {
        char line[GIVE_LINE];
        _snprintf(line, sizeof line - 1, "%s: not moved, %s", order.name, text);
        line[sizeof line - 1] = '\0';
        pass_on(line);
    }
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* give.txt, once: it is gone after this, whatever is in it. */
static BOOL read_order(void)
{
    static char line[ITEM_MAX * 2 + 64];
    char path[MAX_PATH];
    path_of("give.txt", path);
    memset(&order, 0, sizeof order);
    order.width = order.height = 1;
    WIN32_FILE_ATTRIBUTE_DATA a;
    FILETIME now;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return FALSE;
    GetSystemTimeAsFileTime(&now);
    ULONGLONG t = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime,
              w = ((ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
    BOOL stale = t > w && (t - w) / 10000 > STALE_MS, whole = FALSE;
    FILE *f = fopen(path, "rb");
    if (!f) return FALSE;
    while (fgets(line, sizeof line, f)) {
        char *end = line + strlen(line);
        while (end > line && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = '\0';
        if (!strncmp(line, "character ", 10)) _snprintf(order.character, sizeof order.character - 1, "%s", line + 10);
        else if (!strncmp(line, "guid ", 5)) _snprintf(order.guid, sizeof order.guid - 1, "%s", line + 5);
        else if (!strncmp(line, "name ", 5)) _snprintf(order.name, sizeof order.name - 1, "%s", line + 5);
        else if (!strncmp(line, "mule ", 5)) _snprintf(order.mule, sizeof order.mule - 1, "%s", line + 5);
        else if (!strncmp(line, "say ", 4)) _snprintf(order.say, sizeof order.say - 1, "%s", line + 4);
        else if (!strncmp(line, "size ", 5)) sscanf(line + 5, "%d %d", &order.width, &order.height);
        else if (!strncmp(line, "wear ", 5)) order.wear = atoi(line + 5);
        else if (!strcmp(line, "take look")) order.take = 1;
        else if (!strcmp(line, "take out")) order.take = 2;
        else if (!strncmp(line, "item ", 5)) {
            const char *p = line + 5;
            for (; order.bytes < ITEM_MAX && hex(p[0]) >= 0 && hex(p[1]) >= 0; p += 2)
                order.item[order.bytes++] = (BYTE)(hex(p[0]) << 4 | hex(p[1]));
            if (*p) order.bytes = 0;
        } else if (!strcmp(line, "end")) whole = TRUE;
    }
    fclose(f);
    DeleteFileA(path);
    if (stale) { log_line("give: give.txt was left from before -- not used"); return FALSE; }
    if (whole && order.say[0]) { pass_on(order.say); return FALSE; }
    if (whole && order.take) { order.bytes = 0; return TRUE; }
    if (!whole || order.bytes < 12 || order.item[0] != 'J' || order.item[1] != 'M') {
        answer("refused", "give.txt is not whole");
        return FALSE;
    }
    return TRUE;
}

/* --- On the server's thread ----------------------------------------------------------------------- */

static BYTE *inventory_of(BYTE *player) { return *(BYTE **)(player + UNIT_INVENTORY); }

static BYTE **grid_cells(BYTE *player, int *w, int *h)
{
    BYTE *inv = inventory_of(player);
    if (!inv || *(int *)(inv + INV_GRID_COUNT) <= GRID_INVENTORY || !*(BYTE **)(inv + INV_GRIDS)) return NULL;
    BYTE *grid = *(BYTE **)(inv + INV_GRIDS) + GRID_INVENTORY * GRID_SIZE;
    *w = grid[8];
    *h = grid[9];
    return *(BYTE ***)(grid + 0x0C);
}

static BOOL free_place(BYTE *player, int width, int height, int *px, int *py)
{
    int w = 0, h = 0;
    BYTE **cells = grid_cells(player, &w, &h);
    if (!cells || width < 1 || height < 1) return FALSE;
    for (int x = 0; x + width <= w; x++)
        for (int y = 0; y + height <= h; y++) {
            BOOL clear = TRUE;
            for (int j = 0; clear && j < height; j++)
                for (int i = 0; i < width; i++) if (cells[(y + j) * w + x + i]) clear = FALSE;
            if (clear && x < 16 && y < 16) { *px = x; *py = y; return TRUE; }
        }
    return FALSE;
}

static BYTE *item_at(BYTE *player, int x, int y)
{
    int w = 0, h = 0;
    BYTE **cells = grid_cells(player, &w, &h);
    return cells && x < w && y < h ? cells[y * w + x] : NULL;
}

static BYTE *worn_at(BYTE *player, int slot)
{
    BYTE *inv = inventory_of(player);
    for (BYTE *it = inv ? *(BYTE **)(inv + INV_FIRST) : NULL; it; it = *(BYTE **)(*(BYTE **)(it + UNIT_DATA) + DATA_NEXT))
        if (*(DWORD *)(it + UNIT_MODE) == MODE_WORN && (*(BYTE **)(it + UNIT_DATA))[DATA_BODY] == slot) return it;
    return NULL;
}

static void set_bits(BYTE *record, int at, int value)
{
    for (int i = 0; i < 4; i++, at++) {
        if (value >> i & 1) record[at / 8] |= (BYTE)(1 << at % 8);
        else record[at / 8] &= (BYTE)~(1 << at % 8);
    }
}

static int read_items(void *game, void *player, const BYTE *list, DWORD bytes)
{
    DWORD read = 0;
    struct { void *player; DWORD version, bytes, corpse; DWORD *read; } a = { player, SAVE_VERSION, bytes, 0, &read };
    int result;
    BYTE *to = d2game + D2GAME_READ_ITEMS;
    __asm__ volatile("pushl 16(%%ebx)\n\tpushl 12(%%ebx)\n\tpushl 8(%%ebx)\n\tpushl 4(%%ebx)\n\tpushl (%%ebx)\n\tcall *%%edx"
                     : "=a"(result), "+c"(game), "+d"(to) : "b"(&a), "0"(list) : "memory", "cc");
    return result;
}

static BYTE *cursor_of(BYTE *player)
{
    BYTE *inv = inventory_of(player);
    return inv ? *(BYTE **)(inv + INV_CURSOR) : NULL;
}

static int cell_x, cell_y;

/* The item and its record in order.item; NULL: refused, and answered so. */
static BYTE *item_and_record(BYTE *player)
{
    DWORD guid = strtoul(order.guid, NULL, 10);
    BYTE *inv = inventory_of(player), *item = NULL;
    int same = 0;
    for (BYTE *it = inv ? *(BYTE **)(inv + INV_FIRST) : NULL; it; it = *(BYTE **)(*(BYTE **)(it + UNIT_DATA) + DATA_NEXT))
        if (*(DWORD *)(it + UNIT_GUID) == guid) { item = it; same++; }
    order.bytes = 0;
    const char *why = NULL;
    if (!guid || !item) why = "the character does not have it";
    else if (same > 1) why = "the character has two with this id";
    else {
        BYTE *data = *(BYTE **)(item + UNIT_DATA);
        DWORD mode = *(DWORD *)(item + UNIT_MODE);
        if (mode == MODE_WORN) {
            if (data[DATA_BODY] < 1 || data[DATA_BODY] > BODY_LAST) why = "it is in the other set of weapons";
        } else if (mode != MODE_STORED || data[DATA_PAGE] != PAGE_INVENTORY) why = "it is neither worn nor in the inventory";
    }
    if (!why && !write_item) why = "the game's writing of items was not found";
    if (why) { answer("refused", why); return NULL; }
    memset(order.item, 0, sizeof order.item);
    DWORD bytes = write_item(item, order.item, sizeof order.item, TRUE, TRUE, FALSE);
    if (bytes < 12 || bytes > sizeof order.item || order.item[0] != 'J' || order.item[1] != 'M') {
        answer("refused", "the game could not write it");
        return NULL;
    }
    order.bytes = bytes;
    return item;
}

/* Out of the inventory and out of the game. The record is in give-result.txt only after the item has
   left, so the tool never has it while the game still does. */
static void take_out(void *game, BYTE *player, BYTE *item)
{
    given = *(DWORD *)(item + UNIT_ID);
    if (!craft_remove_item(game, player, item)) {
        order.bytes = 0;
        InterlockedExchange(&step, IDLE);
        answer("refused", "the item would not leave");
        return;
    }
    log_line("give: %s, item %lu, is out of the game: %lu bytes", order.name, (unsigned long)given, (unsigned long)order.bytes);
    InterlockedExchange(&step, COMPARING);
}

static void take_on_server(void *game, BYTE *player)
{
    BYTE *item = item_and_record(player);
    if (!item) return;
    BOOL worn = *(DWORD *)(item + UNIT_MODE) == MODE_WORN;
    if (worn && (cursor_of(player) || !free_place(player, order.width, order.height, &cell_x, &cell_y))) {
        order.bytes = 0;
        answer("refused", cursor_of(player) ? "something is on the cursor" : "it is worn, and there is no room in the inventory to take it off");
        return;
    }
    if (order.take == 1) { answer("seen", worn ? "worn" : "in the inventory"); return; }
    if (!worn) { take_out(game, player, item); return; }
    given = *(DWORD *)(item + UNIT_ID);
    worn_where = (*(BYTE **)(item + UNIT_DATA))[DATA_BODY];
    InterlockedExchange(&step, TAKING_OFF);
}

void give_on_server(void *game, BYTE *player)
{
    if (!ready || step != IDLE || !player || *(DWORD *)player || !read_order()) return;
    const char *name = *(const char **)(player + UNIT_DATA);
    if (!name || _stricmp(name, order.character)) { answer("refused", "another character is in the game"); return; }
    if (order.take) { take_on_server(game, player); return; }
    if (cursor_of(player)) { answer("refused", "something is on the cursor"); return; }
    if (!free_place(player, order.width, order.height, &cell_x, &cell_y)) { answer("refused", "no room in the inventory"); return; }

    static BYTE list[ITEM_MAX + 4 + 64];
    memset(list, 0, sizeof list);
    memcpy(list, "JM\1\0", 4);
    memcpy(list + 4, order.item, order.bytes);
    set_bits(list + 4, BIT_X, cell_x);
    set_bits(list + 4, BIT_Y, cell_y);
    int result = read_items(game, player, list, order.bytes + 4);
    BYTE *item = item_at(player, cell_x, cell_y);
    if (result || !item) {
        char text[96];
        _snprintf(text, sizeof text, "the game did not take it (%d%s)", result, item ? ", but something lies there" : "");
        answer(item ? "unsure" : "refused", text);
        return;
    }
    DWORD id = *(DWORD *)(item + UNIT_ID);
    log_line("give: %s is item %lu at (%d,%d)", order.name, (unsigned long)id, cell_x, cell_y);
    worn_before = order.wear ? (worn_at(player, 6) ? 1 : 0) | (worn_at(player, 7) ? 2 : 0) : 0;
    given = id;
    InterlockedExchange(&step, order.wear ? SHOWING : COMPARING);
}

/* Every item worn, in the inventory, the belt and the cube, and on the cursor, as one side sees it. The
   stash is left out: the client need not hold all its pages. */
struct seen { DWORD id; BYTE mode, where, x, y; };
#define SEEN_MAX 512
static struct seen server_sees[SEEN_MAX];
static int server_count;
static volatile LONG server_told;                /* changes with every list */

static int look(BYTE *player, struct seen *out)
{
    BYTE *inv = inventory_of(player);
    int n = 0;
    for (BYTE *it = inv ? *(BYTE **)(inv + INV_FIRST) : NULL; it && n < SEEN_MAX;) {
        BYTE *data = *(BYTE **)(it + UNIT_DATA), *path = *(BYTE **)(it + UNIT_PATH);
        if (!data) break;
        struct seen s = { *(DWORD *)(it + UNIT_ID), (BYTE)*(DWORD *)(it + UNIT_MODE), 0, 0, 0 };
        if (s.mode == MODE_WORN) s.where = data[DATA_BODY];
        else if (s.mode == MODE_STORED && path) {
            s.where = data[DATA_PAGE];
            s.x = (BYTE)*(DWORD *)(path + PATH_X);
            s.y = (BYTE)*(DWORD *)(path + PATH_Y);
        }
        if (s.mode != MODE_STORED || s.where == PAGE_INVENTORY || s.where == PAGE_CUBE) out[n++] = s;
        it = *(BYTE **)(data + DATA_NEXT);
    }
    return n;
}

/* What the server has, for the client to hold its own against; before that, once a worn item has been
   taken off, the item itself. */
void give_wear_on_server(void *game, BYTE *player, DWORD id)
{
    (void)id;
    if (!ready || !player || *(DWORD *)player) return;
    if (step == PUT_DOWN) {
        BYTE *item = item_and_record(player);
        if (!item) InterlockedExchange(&step, IDLE);
        else if (*(DWORD *)(item + UNIT_MODE) == MODE_STORED) take_out(game, player, item);
        return;
    }
    server_count = look(player, server_sees);
    InterlockedIncrement(&server_told);
}

/* --- On the client's -------------------------------------------------------------------------------- */

static BYTE *item_of(BYTE *player, DWORD id)
{
    BYTE *inv = inventory_of(player);
    for (BYTE *it = inv ? *(BYTE **)(inv + INV_FIRST) : NULL; it; it = *(BYTE **)(*(BYTE **)(it + UNIT_DATA) + DATA_NEXT))
        if (*(DWORD *)(it + UNIT_ID) == id) return it;
    return NULL;
}

static const struct seen *find_seen(const struct seen *list, int n, DWORD id)
{
    for (int i = 0; i < n; i++) if (list[i].id == id) return &list[i];
    return NULL;
}

/* The first item the two do not have alike; 0: none. */
static DWORD apart(const struct seen *mine, int n)
{
    for (int i = 0; i < n; i++) {
        const struct seen *s = find_seen(server_sees, server_count, mine[i].id);
        if (!s || memcmp(s, &mine[i], sizeof *s)) return mine[i].id;
    }
    for (int i = 0; i < server_count; i++) if (!find_seen(mine, n, server_sees[i].id)) return server_sees[i].id;
    return 0;
}

static void finish(const char *text)
{
    InterlockedExchange(&step, IDLE);
    answer(order.take ? "taken" : "given", text);
    if (text[0] == 'S') tell("%s: the screen is not as the game has it: leave the game and come back", order.name);
}

void give_client_tick(void)
{
    static DWORD looked, since, asked;
    static LONG was, told;
    static struct seen mine[SEEN_MAX], before[SEEN_MAX];
    static int before_count;
    static LONG heard;
    DWORD now = GetTickCount();
    if (!ready || !craft_ready()) return;
    LONG at = step;
    if (at != was) { was = at; since = now; asked = 0; }
    BYTE *player = *D2CLIENT_VAR(BYTE *, D2C_PLAYER);
    if (passed_count != heard) { heard = passed_count; tell("%s", passed); }
    if (at == IDLE) {
        if (!player || now - looked < 500) return;
        looked = now;
        char path[MAX_PATH];
        path_of("give.txt", path);
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) craft_send(0, CRAFT_GIVE);
        return;
    }
    BOOL late = now - since > LATE_MS;
    if (!player || !inventory_of(player)) {
        if (late) finish("the character left the game before it could be looked at");
        return;
    }
    DWORD id = given;
    int n = look(player, mine);
    const struct seen *it = find_seen(mine, n, id);
    if (at == SHOWING) {
        /* The client has it: the one packet PD2 sends for its own quick equip. The server puts the item on
           and what was there into the inventory, and tells the client of it as one thing. */
        if (it && it->mode == MODE_STORED && !cursor_of(player)) {
            BYTE p[9] = { 0x1A };
            DWORD place = order.wear == 7 || (order.wear == 1 && worn_before == 1) ? 0xBB : 0xAA;
            memcpy(p + 1, &id, 4);
            memcpy(p + 5, &place, 4);
            memcpy(before, mine, sizeof before);
            before_count = n;
            tell("%s: mule %s -> inventory", order.name, order.mule);
            InterlockedExchange(&step, WEARING);
            craft_send_packet(p, sizeof p);
            log_line("give (client): the item is here; put on (%s place)", place == 0xAA ? "first" : "second");
        } else if (late) {
            InterlockedExchange(&step, COMPARING);
        }
        return;
    }
    if (at == WEARING) {
        if ((it && it->mode == MODE_WORN) || late) InterlockedExchange(&step, COMPARING);
        return;
    }
    if (at == TAKING_OFF || at == LIFTED || at == PUT_DOWN) {
        /* The two packets of the player's own clicks, on the worn item and then on the free cell. */
        if (late) {
            order.bytes = 0;
            InterlockedExchange(&step, IDLE);
            answer("refused", cursor_of(player) ? "it came off and is on the cursor: put it down" : "it could not be taken off");
        } else if (at == TAKING_OFF) {
            BYTE p[3] = { 0x1C, (BYTE)worn_where, 0 };
            InterlockedExchange(&step, LIFTED);
            craft_send_packet(p, sizeof p);
            log_line("give (client): take item %lu off place %d", (unsigned long)id, worn_where);
            tell("%s: %s -> inventory", order.name, place_name(worn_where));
        } else if (at == LIFTED) {
            BYTE *held = cursor_of(player);
            if (!held || *(DWORD *)(held + UNIT_ID) != id) return;
            DWORD to[4] = { id, (DWORD)cell_x, (DWORD)cell_y, PAGE_INVENTORY };
            BYTE p[17] = { 0x18 };
            memcpy(p + 1, to, sizeof to);
            InterlockedExchange(&step, PUT_DOWN);
            craft_send_packet(p, sizeof p);
        } else if (it && it->mode == MODE_STORED && !cursor_of(player) && (!asked || now - asked > 200)) {
            asked = now ? now : 1;
            craft_send(id, CRAFT_GIVE_WEAR);
        }
        return;
    }
    /* COMPARING: until both have every item alike. */
    if (asked && server_told != told) {
        DWORD other = apart(mine, n);
        if (!other) {
            log_line("give (client): %d items, all as the server has them", n);
            if (!order.take && it && order.wear) {
                for (int i = 0; i < before_count; i++) {
                    const struct seen *now_at = find_seen(mine, n, before[i].id);
                    if (before[i].mode != MODE_WORN || (now_at && now_at->mode == MODE_WORN)) continue;
                    char name[48] = "what was there";
                    BYTE *old = item_of(player, before[i].id);
                    if (old) item_name(old, name, sizeof name);
                    tell("%s: %s -> %s", name, place_name(before[i].where), now_at ? "inventory" : "gone");
                }
                if (it->mode == MODE_WORN) tell("%s: inventory -> %s", order.name, place_name(it->where));
                else tell("%s: stays in the inventory, the game did not let it be worn", order.name);
            } else if (!order.take && it) tell("%s: mule %s -> inventory", order.name, order.mule);
            finish(order.take ? (it ? "but it is still there" : "out of the game") : !it ? "but it is no longer on the character" : it->mode == MODE_WORN ? "worn"
                   : order.wear ? "in the inventory; the game did not let it be worn" : "in the inventory");
            return;
        }
        if (late) {
            const struct seen *m = find_seen(mine, n, other), *s = find_seen(server_sees, server_count, other);
            log_line("give (client): item %lu is NOT as the server has it: here %d/%d (%d,%d), there %d/%d (%d,%d)",
                     (unsigned long)other, m ? m->mode : -1, m ? m->where : -1, m ? m->x : -1, m ? m->y : -1,
                     s ? s->mode : -1, s ? s->where : -1, s ? s->x : -1, s ? s->y : -1);
            finish("SCREEN DIFFERS: leave the game and come back");
            return;
        }
    }
    if (!asked || now - asked > 200) {
        asked = now ? now : 1;
        told = server_told;
        craft_send(id, CRAFT_GIVE_WEAR);
    }
}

/* From bootstrap's loop until it returns TRUE. */
BOOL give_install(void)
{
    HMODULE game = GetModuleHandleA("D2Game.dll");
    if (!game || !craft_ready()) return FALSE;
    static const BYTE opens[] = { 0x83, 0xEC, 0x30, 0x53, 0x8B, 0xD8, 0x66, 0x81, 0x3B, 0x4A, 0x4D, 0x57, 0x8B, 0xF9 };
    d2game = (BYTE *)game;
    if (memcmp(d2game + D2GAME_READ_ITEMS, opens, sizeof opens)) {
        log_line("give: D2Game's reading of saved items is not as read -- off");
        return TRUE;
    }
    static const BYTE namer[] = { 0xB8, 0xCC, 0x1B, 0x00, 0x00, 0xE8 };
    name_ok = d2.d2client && memcmp(D2CLIENT_VAR(BYTE, D2C_ITEM_NAME), namer, sizeof namer) == 0;
    if (!name_ok) log_line("give: D2Client's name of an item is not as read -- the old item is shown without its name");
    HMODULE common = GetModuleHandleA("D2Common.dll");
    static const BYTE writer[] = { 0x8B, 0x44, 0x24, 0x0C, 0x8B, 0x4C, 0x24, 0x08, 0x83, 0xEC, 0x14, 0x50 };
    void *to = common ? (void *)GetProcAddress(common, (LPCSTR)(DWORD_PTR)D2COMMON_WRITE_ITEM) : NULL;
    if (to && memcmp(to, writer, sizeof writer) == 0) write_item = (write_item_fn)to;
    else log_line("give: D2Common's writing of an item is not as read -- nothing can be taken back");
    char path[MAX_PATH];
    path_of("give.txt", path);
    DeleteFileA(path);               /* nothing from before the game */
    ready = TRUE;
    log_line("give: on -- an item left in give.txt goes to the character in the game");
    return TRUE;
}
