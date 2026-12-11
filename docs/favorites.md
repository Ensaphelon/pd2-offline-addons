# Favourite items

Mark any item as a favourite, in the game or on pd2-holy-inventory's site. The mark is kept in the item itself, so it goes wherever the item goes. The game shows a "Favorite" line in the item's tooltip; the site shows a heart beside the item and can list only favourites.

## In the game

Open the [item menu](item-menu.md) over an item (LB or ~). Its first line is **Favorite**, or **Unfavorite** for an item that already is one. Pick it with A, Enter or a click.

A favourite's tooltip gets a gold **Favorite** line of its own, under the weapon class line, above the item level.
The tooltip is drawn bottom up, so the line is appended as `Favorite` plus a newline. Before 2026-12-11 it was
appended as a newline plus `Favorite`, which left an empty line and ran the mark into the weapon class line
("FavoriteSword Class").

The mark reaches the save when the game saves the character: on leaving the game, as with anything else done in it.

## Where the mark is kept

It is one bit of the item's flag word, ItemData `+0x18`: `0x80000000`.

- **The game keeps it.** D2Common's item writer takes `+0x18` and writes all 32 bits right after "JM". It only clears 0x80000 (init) and sets 0x800000 (just saved) and the compact bit on the way. Its reader ORs the 32 bits it reads back into `+0x18`, and handles only 0x2000000 (low quality) on its own. So the bit lasts as long as the item does: in a character's save or in the shared stash, moved, dropped or traded.
- **Any item has it.** Every item has that word, including a simple ("compact") one such as a rune, a gem or a potion. So any item can be marked, each stack on its own.
- **Nothing else reads it.** D2Common, D2Game and D2Client never test or set 0x80000000 there, and neither does ProjectDiablo.dll. PD2 does use 0x20000000 and 0x40000000 of the same word, so those two are taken. This was checked on 2026-11-26 over their whole disassembly.
- **Cain keeps it.** Cain keeps the bits it has no name for: its `flags8` field holds bits 27..31, this one as 0x10. It writes them back as they were, which is how pd2-holy-inventory reads the mark and sets it.

## How the game side works

- **The toggle** runs on the server thread, on the server's unit, the one that is saved. It goes through the same button packet as the craft (0x4F, button `0x7A00 + 10`).
- **The tooltip mark.**
  - The client asks the server whether the hovered item is a favourite (button `0x7A00 + 0x20`). It asks whenever the hovered item changes, and again each second while the item stays hovered.
  - BH.dll's `_BHOnProperties@4` adds the maphack's lines to the hovered item's description. It is hooked at its first six bytes (`push ebp; mov ebp,esp; and esp,-8`). After BH's own lines, it appends a gold "Favorite" line when the server answered yes for that item.

Each toggle is logged in `pd2addons.log` under `favorites:`.

## On the site

The site reads the bit from each item as it reads the saves. It marks favourites with a heart, and the Items page has a Favorites filter: a chip above the list and an option in the filter drawer.

Setting the mark there writes the save. The site does that the way it does all its writes: never while the game runs, with a backup first. While the game is running, mark the item from the game's item menu instead.
