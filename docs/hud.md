# The bottom of the screen in styles

Status: seen working in a game 2026-12-25. Code: `src/hud.c`.

Options > ADDON OPTIONS > HUD SETTINGS > STYLE goes through the styles left and right, like the game's own ON and OFF.
It is kept as `hud` in `text-size.cfg` and works at once. The user chose styles over a switch for each part
(2026-12-25): each is a whole arrangement, and more mobile ones may come.

| Style | Key | |
|---|---|---|
| CLASSIC | `classic` | the game's own, and what there is without the setting |
| MOBILE | `mobile` | below |

## Mobile

There is no stone and there are no orbs. From the bottom up in the middle:

1. the belt's four potions, x1.3;
2. experience, with BH's line about it on the bar;
3. mana;
4. life, green while poisoned.

The numbers on life and mana are there when the game's own numbers over the orbs are on.

- The left and right skill stand beside the potions. PD2's row of skills on the pad's buttons is not shown.
- PD2's buffs are x1.5 in the lower right corner, one over the other, six to a column, with their timers.
- PD2's marks of how many potions the belt holds lie under the potions.
- PD2's DPS meter is in the bottom left corner.
- The corner map is up in the right corner. BH's lines about the area are in the left one, from one left edge; lower while
  portraits are there, and the game's messages go under them. With a panel open, or the map set to the left, they are
  as the game has them.
- The buttons for stat and skill points stand beside the bars while there are points to spend. The grey ones the game
  draws without any are left out.
- There are no debuffs: the game draws none.
- Left out: the run button, the stamina, the small arrow with its menu, the skills' tooltips.
- While a panel is open the game's own bar is back. The panels are made to stand on it.

A mouse still finds the belt and the skills where the game has them, not where they are drawn. The style is for a pad.

## How

- D2Client draws the bar in +0x29250, a list of ten calls and a jump. Each goes through `hud.c`. What is left out returns
  at once. The belt (+0x28DC0) and each skill (+0x28BC0) are the game's own drawing inside a stretch of `ui_zoom.c`.
- The numbers over the orbs are another call (+0xC3C01 to +0x27590).
- PD2 draws its buffs in +0x2ECB70 and the pad's skills in +0x2ECE30, 24 pixels a picture. Each picture's call begins a
  stretch that lasts until the next picture, so the timer or the button on it goes with it.
- The bars are D2Gfx rectangles, never in colour 0: D2GL takes those for its own layer, over the text.
- Everything is checked before it is changed. If something is not as read, `pd2addons.log` says so under `hud:`.

- **The world to the screen's edge.** D2Glide leaves out every tile that begins less than 47 above the bottom, since the
  bar covers it, and D2Client's darkening of the world ends there. In seven places the -0x2F is made 0 while a style of
  ours is chosen.

- **The map's corner.** Two numbers in D2Client, 0x4E at +0x5FA6F and 0x39 at +0x604B5, are where a map on the right begins
  and is cut; both are made 57 less. +0x123470 is made -1, so the game puts the map anew. The messages' first line is
  the number at +0x7B769 (+0x7B773 with portraits, flag +0xFADCC).
- PD2 itself has only the map's side (`automap_left`) and which lines BH shows (`automap_info`), not where the lines go.

**A new style** is a row in `styles` in `hud.c`: its key, its name in the menu and its lengths. The menu and the file
take it from there. A style with other parts, not only other places, needs code.

## Found in a game (2026-12-25)

- The grey buttons for new points lay over the pad's skills.
- The marks of how many potions there are stayed where the old belt was.
- The world ended raggedly where the bar had been.
- Asked for after the second build: the marks under the potions, no pad skills, the DPS meter in the corner, the map and
  its text apart.

## To check in a game

- The world is drawn to the screen's edge, without the ragged end of the first build.
- What is still drawn of the bar. Two seconds into the first use of the style in a session the log gets a list, `ui census:`,
  of everything drawn and where.
- Opening the belt's other rows covers the bars.
- Buffs, their timers.
- The map in the corner and the text on the left, with and without the hireling's portrait.
- The change to the game's bar and back when a panel opens.
