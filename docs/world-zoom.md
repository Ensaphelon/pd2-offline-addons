# The world closer, the interface as it is

Status: seen in a game 2026-12-25 at 105%; the enemy's bar fixed since. Code: `src/ui_zoom.c` ("The world nearer"), the labels in `src/text_size.c`.

Options > ADDON OPTIONS > WORLD SETTINGS > ZOOM, 100% to 150% in fives. 100% is the game's own view. More brings the world
closer to the character, and less is seen at the edges. Tooltips, panels, the map and the HUD keep their size. It is
`world_zoom` in `text-size.cfg`, 1.0 to 1.5, and works at once.

## How

- D2 draws the world first (D2Client +0x44344), then the interface (+0xC39E0). D2GL's stage number tells them apart: 0 is
  the world. In it every vertex on its way from D2Glide becomes `p * z + t`, about the point the character stands at: the
  screen's middle, or that of the half an open panel leaves (a quarter of the width aside). D2 knows nothing of it.
- `t` has 0.0125 more than it needs. With z in twentieths, no pixel's middle then falls on the line between two pixels
  of a texture, where two tiles side by side could round apart and show a seam.
- **Names.** The interface draws the name of what the mouse or the pad is on (+0xC0D30, called at +0xC3A57) and another
  player's (+0xC1340, at +0xC3A64) at its place. While those two run, a text's position is moved by the same rule; its
  size stays.
  An enemy's name at the top of the screen comes the same way, at a height of 32 always. It is not moved: D2GL knows
  it by that 32 and fills its bar with the enemy's life (glide3x.dll +0x700B5). Moved, it was an empty black box
  (user, 2026-12-25).
- **Labels of dropped items** are laid out as before, then each is moved by the middle of its lower edge, with the pad's
  button on it. They move apart, so none overlap that did not.
- **The mouse** over the world is turned back by the same rule, and D2GL's cursor is drawn where the mouse is. Not while a
  panel or a window is open, and not on the lowest 47 pixels, which D2 takes for the bar. The message D2Client sends
  itself at its own cursor is let through as it is.

## Not done

- **Farther than 100%.** D2 draws nothing outside 1068x600, so there would be black edges. A larger picture from D2 would
  make the interface smaller.
- **Smoothing.** D2GL draws the world into a picture of 1068x600 by the nearest pixel. At 125% every fourth pixel is
  doubled, so fine lines are uneven and may shimmer while walking. D2GL's sprite shader is plain text in `glide3x.dll` and
  could smooth what is drawn enlarged.
- An item held on the cursor over the world, with no panel open, is drawn at D2's place, not at the zoomed one.

## To check in a game

- Seams between floor tiles, walls and roofs.
- Names over people, objects and players; labels and the pad's buttons on them; picking things up.
- The pad's aim, and where its cursor is drawn.
- With one panel open: the world beside it.
- Anything of the world's that stays behind: it is drawn by the interface in a place not followed yet.
