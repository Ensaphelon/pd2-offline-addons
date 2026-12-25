# Addon Options

Status: seen working in a game 2026-12-25, SPLIT TOOLTIPS too; DIALOGS and TOOLTIP SETTINGS not yet. Code: `src/addon_menu.c`.

A line in the game's Options menu, after PD2 Options, for this project's own settings:

- Options > ADDON OPTIONS > FONT SETTINGS
  - DROPS: names of items on the ground, 50% to 300% in tens
  - TOOLTIPS: the same for tooltips
  - DIALOGS: the windows an NPC opens, whole ([ui-zoom.md](ui-zoom.md), Dialogs)
  - ENEMY INFO: what is written under an enemy's name at the top, its kind and immunities ([text-size.md](text-size.md))
- Options > ADDON OPTIONS > TOOLTIP SETTINGS
  - SPLIT TOOLTIPS: an item's tooltip in two columns ([tooltip.md](tooltip.md))
- Options > ADDON OPTIONS > MAP SETTINGS
  - SHADE: a dark background under the corner map ([map-shade.md](map-shade.md))
- Options > ADDON OPTIONS > INVENTORY SETTINGS ([inventory-tabs.md](inventory-tabs.md))
  - TWO TABS: the pad's Inventory tab as two larger ones
  - BUTTON HINTS: PD2's list of the pad's buttons beside the panels
- Options > ADDON OPTIONS > HUD SETTINGS ([hud.md](hud.md))
  - STYLE: the bottom of the screen, CLASSIC or MOBILE
- Options > ADDON OPTIONS > WORLD SETTINGS ([world-zoom.md](world-zoom.md))
  - ZOOM: how close the world is, 100% to 150% in fives

100% is D2GL's own size (`hd_text_scale`). A change is in force at once and is written to `text-size.cfg` within a
second. See [text-size.md](text-size.md).

## How

PD2 keeps its Options menu as a static header (+0x479CA0) and entries (+0x479CE8) in ProjectDiablo.dll, like its ESC
menu (`menu.c`). The seven places in its code that hold those addresses are pointed at a copy with one more line:
loading the labels, releasing them, opening the menu, and the check in the Escape handler (+0x2C0257).

The menus behind the line are not PD2's. They are opened by its own switch to Options (+0x2C3630) and then D2Client's
menu globals are pointed at them. PD2 keeps the line Escape activates at +0x4AF9E4; it is always the last one here.

A slider is D2Client's menu type 2, the one PD2 uses for its player count and filter level. D2Client draws and drags
it, and calls the line's `on_press` on each step.

Labels are pictures that D2 loads by name. For our lines D2Client's calls that draw them (+0x653AE, +0x653D7, +0x6540D, +0x6543F) write
text instead, in the fonts D2GL uses for the other lines, so no new pictures are needed in PD2's archives.

To add a setting: a line in `lines` and one in its menu.
