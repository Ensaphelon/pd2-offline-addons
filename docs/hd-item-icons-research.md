# Research: item pictures upscaled to HD

Status: research (2026-12-05). Option 1 is now a test build: see [hd-items.md](hd-items.md).

**The goal.** Item pictures (inventory, stash, cube, belt, vendor, the item on the cursor, socketed gems and runes) are drawn sharp at the window's resolution from AI-upscaled copies, instead of D2's 28-pixel cells enlarged by the upscale.

## Why they look pixelated

Item pictures are DC6 files in the MPQs (`data\global\items\inv*.dc6`): 28x28 for a gem or a rune, up to 56x112 for a two-handed weapon.

D2GL (see [ui-zoom-research.md](ui-zoom-research.md)) draws every Glide sprite into one framebuffer at the game's size (1068x800 on the iPad). The textures are palette indices, sampled nearest-neighbour. The frame is then upscaled to the window, about 2.6 window pixels per game pixel. Inside a stretched panel ([ui-zoom.md](ui-zoom.md)) it is about 3.1.

A 28x28 gem therefore covers about 87x87 screen pixels, built from 28x28 source pixels. No setting changes this. The game framebuffer cannot hold more detail than the game's size.

**Bigger DC6 files in the MPQ do not help either.** D2 draws a picture at its pixel size. A 112x112 gem would cover four cells.

## What is already on this computer

**Extraction.** `pd2-holy-inventory` (`apps/server/pd2_holy_inventory/services/asset_worker.py`) already decodes the item DC6 files to PNG. It handles:
- the ACT1 palette;
- the InvTrans colour maps;
- the Colors.txt tints.

Its latest cache has 421 base pictures and 306 tinted variants.

**Upscalers.** The upscale lab, a folder outside this repository, has:
- `realesrgan-ncnn-vulkan.exe` with realesrgan-x4plus, realesrgan-x4plus-anime, ultrasharp-4x, remacri-4x, ultramix-balanced-4x and high-fidelity-4x;
- a venv with torch, spandrel and diffusers, plus `4xNomos8kDAT`.

**A test run.** Twenty pictures went through five ncnn models in seconds, with alpha kept. They included gems, runes, an amulet, a ring, a jewel, armour, helmets, swords, a staff and a map. What the results showed:

- **ultrasharp-4x, remacri-4x, ultramix-balanced-4x.** These stay closest to the original and keep its texture: mail, engraving, wood. They also sharpen D2's dithering into noise on some items (a purple hood).
- **realesrgan-x4plus.** Smoother, a middle ground.
- **realesrgan-x4plus-anime.** The cleanest outlines, but it flattens texture and sometimes changes the shape (the amethyst).

The models' output is 4x. On screen 2.6–3.1x is needed, so 3x with mipmaps is enough.

## Where an HD picture can be drawn

PD2's `glide3x.dll` is a D2GL build. The parts read for this match upstream D2GL (github.com/bayaraa/d2gl, GPL-3): the same mod shader text, the same uniform names, and `CreateThread`/`wglMakeCurrent` for a render thread. No public source of PD2's fork was found.

How D2GL makes a frame:

1. **The game thread** records commands. D2Gfx draws become Glide vertices. D2GL's own objects (HD text, the HD cursor, item quantities, HD tooltip boxes) become `VertexMod` quads.
2. **The render thread** owns the GL context. It:
   1. draws the Glide vertices into the game framebuffer;
   2. upscales the result to the window (shader preset, sharpen, FXAA);
   3. draws all `VertexMod` quads in one `glDrawElements` with the mod program. That program's samplers are `u_CursorTexture`, `u_FontTexture`, `u_MapTexture` and `u_MaskTexture`, and its `u_MVP` maps game coordinates to the window;
   4. draws D2GL's own options menu and calls `SwapBuffers`.

**HD tooltip boxes are in the mod layer.** `HDText::drawFramedText` pushes its background as a mod object. So anything drawn between steps 2.2 and 2.3 is covered by HD tooltips, HD text, the HD cursor and item quantities, which is the right order for item pictures.

**PD2's mask.** PD2's build adds a mask to the mod shader: a mod pixel is hidden where `u_MaskTexture` (attachment 2 of the game framebuffer) is set. Some Glide draws therefore hide HD text under them. Which ones is not known. If the HD pictures are tested against the same mask, they would be hidden by the same things.

## Options

### 1. Draw HD pictures just before D2GL's mod layer (recommended)

**On the game thread.** `ui_zoom.c` already passes every D2Gfx image call through a thunk. For each call:

- Identify the picture by a hash of its DC6 frame: width, height and encoded bytes, read through the call's CellContext → CellFile → frame. The same hash is computed offline from the MPQ, so no file names are needed. Any picture in the pack is replaced: items, gems, runes, sockets, and the pictures in the item menu.
- Identify the colour by a hash of the remap table passed with the call.
- Record the quad as drawn, after the stretch, and the draw mode (ethereal is half-transparent), in drawing order.
- Hand the list to the render thread at `grBufferSwap`, one list per frame.

To verify first:
- that a loaded CellFile keeps the file's frame bytes;
- which argument carries the remap.

**On the render thread.**

- Find D2GL's `glDrawElements` pointer: the one word in glide3x's data that holds `opengl32!glDrawElements`. This is the same scan as for the mouse pointers, so it survives updates.
- In the hook, when the bound program has a `u_FontTexture` uniform (the mod program), first draw the HD quads:
  - with a small program of our own;
  - with one texture atlas, linearly filtered with mipmaps;
  - with `u_MVP` read from the mod program.
- Then restore the GL state D2GL caches: program, VAO, buffers, texture unit, blend and viewport.

**Covering.** The low-resolution picture is still drawn in the game layer underneath. Each HD picture's alpha is widened to cover the original's pixels, so no stair-steps show at its edge.

Something D2 draws later over a picture in the game layer would be wrongly covered by the HD picture. Examples are the item menu's box and PD2's overlays. Those rectangles are known from the same thunks, and the HD picture skips them there. Tooltips need nothing, because they are in the mod layer.

**Colours.** Each (frame, remap) pair is its own HD picture. There are two ways to produce them:
- upscale the base pictures and every tint of each tintable item ahead of time;
- or, on first sight of a pair, have the DLL write the original pixels to a folder and a script upscale them for the next game.

### 2. Draw over the finished frame at `SwapBuffers`

Simpler, because the hook is one import of glide3x. But the HD pictures would cover HD tooltips, HD text, the HD cursor and item quantities. Rejected.

### 3. A rebuilt `glide3x.dll`

Upstream D2GL could get an HD-sprite feature. But PD2's fork is not public, and ProjectDiablo.dll depends on its additions:
- `d2glConfigQueryImpl` and `d2glConfigSetImpl`;
- the tooltip screenshot;
- the global offsets;
- the mask.

PD2Launcher also replaces the file. Rejected.

## Open questions

- Which model, judged on the iPad at the real size (2.6–3.1x), not at 4x?
- Does the pixel noise on dithered items need a denoise step before or after the upscale?
- What sets PD2's mask attachment?
- Panel art (frames, the inventory grid) stays pixelated. The same machinery could replace it later, but those sprites are large and tiled.
