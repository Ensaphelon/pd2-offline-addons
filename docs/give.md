# An item off a mule, in the running game

Status: works in a game, 2026-12-25: two Raven Frosts and gloves put on, one ring in place of another, and
two rings back on their mule, one from the inventory and one worn. Code: `src/give.c`, `tools/give_item.py`.

`tools/give_item.py find raven frost --slot ring` looks in pd2-holy-inventory's index. `give <guid> <character> --wear` moves
that item onto the character in the game that is running, without leaving it. It is a move, not a copy (user, 2026-12-25:
no copies on loan): from then on it is the character's, saved like anything else.

## How

1. **The tool** takes the item's record out of the mule's `.d2s` with Cain, copies the mule's file to
   `ProjectD2/give-backups` (the last 100 are kept) and leaves `give.txt` beside the DLL. It works out what the mule is to
   be without the item, and checks that, before anything is asked.
2. **The client** sees the file, looking twice a second, and asks the server with a button packet, as Craft does.
3. **The server** reads the record with the routine that reads a character's own items at a join (D2Game +0x54810, "JM", a count of
   one, the record) into a free cell of the inventory. What is in its sockets comes with it.
4. **Putting on** is PD2's own quick equip: client packet 0x1A with 0xAA for the item's first place or 0xBB for its second
   (`+0x394740`; PD2's client sends it from +0x2C0CC0). One packet, sent once the client has the item. What was worn goes to the
   inventory. The game's own rules hold: level, strength, dexterity.
   `--wear left` and `right` are the icons in the inventory window; the left one is the character's right hand, the first place.
5. **At the end** the client's list of worn items, the inventory, the belt, the cube and the cursor is held against the server's.
   Only when they are alike, or after three seconds, is `give-result.txt` written.
6. **The tool** takes the item off the mule once the game says it has it. The game never opens a mule's file.

**On the screen** (user, 2026-12-25: to see that it works), in the top right corner, a line for each thing moved, until eight
seconds after the last: `Raven Frost: mule HIU27501 -> inventory`, `Old Ring: left ring -> inventory`,
`Raven Frost: inventory -> left ring`; a refusal, with its reason. "-> mule" comes from the tool, after the mule's
file is written. Drawn in `item_menu.c`, in the size set for tooltips (FONT SETTINGS).

`give-journal.jsonl` has a line for each step. `check` says which given items are in a save by now. `undo` puts an item
back on its mule, if it is in no save.

If the game dies before it has saved, the item is neither on the mule nor on the character: `check` shows it, `undo`
brings it back.

## What went wrong the first time

The server picked the ring up and put it on within one call, with the handlers for a click (0x19, 0x1A). The server had it worn;
the client was left with it on the cursor and could not put it down. Leaving the game and coming back set it right. It is
the shared stash's first mistake again: the client is told once a tick, not of each step.

## Refused

Another character in the game, something on the cursor, no room in the inventory, an item Cain cannot read whole, a
`give.txt` older than a minute.

## Back onto the mule

`back <guid>`, for an item that was given and is worn or lies in the inventory.

1. `take look` in `give.txt`: the server writes the item's record with the routine a save is written with (D2Common #10987)
   and leaves the item where it is. The tool builds the mule with that record at the item's old place in the stash and
   checks the file whole. If it does not hold, nothing has moved.
2. `take out`. A worn item first comes off as the player's two clicks do it (0x1C, the item to the cursor; 0x18, down into a
   free cell of the inventory), each packet sent once the client has what the last one did. Then the record once more, and the item leaves the game the way a sale away from a vendor does (D2Game +0xD39B0).
   The record is in `give-result.txt` and in the journal before the mule is written, so it cannot be lost between the two.

The item goes back as it is now: worn durability, a rune put in, stay.
   Refused: no free cell for a worn item, something on the cursor, a weapon in the set not in hand.
If the game dies before it has saved, the character's save still has the item and so has the mule: look with `check`.

## Not done

A whole build at once; items that never came from a mule; skill and stat points.
