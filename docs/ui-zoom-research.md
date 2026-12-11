# Research: panels stretched to the screen

Status: research (2026-12-05). Option 1 was built first and rejected in the game: the whole picture at x1.667 was too big, the panels were cut off, and switching HD text off made the text pixelated. The prototype now draws only the panels larger, with HD text kept: see [ui-zoom.md](ui-zoom.md).

**The goal.** When a panel is open (inventory, character, stash, cube, waypoints, vendor and so on), it should fill the screen. Today it is drawn at its natural size in the middle, with border art and empty space around it.

## What is on screen now

On the iPad the game runs at 1068x800 (see [aspect.md](aspect.md)). D2GL scales that by 1.918 to 2048x1534.

**The panels.** The game's panels keep D2's 640x480 layout: a left panel and a right panel, 320x432 each. SGD2FreeRes centres that 640x480 block on the screen:

- x from `(width - 640) / 2` = 214 to 854;
- y from `-PanelDY` = 160 to 640 (panel art 160..592).

On the iPad the block is 1227x920 pixels. Around it is about 410 pixels on each side and 300 above, filled with SGD2FreeRes's border art and the world.

**The control bar** stays at the bottom, at full width: y 753..800, with the orbs at the screen's edges.

## How the picture is made (PD2's D2GL)

PD2 renders through D2GL, built from PD2's own fork. The PDB path inside `glide3x.dll` is `...\Project-Diablo-2\scripts\build-d2gl-release\glide3x.pdb`. Upstream is github.com/bayaraa/d2gl, and the parts read for this match the binary's strings and exports.

### Two layers

