# Shared stash

A line of the [item menu](item-menu.md) for an item in the inventory: **Shared stash**, with the page the item will go to. Choosing it puts the item on the first page of the shared stash with room for it. This works anywhere, not only at the stash or in town.

Status: works in the game. The stepped move (2026-12-14 15:04) agreed every time but left the stash's tab buttons dead (see "What went wrong the second time"). The fix, installed 2026-12-14 20:48, was confirmed on 2026-12-16 by nine moves from a material tab, each logging `the server got the answer to the change`.

Code: `src/shared_stash.c`.

## Which page

- **The pages.** The shared stash's pages 1 to 9 are tried in order. The character's own page is never used, and nor are PD2's material tabs or the compendium's.
- **Where on the page.** Column by column, each from the top, the first place the item fits.
- **Pages to skip.** `shared-stash.txt` beside the DLL lists them, as a line like `skip 8 9 10`.
  - pd2-holy-inventory writes it from its setting "Shared-stash pages Sort should always ignore", at startup and whenever settings are saved. Its page numbers are the game's own (see below).
  - The file is read each time, so a change counts at once.
  - Without the file, no page is skipped.
- **When nothing fits.** The line is grey and says why:
  - "no room on the shared pages";
  - "every shared page is skipped";
  - "put down what is on the cursor";
  - "PD2 keeps this charm": PD2's own pick (`+0x3946B0`) refuses a charm below the inventory's fourth row while player data `+0x269` is set.

The line on screen afterwards says where the item went ("shared stash: page 3"). Each move is logged in `pd2addons.log` under `shared stash:`, one line per step. The lines record:
- where the item lay, the page and cell it goes to, and the page that was showing;
- each step the client takes (`shared stash (client): step 2 ...`);
- whether the server placed it (`step 3 ...`);
- where the item is afterwards (`step 4 ...`);
- whether the client's copy agrees (`agrees with the server` or `DISAGREES`);
- whether the server got the client's answer to the page change back (`the server got the answer`, or `sent it again`).

At game start the log also says which routine PD2 sends packets through (`PD2 sends packets through D2Client +0x143E0` is the one that drops repeats).

## How PD2 keeps its stash pages

Read out of ProjectDiablo.dll (season 14), 2026-12-12.

