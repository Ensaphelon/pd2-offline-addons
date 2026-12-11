#include <windows.h>
#include <string.h>
#include "d2.h"
#include "log.h"

/* Rooms at the edges of a taller picture: see docs/aspect.md, "Rooms at the edges".
 *
 * D2Client draws the floor of the rooms near the player's room, and nothing else: the floor pass
 * (D2Client +0x14050) takes the player's room (D2Common #10331) and walks its list of near rooms
 * (#10383). "Near" is decided once per room, when D2Common builds the list (+0x44DF0): every room
 * of the same level whose gap to this one is under 6 tiles on both axes, so the room itself and
 * the ring around it. Outdoors a room is 8x8 tiles, so the floor reaches at least 8 tiles past the
 * player's room. At 1068x600 that covers the screen. At 1068x800 the top and bottom corners reach
 * further, and there the floor is black until the player walks closer.
 *
 * This widens the lists of the client's rooms, and only the client's: a gap under 10 tiles, which
 * outdoors is two rings. The server keeps its own rooms (a separate DRLG in the same process), so
 * which monsters are active, what the server sends and everything else about play stay as they
 * are. On the client, a longer list does two things through D2's own machinery:
 *   - The rooms of the second ring become "out of sight" rooms when the server sends the first
 *     ring (D2Common's status propagation walks the lists), and D2Client's tick preloads those:
 *     it builds one of their rooms every 5 ticks (D2Common #10715, +0x7C170). Here it is every
 *     tick, for the client only, so a fresh area fills in within about a second.
 *   - The floor pass draws every room in the list that has been built.
 * Outdoor levels meet without a warp (Blood Moor and Cold Plains); D2 links the rooms along such a
 * border through the levels' Vis/Warp entries. The same is done here at the wider gap, so the
 * floor carries on across the border too.
 *
 * The list is built in two steps that both stay D2's: D2Common's builder runs unchanged (it is
 * called from two places, +0x7BFB6 and +0x7C0F9, and both calls go through a thunk), and only then
 * are the extra rooms appended, reallocated with the pool D2 used and sorted with D2's own rule.
 * A list is never changed after it is built: D2 counts each room's references through these lists
 * (wRoomsInList) and undoes them through the same lists. */

#define C_BUILDER          0x45550   /* builds a room's near list; eax = room, ebx = memory pool */
#define C_BUILDER_CALL_1   0x7BFB6   /* from the status propagation */
#define C_BUILDER_CALL_2   0x7C0F9   /* from building a room */
#define C_GAP_CHECK        0x44E38   /* cmp esi, 6 / jge / cmp eax, 6: the gap D2 uses */
#define C_PRELOAD_DEC      0x7C1D9   /* dec byte [drlg+0x45C] in the preload */
#define C_POOL_REALLOC     0x9252    /* Fog's pool realloc, through D2Common's import thunk */
#define C_ALLOC_FILE       0x93340   /* the source file D2Common names with its room lists */
#define C_INIT_LEVEL       0x2E360   /* builds a level's rooms; stdcall (level) */
#define C_VIS_LOOKUP       0x44CE0   /* the level's Vis entries, as D2Common finds them */
#define C_WARP_LOOKUP      0x19950   /* the level's Warp entries */
#define C_LEVEL_DEFS       0xA0B38   /* Levels.txt, 0x9C a record */
#define C_DATA_TABLES      0x99E1C   /* the data tables; +0xC5C is the number of levels */
#define CL_PRELOAD_CALL    0x44B18   /* D2Client's tick: push drlg; call #10715 */

#define ALLOC_LINE         0x314

/* Room2 */
#define R2_NEAR            0x08
#define R2_NEXT            0x24
#define R2_NEAR_COUNT      0x2C
#define R2_X               0x34
#define R2_Y               0x38
#define R2_W               0x3C
#define R2_H               0x40
#define R2_LEVEL           0x58
/* Level */
#define LV_FIRST_ROOM      0x10
#define LV_X               0x1C
#define LV_Y               0x20
#define LV_W               0x24
#define LV_H               0x28
#define LV_NEXT            0x1AC
#define LV_DRLG            0x1B4
#define LV_ID              0x1D0
/* DRLG */
#define DRLG_FLAGS         0x8C      /* bit 0: the client's */
#define DRLG_LINKS         0x90      /* per-game Vis/Warp overrides: id, vis[8] at +4, warp[8] at +0x24, next at +0x44 */
#define DRLG_PRELOAD_WAIT  0x45C
#define DRLG_LEVELS        0x47C
#define DEF_SIZE           0x9C
#define DEF_VIS            0x48
#define DEF_WARP           0x68
#define LEVELS_COUNT       0xC5C

