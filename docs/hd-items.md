# HD item pictures (test)

Status: test build, 2026-12-05. The first test replaced nothing: of the test set only the empty socket was looked up (see "The first test" below). The second test found the items looked up but every one refused by a size check (see "The second test"). In the third test the pictures were drawn in HD but 4 game pixels too high, and the game's own pictures flickered under them (see "The third test"). In the fourth test the places were right, but a hovered item stayed low-resolution for half a second after the mouse left, and the originals still flickered under the copies (see "The fourth test"). In the fifth test hovering was right, but the flicker stayed (see "The fifth test"). The sixth build fixed it, seen in a game and in the log on 2026-12-05. The seventh build (installed 2026-12-05 18:43) adds see-through pictures, pictures laid over HD ones drawn again over them, and screenshots for the test (see "The seventh build"). On 2026-12-09 the HD copies looked darker than the game's pictures. The eighth build (installed 2026-12-09 10:18, not yet tested) draws them through the game's gamma, and the copies were retoned (see "The eighth build"). Off unless `aspect.cfg` says `hd_items = on` or `hd_items = dump`. Code: `src/hd_items.c`, riding on `src/ui_zoom.c`'s thunks. Pictures: `tools/hd_items.py`. The research is in [hd-item-icons-research.md](hd-item-icons-research.md).

## What it does

An item picture with an upscaled copy in `ProjectD2\hd-items\` is drawn from that copy at the window's resolution, in the inventory, the stash, the cube, the belt, on the cursor, in sockets and in the item menu. A picture without a copy is drawn as the game draws it.

The test set holds 152 pictures:
- everything on the paladin, its mercenary and in its inventory and belt, with what is in their sockets;
- everything in the shared stash;
- every rune, gem, skull and map picture;
- the empty socket (`data\global\ui\PANEL\gemsocket.dc6`).

## How

**Which picture.** On the game thread, each D2Gfx image call from the interface is looked up: 10041 (image), 10019 (shifted), 10074 (vcrop, only when drawn whole), 10079 (clipped) and 10046 (fast). The frame is read from the CellContext's CellFile and frame number, or from its frame pointer (`+0x3C`) when it has no CellFile. The key is:
- an FNV-1a 64 hash of its DC6 frame: width, height and length as DWORDs, then the encoded bytes, which D2 keeps in memory as they are in the file;
- for a recoloured item, the hash goes on over the 256-byte colour remap passed with the call;
- for a palette shift (10019) or palette index (10046) other than 0, over a tag and that number. What those do to the colours is not known yet, so such pictures get no copy for now.

Draw mode 5 (normal) is always replaced, drawn opaque. Since the seventh build other modes are replaced too (`hd_items_translucent`, on by default), drawn the way D2Glide drew the picture: see "The seventh build".

**The frame's list.** A hit becomes an entry in the frame's list, with the box its vertices are drawn at. D2 draws a frame without offsets up and to the right from the point it is given, its bottom-left corner. The quad is the size of its texture, rounded up to powers of two: a 28x28 gem on a 32x32 quad, the picture at the quad's bottom-left, the rest transparent. So the HD copy goes at (x, y - h) .. (x + w, y), times the panel stretch about (x, y). If that is not inside the quad, or the quad is twice the picture's size or more, it is drawn as the game draws it. Anything drawn after the first entry is kept as a box too, as something that may cover an earlier picture.

**Hiding the original.** A picture's vertices are not handed to D2GL, so no low-resolution edge shows around the HD copy. Two cases are exceptions:
- the picture was covered in one of the two frames before;
- the render thread has not drawn HD pictures for 500 ms. If it stops, the game's own pictures come back.

**Handing over.** D2GL renders on its own thread. At the buffer swap the list is handed over, and D2GL's game thread then releases the semaphore of the command buffer the frame went into. The render thread waits on that semaphore before drawing the frame. Both calls are glide3x imports, so the list is tied to the semaphore on release and taken up on the wait. The render thread thus draws exactly the list of its frame.

**Drawing.** glide3x's `glDrawElements` import is hooked. When the program in use is D2GL's mod program (it has `u_FontTexture`), the pictures are drawn first:
- with a program, vertex array and textures of our own;
- on the last texture unit;
- through the mod program's `u_MVP`, from game coordinates to the window;
- with trilinear filtering from the 4x copy.

HD text, the HD cursor, item quantities and HD tooltips are drawn after them by D2GL, so they stay on top. Every piece of GL state touched is put back.

Covering works like this. A box drawn later counts only where its picture is, not its whole quad, when it is a picture of known size without offsets:
- A picture covered later in the frame by something not drawn in HD (the item menu's box, PD2's overlays) is left to the game when its own pixels were drawn.
- If its pixels were held back, the HD copy is drawn anyway for that one frame. From the next frame on, its pixels are drawn again.
- A picture covered once stays with the game's pixels for 2 frames more.

## The pictures

```sh
"<lab>/venv/Scripts/python.exe" -I tools/hd_items.py build --game "<...>/ProjectD2" --names names.txt \
    --esrgan "<lab>/esrgan/realesrgan-ncnn-vulkan.exe"
