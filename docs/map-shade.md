# A background under the corner map

Status: seen working in a game 2026-12-25. Code: `src/map_shade.c`.

The corner map's lines are lost on ground of the same colour. Options > ADDON OPTIONS > MAP SETTINGS > SHADE puts a
dark see-through rectangle under them: 0% (none) to 100% (black), in fives. It is `map_shade`, 0 to 1.0, in
`text-size.cfg`. Only the corner map (PD2's automap mode "mini") has it, not the one across the screen.

- D2Client draws the map in +0x62680. The call there that draws the lines (+0x626A3, to +0x60C40) is taken, and the
  rectangle is drawn before it, so it is over the ground and under the lines, the players and the names.
- The rectangle is the one the lines' pictures are cut to (+0x60489): from 281 left of the screen's right edge, 57 to
  282 down, or its counterpart on the left while a panel is open on the right. Checked against a screenshot.
- It is drawn by D2Gfx 10014, which has four strengths. For the others, D2Glide's import of `grConstantColorValue` is
  answered with ours for that one rectangle: D2Glide draws rectangles in that colour and alpha.
- The rectangle is asked for in palette colour 1, not 0. D2GL draws rectangles of colour 0 in its HD layer, over the
  whole game picture, where it would cover the map.