#define VANILLA_REACH      6
#define WIDE_REACH         10
#define MAX_EXTRA          96

#define PTR(base, off) (*(BYTE **)((BYTE *)(base) + (off)))
#define INT(base, off) (*(int *)((BYTE *)(base) + (off)))

typedef void *(__fastcall *pool_realloc_fn)(void *pool, void *block, DWORD size, const char *file,
                                            int line, int zero);
typedef void (__stdcall *init_level_fn)(BYTE *level);
typedef void (__stdcall *drlg_update_fn)(BYTE *drlg);

static BYTE *common;
static pool_realloc_fn pool_realloc;
static init_level_fn init_level;
static drlg_update_fn drlg_update;
static volatile LONG reach = VANILLA_REACH;
static volatile LONG lists_widened, rooms_added, levels_built;

/* The thunk's way back to D2's builder. Not static: the thunk below names it. */
void *edge_rooms_builder;

void __stdcall edge_rooms_extend(BYTE *room, void *pool);
void edge_rooms_thunk(void);
__asm__(
    ".text\n"
    ".globl _edge_rooms_thunk\n"
    "_edge_rooms_thunk:\n\t"
    "pushl %eax\n\t"                       /* the room, which the builder does not keep */
    "call *_edge_rooms_builder\n\t"        /* eax = room, ebx = pool: as D2 called it */
    "popl %eax\n\t"
    "pushl %ebx\n\t"
    "pushl %eax\n\t"
    "call _edge_rooms_extend@8\n\t"
    "ret\n");

/* D2's gap between two boxes along one axis, in its own words (+0x44E06): negative when they
   overlap. */
static int gap(int a, int a_size, int b, int b_size)
{
    return a >= b ? a - b_size - b : b - a_size - a;
}

static BOOL listed(BYTE **list, int count, BYTE *room)
{
    for (int i = 0; i < count; i++)
        if (list[i] == room) return TRUE;
    return FALSE;
}

static void add_near(BYTE *room, BYTE *level, int within, BYTE **old, int count, BYTE **extra, int *added)
{
    for (BYTE *other = PTR(level, LV_FIRST_ROOM); other; other = PTR(other, R2_NEXT)) {
        if (gap(INT(room, R2_X), INT(room, R2_W), INT(other, R2_X), INT(other, R2_W)) >= within) continue;
        if (gap(INT(room, R2_Y), INT(room, R2_H), INT(other, R2_Y), INT(other, R2_H)) >= within) continue;
        if (listed(old, count, other) || listed(extra, *added, other)) continue;
        if (*added == MAX_EXTRA) return;
        extra[(*added)++] = other;
    }
}

/* D2's order for a near list (+0x445A0), kept so the floor is drawn in the order it expects. */
static void sort_like_d2(BYTE **list, int count)
{
    for (int pass = count - 1; pass > 0; pass--)
        for (int i = 0; i < count - 1; i++) {
            BYTE *a = list[i], *b = list[i + 1];
            if (INT(a, R2_X) >= INT(b, R2_X) + INT(b, R2_W) || INT(a, R2_Y) >= INT(b, R2_Y) + INT(b, R2_H)) {
                list[i] = b;
                list[i + 1] = a;
            }
        }
}

/* A level's Vis (or Warp) entries, found the way D2Common finds them (+0x44CE0, +0x19950). */
static const int *level_links(BYTE *drlg, int level_id, BOOL warps)
{
    for (BYTE *entry = PTR(drlg, DRLG_LINKS); entry; entry = PTR(entry, 0x44)) {
        int id = INT(entry, 0);
        if (!id) return NULL;
        if (id == level_id) return (const int *)(entry + (warps ? 0x24 : 0x04));
    }
    BYTE *tables = PTR(common, C_DATA_TABLES), *defs = PTR(common, C_LEVEL_DEFS);
    if (!tables || !defs || level_id < 0 || level_id >= INT(tables, LEVELS_COUNT)) return NULL;
    return (const int *)(defs + level_id * DEF_SIZE + (warps ? DEF_WARP : DEF_VIS));
}

