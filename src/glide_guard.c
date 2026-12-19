#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"

/* D2Glide's texture cache, watched and kept whole: see docs/glide-cache.md.
 *
 * "Unrecoverable internal error 6f8574ae" (D2Glide.dll+0x74AE, line 193) is D2Glide's texture
 * cache finding its own books wrong: the count says a slot is free, the free list is empty. Five
 * of the game's closes between 2026-12-09 and 12-11 were this one halt.
 *
 * The cache, read off D2Glide.dll (1.13c, 98 304 bytes, base 0x6F850000):
 *
 *   three pools, one per texture size class, at +0x16478 / +0x16498 / +0x164B8:
 *     +0x00 block size   +0x04 capacity   +0x08 count (slots not on the free list)
 *     +0x0C used head    +0x10 used tail  +0x14 free head   +0x18 free tail   +0x1C the slots
 *   a slot, 0x1C bytes:
 *     +0x00 its index    +0x04 texture address   +0x08 owner (the picture's cache entries)
 *     +0x0C which entry of the owner   +0x10 key   +0x14 next   +0x18 prev
 *   a picture (GfxCell) keeps its cache entries behind +0x18 (D2CMP #10098): per draw mode a
 *   pair {size class, slot index + 1}.
 *
 * The one place a picture's entries are read is +0xA560, called for every picture drawn. At
 * +0xA610 it takes the slot index from the entry and, if there is one, uses that slot without
 * asking whose it is: it moves it to the front of the used list (+0x7850) or, for another
 * palette, downloads into it. Neither checks the slot's owner. A slot index that belongs to
 * another picture, or to a slot back on the free list, is all it takes: the free slot is taken
 * off the free list and onto the used one without being counted, and some frames later the free
 * list runs out while the count still says there is room. That is the halt.
 *
 * So the check goes where the index is read. +0xA610 is `mov ecx,[eax+ebx*8+4] / test ecx,ecx`
 * (eax the picture's entries, ebx the draw mode, esi the pool); a jump there runs on_lookup
 * first. A slot whose owner is not this picture is logged with the picture, where it was drawn
 * from, and what the slot really holds, and the entry is cleared: D2Glide then takes a fresh slot
 * the honest way, and the books stay right.
 *
 * And every few frames, at the frame's end on the game's thread, the pools themselves are walked:
 * the lists well formed, and free + count = capacity. A break is logged once, with what it is. If
 * the lists are sound and only the count has drifted (uncounted slots on the used list), the
 * count is set right, which is the exact state the halt checks. */

#define RVA_HOOK        0xA610   /* mov ecx,[eax+ebx*8+4]; test ecx,ecx */
#define RVA_BACK        0xA616
#define RVA_POOL_LEA    0xA5F2   /* lea esi,[ecx+pools-0x20] */
#define RVA_TAKE_FREE   0x7460   /* the function that halts, at +0x74AE */
#define RVA_POOLS       0x16478
#define POOL_STRIDE     0x20
#define POOLS           3

static const BYTE hook_bytes[] = { 0x8B, 0x4C, 0xD8, 0x04, 0x85, 0xC9 };
static const BYTE take_free_bytes[] = { 0x8B, 0x48, 0x08, 0x3B, 0x48, 0x04, 0x75, 0x03, 0x33, 0xC0,
                                        0xC3, 0x8B, 0x48, 0x14 };

struct slot {
    DWORD index, address, owner, entry, key;
    struct slot *next, *prev;
};

struct pool {
    DWORD block, capacity, count;
    struct slot *used_head, *used_tail, *free_head, *free_tail, *slots;
};

static BYTE *glide;
static struct pool *pools;          /* the three, in D2Glide's .data */
static int state;                   /* 0 not yet, 1 hooked, -1 not this D2Glide */
static DWORD game_thread;

/* --- describing a picture ------------------------------------------------------------------- */

static BOOL safe_read(const void *at, void *into, SIZE_T bytes)
{
    SIZE_T got = 0;
    return at && ReadProcessMemory(GetCurrentProcess(), at, into, bytes, &got) && got == bytes;
}

