# Glide cache guard

Status: built 2026-12-11. In the game since 2026-12-11 21:19: it named the culprits (pictures this plugin keeps across games: the item menu's and the deposit button's, below) and the game did not halt. The fix was installed 2026-12-12 10:44. Code: `src/glide_guard.c`.

## The halt

`Unrecoverable internal error 6f8574ae`, D2's Fog report naming line 193, is D2Glide.dll stopping the game at `+0x74AE`. Five of the game's closes between 2026-12-09 and 12-11 were this halt, and one more was on 2026-11-27. They came about once every 1.4 hours of play from the evening of 12-09, against about once in 8 hours before.

Most of them came a few seconds after joining a game, when the area's pictures fill the cache.

## D2Glide's texture cache

Read off D2Glide.dll (1.13c, 98,304 bytes, base `0x6F850000`).

**The pools.** There are three, one for each texture size class, at `+0x16478`, `+0x16498` and `+0x164B8`:

| Offset | Field |
|---|---|
| `+0x00` | block size |
| `+0x04` | capacity |
| `+0x08` | count: slots not on the free list |
| `+0x0C` / `+0x10` | used list, head and tail (least recently used first) |
| `+0x14` / `+0x18` | free list, head and tail |
| `+0x1C` | the slots |

`+0x7670` builds a pool. Slots that would straddle a 2 MB texture boundary are counted but go on neither list. So the rule the halt relies on is **free + count = capacity**.

**A slot**, 0x1C bytes:

| Offset | Field |
|---|---|
| `+0x00` | its index |
| `+0x04` | texture address |
| `+0x08` | owner: the picture's cache entries |
| `+0x0C` | which of the owner's entries |
| `+0x10` | key (the palette it was downloaded with) |
| `+0x14` / `+0x18` | next, prev |

**A picture's entries.** A picture (GfxCell) keeps its cache entries behind its `+0x18`: D2CMP #10098 returns that pointer. There is one pair per draw mode: {size class, slot index + 1}.

**Taking a slot.** `+0x7460` takes the free list's head. When the count equals the capacity it returns 0, and `+0x74E0` evicts least-recently-used slots, clearing their owners' entries through the slot's owner pointer. When the count is below the capacity but the free list is empty, `+0x7460` halts. That is line 193.

## How the books go wrong

Every picture drawn goes through `+0xA560`. At `+0xA610` it reads the slot index from the picture's entry for the draw mode. If there is one, it uses that slot **without checking whose it is**:

- **Same key:** it is moved to the end of the used list by `+0x7850`. That unlinks it wherever it is, so a free slot leaves the free list for the used one, and the count does not change.
- **Another key:** the texture is downloaded into it, and its owner is overwritten.

So one entry naming a slot that is not its picture's is enough. Either a free slot ends up on the used list uncounted, or two pictures share one slot. When the cache next fills, the free list is empty while the count says there is room, and the game halts.

**Which pictures: the item menu's own** (found 2026-12-12 from the guard's log).
- In the session of 2026-12-11 23:43 the guard cleared 14 pictures, all within 5 ms at 00:28:02. Each was 28×28 with one cell, in one block of cell files. That is the item menu's ingredient pictures; the menu was open at that moment.
- The menu had been used in the game before. A Quick Restart came at 00:25:56.
- D2Glide builds its pools anew on every leave and every join. The log shows 255 slots of class 1 at the character screen and 63 in a game.
- The menu loads its pictures once with D2Win #10111 and kept them across games. Their cells still named the last game's slots, which in the new cache belong to other pictures or are free.
- Every halt seen in detail came seconds after joining a game that followed another one in the same process, with the menu used before it.

**And the deposit button** (found 2026-12-12, the session from 09:46).
- One more picture was cleared at 10:39:27, 2.6 seconds after a Quick Restart: 30×26, frame 8 of a 10-frame file.
- It was drawn from `pd2addons.dll` `draw_button`, which is the inventory's deposit button (`compendium_btn`). It is loaded once and kept, like the menu's pictures.
- Its slot was on the free list. That is exactly the uncounted take that ends in the halt.

