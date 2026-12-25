# Open panels drawn larger (prototype)

Status: second prototype, built 2026-12-05, not yet seen in a game. Off unless `aspect.cfg` says `panels = stretch`. Code: `src/ui_zoom.c`. The research behind it, with the other options, is in [ui-zoom-research.md](ui-zoom-research.md).

## What it does

While a panel is open (inventory, stash, character, cube, vendor, waypoints and so on), the panels are drawn larger. Only the panels are drawn larger:

- the world stays as it is;
- the control bar stays as it is;
- the frame SGD2FreeRes draws around the panels stays as it is;
- PD2's pad hints beside and above the panels stay as they are.

D2GL's HD text, HD cursor and item quantities stay on. They move with the panels but keep their own size.

**How much larger.** `panel_scale` in `aspect.cfg` (1.2 by default), but never more than fits. The transform is the same for both sides:

- `p' = c + (p - c) * s`;
- `c` is where the left and right panel meet at the top of PD2's panel art: (534, 125) at 1068x800;
- the left panel grows to the left and up, the right panel to the right and up;
- the panels' tops stay where they were.

At 1068x800 the room is x1.21:

- PD2's art is 502 high (y 125..627);
- the control bar's middle starts at y 736;
- the art may end at y 733 at most.

At 1068x600 there is no room, so nothing changes there.

