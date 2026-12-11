# Deposit button everywhere

PD2's button that puts every material from the inventory into the material tab, and the gold carried into the stash, shows only while the stash is open. With this add-on the same button is there whenever the inventory is open, wherever you are, and does exactly what PD2's does.

## Using it

Open the inventory. The button sits at the bottom right of the inventory panel, where PD2 puts it at the stash. Click it, press PD2's hotkey for it (B, unless rebound), or with the pad move the cursor over it and press A. Hovering shows PD2's own tooltip for it.

With the stash open, PD2 draws its own button and this one stays out of the way.

## What PD2's button is

Read out of ProjectDiablo.dll (season 14).

- **The packet.** It sends client packet 0x5C, PD2's command packet: 13 bytes, `[0x5C][DWORD 6][8 zeros]`. The click is handled at `+0x2A9A30` and the hotkey at `+0x2BCB14`. Either sends at most once in 600 ms and plays sound 4 through `+0x2C7100`.
- **The server side.** The handler for 0x5C (`+0x396F90`) does two things for command 6:
  - Each item in the inventory grid that is a material with a slot in the material tab goes into the tab. It uses the same routine (`+0x3963D0`) a ctrl-click uses.
  - The gold carried goes into the stash, up to 25,000,000.
- **What the server checks.** Only that nothing is on the cursor, and that the game was not started with `-plugy` (`+0x5B1C44`). It does not check for the stash to be open.
- **Why it shows only at the stash.** PD2's stash panel code draws it (`+0x2A7290`, called from `+0x2EE36D`). Where it sits is the inventory panel's bottom right:
  - **Picture:** `DATA\GLOBAL\ui\PANEL\compendium_btn`, frame 8, or 9 while held.
  - **Position:** its bottom-left is at (screen width − D2Client `+0x11B9A0` − 0x84, screen height + D2Client `+0x11B9A4` − 0x15).
  - **Hover:** the 24×20 box that `+0x2A6C60` tests.

## How this one works

- **Drawing.** The same picture is drawn at the same place while the inventory is open and the stash is not (`deposit_button.c`). It is drawn with PD2's panels, as PD2's own is: PD2's panel drawing (`+0x2EDD50`, `__stdcall(1)`) is a call PD2 puts into D2Client's interface drawing at D2Client `+0x9A6CE`, and PD2 also calls it from `+0x2B8C1D`. Both calls go to the plugin, which calls PD2's panels and then draws the button. That is before the item tooltips, which therefore lie over it. Drawn at the frame's end, it lay over them. While the mouse is over the button, the cursor is drawn again with #10019 from the game's own call, as the item menu does.
- **The mouse.** A left click inside PD2's box sends the same packet and plays the same sound. The click does not reach the game.
- **The pad.** PD2's pad clicks go straight to PD2's own handlers and never reach the window, so in pad mode an A pressed over the button is caught from the pad's state, in `focus_input.c`'s XInput hook. That A does not reach the game.
- **The hotkey.** PD2's hotkey for the button calls `+0x2BCAE0` through PD2's hotkey table. Its entry at `+0x46BD8C` holds the function twice and a flag. The pad reaches the same function from `+0x29A633`.
  - With the stash open, the function sends command 6.
  - With the stash closed, the same key does something else: with an NPC's dialogue open, it sends packet 0x57 for that NPC. The server side (`+0x396E90`) wants the player to be interacting with that NPC.
  - So the table's entry points at the plugin. The key deposits while the button is shown, no NPC's dialogue (UI 0x08) or shop (UI 0x0C) is open, and PD2's flag at `+0x4BD778`, which stops its own deposit, is clear. Anything else goes to PD2 as before. The binding stays PD2's.

Each press is logged in `pd2addons.log` under `deposit button:`.

## Checked against

PD2's handler for 0x5C, its sound routine, its hotkey table entry and its panel drawing and the calls to it are compared against the bytes they were read from. If PD2 has changed the handler, the button stays away and the log says so. Without the sound routine, the button is silent.