- **Game layer.** Every Glide sprite (world, panels, items, D2's own fonts and cursor) goes into one framebuffer at the game's size. Textures are palette indices, so they are sampled nearest-neighbour. Then come bloom and LUT, the upscale preset (`advanced-aa.slangp` here), sharpen and FXAA. The result is drawn into the window's viewport.
- **Mod layer.** D2GL's own objects are drawn after the upscale, at window resolution: HD text, the HD cursor, item quantities and the mini map. They are placed by game coordinates through the same viewport. This is why the item menu and the deposit button found D2GL putting text and the cursor on top regardless of draw order.

### Mouse

D2GL subclasses the window. It turns window coordinates into game coordinates with `App.viewport.offset` and `App.cursor.unscale`, then hands them to D2. It also detours `SetCursorPos` the other way, from game to window.

`SetCursorPos` is imported by:

- ProjectDiablo.dll (the controller mode);
- D2Client;
- D2Win.

### Stages

D2GL hooks D2Client to know what is being drawn. It moves through these stages:

1. world;
2. automap;
3. UI, from D2Client `+0xC39E6`. That is inside `+0xC39E0`, the function that sets PanelDX/PanelDY every frame and then calls about 70 element draws;
4. cursor item;
5. cursor.

Motion prediction uses these stages to move only the world.

### What D2Glide calls

D2Glide.dll imports the drawing calls from glide3x.dll: `_grDrawVertexArray@12`, `_grDrawVertexArrayContiguous@16`, `_grDrawLine@8` and `_grDrawPoint@4`.

pd2addons already redirects D2Glide imports: `frame.c` hooks `_grBufferSwap@4` and `_grVertexLayout@12`. A vertex is `{float x, y; uint32 argb; float scale; float s, t; uint32}`.

### What PD2's build adds to upstream

**Exports:**

- `_d2glConfigQueryImpl@4` and `_d2glConfigSetImpl@8`;
- `d2glGetGlobalXOffset` and `d2glGetGlobalYOffset` (the motion-prediction offset);
- `d2glToggleInterface`, `d2glCopyTooltipScreenShot` and `d2glIsReady`.

**Settings fields.** The query function reads `App` fields directly, so it is a stable way to find them in this build:

| Id | Field | Address |
|---|---|---|
| 2 | HD cursor | `0x102B1628` |
| 3 | HD text | `0x102B1618` |
| 4 | motion prediction | `0x102B1629` |
| 6 | item quantity | `0x102B162C` |

The setter also saves `d2gl.json`. To switch a field per frame, write the byte, not the setter.

**A mask texture.** The mod shader has a mask texture (`u_MaskTexture`) that hides Glide pixels under it. What PD2 uses it for is not known.

## Options

### 1. Zoom the picture onto the panel block (recommended)

**What it does.** While a full panel is open (D2Client `+0x11C414`, the panel state D2GL also reads: none, left, right or both), every Glide vertex goes through one affine transform before D2GL sees it. The 640x480 block is mapped onto the screen:

- `x' = (x - 534) * z + W/2`
- `y' = (y - 160) * z`
- `z = min(W / 640, H / 480)`

At 1068x800, `z` = 1.667 and the block fills the frame. On the iPad the panels grow from 1227x920 to 2046x1534 pixels, a scale of 3.2 instead of 1.92. The border art falls outside the frame and is gone.

At 1068x600 on a 16:9 screen, `z` = 1.25.

**What else must change with it:**

- **The control bar stays as it is.** Its draws inside the UI function are left untransformed. The zoomed panels end at y 720 (`432 * 1.667`), and the bar sits at 753..800, so they do not overlap and the orbs stay visible. The belt and skill pop-ups are drawn with the bar and stay with it.
- **The world zooms too.** With one panel open, the other half shows the world at 1.67. D2 already centres the player in the uncovered half of the 640 layout, so after the zoom the player is in the middle of that half.
- **HD text, the HD cursor and item quantities are switched off while zoomed.** They are drawn in the mod layer from unzoomed game coordinates, so they would land in the wrong place. With them off, D2 draws its own fonts and cursor through Glide, and they zoom with the panels.

  Turning them back on means hooking D2Win's text calls in every caller. Each call's position would be transformed, D2GL's HD font scale raised, and the measured widths divided back. Without the division, D2's boxes come out `z` times too wide. That is left for later.
- **The mouse.** A window subclass in front of D2GL's applies the inverse transform to mouse messages, except in the control-bar strip. D2's mouse variables then stay in unzoomed game coordinates, so every hit test works as before: D2's, PD2's and this plugin's. `SetCursorPos` gets the forward transform in the import tables of ProjectDiablo.dll, D2Client and D2Win.
- **Motion prediction.** Nothing to do. D2GL applies its offset to D2's draw positions in game coordinates, before any vertex is made (`drawImageHooked` and the rest in `d2/funcs.cpp`). The zoom therefore scales it with everything else. (The first draft of this page said it would shake and had to be switched off. That was wrong.)
- **Item tooltips.** D2 keeps them inside the 1068x800 screen, not inside the block. A long one near the block's edge would be cut off when zoomed, so it has to be clamped to the block.

**Why this one.** All of it happens on the game thread, in pd2addons, through imports already being redirected. D2GL is not modified. Everything inside the zoom (D2's panels, PD2's additions, this plugin's menus and buttons, BH's text) moves together, because it is one transform of the whole picture.

**Cost.** Pixel art is enlarged 1.67 times nearest-neighbour inside the game framebuffer, before the AA upscale, so thin lines will look a little uneven. The fonts are D2's own instead of HD ones while a panel is open.

### 2. Scale each panel on its own

The left panel would be anchored to the left edge and the right panel to the right edge, each 534x720. The world would not zoom.

The same vertex machinery would apply, with two transforms. But every draw has to be assigned to a panel, and a tooltip that crosses from one panel to the other would split in two. With both panels open the result looks the same as option 1, and with one open it looks only a little different. This could grow out of option 1 later.

### 3. Switch the game's resolution while a panel is open

Use 800x600 or 640x480 while a panel is open, and 1068x800 otherwise. Everything would be native: HD text, the HD cursor, the mouse, D2's 640 or 800 layout with the control bar, and tooltips kept on screen.

But D2GL's `grSstWinOpen` during a game clears its whole texture cache and resizes every framebuffer. D2 also reloads its control-panel art for the new size. That would mean a hitch and a flash every time the inventory opens. Rejected.

### 4. 800x600 all the time

`aspect.c` already rewrites SGD2FreeRes's in-game height immediate. The width (1068, `+0x48A7`) could be rewritten the same way. At 800x600 everything is 2.56 instead of 1.92 on the iPad, but less of the world is visible all the time.

PD2's only width branch is `width == 1068` (`+0x2EFD30`), so 800 takes its other path. Whether that path still works in season 14 is untested. This is a cheap fallback, but not what was asked.

## First prototype (option 1)

1. **A setting.** `panels = zoom | normal` in `aspect.cfg`, off by default.
2. **The import hooks.** Redirect D2Glide's four drawing imports. A non-identity transform copies the vertices before passing them on. Log the state on each panel change.
3. **Find the control bar's draws** among the calls of D2Client `+0xC39E0`. Leave the transform off around them.
4. **The D2GL fields.** Find them through `_d2glConfigQueryImpl@4` and check its bytes before using it. Switch HD text, the HD cursor and item quantities off while zoomed, and back to the user's own values afterwards.
5. **The mouse.** Add the window subclass for the inverse transform and the `SetCursorPos` redirects for the forward one.
6. **Test in a game at 1068x800 and 1068x600:**
   - inventory, stash pages, cube, vendor, waypoints and the character screen;
   - hover and clicks, including drag and drop to the ground with one panel open;
   - the controller mode;
   - the item menu and the deposit button;
   - tooltips at the block's edges.

## Open questions

- Which of the about 70 calls in D2Client `+0xC39E0` draw the control bar, the belt and the skill pop-ups?
- What does PD2's D2GL mask texture cover, and does a zoom misplace it?
- Does `d2glCopyTooltipScreenShot` (PD2's copy-tooltip-as-picture) need the zoom? It reads window pixels from game coordinates.
- Is a short zoom animation (100–150 ms) worth it, instead of a jump?
