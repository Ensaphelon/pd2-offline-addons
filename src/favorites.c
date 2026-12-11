#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "d2.h"
#include "log.h"
#include "craft.h"

/* Favourite items, kept in the item itself (user, 2026-11-26: "any type at all, see them on the
 * site in their own section or by a filter, a mark on the item itself, from both sides" — and, of
 * a shared file, "that won't do: can some bytes of the item's data be given to the mark?").
 *
 * The mark is one bit of the item's flag word, ItemData +0x18: 0x80000000.
 *   * The game saves that word whole: D2Common's item writer (+0x58D70 at 1.13c's base) takes
 *     +0x18, clears 0x80000 (init), sets 0x800000 (just saved) and the compact bit as the item
 *     needs, and writes all 32 bits right after "JM". Its reader ORs the 32 bits it reads back
 *     into +0x18, handling only 0x2000000 (low quality) on its own. So the bit lives as long as
 *     the item does, in a character's save or in the shared stash, moved, dropped or traded.
 *   * Every item has that word, a simple ("compact") one too — a rune, a gem, a potion — so any
 *     item can be marked, each stack on its own.
 *   * Nothing reads the bit. D2Common, D2Game and D2Client never test or set 0x80000000 there, and
 *     neither does ProjectDiablo.dll — which does use 0x20000000 and 0x40000000 of the same word,
 *     so those two are taken (checked 2026-11-26 over their whole disassembly).
 *   * Cain keeps the bits it has no name for (its `flags8` holds 27..31, this one as 0x10) and
 *     writes them back as they were, so pd2-holy-inventory can read it and set it.
 *
 * The game side has two halves:
 *   * the server thread (through craft.c's button packet, like the craft) answers "is this one a
 *     favourite" and toggles it — on the server's unit, the one that is saved;
 *   * the client marks the tooltip: BH.dll's _BHOnProperties@4, which adds the maphack's lines to
 *     the hovered item's description, gets a "Favorite" line after its own when the server has
 *     answered yes for that item. The client asks again whenever the hovered item changes, and
 *     each second while it stays. */

#define ITEMDATA_FLAGS  0x18
#define FAVORITE_BIT    0x80000000u
#define UNIT_ID         0x0C
#define UNIT_DATA       0x14

static DWORD *flags_of(BYTE *item)
{
    BYTE *data = item ? *(BYTE **)(item + UNIT_DATA) : NULL;
    return data ? (DWORD *)(data + ITEMDATA_FLAGS) : NULL;
}

/* Server thread. */
BOOL favorites_is(BYTE *item)
{
    DWORD *flags = flags_of(item);
    return flags && (*flags & FAVORITE_BIT);
}

/* Server thread: favourite or not any more; returns what it is now. */
BOOL favorites_toggle(BYTE *item)
{
    DWORD *flags = flags_of(item);
    if (!flags) return FALSE;
    *flags ^= FAVORITE_BIT;
    BOOL now = (*flags & FAVORITE_BIT) != 0;
    char code[5];
    craft_code_text(item, code);
    log_line("favorites: item %lu '%s' -> %s", (unsigned long)*(DWORD *)(item + UNIT_ID), code,
             now ? "favourite" : "not any more");
    return now;
}

/* --- The answer for the hovered item ------------------------------------------------------------ */

static volatile LONG answer_id = -1, answer_yes;

/* Server thread, for the client's hover question. */
void favorites_answer(BYTE *item, DWORD id)
{
    BOOL yes = item && favorites_is(item);
    InterlockedExchange(&answer_yes, yes);
    InterlockedExchange(&answer_id, (LONG)id);
}

/* Client: the hovered item, once a frame (item_menu.c). Asks when it changes, and again each
   second while it stays. */
void favorites_hover(DWORD id)
{
    static DWORD asked_id, asked_at;
    DWORD now = GetTickCount();
    if (!id) { asked_id = 0; return; }
    if (id == asked_id && now - asked_at < 1000) return;
    asked_id = id;
    asked_at = now;
    craft_send(id, CRAFT_FAVORITE_QUERY);
}

/* --- The mark in the tooltip ------------------------------------------------------------------- */

#define BH_EXPORT "_BHOnProperties@4"
#define D2C_HOVERED_ITEM 0x11BC38
/* `push ebp; mov ebp,esp; and esp,0xfffffff8` — six bytes, ending on an instruction boundary. */
static const BYTE PROLOGUE[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF8 };
typedef void (__stdcall *properties_fn)(wchar_t *text);
static properties_fn original;

/* D2Client's description buffer holds far more than the maphack and this ever add; the line goes
   in only while the text is well short of the smallest size it could be. */
#define TEXT_ROOM 1000

/* The tooltip is drawn bottom up: the last line of this text shows at the top of the properties,
   and the text that follows it in the tooltip (the weapon class line, "Sword Class - Fast Attack
   Speed") is joined straight on after it. The text ends with a newline for that; the mark keeps
   it so, as a line of its own: "...\n" + "Favorite\n". Written as "\nFavorite" it made an empty
   line under it and ran into the weapon class line: "FavoriteSword Class" (user, 2026-12-11). */
static void __stdcall on_properties(wchar_t *text)
{
    original(text);
    if (!text || !d2.d2client) return;
    BYTE *item = *(BYTE **)((BYTE *)d2.d2client + D2C_HOVERED_ITEM);
    if (!item || answer_id != (LONG)*(DWORD *)(item + UNIT_ID) || !answer_yes) return;
    size_t len = wcslen(text);
    static const wchar_t MARK[] = L"\xFF" L"c4Favorite\n";
    BOOL open_line = len > 0 && text[len - 1] != L'\n';
    if (len + open_line + sizeof MARK / sizeof MARK[0] < TEXT_ROOM) {
        if (open_line) wcscat(text, L"\n");
        wcscat(text, MARK);
    }
}

/* From bootstrap's loop until it returns TRUE: needs BH.dll loaded. */
BOOL favorites_install(void)
{
    HMODULE bh = GetModuleHandleA("BH.dll");
    if (!bh) return FALSE;
    BYTE *target = (BYTE *)(void *)GetProcAddress(bh, BH_EXPORT);
    if (!target || memcmp(target, PROLOGUE, sizeof PROLOGUE) != 0) {
        log_line("favorites: no %s with the expected start -- no mark in the tooltip", BH_EXPORT);
        return TRUE;
    }
    BYTE *tramp = VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return TRUE;
    memcpy(tramp, target, sizeof PROLOGUE);
    tramp[sizeof PROLOGUE] = 0xE9;
    LONG back = (LONG)((target + sizeof PROLOGUE) - (tramp + sizeof PROLOGUE + 5));
    memcpy(tramp + sizeof PROLOGUE + 1, &back, 4);
    original = (properties_fn)(void *)tramp;
    DWORD was;
    if (!VirtualProtect(target, sizeof PROLOGUE, PAGE_EXECUTE_READWRITE, &was)) return TRUE;
    LONG to = (LONG)((BYTE *)(void *)on_properties - (target + 5));
    target[0] = 0xE9;
    memcpy(target + 1, &to, 4);
    target[5] = 0x90;
    VirtualProtect(target, sizeof PROLOGUE, was, &was);
    FlushInstructionCache(GetCurrentProcess(), target, sizeof PROLOGUE);
    log_line("favorites: on -- the mark is bit 0x80000000 of the item's flags; shown in BH's tooltip lines");
    return TRUE;
}