static void describe(const void *address, char *out, size_t size)
{
    HMODULE m = NULL;
    if (address && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                      | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      (LPCSTR)address, &m) && m) {
        char path[MAX_PATH];
        const char *name = "?";
        if (GetModuleFileNameA(m, path, MAX_PATH)) {
            name = path;
            for (const char *p = path; *p; p++) if (*p == '\\' || *p == '/') name = p + 1;
        }
        _snprintf(out, size, "%s+0x%lX", name, (unsigned long)((const BYTE *)address - (BYTE *)m));
    } else {
        MEMORY_BASIC_INFORMATION mbi;
        if (address && VirtualQuery(address, &mbi, sizeof mbi))
            _snprintf(out, size, "%p (%s, block %p)", address,
                      mbi.State != MEM_COMMIT ? "not committed" : mbi.Type == MEM_PRIVATE ? "private"
                      : mbi.Type == MEM_MAPPED ? "mapped" : "image", mbi.AllocationBase);
        else
            _snprintf(out, size, "%p", address);
    }
    out[size - 1] = '\0';
}

/* Return addresses on the stack: values that point into a module's code (not its data, which
   the stack holds plenty of pointers to as well). */
static void trail(const DWORD *sp, char *out, size_t size, int wanted)
{
    const void *top = ((NT_TIB *)NtCurrentTeb())->StackBase;
    size_t used = 0;
    int found = 0;
    out[0] = '\0';
    for (const DWORD *p = sp; found < wanted && (const void *)(p + 1) <= top && p < sp + 1024; p++) {
        HMODULE m = NULL;
        if (*p < 0x10000 || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                (LPCSTR)(DWORD_PTR)*p, &m) || !m)
            continue;
        if ((DWORD_PTR)*p - (DWORD_PTR)m < 0x1000) continue;
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((const void *)(DWORD_PTR)*p, &mbi, sizeof mbi)
            || !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE
                                | PAGE_EXECUTE_WRITECOPY)))
            continue;
        char at[96];
        describe((const void *)(DWORD_PTR)*p, at, sizeof at);
        int n = _snprintf(out + used, size - used, " %s", at);
        if (n < 0 || (size_t)n >= size - used) break;
        used += (size_t)n;
        found++;
    }
    if (!found) _snprintf(out, size, " (nothing that looks like code)");
    out[size - 1] = '\0';
}

static int pool_class(const struct pool *p)
{
    for (int i = 0; i < POOLS; i++) if (p == &pools[i]) return i + 1;
    return 0;
}

static BOOL on_free_list(const struct pool *p, const struct slot *s)
{
    DWORD steps = 0;
    for (const struct slot *n = p->free_head; n && steps <= p->capacity; n = n->next, steps++) {
        if (n == s) return TRUE;
        if (n < p->slots || n >= p->slots + p->capacity) break;
    }
    return FALSE;
}

/* --- the check where the index is read (drawing thread) ------------------------------------- */

static volatile LONG mismatches, other_threads;
static DWORD last_summary, summarised;

static void report_mismatch(const DWORD *regs, DWORD *entries, DWORD mode, struct pool *pool, DWORD index,
                            const struct slot *s, LONG n)
{
    char what[200], from[700], file_at[120], entries_at[120];
    int cls = pool_class(pool);
    if (!cls)
        _snprintf(what, sizeof what, "size class %lu, which is no pool", (unsigned long)entries[mode * 2]);
    else if (!s)
        _snprintf(what, sizeof what, "slot %lu of class %d, past its %lu slots", (unsigned long)index, cls,
                  (unsigned long)pool->capacity);
    else if (!s->owner)
        _snprintf(what, sizeof what, "slot %lu of class %d, owned by nobody (%s)", (unsigned long)index, cls,
                  on_free_list(pool, s) ? "on the free list" : "on neither list");
    else
        _snprintf(what, sizeof what, "slot %lu of class %d, owned by %p entry %lu (%s)", (unsigned long)index,
                  cls, (void *)(DWORD_PTR)s->owner, (unsigned long)s->entry,
                  on_free_list(pool, s) ? "and on the free list" : "on the used list");
    what[sizeof what - 1] = '\0';

    /* The draw's arguments: ebp points at them, the CellContext first. */
    DWORD ctx = 0, file = 0, cell = 0, frame = 0, head[6] = {0}, size[3] = {0};
    safe_read((const void *)(DWORD_PTR)regs[2], &ctx, 4);
    safe_read((const BYTE *)(DWORD_PTR)ctx + 0x34, &file, 4);
    safe_read((const BYTE *)(DWORD_PTR)ctx + 0x3C, &cell, 4);
    safe_read((const void *)(DWORD_PTR)ctx, &frame, 4);
    safe_read((const void *)(DWORD_PTR)file, head, sizeof head);
    safe_read((const void *)(DWORD_PTR)cell, size, sizeof size);
    describe((const void *)(DWORD_PTR)file, file_at, sizeof file_at);
    describe(entries, entries_at, sizeof entries_at);
    trail((const DWORD *)(DWORD_PTR)(regs[3] + 4), from, sizeof from, 14);

    log_line("glide cache: picture %p (%lux%lu, frame %lu of cell file %s: version %lu, %lu cells) drew in"
             " mode %lu with its entries at %s naming %s -- cleared, it takes a slot of its own (#%ld)",
             (void *)(DWORD_PTR)cell, (unsigned long)size[1], (unsigned long)size[2], (unsigned long)frame,
             file_at, (unsigned long)head[0], (unsigned long)head[5], (unsigned long)mode, entries_at, what,
             (long)n);
    log_line("glide cache: drawn from:%s", from);
}