static BYTE *find_level(BYTE *drlg, int level_id)
{
    for (BYTE *level = PTR(drlg, DRLG_LEVELS); level; level = PTR(level, LV_NEXT))
        if (INT(level, LV_ID) == level_id) return level;
    return NULL;
}

/* Runs on the game's thread, after D2's builder, for every room of either DRLG. */
void __stdcall edge_rooms_extend(BYTE *room, void *pool)
{
    int within = reach;
    if (within <= VANILLA_REACH || !room) return;
    BYTE *level = PTR(room, R2_LEVEL);
    BYTE *drlg = level ? PTR(level, LV_DRLG) : NULL;
    if (!drlg || !(INT(drlg, DRLG_FLAGS) & 1)) return;        /* the server's rooms stay as they are */

    BYTE **old = (BYTE **)PTR(room, R2_NEAR);
    int count = INT(room, R2_NEAR_COUNT);
    if (!old || count <= 0) return;

    BYTE *extra[MAX_EXTRA];
    int added = 0;
    add_near(room, level, within, old, count, extra, &added);

    /* Across a border with no warp. A level D2 has not placed yet is left alone; one it has placed
       but not filled is filled, which is what D2 does itself for the rooms along the border. */
    int id = INT(level, LV_ID);
    const int *vis = level_links(drlg, id, FALSE), *warp = level_links(drlg, id, TRUE);
    for (int i = 0; vis && warp && i < 8; i++) {
        if (vis[i] <= 0 || warp[i] != -1) continue;
        BYTE *other = find_level(drlg, vis[i]);
        if (!other || other == level) continue;
        if (gap(INT(room, R2_X), INT(room, R2_W), INT(other, LV_X), INT(other, LV_W)) >= within) continue;
        if (gap(INT(room, R2_Y), INT(room, R2_H), INT(other, LV_Y), INT(other, LV_H)) >= within) continue;
        if (!PTR(other, LV_FIRST_ROOM)) {
            init_level(other);
            InterlockedIncrement(&levels_built);
        }
        add_near(room, other, within, old, count, extra, &added);
    }
    if (!added) return;

    BYTE **list = pool_realloc(pool, old, (DWORD)(count + added) * sizeof *list,
                               (const char *)(common + C_ALLOC_FILE), ALLOC_LINE, 0);
    if (!list) return;
    memcpy(list + count, extra, added * sizeof *extra);
    sort_like_d2(list, count + added);
    PTR(room, R2_NEAR) = (BYTE *)list;
    INT(room, R2_NEAR_COUNT) = count + added;
    InterlockedIncrement(&lists_widened);
    InterlockedExchangeAdd(&rooms_added, added);
}

/* D2Client's tick hands the client's DRLG to D2Common's preload, which builds one waiting room
   when its countdown runs out (5 ticks on the client). With wider lists more rooms wait, so the
   countdown is cut to one tick. */
static void __stdcall preload_update(BYTE *drlg)
{
    if (reach > VANILLA_REACH && drlg && (INT(drlg, DRLG_FLAGS) & 1) && drlg[DRLG_PRELOAD_WAIT] != 1)
        drlg[DRLG_PRELOAD_WAIT] = 1;
    drlg_update(drlg);
}

static BYTE *call_target(BYTE *site)
{
    return site[0] == 0xE8 ? site + 5 + *(int *)(site + 1) : NULL;
}

static BOOL write_call(BYTE *site, void *to)
{
    DWORD previous;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &previous)) return FALSE;
    *(int *)(site + 1) = (int)((BYTE *)to - (site + 5));
    VirtualProtect(site, 5, previous, &previous);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return TRUE;
}

/* TRUE once there is nothing more to do: hooked, or found not to be the build this was read
   from. Called only outside a game. */