"<lab>/venv/Scripts/python.exe" -I tools/hd_items.py seen --game "<...>/ProjectD2" --esrgan "<...>"
```

`names.txt` has one picture a line, named as pd2-holy-inventory names them: `invgsye`, `invcap__t8-12` (InvTrans 8, Colors.txt row 12), or a path in the archives. `seen` upscales what the DLL wrote to `hd-items\seen\` with `hd_items = dump`, so a picture can be added by showing it in the game once.

**The model.** The ultrasharp-4x result is averaged with realesrgan-x4plus:
- ultrasharp keeps the most detail, but sharpens D2's dithering into noise;
- the average keeps the detail without the noise.

**A recoloured item** (a tinted unique or set item) is not upscaled as recoloured. The remap squeezes it into a few shades, and the upscaler sharpens the steps. Instead the plain picture is upscaled and the remap is carried over. Each HD pixel is matched to the nearest four colours of the plain picture's palette, takes what the remap turns them into, and keeps its own difference from them.

**The tone.** The models come out a little darker than the picture they start from. `match_tone()` takes that out of every copy (see "The eighth build"):
- each original pixel is compared with the average of the HD pixels over it;
- the difference is blurred and scaled up;
- it is added to the copy.

`retone` does it for the copies already made:

```sh
"<lab>/venv/Scripts/python.exe" -I tools/hd_items.py retone --game "<...>/ProjectD2" --names names.txt [--out <folder>]
```

The copies' transparent pixels take the colour of the picture's edge, so filtering does not darken the outline.

**The file.** Each copy is `hd-items\<key>.rgba`:
- a header: "HDI1", then the game picture's width and height and the copy's width and height, all as DWORDs;
- then RGBA pixels, top row first.

`index.txt` lists key, name and size.

## The first test

On 2026-12-05 the first build looked up only 10041 calls that had a CellFile. In the game no item picture was looked up: there were no item-sized misses, no dumps and no hits, except the empty socket (`gemsocket.dc6`), drawn with draw mode 0 and so left alone. Upstream D2GL draws item quantities right after a 10041 call, so items most likely do come through 10041. The open questions are whether their CellContext has no CellFile and whether they are drawn in another stage. The second build covers those cases and logs which of them it is.

## The second test

Item pictures are drawn by ProjectDiablo.dll (`+0x2F24C8`) with 10041, in D2GL's stage "after the automap". They were looked up and found: about 32 a frame. But every one was refused, because its vertices spanned 32x32 for a 28x28 picture. Five items in the inventory had no copy; they were dumped and upscaled with `seen --keys`.

## The third test

The texture's first texel is at the quad's top-left. The picture is at the quad's bottom-left. So the third build, which placed the copy by the texture coordinates, drew it 4 game pixels too high. The original's bottom rows showed under it.

The pictures also flickered. In 30 s, 42% of the pictures with a copy were covered by something drawn after them. A covered picture is drawn by the game, so a picture covered in some frames and not in others switched between the two. The covering boxes were whole quads, transparent edges included. The fourth build:
- counts a picture's own box, not its quad;
- holds a covered picture for 30 frames;
- logs the first 16 kinds of covering box, with their caller.

## The fourth test

The pictures were in the right places. Two faults remained:
- A hovered item with sockets stayed low-resolution for half a second after the mouse left. Its socket frames (`D2Client+0x95244`) cover it while it is hovered, and the 30-frame hold kept it with the game afterwards.
- The originals were held back in only 54% of the frames, so their pixels showed under the copies' soft edges in the other frames. Holding back depended on the picture having been drawn uncovered at the same place in the frame before. Why that missed so often was not found.

The fifth build holds back every picture not covered in the last two frames, with no look at the frame before, and the hold is 2 frames. Some 10 s after the first HD pictures it logs six frames in a row: how many pictures were held back, and why any were not.

## The fifth test

The six logged frames showed the cause of the flicker. In three of them all 51 uncovered pictures were held back; in the other three none were. In those frames the render heartbeat read as 4294967295 ms old, or 15 ms old while not held back.

The render thread sets the heartbeat at any moment. The game thread took the time first and read the heartbeat after it, so the heartbeat could be a tick newer. The unsigned age then wrapped round, and the whole frame drew the originals too.

The sixth build decides once per frame, at the swap before it, whether pictures hold their pixels back. It reads the heartbeat once and takes its age as signed. The "Why that missed so often was not found" of the fourth test was this.

## The sixth test

The user saw no flicker. In the log, all six logged frames held back 51 of 55 pictures; the other 4 were covered. Over 30 s, 68969 of the 69114 uncovered pictures were held back (99.8%).

Still drawn by the game:
- pictures covered by something drawn after them: a belt potion under a 20x20 picture from `ProjectDiablo.dll+0x296D18`, a socketed item while it is hovered, and a stash item under a 28x28 picture from `ProjectDiablo.dll+0x2B58C3`;
- ethereal items (draw mode 1) and the socket frame (draw mode 0).

## The seventh build

Three things, for one test (`aspect.cfg` switches, all on by default):

**See-through pictures** (`hd_items_translucent`). Ethereal items are drawn with draw mode 1, the socket frame with draw mode 0. D2Glide turns a draw mode into Glide state, and D2GL draws with it. Its calls are followed in D2Glide's imports from glide3x (`_grAlphaBlendFunction@16`, `_grAlphaCombine@20`, `_grColorCombine@20`, `_grConstantColorValue@4`). The HD copy is drawn the same way:
- `rgb_df` 5 (alpha blend): alpha from `grConstantColorValue`'s low byte when `grAlphaCombine` is LOCAL;
- 4 (add): `GL_SRC_ALPHA, GL_ONE`, with that alpha when `rgb_sf` is SRC_ALPHA;
- 2 with `rgb_sf` 0 (multiply): `GL_DST_COLOR, GL_ZERO`, uncovered pixels white;
- 0 (replace): opaque;
- anything else, a solid colour (`grColorCombine` LOCAL) or 2x modulate: left to the game.

The vertices' colour (`argb` at +8 of a vertex) tints the copy, as it tints the game's picture. Draw mode 5 is drawn opaque whatever the state followed says.

**Pictures laid over HD ones** (`hd_items_covers`). PD2's icon on a belt potion, the socket frame, the cursor: drawn after an HD picture and over it, so the game drew it under the HD copy. Before, the HD copy was given up for the game's picture while covered. Now a picture without an HD copy, drawn after an HD picture and near it, is decoded from its DC6 frame with D2Glide's palette (`_grTexDownloadTable@8`, type 2) and its remap: an "overlay" (at most 384 a session, one per frame, remap and palette). If it lies over an HD picture, it is drawn again over the HD copy, nearest-filtered like the game's, in the frame's order. It is not drawn again if something drawn after it lies over it that cannot be drawn again (a box, a solid colour, a picture with offsets); then it covers, as before. An HD picture under a later HD picture that the game draws is drawn by the game too, so the later one is not hidden.

**Pictures read when first drawn.** Only the headers of `hd-items\*.rgba` are read at the start. A copy's pixels are read from its file the first time it is drawn, uploaded, mipmapped and freed: at most 12 a frame. The game's own picture is held back only once its copy is uploaded. So the whole set (some 100 MB of pixels) fits in the 32-bit game.

**Screenshots** (`hd_items_shots`). Up to 4 a session in `hd-items\shots\`, each once its condition has held for 30 frames in a row: `panel` (20 or more HD pictures drawn), `see-through`, `drawn-again`, and `panel-later` (20 or more, 90 s after the first). Each is a BMP of the window, read back at the buffer swap after D2GL has drawn everything, and a `.txt` with the frame's list: every entry, its key, its box in the game and in the window, its flags, draw mode, blend, alpha, colour and caller.

**The whole set.** `build` with every item picture name (1122 pictures, 973 new) failed twice on the GPU, an RTX 5080. Each time the NVIDIA driver logged "Graphics SM Global Exception: Multiple Warp Errors" (nvlddmkm event 13, Xid 13):
- At 17:13:01 realesrgan-ncnn-vulkan crashed with realesrgan-x4plus (exit 0xC0000409). The driver then logged event 153 every few seconds, until the computer hung and rebooted at 18:31.
- At 18:49:09 the second run hit it again, in chunks, after 256 of 657 base pictures. The computer rebooted at 18:50.

Runs of 20 to 150 pictures earlier that day logged no errors. Why the full set trips it is not known; an ncnn build too old for Blackwell is a guess. So `tools/hd_items.py` now runs the same models on the CPU by default (`tools/ncnn_torch.py`):
- it reads the ncnn `.param`/`.bin` files and runs their graph with PyTorch;
- it runs at idle priority, on `--threads` threads (default 4);
- `--gpu` brings back realesrgan-ncnn-vulkan.exe.

The CPU results match the GPU's. Mirrored padding of 10 pixels round the picture, as the exe does, and a bicubic alpha (a = -0.75) give:
- the same alpha;
- colour within 0.2 of 255 on average (p99 1), from fp16 rounding.

Edge-repeated or zero padding were 2 to 7 off. A 28x28 picture takes about 0.4 s through both models on 2 threads.

Pictures are upscaled in chunks of 64 base pictures, each written as it is done, so a stop loses one chunk at most.

The rest of the set was done on the CPU (4 threads, idle priority) from 18:56 to 19:05. 640 copies were written from 401 base pictures, and none failed. `hd-items\` now holds 1130 copies, 211 MB.

## The eighth build

On 2026-12-09 the HD copies looked darker than the pictures they replace. Two causes, both measured.

**The game's gamma.** D2GL's game shader puts every pixel it draws through a gamma table, `u_Gamma`, in `ubo_Colors` beside `u_Palette`: `FragColor.x = u_Gamma[int(FragColor.x * 255)].x`, and so on. The table is the game's brightness. The HD copies are drawn by a program of our own, so they never went through it.

The 67 test screenshots of 2026-12-05 to 12-09 show it. In flat areas of pictures the game drew, the screen is far brighter than the palette colour (medians of 36,006 pixel samples, per channel):
- 32 → 64, 64 → 113, 96 → 156, 208 → 250.

Pictures drawn again by us stayed at the palette's colours: 32 → 36, 64 → 66. Over whole pictures, the game's came out 48% above the palette in luma, and the HD copies 8% below it.

The fix is in our fragment shader. It declares the same `ubo_Colors` block and reads D2GL's own buffer, at the binding point D2GL's game program uses:
- The binding point is found by asking the linked programs for the block.
- The buffer is read back once, to check that it holds a rising table and D2Glide's palette.
- The table is interpolated between entries.
- Until the block is found, our program reads a buffer of its own, so the block always has one.

`hd_items_gamma = off` draws without the table. Bloom, sharpening and FXAA are D2GL's post-processing of the game layer. The HD layer is drawn after them and still gets none of them.

**The upscale.** The models came out darker than the picture they start from. Each copy was scaled back down (alpha-weighted, 4x4 HD pixels per original pixel) and compared with its original, over all 1130 copies:
- luma 71.5 against 74.8: −3.25 of 255, p5 −7.6;
- dark pictures (maps, jewels, Diablo's blood) up to −10.

`match_tone()` in `tools/hd_items.py` fixes it. Per original pixel, the difference from the original is blurred (σ = 1 original pixel), scaled up bilinearly and added to the copy. After it:
- luma +0.12 (p5 −0.05, p95 +0.34);
- per-pixel |difference| 8.5 → 7.0;
- detail (mean |Laplacian|) 21.31 → 21.35, unchanged.

Every new copy gets it, and `retone` gave it to the 1130 copies already there.

**The index.** 338 copies were missing from `hd-items\index.txt`. `build` wrote the index at the end of a run, and the run cut short by the GPU fault on 2026-12-05 never got there. `build` now adds every copy there is that the index lacks, and `retone --names` found the missing ones by name.

## Log lines

- `hd items: 152 picture(s) loaded from hd-items\, ... KB`
- `hd items: on -- glide3x's semaphores and glDrawElements followed ...`
- `hd items: D2GL's render thread picks up the frames' lists`
- `hd items: D2GL's mod program is N`, then `drawing on D2GL's render thread (texture unit ...)`
- `hd items: picture ... drawn at x,y .. x,y (x1.000)`: the first three, to check the box against the size.
- `hd items: no HD copy of <key> (WxH, function, colours, draw mode, extra) -- stage, from caller`: the first 150 misses.
- `hd items: D2Gfx's <function> first draws in <stage>: WxH, from <caller>`: once for each function and stage.
- `hd items: a picture drawn by D2Gfx's <function> is not looked up: <why>`: once for each function and reason.
- `hd items: an item-sized picture ... in the world / the automap ... -- not looked up there`: up to 32.
- `hd items: vertices WxH ... outside every drawing call followed`: item-sized vertices from a D2Gfx function not followed, up to 24.
- Every 30 s: pictures with an HD copy, how many at their size and see-through, how many stood in for the game's, how many were covered, how many were drawn in HD; pictures laid over others, how many over HD copies, how many drawn again.
- Seventh build:
  - `hd items: on -- ...; D2Glide's blend followed, its palette followed; see-through pictures in HD, pictures laid over HD copies drawn again, screenshots on (at most 4)`;
  - `hd items: palette N from D2Glide (...)`: the first 3 palettes and every 50th. With none, nothing is drawn again;
  - `hd items: draw mode M drawn by D2Glide with blend sf/df, alpha ..., colour ..., vertex colour ... -- drawn in HD with ...`: once per draw mode;
  - `hd items: picture ... has ... drawn over it (...) -- drawn again over the HD copy`: the first 24 kinds;
  - `hd items: ... not drawn again over the HD pictures: ... lies over it`: the first 8;
  - `covered by ... (..., why)`: why a picture over an HD one was not drawn again;
  - `hd items: N HD copies uploaded (key, WxH, in T ms)`: the first 3 and every 100th;
  - `hd items: first frame with see-through HD pictures` and `first frame with pictures drawn again over HD copies`;
  - `hd items: screenshot <path> written`.