**Where a picture keeps its slots.**
- D2CMP #10006 readies a cell file: it allocates numdirs × numcells × 0x2C zeroed bytes from Fog and gives each cell its 0x2C at GfxCell `+0x18` (D2CMP `+0x11B20`).
- D2Win #10111, which loads the menu's and the button's pictures, calls #10006 itself (D2Win `+0xA806`). `beam.c` calls it directly for its own art.
- D2Glide reads its {size class, slot + 1} pairs from that block through D2CMP #10098 (`mov eax,[eax+0x18]`). The draw modes go up to 4, so the pairs need 0x28 of the 0x2C bytes.

**The fix.**
- `glide_cache_rebuilt(&seen)` compares the three pools' slot arrays and capacities with the last ones seen. It says once per module when they changed. The check runs at the draw itself, so the first draw in a new game is covered.
- `glide_forget(cell_file)` zeroes each cell's 0x2C block: the picture is as it was before its first draw, and D2Glide takes a slot for it the honest way.
- All three modules that keep cell files across games call them before drawing:
  - `item_menu.c`, the ingredient pictures;
  - `deposit_button.c`, the button;
  - `beam.c`, the beam, jet and slant.
- Nothing is reloaded, so nothing leaks.
- If the block were zeroed while one of its slots in the current cache is still in use, that slot would stay on the used list, counted. The cache would evict it later in the usual way. The books stay right either way.

A related halt, D2CMP line 1525 (`6fe2156f`, D2CMP #10065), is a cell file whose first picture has no cache entries pointer at all. It was seen once, on 2026-12-11, while the ESC menu was drawn. Eviction writes zeros through a stale owner pointer, which could clear such a field. That link is unproven.

## What the guard does

**At the lookup, on every picture drawn.** `+0xA610` (`mov ecx,[eax+ebx*8+4] / test ecx,ecx`) is replaced by a jump. Before those two instructions run, `on_lookup` checks the slot the entry names. The registers there are: eax the picture's entries, ebx the draw mode, esi the pool, ebp the draw's arguments (CellContext first). The slot must be in range and owned by these entries for this draw mode.

If it is not:
- The first 12 such entries are logged. Each line has the picture (size, frame, its cell file and what memory holds it), what the slot really is (another picture's, free, or past the end), and the return addresses on the stack.
- The entry is cleared. D2Glide then takes a fresh slot the ordinary way, and the slot that was named stays with its real owner.

A draw from any thread other than the one that swaps the frames is logged too. Two threads in D2Glide at once would break the lists just as well.

**Between frames, every fourth frame, on the game's thread.** Each pool's lists are walked, checking:
- every link is inside the slots and lands on a slot;
- the back links match;
- each index matches its slot's place;
- there are no loops, and no slot is on both lists;
- the tails are right.

A broken list is logged once. If the lists are sound but free + count ≠ capacity, the count is set to capacity − free and the fix is logged. That is exactly the state line 193 checks.

**At the end.** The exit hook logs how each pool stood: slots, count, free, whether the books add up, and the totals.

The guard checks the bytes it replaces, the function that halts and the address of the pools before anything is written. If D2Glide is a different build, it is left alone.

## Log lines

- `glide cache: watched -- ...`: installed. Tried every 30 frames until D2Glide.dll is loaded.
- `glide cache: class N has S slots of B bytes`: when a pool is built, after each renderer restart.
- `glide cache: picture ... naming slot ... -- cleared, it takes a slot of its own (#n)`, then `glide cache: drawn from: ...`: the answer to "which pictures".
- `glide cache: class N counts ... -- count set to ...`: the count was repaired.
- `glide cache: class N's used/free list is broken: ...`: something wrote over the lists themselves.
- `glide cache: a picture drawn on thread ...`: a second thread was drawing.
- `glide cache: so far ...`: at most once a minute, and only when something changed.
- `glide cache at exit: ...`.

## Checked

A test program loaded a copy of D2Glide.dll with `DONT_RESOLVE_DLL_REFERENCES`, installed the jump, and patched `+0xA616` to return. It then called `+0xA610` with set registers against a fake class-3 pool. Results:
- the guard's signature checks pass on the real file;
- a picture's own slot goes through untouched: ecx = index, ZF = 0;
- another picture's slot, a free slot, and an index past the end are each logged and cleared: ecx = 0, ZF = 1;
- edx, edi and ebp come back unchanged;
- a free slot moved to the used list uncounted gets its count set right, once;
- a loop on the free list is logged once.

It has not yet run in the game.