static void __stdcall on_lookup(DWORD *regs)
{
    /* pushad order: edi esi ebp esp ebx edx ecx eax */
    DWORD *entries = (DWORD *)(DWORD_PTR)regs[7];
    DWORD mode = regs[4];
    struct pool *pool = (struct pool *)(DWORD_PTR)regs[1];

    DWORD tid = GetCurrentThreadId();
    if (tid != game_thread && game_thread) {
        if (InterlockedIncrement(&other_threads) <= 3) {
            char from[700];
            trail((const DWORD *)(DWORD_PTR)(regs[3] + 4), from, sizeof from, 14);
            log_line("glide cache: a picture drawn on thread %lu, not the game's %lu -- two threads in"
                     " D2Glide at once would break the cache:%s", (unsigned long)tid,
                     (unsigned long)game_thread, from);
        }
    }

    DWORD index = entries[mode * 2 + 1];
    if (!index) return;
    const struct slot *s = NULL;
    if (pool_class(pool) && pool->slots && index <= pool->capacity) {
        s = pool->slots + (index - 1);
        if (s->owner == (DWORD)(DWORD_PTR)entries && s->entry == mode) return;   /* its own */
    }
    LONG n = InterlockedIncrement(&mismatches);
    if (n <= 12) report_mismatch(regs, entries, mode, pool, index, s, n);
    /* A size class that is no pool cannot be put right from here (D2Glide has already picked
       the pool from it); anything else can. */
    if (pool_class(pool)) entries[mode * 2 + 1] = 0;
}

/* --- the jump ---------------------------------------------------------------------------------- */

static BOOL install(void)
{
    HMODULE m = GetModuleHandleA("D2Glide.dll");
    if (!m) return FALSE;
    BYTE *base = (BYTE *)m;
    BOOL ok = memcmp(base + RVA_HOOK, hook_bytes, sizeof hook_bytes) == 0
              && memcmp(base + RVA_TAKE_FREE, take_free_bytes, sizeof take_free_bytes) == 0
              && base[RVA_POOL_LEA] == 0x8D && base[RVA_POOL_LEA + 1] == 0xB1
              && *(DWORD *)(base + RVA_POOL_LEA + 2) == (DWORD)(DWORD_PTR)(base + RVA_POOLS - POOL_STRIDE);
    if (!ok) {
        log_line("glide cache: D2Glide.dll at %p is not the build this was read from -- not watched",
                 (void *)base);
        state = -1;
        return TRUE;
    }

    /* pushfd; pushad; push esp; call on_lookup; popad; popfd; <the six bytes>; jmp back */
    BYTE *t = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) { state = -1; return TRUE; }
    BYTE *p = t;
    *p++ = 0x9C;
    *p++ = 0x60;
    *p++ = 0x54;
    *p++ = 0xE8; *(DWORD *)p = (DWORD)((BYTE *)(void *)on_lookup - (p + 4)); p += 4;
    *p++ = 0x61;
    *p++ = 0x9D;
    memcpy(p, hook_bytes, sizeof hook_bytes); p += sizeof hook_bytes;
    *p++ = 0xE9; *(DWORD *)p = (DWORD)((base + RVA_BACK) - (p + 4)); p += 4;
    FlushInstructionCache(GetCurrentProcess(), t, (SIZE_T)(p - t));

    DWORD old;
    BYTE *at = base + RVA_HOOK;
    if (!VirtualProtect(at, sizeof hook_bytes, PAGE_EXECUTE_READWRITE, &old)) { state = -1; return TRUE; }
    BYTE jump[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
    *(DWORD *)(jump + 1) = (DWORD)(t - (at + 5));
    memcpy(at, jump, sizeof jump);
    VirtualProtect(at, sizeof hook_bytes, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof jump);

    glide = base;
    pools = (struct pool *)(base + RVA_POOLS);
    state = 1;
    log_line("glide cache: watched -- a picture naming a slot that is not its own is cleared at"
             " D2Glide+0x%X; the pools at %p are walked every few frames", RVA_HOOK, (void *)pools);
    return TRUE;
}