BOOL edge_rooms_install(void)
{
    HMODULE module = GetModuleHandleA("D2Common.dll");
    if (!module || !d2.d2client) return FALSE;
    BYTE *c = (BYTE *)module, *client = (BYTE *)d2.d2client;

    static const BYTE builder[] = { 0x51, 0x57, 0x8B, 0xF8, 0x53, 0xE8 };
    static const BYTE gap_check[] = { 0x83, 0xFE, 0x06, 0x7D, 0x05, 0x83, 0xF8, 0x06 };
    static const BYTE preload_dec[] = { 0xFE, 0x8E, 0x5C, 0x04, 0x00, 0x00 };
    static const BYTE init_level_start[] = { 0x56, 0x8B, 0x74, 0x24, 0x08, 0x8B, 0x86, 0xB4, 0x01, 0x00, 0x00 };
    static const BYTE links_start[] = { 0x8B, 0x80, 0x90, 0x00, 0x00, 0x00, 0x85, 0xC0 };
    BYTE *update = call_target(client + CL_PRELOAD_CALL);
    BOOL ok = call_target(c + C_BUILDER_CALL_1) == c + C_BUILDER
              && call_target(c + C_BUILDER_CALL_2) == c + C_BUILDER
              && memcmp(c + C_BUILDER, builder, sizeof builder) == 0
              && memcmp(c + C_GAP_CHECK, gap_check, sizeof gap_check) == 0
              && memcmp(c + C_PRELOAD_DEC, preload_dec, sizeof preload_dec) == 0
              && memcmp(c + C_INIT_LEVEL, init_level_start, sizeof init_level_start) == 0
              && memcmp(c + C_VIS_LOOKUP, links_start, sizeof links_start) == 0
              && memcmp(c + C_WARP_LOOKUP, links_start, sizeof links_start) == 0
              && c[C_VIS_LOOKUP + 0x40] == 0x8D && c[C_VIS_LOOKUP + 0x41] == 0x42 && c[C_VIS_LOOKUP + 0x42] == DEF_VIS
              && c[C_WARP_LOOKUP + 0x40] == 0x8D && c[C_WARP_LOOKUP + 0x41] == 0x42 && c[C_WARP_LOOKUP + 0x42] == DEF_WARP
              && *(DWORD *)(c + C_VIS_LOOKUP + 0x27) == (DWORD)(UINT_PTR)(c + C_DATA_TABLES)
              && *(DWORD *)(c + C_VIS_LOOKUP + 0x2D) == LEVELS_COUNT
              && *(DWORD *)(c + C_VIS_LOOKUP + 0x34) == (DWORD)(UINT_PTR)(c + C_LEVEL_DEFS)
              && *(DWORD *)(c + C_VIS_LOOKUP + 0x3A) == DEF_SIZE
              && c[C_VIS_LOOKUP + 0x63] == 0x83 && c[C_VIS_LOOKUP + 0x65] == 0x04
              && c[C_WARP_LOOKUP + 0x63] == 0x83 && c[C_WARP_LOOKUP + 0x65] == 0x24
              && c[C_POOL_REALLOC] == 0xFF && c[C_POOL_REALLOC + 1] == 0x25
              && client[CL_PRELOAD_CALL - 1] == 0x50 && update;
    if (!ok) {
        log_line("aspect: D2Common or D2Client is not the build the room lists were read from"
                 " -- the rooms at the edges load as the game loads them");
        return TRUE;
    }

    common = c;
    pool_realloc = (pool_realloc_fn)(c + C_POOL_REALLOC);
    init_level = (init_level_fn)(c + C_INIT_LEVEL);
    drlg_update = (drlg_update_fn)update;
    edge_rooms_builder = c + C_BUILDER;
    if (!write_call(c + C_BUILDER_CALL_1, edge_rooms_thunk) || !write_call(c + C_BUILDER_CALL_2, edge_rooms_thunk)
        || !write_call(client + CL_PRELOAD_CALL, preload_update)) {
        log_line("aspect: VirtualProtect failed (%lu) on the room lists", GetLastError());
        return TRUE;
    }
    log_line("aspect: the client's room lists can reach a second ring");
    return TRUE;
}

/* Set in the menus only, so one game's lists are all built alike. */
void edge_rooms_set(BOOL wide)
{
    LONG want = wide ? WIDE_REACH : VANILLA_REACH;
    if (InterlockedExchange(&reach, want) != want)
        log_line("aspect: the floor reaches %s", wide ? "two rings of rooms past the player's (taller picture)"
                                                     : "one ring of rooms past the player's, as D2 has it");
}

/* For the log, once a game is over. */
void edge_rooms_report(void)
{
    LONG lists = InterlockedExchange(&lists_widened, 0), rooms = InterlockedExchange(&rooms_added, 0);
    LONG levels = InterlockedExchange(&levels_built, 0);
    if (lists)
        log_line("aspect: last game, %ld room lists widened by %ld rooms (%ld levels across a border filled early)",
                 lists, rooms, levels);
}