- Eighth build:
  - `hd items: D2GL's ubo_Colors (program P, binding B, buffer N at O): gamma 16 -> .., 32 -> .., 64 -> .., 128 -> .., 192 -> .., 255 -> ..; palette 1 = r,g,b (as D2Glide's) -- the HD pictures go through it`: the game's gamma table, red channel;
  - `hd items: ubo_Colors of program P (binding B) does not look right yet: ...`: on the first try only, tried again every 3 s;
  - `hd items: D2GL's ubo_Colors not found in 20 tries -- the HD pictures are drawn without the game's gamma`;
  - `aspect.cfg says ...` ends with `gamma the game's` or `gamma none`.

## To check in a game

- The paladin's equipment, inventory and belt; the mercenary's equipment; the shared stash and the materials tab.
- Hovering an item with sockets: the gems, runes and jewels in it.
- Picking an item up and dropping it: on the cursor it may show the original while it moves.
- Tooltips, item quantities and the HD cursor over the pictures.
- With the panels stretched (`panels = stretch`) and without.
- Eighth build: the HD pictures as bright as the game's own beside them (the belt's potions, the panels' frames); the game's gamma slider changes them too.
- Seventh build: an ethereal item; a hovered socketed item (its socket frames); the belt with PD2's icons on the potions; the cursor over items; items never seen before (the whole set).