/* --- walking the pools (game thread, between frames) ------------------------------------------ */

static BYTE *marks;
static DWORD marks_size;
static int broken_told[POOLS];
static DWORD last_shape[POOLS][3];   /* capacity, count, free: logged when the pool is (re)built */
static struct slot *last_slots[POOLS];
static LONG count_fixes;

/* --- pictures kept across games ---------------------------------------------------------------- */

/* D2Glide builds its pools anew on every leave and every join (seen 2026-12-11: 255 slots of class
 * 1 at the character screen, 63 in a game). A picture the game loads for one game is freed with it,
 * but one this plugin loads and keeps keeps its slot numbers too, and in the next cache they name
 * someone else's slot. Both pictures of this kind were caught at it:
 *   - the item menu's ingredient pictures, 14 cleared on 2026-12-12 at 00:28, two minutes after a
 *     Quick Restart (item_menu.c);
 *   - the inventory's deposit button, frame 8 of compendium_btn, cleared at 10:39:27, 2.6 seconds
 *     after one (deposit_button.c).
 * beam.c keeps cell files of its own the same way.
 *
 * Where the slot numbers live: D2CMP #10006, which readies a cell file, gives each cell a zeroed
 * block of 0x2C bytes behind GfxCell +0x18 (D2CMP +0x11B20: numdirs x numcells x 0x2C from Fog's
 * allocator, then `mov [cell+0x18], block` for each), and D2Glide's {size class, slot + 1} pairs
 * are in it (+0xA560 reads them through D2CMP #10098, `mov eax,[eax+0x18]`). Zeroing the block
 * puts a picture back as it was before its first draw: D2Glide takes a slot for it the honest way.
 *
 * So a module that keeps a cell file asks glide_cache_rebuilt() before it draws and, when told,
 * hands each of its cell files to glide_forget(). The pools are compared then and there rather
 * than every few frames, so the first draw in a new game is already covered. */
static volatile LONG rebuilds;
static struct slot *seen_slots[POOLS];
static DWORD seen_capacity[POOLS];

static void notice_rebuild(void)
{
    if (state != 1) return;
    BOOL changed = FALSE;
    for (int k = 0; k < POOLS; k++)
        if (seen_slots[k] != pools[k].slots || seen_capacity[k] != pools[k].capacity) {
            seen_slots[k] = pools[k].slots;
            seen_capacity[k] = pools[k].capacity;
            changed = TRUE;
        }
    if (changed) InterlockedIncrement(&rebuilds);
}

BOOL glide_cache_rebuilt(LONG *seen)
{
    notice_rebuild();
    LONG now = rebuilds;
    if (*seen == now) return FALSE;
    *seen = now;
    return TRUE;
}

#define CELL_CACHE_BYTES 0x2C

int glide_forget(void *cell_file)
{
    BYTE *file = cell_file;
    if (!file || IsBadReadPtr(file, 0x18)) return 0;
    DWORD dirs = *(DWORD *)(file + 0x10), cells = *(DWORD *)(file + 0x14), n = dirs * cells;
    if (!dirs || !cells || n > 1024 || IsBadReadPtr(file + 0x18, n * 4)) return 0;
    int cleared = 0;
    for (DWORD i = 0; i < n; i++) {
        BYTE *cell = ((BYTE **)(file + 0x18))[i];
        if (!cell || IsBadReadPtr(cell, 0x1C)) continue;
        BYTE *block = *(BYTE **)(cell + 0x18);
        if (!block || IsBadWritePtr(block, CELL_CACHE_BYTES)) continue;
        memset(block, 0, CELL_CACHE_BYTES);
        cleared++;
    }
    return cleared;
}

/* Walks one list; 0 if sound. Marks each slot with `mark`. */
static const char *walk(const struct pool *p, struct slot *head, struct slot *tail, BYTE mark,
                        DWORD *length, const struct slot **bad)
{
    const struct slot *prev = NULL;
    DWORD n = 0;
    for (struct slot *s = head; s; s = s->next) {
        *bad = s;
        if (s < p->slots || s >= p->slots + p->capacity) return "a link that leaves the slots";
        if (((const BYTE *)s - (const BYTE *)p->slots) % sizeof(struct slot)) return "a link into the middle of a slot";
        DWORD i = (DWORD)(s - p->slots);
        if (marks[i]) return marks[i] == mark ? "a loop" : "a slot on both lists";
        marks[i] = mark;
        if (s->prev != prev) return "a back link that does not match";
        if (s->index != i) return "a slot whose index is not its place";
        prev = s;
        if (++n > p->capacity) return "more slots than the pool has";
    }
    *bad = prev;
    if (tail != prev) return "a tail that is not the last slot";
    *length = n;
    return NULL;
}

