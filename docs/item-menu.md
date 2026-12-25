# Item menu

Hover over an item and press LB on the pad (the front bumper) or ~ on the keyboard. A menu opens beside the item with what can be done to it right there: craft it with each of its recipes, put sockets in a clean base, make a runeword of a socketed base, corrupt it, sell it, or put it in the shared stash. Nothing has to be carried to the cube, the stash or a vendor first.

The crafts and corruption are [Craft from the item](craft-from-item.md); this page is the menu, and selling.

## The menu

The menu opens over an item in a panel: the inventory, the cube or the stash.

- **Rows.** Only what can be done to this item is listed; an item with nothing gets "No actions available".
  - Sell comes first, with the price. It is left out for an item the game will not buy.
  - An item in the inventory gets Shared stash, with the page it will go to: the first page of the shared stash with room for it, leaving out the pages pd2-holy-inventory's settings say Sort must never touch. It works anywhere, not only in town. See [Shared stash](shared-stash.md).
  - Then one line per recipe family the item's type has: the family name, its three ingredients drawn as the game's own inventory pictures, each with how many there are to take, and what the recipe is sure to add, with its ranges.
  - A clean base instead gets Socket: a normal or superior weapon, body armour, helm, shield or quiver with no sockets yet. It shows the cube's socket recipe for that type and how many sockets it can give this item. See [Sockets on a clean base](craft-from-item.md#sockets-on-a-clean-base).
  - A magic or rare jewel gets Fragment, with how many keys there are. It turns the jewel into a Jewel Fragment where the jewel lay; the key comes back. See [A jewel into a fragment](craft-from-item.md#a-jewel-into-a-fragment).
  - A socketed base that some runeword fits gets Runeword, with how many fit and how many can be made now. It opens the list of them: see [Runewords](#runewords).
  - The last line is Corrupt, with its Worldstone Shard and the chance of no outcome. An item already corrupted has no Corrupt line.
- **Colours.** A line that cannot be done is grey, with the reason in place of what it adds, and a missing ingredient's count is red. Anything that blocks every craft is written in red at the top: no cube, the cube in the stash away from it, the cube not empty, or something on the cursor. None of that stops a sale, a runeword or the shared stash.
- **Controls.** Up and down (D-pad or arrows) or the mouse choose a line, and A, Enter or a click does it. Y on the pad (triangle on a PlayStation pad) or Space sells at once, whichever line is chosen. B, LB, Esc or ~ close the menu.
- **Input.** While the menu is open the game gets neither the pad nor those keys. Afterwards a line with the outcome shows for three seconds.

The lines come from the server. Opening the menu sends a question (packet 0x4F, button 0x7A00), and the server answers into memory the client reads (`craft.h`). The rules it answers with are the ones the craft and the sale themselves apply, so what is offered is what will work.

## Runewords

The Runeword line opens a list of every runeword the base takes, in the menu's place. Pick one, and its runes go into the sockets from the stash's material tab.

**The list.**

- **Which runewords.** Every runeword whose rune count equals the base's sockets and whose types the base is. If some sockets are already filled, only runewords that begin with those runes, in that order, are listed.
- **Layout.** A grid, filled down each column. Each entry is the runeword's name, then its runes. The box grows as wide as the screen needs, and turns into pages past that. PD2's 119 runewords never fill more than one page for a single base.
- **Order.** The ones that can be made come first, in gold. Then the rest, in grey, each by name.
- **Rune colours.** A rune is white if it is to be had, red if it is missing, and grey if it is already in the base.
- **The line under the grid.** For the chosen runeword, it shows each rune still to go in with how many there are, or what stops it ("missing Ber, Jah").
- **Blocked.** Something on the cursor, or the item being worn, stops every runeword. That reason is written in red at the top.

**Controls.**

- **Choosing.** Up and down move by one. Left and right move a column. PgUp, PgDn and the mouse wheel turn a page. The mouse picks what it is over.
- **Making it.** A, Enter or a click arms the chosen runeword. The line under the grid turns orange and names the runes it will use. The same again makes it, because a rune once in a socket does not come out.
- **Leaving.** B, Esc, Backspace or a right click go back to the menu. LB or ~ close the menu.
- **Size and place.** The menu, the list and the line that says what came of it are drawn on the screen, not on a panel that is drawn larger: beside where the cursor was, never past the screen's edges, as large as Options > ADDON OPTIONS > FONT SETTINGS > TOOLTIPS says and at most as large as fits. The larger, the fewer runewords to a page. The mouse is read where it is on the screen.

**Where the runes come from.** From the material tab first. Then, if the tab runs short, a single rune lying loose in the inventory. A stack in the inventory is left alone: the game would put the whole stack on the cursor. The menu's counts are those two sources together.

**How it is made.** Each rune goes in through the game's own two packets, on the server's thread, one rune after the other:

1. **To the cursor.** Client packet 0x42 with only the material set, `[WORD material][0][0][0][0]`, takes one rune out of the material tab onto the cursor. That is what a click on the tab sends. PD2's handler (`+0x395AC0`) wants nothing on the cursor and a material tab showing, and no cube. The tab is set for the length of it, as the craft does. A loose rune is picked up instead with 0x19.
2. **Into the socket.** Client packet 0x28, `[DWORD rune][DWORD item]`, sockets it. The handler is whatever D2Game's packet table holds at that moment, which is PD2's own (`+0x395220`) in front of D2Game's (`+0xCEBD0`).
   - D2Game wants the rune on the cursor (mode 4) and the item the player's, stored or worn.
   - D2Game's insert (`+0xD4A70`) wants the item identified and socketed, with a socket free.
   - PD2's handler takes one rune off a stack on the cursor.
   - PD2's handler refuses a worn item, other than on the weapon swap, while the player's `+0x269` is set. The menu checks that first.
3. **The runeword.** After the last rune, D2Game's insert asks D2Common #10918 which runeword the item now is, and gives it that runeword's properties. #10918 is what the list replays row by row:
   - no runeword for an item of quality 4–9, or for a quest item (ItemsTxt `+0x12A`);
   - every socket must be filled by items;
   - it takes the first complete RunesTxt row with the same runes in the same order;
   - that row must be of none of its three excluded types and of one of its six types (#10744, which counts a type's parents).
   - A row marked "server" is made only in a game with `+0x74` set. That is D2's ladder-only rule, and none of PD2's rows uses it.

**Planned first.** Every rune is planned before anything moves, and a rune that is not to be had stops it with nothing used.

**If a rune will not go in.** It stays on the cursor, and the outcome line says so: "Spirit: Tal would not go in and is on the cursor -- nothing was socketed". Click it back into the material tab.

**Checked after.** The runeword is confirmed by the item's runeword flag (ItemData `+0x18`, `0x4000000`). Every step is logged in `pd2addons.log` under `runeword:`: where each rune came from, the tab's count before and after, the packet's result and the sockets filled.

## Selling

**At a vendor** (trade window open) the sale is the game's own packet 0x33 to that vendor, through PD2's wrapper (`+0x3955A0`) and D2Game's sale (`+0xBF990`). The vendor's price and shelf apply. Only inventory items are sold this way, as with a drag to the vendor.

**Anywhere else** the plugin runs D2Game's sale itself, minus the vendor. The rules are copied from `+0xBF990` for an item stored in a grid:

- **Refused** unless the item is the player's, it lies in the inventory, the cube, or the stash with the stash open, and D2Common #10705 says it can be sold. #10705 fails for an item flagged "can't sell" and for a quest item. Such an item gets no Sell line at all.
- **Price** is D2Common #10107(player, item, difficulty, quest flags, vendor class, 1), with Charsi's class (154). D2 1.13's vendors share their price rules; they differ in what they stock.
- **Scrolls and tomes** (ItemTypes 22 and 18) are left to a vendor: the vendor's sale also takes back the matching skill's charges, and that part is not copied. Their line is grey and says "at a vendor".
- **Ethereal, personalised, broken, socketed-and-filled and "Cracked" items** sell normally. In D2Game those conditions only keep an item off the vendor's shelf; they never refuse the sale.
- **PD2's own rule** is kept: with player data `+0x269` set, a charm below the inventory's fourth row is not sold.
- **The sale itself** is two D2Game routines. `+0xD39B0` (eax item, ecx player, game on the stack) takes the item out of the inventory, tells the client and frees it. PD2 calls the same routine when a rune from the inventory goes into a material tab. `+0x12DF0` (esi player, game and gold on the stack) pays. It pays up to the gold the player can carry and drops the rest at their feet, as the vendor does. The menu says so beforehand.
- **The sound.** At a vendor, the coin sound comes with the vendor's answer, server packet 0x2A. On "sold" the client's handler (D2Client `+0xAF9B0`, by way of `+0x4BC80`) plays sound 0xDD through D2Client `+0x88A70`, which takes the sound id in ebx and four zeros on the stack. A sale away from a vendor has no such packet. Faking one would write into the trade window's state, so the client plays sound 0xDD itself, with the same call.

Each sale is logged in `pd2addons.log` under `craft:` with the item, where it lay, the price and the gold before and after.

## Drawing it, under D2GL

- **When.** The menu goes out just before the cursor: D2Client draws the cursor with D2gfx #10041 at the mouse, from `+0x168FC`, as the frame's very last call. Drawn where the Holy Grail beam is drawn (#10054), the inventory panel painted over its pictures.
- **The cursor.** D2GL still put the cursor under the menu, however late the menu went out. So while the mouse is over the menu, the cursor is drawn a second time with D2gfx #10019, from the game's own #10041 call: the same picture, frame and place.
- **Rectangles** (D2gfx #10014) are drawn over text. A blended rectangle only darkens, whatever its colour. So the chosen line is a solid frame around the line, in palette index 0x58 (160,120,64 in ACT1's pal.dat), and never a fill: a fill hid the line's own words.
- **Pictures.** D2Win #10111 loads `data\global\items\<invfile>`, and D2gfx #10019 draws it with `-1, 5, 4`, as the game does for its skill button.
- **The hovered item** is D2's `SelectedInvItem`, or PD2's hovered unit (`+0x4ABE88`) when it is an item in a panel.

## Checked against

Every address is compared against the bytes it was read from before it is used. A PD2 update turns selling away from a vendor (or the sound) off and says so in the log, rather than calling into the wrong place. For runewords, RunesTxt's routine (D2Common #11032, `mov eax, the row count; ret`) and D2Lang's string routine (#10003) are checked the same way. Without the first, the Runeword line is left out; without the second, the runewords go unnamed.