**All pages are on the player at once.**
- The page showing is inventory page 4, as in the game without PD2.
- The others lie on page 5. This is a hidden 127×127 grid (Inventory.txt's `LocalStashPagesSave`), cut into rectangles one page (10×15, `Big Bank Page 1`) in size.
- `+0x3827A0(n)` gives page n's rectangle's corner: pages 0–6 down the first column of rectangles, 7–9 down the second.
- `+0x382850(x, y)` gives the page a cell of page 5 belongs to.

**Page 0 is the character's own; pages 1–9 are the shared stash.**
- Before a save (`+0x36EAC0`), every item on page 5 gets its page number in ItemData `+0x44`, the byte the save writes as an item's body slot.
- Cain reads it back from `pd2_shared.stash` as the "tab", and pd2-holy-inventory shows it as "Page n". So the setting's page numbers are the game's.

**Changing the page.**
- Player data `+0x1B4` is the page showing: 0–16, where 12–16 are the material tabs and 10 and 11 the compendium's.
- `+0x382670(player, page + 1, from_client)` changes it:
  - `+0x382450` moves page 4's items into the showing page's rectangle;
  - `+0x382540` moves the new page's items out of their rectangle onto page 4.
- Any page number of 10 or more moves page 9's rectangle. On a material tab, page 4 therefore holds page 9's items.
- On the server the routine then sets player data `+0x1B8` ("a change is on its way") and sends the client the new page (packet 0x2D). The client's handler (`+0x393C10`) does the same to its own copy and answers with packet 0x5A, one byte. The answer's handler (`+0x396F70`) clears `+0x1B8`.
- A click on a tab only asks the server (packet 0x55, `+0x2AADD0`). The client changes nothing until the answer comes.
- The server's handler for the click (`+0x396E50`) does nothing while `+0x1B8` is set. An answer that never arrives therefore leaves every tab button dead until the game ends.
- PD2 sends both the click and the answer through D2Client's packet send (`+0x143E0`). That send drops a packet identical to the last one it sent if fewer than 200 ms have passed (50 ms for a few packet kinds). The time of the last packet is at D2Client `+0x1234C8`.

**Putting an item down.** PD2 replaces D2Game's handler for packet 0x18 (cursor to a buffer) with its own (`+0x3944D0`). For the stash (buffer 4):
- On a material tab, it deposits the item into the tab.
- It refuses the compendium's pages.
- It asks `+0x34C370`, and refuses if that refuses.
- It wants the player in town (D2Common #10331, #10057).
- Then it does what D2Game's handler does: #10012 sets the item's page, D2Game `+0xD76A0` places the item from the cursor, and `+0x34C2D0` follows.

## The move

### What went wrong the first time

The first version (2026-12-12) did the whole move on the server within one tick: show the page, pick the item, place it, show the old page again.

Reported the same day: the item would not go back into the inventory. On 2026-12-14 the watch (below) showed why, and the game then halted.
- At 14:42:17 a 1×2 charm went from the inventory's (9,2) to page 1's (9,0), with a material tab showing.
- The server's copy was right: page 5 at (9,15), in the 127×127 grid only.
- The client's copy was not:
  - The charm's two cells in the inventory grid at (9,2) were still held by it. So the old place stayed taken.
  - It also had the charm at (9,19), four rows lower than the server.
- At 14:44:20 the game halted: "Unrecoverable internal error 6fb35460", line 3061.
  - That is D2Client's item packet handler (`+0x84F00`).
  - A packet came about an item the client counts as the player's. D2Common #10646 (remove from an inventory) then refused it: the item's ItemData `+0x5C` was not the player's inventory.
  - Which item it was is not known. The process ended before the server's log line.

### How it goes now

As a player does it, each step once the client has seen the last.

1. **The button (server).** The page and cell are chosen as above, and that page is shown (`+0x382670`) if another is showing.
2. **The client picks the item.** Once that page shows and the client's cursor is empty, the client sends packet 0x19 for the item. This is what a click on the item sends.
   - D2Client's click (`+0x96E00`) sends the same packet. Locally it only sets a "waiting" flag and starts the item's highlight. The item itself moves when the server answers.
   - The server handles the packet with PD2's own pick handler.
3. **The client puts it down.** Once the item is on the client's cursor, the client sends packet 0x18 for page 4 at the cell. This is what a click on the stash sends.
   - PD2's handler for it wants town. So D2Game's packet-table entry for 0x18 is wrapped.
   - For this one packet (this item, this cell, page 4, during a move), the wrapper does what PD2's handler does once its checks pass: `+0x34C370`, #10012, D2Game `+0xD76A0`, then `+0x34C2D0`.
   - The wrapper returns 0 either way. If the place is refused, the item stays on the cursor.
4. **The finish (server).** The client sends the button again (`CRAFT_STASH_DONE`) once the item is off its cursor, or after three seconds at any step. The server then:
   - puts the item back into the inventory if it is still on the cursor;
   - shows the page that was showing;
   - says where the item is.

Every packet the client gets is then one it gets when the same is done by hand.

**The client's check.** After step 4, the client compares its copy of the item with the server's: the same page and cell, its cells in one grid only, and as many cells as the item's size.
- If they agree within three seconds, the log says `agrees with the server`.
- If not, the log says `DISAGREES` with both pictures. The screen says "something went wrong -- leave the game and come back now". The line then refuses moves until another game.

Not done while the stash is in the middle of a change: player data `+0x1C8` set means page 4 is already in its rectangle.

### What went wrong the second time

The stepped move was tried on 2026-12-14 between 20:21 and 20:41. All five moves agreed. After the first one, the stash's tab buttons did nothing.

The cause: step 1 changes the page and step 4 changes it back, 80–125 ms apart in the log. The client answers each change with the same one-byte packet 0x5A. D2Client's send dropped the second answer as a repeat of the first. The server's `+0x1B8` stayed set, and every tab click after that was ignored. Our own page changes still worked, because they call `+0x382670` directly. Changing tabs by hand never puts two changes that close together. Leaving the game clears the flag, since the player data is made anew.

The fix has two parts:
- **Before step 4.** When the client asks for step 4, it puts the time of its last packet a second back. Its answer to the change back is then sent.
- **After step 4.** The client waits until both sides show the same page, then reads the server's `+0x1B8`. If it is clear, the log says `the server got the answer to the change`. If it is still set half a second later, the client sends the answer itself, straight through D2Net, and the log says `sent it again`. If the two pages still differ after five seconds, it stops looking.

### The watch

For three minutes after each move, `pd2addons.log` also gets two kinds of line.
- `shared stash (server): packet 0x.. ...`: an item packet the client sends (0x16–0x26) that names the item or changes where it is. The line shows the packet's words, the handler's result, and the item before and after.
- `shared stash (client): ...`: whenever the client's picture changes. It shows the client's cursor, the item in its list, and every cell of its inventory grids holding the item. A cell held by another unit of the same id is shown as such.

The grid layout is D2MOO's, and the game's own logs agree with it:
- the inventory: `+0x14` grids, `+0x18` their count;
- a grid: 0x10 bytes, `+0x08` width, `+0x09` height, `+0x0C` cells.

In PD2 grid 2 is the inventory (10×8) and grid 7 is page 5 (127×127).

## Checked

**Before use.** Every routine is compared against the bytes it was read from. Absolute addresses inside them are skipped, since those move with the module. If PD2 or a D2 module differs, the line stays off and the log says so.

**In a harness**, on 2026-12-12. A test program mapped the real ProjectDiablo.dll, D2Game.dll and D2Common.dll without their imports. It ran PD2's own page routines on fake units, with a 127×127 / 10×15 Inventory.txt. Results:
- The signature checks pass.
- PD2's corners and its cell-to-page routine agree for pages 0–9. Pages 10 and 11 land on 9.
- Choosing a page and cell worked in each case tried:
  - an empty stash;
  - a full page on page 5;
  - the page showing on page 4;
  - a 2×4 item needing two columns;
  - a material tab showing, where page 9 is read from page 4;
  - every page skipped;
  - `skip 9, 10`;
  - no file.
- The menu line shows for an item in the inventory and not for one in the stash. It is grey with something on the cursor.

**The stepped move, in the harness**, on 2026-12-14. The fakes were: PD2's page change, which moves the items between page 4 and the rectangles as described above; the place; the put-back; and the packets sent. The checks:
- **The whole move.** Each step sends the right packet only when the one before has shown on the client. The server places the item, and the old page shows again. The item ends on page 5 inside page 1's rectangle, and the line says "page 1".
- **The client's check.** It agrees when the item is where the server has it. With a cell still held at the old place, it says DISAGREES once the three seconds are up. After that the same game refuses moves, and another game moves again.
- **A refused place.** The item stays on the cursor. The client finishes after three seconds, and the item goes back to its cell in the inventory.
- **Other packets.** Another 0x18, or any 0x18 with no move under way, goes to the handler as before.
- **A charm PD2 keeps.** The line is grey with "PD2 keeps this charm", and the move refuses it.

**In the game**, on 2026-12-14 from 20:21 to 20:41, five moves from a material tab to pages 1–3 all agreed. The tab buttons then did not work (see "What went wrong the second time").

**The answer to the page change, in the harness**, on 2026-12-14:
- Asking for step 4 puts the client's last packet time a second back.
- After step 4 nothing is sent while the server's flag is set for less than half a second. After that, one byte 0x5A is sent. With the flag clear, nothing is sent. With the pages still apart after five seconds, the client stops looking.
- On the real D2Client.dll, the time of the last packet is found at `+0x1234C8`.

**In the game**, on 2026-12-16 from 16:29 to 16:50: the log said `PD2 sends packets through D2Client +0x143E0`. Nine moves went from material tab 16 to pages 1, 3 and 4. Each agreed, and each logged `page 16 on both sides, the server got the answer to the change` about 8 ms after the check. None needed the answer sent again.