static void check_pool(int k)
{
    struct pool *p = &pools[k];
    if (!p->slots || !p->capacity || p->capacity > 0x100000) return;
    if (last_shape[k][0] != p->capacity || last_slots[k] != p->slots) {
        last_shape[k][0] = p->capacity;
        last_slots[k] = p->slots;
        log_line("glide cache: class %d has %lu slots of %lu bytes", k + 1, (unsigned long)p->capacity,
                 (unsigned long)p->block);
        broken_told[k] = 0;
    }
    if (marks_size < p->capacity) {
        BYTE *grown = realloc(marks, p->capacity);
        if (!grown) return;
        marks = grown;
        marks_size = p->capacity;
    }
    memset(marks, 0, p->capacity);

    DWORD used = 0, free_ = 0;
    const struct slot *bad = NULL;
    const char *why = walk(p, p->used_head, p->used_tail, 1, &used, &bad);
    const char *list = "used";
    if (!why) { why = walk(p, p->free_head, p->free_tail, 2, &free_, &bad); list = "free"; }

    if (why) {
        if (broken_told[k]++ == 0)
            log_line("glide cache: class %d's %s list is broken: %s (slot %p; capacity %lu, count %lu)",
                     k + 1, list, why, (const void *)bad, (unsigned long)p->capacity, (unsigned long)p->count);
        return;
    }
    if (free_ + p->count == p->capacity && used <= p->count) {
        broken_told[k] = 0;
        return;
    }
    /* The lists are sound, only the count is off: slots on the used list it never counted (or
       counted slots that are on neither list). The halt reads exactly this; set it right. */
    LONG n = InterlockedIncrement(&count_fixes);
    if (n <= 12)
        log_line("glide cache: class %d counts %lu of %lu slots taken, but %lu are free (%lu on the used"
                 " list) -- count set to %lu (#%ld)", k + 1, (unsigned long)p->count,
                 (unsigned long)p->capacity, (unsigned long)free_, (unsigned long)used,
                 (unsigned long)(p->capacity - free_), (long)n);
    if (used <= p->capacity - free_) p->count = p->capacity - free_;
}

static void summary(void)
{
    DWORD now = GetTickCount();
    if (now - last_summary < 60000) return;
    last_summary = now;
    LONG m = mismatches, f = count_fixes;
    if ((DWORD)(m + f) == summarised) return;
    summarised = (DWORD)(m + f);
    log_line("glide cache: so far %ld picture(s) cleared of a slot not their own, %ld count(s) set right;"
             " classes %lu/%lu, %lu/%lu, %lu/%lu taken", (long)m, (long)f,
             (unsigned long)pools[0].count, (unsigned long)pools[0].capacity,
             (unsigned long)pools[1].count, (unsigned long)pools[1].capacity,
             (unsigned long)pools[2].count, (unsigned long)pools[2].capacity);
}

/* From the frame hook, on the game's thread. */
void glide_guard_frame(void)
{
    static DWORD frames;
    frames++;
    if (!game_thread) game_thread = GetCurrentThreadId();
    if (state == 0) {
        if (frames % 30 == 1) install();
        return;
    }
    if (state < 0) return;
    if (frames % 4 == 0)
        for (int k = 0; k < POOLS; k++) check_pool(k);
    summary();
}

/* From the exit hook: how the pools stood when the game ended. */
void glide_guard_exit(void)
{
    if (state != 1) return;
    for (int k = 0; k < POOLS; k++) {
        const struct pool *p = &pools[k];
        DWORD free_ = 0;
        const struct slot *s = p->free_head;
        while (s && free_ <= p->capacity && s >= p->slots && s < p->slots + p->capacity) { free_++; s = s->next; }
        log_line("glide cache at exit: class %d: %lu slots, count %lu, %lu on the free list%s", k + 1,
                 (unsigned long)p->capacity, (unsigned long)p->count, (unsigned long)free_,
                 p->slots && free_ + p->count != p->capacity ? " -- the books do not add up" : "");
    }
    log_line("glide cache at exit: %ld picture(s) cleared of a slot not their own, %ld count(s) set right,"
             " %ld draw(s) off the game's thread", (long)mismatches, (long)count_fixes, (long)other_threads);
}
