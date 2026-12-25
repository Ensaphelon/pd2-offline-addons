# Text sizes

Status: dropped items' names, their layout and the pad's buttons on them seen working in a game 2026-12-25. Code: `src/text_size.c`.

D2GL has one size for all of its HD text, `hd_text_scale` in `d2gl.json`. It is held to 0.8..1.2 in code
(`glide3x.dll` +0x189DC / +0x189E4), so a larger number in the file is read as 1.2. On a phone the names of
items on the ground want to be larger than that, and the rest of the text does not.

Options > ADDON OPTIONS > FONT SETTINGS sets each kind on its own, as a share of D2GL's size
([addon-menu.md](addon-menu.md)). It is kept in `text-size.cfg` beside the DLL, which can be edited too:

| key | what | D2GL's font |
|---|---|---|
| `ground_items` | names of items on the ground, with Alt or under the cursor | 16 |
| `tooltips` | item, skill and other tooltips | 14 |
| `dialogs` | the windows an NPC opens, whole: see [ui-zoom.md](ui-zoom.md), Dialogs | - |

From 0.5 to 3.0. Without the file, or at 1.0, nothing is hooked or written. It is re-read about once a second.

## How

D2GL draws each kind of text with a `Font` of its own, kept in `HDText::m_fonts`. A font keeps the size it is
drawn at (+0x30), the same again as its smoothness (+0x50), and that over 32 as its scale (+0x20). They are set
between frames, on the drawing thread, and again if D2GL's own slider resets them. The `Font`s are found from
the loop behind that slider (+0x2D290), by its bytes. `App`, which D2GL saves to `d2gl.json`, is not written.

A tooltip is measured by D2GL with the font it is drawn with, so its box follows. One too tall for the screen is
[tooltip.md](tooltip.md)'s matter.

The labels shown with Alt are laid out by the game. PD2 has its own copy of D2Client's function (+0x58FB0) in
ProjectDiablo.dll (+0x2B4120, 48 labels instead of 32) and calls that instead. The first build followed only
D2Client's, so the text grew and its place did not, and labels lay over each other (the user, 2026-12-25). Both are
followed now; the addresses below are PD2's, then D2Client's.

- +0x2B44E6, +0x591F0 measures a label (D2Win 10177). D2GL answers with font 1's width and 18 a line, whatever font
  16 is. Here the answer is made larger by the same factor.
- +0x2B3F40, +0x58DE0 moves the rectangles apart. It gives up on a label after 12 tries and that label is not drawn.
- The same rectangles are what the mouse is tested against.
- +0x2B45DA, +0x5946E draws (D2Win 10013). Its position is moved so the text sits in the middle of its larger
  rectangle.

After its labels PD2 draws the pad's buttons on them (+0x2ED6A0, each by the call at +0x2ED70D): 20 square, left of
the label, at the middle of its height. They are stretched as much as the labels, about the middle of the label's left
edge, by the stretch `ui_zoom.c` has for panels and dialogs.

Every call is checked before it is changed. If D2Client's or D2GL's part is not as read, all text keeps its size; if
PD2's is not, `pd2addons.log` says that larger labels may overlap.

## To check in a game

- A pile of drops with Alt held: labels do not overlap, and the one under the cursor is the one highlighted.
- Larger labels fill the screen sooner, so in a very big pile more of them may be left out (D2Client's 12 tries,
  and its limit of 48).
- One item under the cursor without Alt.

## What is written under an enemy's name

`enemy_info`, ENEMY INFO in the menu. D2Client draws an enemy's kind and immunities from two calls, +0xC3D96 (to +0xC1A20)
and +0xC3DA0 (to +0xC19B0), in font 6, and measures them in it. Much else is written in font 6, so the font is made
larger only while those two run; the lines' places follow. The name and its bar keep their size. Not yet seen in a game.