The first version zoomed the whole picture by 1.667. The user found it too big, with the panels cut off and pixelated text. The cuts came from PD2's art reaching outside D2's 640x480 block (y 125..627, against 160..640) and from PD2's strip of panel tabs at y 74..138. That version also switched HD text off by writing D2GL's settings, and those settings were saved (see [the lesson](#d2gls-settings-are-never-written)).

## How

### Which drawing call is a panel's

D2GL detours the D2Gfx and D2Win functions everything is drawn with:

| Kind | Functions (1.13c ordinals) |
|---|---|
| Images | D2Gfx 10041, 10019, 10074, 10079, 10046 |
| Rects and lines | D2Gfx 10014, 10010 |
| Text | D2Win 10150, 10096, 10085, 10013 |

Each function starts with a jump into glide3x.dll, and that jump goes through a thunk here first:

1. The thunk hands the registers and the caller's stack to `on_enter`, which may change the call's arguments in place.
2. If `on_enter` asks it to (in `eax`), the thunk keeps the caller's return address on a stack of its own and calls D2GL.
3. `on_leave` then gives the return address back.

So the calls in progress are known, and the vertices D2Glide hands D2GL meanwhile belong to the innermost one. A call made from inside another drawing call (D2Win drawing glyphs through D2Gfx, for example) goes the way its outer call went. A harness tested the thunk with stdcall, fastcall and cdecl functions, nested calls, a 64-bit return and 300,000 calls in a row.

A call from no other drawing call belongs to a panel if:

- D2GL's draw stage is 1, 3, 4 or 5 (not the world, not the automap);
- it is not inside the control bar's call (D2Client `+0xC3B96` to `+0x29250`). That call also draws the skill and belt pop-ups;
- it is not from PD2's pad-hint overlay (`ProjectDiablo.dll +0x2ED720..+0x2EDB4C`), which draws the strip of panel tabs over the panels' top. A pad hint drawn inside that strip's box of the frame before is left alone too;
- its caller is not one found drawing the frame around the panels. An image that reaches more than 64 pixels past the screen's edge while panels are open is that frame. Its caller is remembered for the session and drawn as it is from then on;
- the point it draws at is in an open side's zone:
  - y between 40 and the block's bottom (640 at 800);
  - left side: from 450 left of the seam to the seam;
  - right side: from the seam to 330 right of it;
  - a tooltip (framed text) counts in the whole half.

**The cursor.** The cursor and the item on it are drawn from six D2Client call sites, which PD2 now points at `ProjectDiablo.dll +0x2F2780`. Those calls go through thunks. Inside them, D2's drawing is moved only while the cursor is over a stretched panel.

**This plugin's own drawing.** The item menu and the deposit button are drawn from inside the cursor's call, and go by their own place. The item menu is moved as one piece, by the point it was opened at (`item_menu_anchor`, set around `item_menu_draw` in `calls.c`).

### How it is moved

| Kind | What changes |
|---|---|
| Image | Its x and y. Its vertices are then scaled by `s` about the new point, so it is drawn larger. The crop rectangle of a clipped image moves with it. |
| Rect, line | Every corner or end, so D2GL's own black boxes behind text and its item quantities (drawn from a cell's rect) move too. |
| Text, HD on | The position only. D2GL draws it at its own size, so it keeps its centre where the larger panel has it. The width and height come from D2Win 10028 and 10083, which D2GL answers with its HD fonts. |
| Text, HD off | The position, and D2's glyph images scale about it. |
| Tooltip | The position. D2GL places and clamps the box itself. |

### The mouse

D2 keeps every position in its own, unstretched coordinates. Every hit test therefore works as before: D2's, PD2's, the item menu's and the deposit button's.

**On the way in.** PD2's window procedure forwards to `pad_cursor.c`'s, whose first step is `ui_zoom_mouse`. A point over a stretched panel is turned back with `p = c + (p' - c) / s`. Which points count is decided from the frame on screen:

- **Counted:** points inside the box of what was drawn larger on each side.
- **Left out:** the control bar (the bottom 64 pixels, and 137 at the orbs) and PD2's strip of panel tabs.

The wheel message is turned back too, because D2GL fills it from its pointers (below).

**On the way out.** These are stretched by the same rule:

- `SetCursorPos` in ProjectDiablo.dll (the controller), D2Client and D2Win;
- the `WM_MOUSEMOVE` D2Client sends itself.

**D2GL's HD cursor.** D2GL reads D2's mouse through two pointers of its own (`d2::mouse_x` and `d2::mouse_y`, at `0x102B16BC` and `0x102B16C0` in the build of 2026-10-24). They are found as the one pair of neighbouring words in its data that hold D2Client `+0x11B828` and `+0x11B824`. They are pointed at a copy that holds where D2's cursor is on the screen. The HD cursor is therefore drawn over the larger panel, and so are tooltips that D2GL places by the cursor. The copy is refreshed at the start of each frame and at the swap. Without these pointers, nothing is stretched.

### D2GL's settings are never written

The first version switched HD text, the HD cursor and item quantities off while zoomed. It did so by writing their bytes in D2GL's `App`. PD2 calls `d2glConfigSetImpl` during play, for example around the switch between pad and mouse, and every such call saves all of `App` to `d2gl.json`. In the first test, `hd_text` and `show_item_quantity` were saved as `false`. Both were set back in the file after the game closed.

Only one of D2GL's settings is read now: HD text, through `_d2glConfigQueryImpl@4` (id 3, `0x102B1618`).

## Setting

In `aspect.cfg` beside the DLL:

```
panels = stretch     # open panels drawn larger
panels = normal      # D2's own layout (the same as no line)
panels = census      # log where the interface is drawn, for finding positions
panel_scale = 1.2    # how much larger; at most what fits above the control bar
panel_shots = on     # a screenshot of each new set of open panels, at most 12 a session
```

The file is read in the menus, so a change takes effect on the next game. Nothing is hooked until the first time it says `stretch` or `census`.

## Log lines

- `ui zoom: aspect.cfg says panels = stretch, panel_scale = 1.20, panel_shots = on`
- `ui zoom: on -- 11 of 11 D2Gfx/D2Win drawing functions followed, ...; D2GL's HD text switch found, its mouse pointers found, ...`
- `ui zoom: first panel open, 1068x800: stretched x1.200 about (534,125) (asked x1.20, room for x1.211)`
- `ui zoom: open UIs 0x..., panels 1 -- x1.200 about (534,125); left -, right 534..918 x 125..733, pad-hint strip 94..1006 x 74..138`. One line for each new set of open panels, with the boxes the mouse is turned back over. With `panel_shots = on`, `ScreenshotNNN.png` in the game folder is that frame.
- `ui zoom: D2Client.dll+0x... draws past the screen's edge while panels are open: the frame around them, drawn as it is from now on`

## Known gaps

- **Pixel art at x1.2.** Panel art and item pictures are enlarged by repeating every fifth pixel, before D2GL's upscale. Thin lines can look a little uneven. HD text is not affected.
- **HD text keeps its size.** It is placed on the larger panel, centred where it was. To make it larger everywhere, use `hd_text_scale` in `d2gl.json` (D2GL's own setting).
- **D2GL's HD box frames** (`HDText::drawRectFrame`, from D2's rect in memory) stay where D2 put them. No panel is known to use one.
- **The first frame** a set of panels is open, the mouse is not turned back yet (the boxes come from the frame before). The frame around the panels is drawn larger on the very first frame it is seen, before its caller is known.
- **A tooltip D2 pushed outside the zone**, at a panel's far edge, is not moved.

## To check in a game (1068x800)

- The inventory, stash pages, cube, vendor, waypoints, character screen and skill tree.
- Hover and clicks on items, buttons and tabs. Also drag an item between the stash and the inventory, and to the ground.
- Tooltips, item quantities and the HD cursor over the panels.
- The control bar with a panel open: belt, skills, the skill pop-up.
- The controller: the cursor on inventory cells, and LB/RB.
- The item menu and the deposit button.

## Dialogs

Built 2026-12-25, not yet seen in a game. `dialogs = 1.5` in `text-size.cfg` (Options > ADDON OPTIONS > FONT SETTINGS >
DIALOGS) draws the windows an NPC opens larger, whole: the talk, trade and resurrect menus, the hire window with its
list, and the speech that scrolls. It works with `panels = normal` too.

- D2Client has one widget for these windows. It is drawn by +0xA3840 with the window in esi: x, y, width and height at
  +0x2C. PD2 calls it by address, so a jump is put on its first bytes. The hirelings' list (+0x67FD0) is drawn from
  inside it. The speech is drawn by +0x7BB40, called once (+0x7E9B0).
- While one of them draws, the stretch the panels use is swapped for one about the window's middle, kept on the screen
  and above the control bar, and no larger than fits.
- D2 lays the windows out and tests the mouse at their own size. The mouse is turned back over the larger window.
- D2GL's HD text is drawn with its font enlarged for that one call. D2's measuring of it is not touched: the widget
  ends the game if a window is laid out larger than the screen less 80 by 98.
- D2GL draws the HD border from D2's rectangle in memory, so the rectangle is moved for the calls to +0xBE4C0.
