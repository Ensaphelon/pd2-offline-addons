# The picture fitted to the screen

On a 4:3 screen, such as an iPad streamed to with Sunshine and Moonlight, the game fills the screen instead of showing black bars above and below.

## The problem

PD2 plays at 1068x600, which is 16:9. D2GL keeps the picture's shape, so on a 4:3 screen (2048x1536) the picture is 2048x1151 and has 192 pixels of black above and below it. The main menu is 800x600, which is 4:3, so it fills the same screen.

The resolution cannot be changed in `SGD2FreeResolution.json`. PD2's build of SGD2FreeRes (3.0.1.0) ignores the list there:

- **The list is built in code.** Its in-game resolutions are a static vector with one entry. That entry is built from two immediates the first time the list is asked for: `+0x489E` `mov [ebp-0x20], 600` and `+0x48A7` `mov [ebp-0x1C], 1068`.
- **Every lookup reads a copy.** The copy is at `+0x42FEC`. It is refilled from the vector (`+0x42F88`) whenever the game type changes.
- **The config parser forces 1068x600 too.** Even its parser for the config's `"WxH"` strings turns any value into 1068x600 (`+0xD2AA`).

## What this does

The width stays 1068. The height follows the shape of the monitor the game is on: 1068 × height ÷ width, rounded down to even, at least 600 and at most 900.

| Screen | In game |
|---|---|
| 16:9 (1920x1080, 2560x1440, 3840x2160) | 1068x600, as before |
| 16:10 (1920x1200) | 1068x666 |
| 2056x1300 | 1068x674 |
| 4:3 (2048x1536) | 1068x800 |

The view is as wide as before, and more of the map shows above and below. On the iPad the scale is the same as before, ×1.92.

**Where the height is written:**

- into the immediate, for a list that is not built yet;
- into both vectors, for one that is. An entry is MSVC's `std::tuple<int, int>`, which stores the height at +0 and the width at +4.

**When it takes effect.** SGD2FreeRes reads the list again each time the game switches to its in-game resolution. That happens on every join, and it is where SGD2FreeRes hands the size to D2GL (`_setCustomScreenSize`). So the height is changed only in the menus, and it takes effect on the next game. Sunshine switches the desktop to the client's resolution, so going from the PC to the iPad needs no restart: leave the game and join again.

## Why the rest copes with another height

- **The game's panels.** SGD2FreeRes centres them vertically on any height. It sets ScreenShiftY to `-(height / 2 - 240)` and moves the item grids by the same rule. This is upstream SGD2FreeRes code, read in an open fork of the same version (`set_screen_shift`, `position_realignment.cc`). At 800 the panels and their grids move down 100 pixels together. The control bar and the belt stay at the bottom.
- **PD2's own interface.** ProjectDiablo.dll reads the screen height (D2Client `+0xDBC4C`) in 93 places, as `height + PanelDY (+0x11B9A4) + constant`. That is the same formula D2 itself uses for its panels. PD2's stash buttons, material tabs and other additions therefore move with the game's panels. The one place PD2 checks the resolution looks at the width (`+0x2EFD30`, width == 1068), and the width does not change.
- **This plugin's own drawing.** The item menu, the deposit button and the beam use the same screen and panel variables.

## Settings

`aspect.cfg` beside the DLL can pin the height. It is read again in the menus, so a change takes effect on the next game.

```
height = auto    # follow the screen (the same as no file)
height = 600     # PD2's own 1068x600 on any screen
height = 800     # 1068x800 on any screen
```

A value outside 600–900 counts as `auto`.

```
rooms = normal   # the floor reaches as far as D2 has it (see "Rooms at the edges")
panels = stretch   # open panels drawn larger (prototype, see ui-zoom.md)
panel_scale = 1.2  # how much larger, at most what fits above the control bar
```

## Checked against

Before anything is written, the plugin compares:

- the two immediates' instructions;
- the two instructions that load the vectors' addresses, which must point at `+0x42F88` and `+0x42FEC` of the loaded module.

If anything differs, as after a PD2 update, the log says so and the picture stays 1068x600. Every step is logged in `pd2addons.log` under `aspect:`.

## PD2's controller hints

In pad mode PD2 draws button hints over the game's panels. Every y it gives them is a constant for a 600-high screen. The panels are centred instead, so at 800 they move down 100 pixels and the hints stayed behind. Four places in ProjectDiablo.dll draw them:

| Place | What it draws | Calls (text, button, cell) |
|---|---|---|
| `+0x296D30` | The buttons listed beside the inventory ("Left Click", "Right Click", "Open Cube" ...) and PD2's help overlay | 28, 41, 4 |
| `+0x2ED720` | On the waypoint list, a button beside each row and LB/RB over the act tabs; LB/RB over a vendor's tabs; the bar of panels over the inventory, character, skill ... screens. It ends by calling `+0x296D30`. | 1, 8, 3 |
| `+0x2B75F3` | LB/RB over the stash tabs | 0, 2, 0 |
| `+0x2B8A09` | LB/RB over the trade stash's tabs | 0, 2, 0 |

On the waypoint list the buttons sat three rows above the rows they pick. PD2 puts the button for row *n* at y `145 + 36n`. The game draws that row's icon at about `89 + 36n` (a table at D2Client `+0xDE6D8`) less the panel shift. The shift is -60 at 600 and -160 at 800.

These 89 drawing calls go through small thunks. Each adds `(height - 600) / 2` to the call's y and goes on to the real function. The height is read on every call, so at 600 the hints are where PD2 puts them. Three functions are redirected:

| Function | Arguments | y |
|---|---|---|
| `+0x324840` text | fastcall (text, x, y, colour, 0) | `[esp+4]` |
| `+0x296C80` button icon | (id, x, y, 0x14), caller cleans | `[esp+4]` |
| `+0x322180` cell | stdcall (context, x, y, -1, 5, 0) | `[esp+0xC]` |

For each place, the bytes it starts with and its three counts are checked first. A place that differs after a PD2 update is left as PD2 has it, and the log names it.

**Not covered.** Other PD2 code draws at fixed y too: `+0x34FED0`, `+0x351E60`, `+0x352DD0` (drawn after the game's panels, for UI 0x20 and 0x1E), `+0x2F04B0`, `+0x2F0D00`, `+0x2BECC0`. What those draw was not looked into. If a PD2 window or hint is out of place at 800, these are where to look first.

## PD2's stash pages

The game's panel shift (D2Client `+0x11B9A4`) is `-(height / 2 - 240)`: -60 at 600, -160 at 800. PD2 reads it in 95 places through nine pointers of its own. Nearly everywhere it either adds it to the screen height (`height + shift - c`, measured from the panel's bottom) or takes it from a constant (`c - shift`, from the panel's top). Both follow the panels down.

Five places add it to a constant. They set the base of the compendium's Uniques and Sets pages and of the Maps page in the stash: `(panel x + 0xF, shift + 0x64)`. At 600 that is y 40, as meant. At 800 it is -60, so the pages went 100 pixels up while the stash went 100 down (2026-12-05).

| Place | What |
|---|---|
| `+0x29F0C8` | Uniques/Sets: the base the page is drawn from |
| `+0x2A10FB`, `+0x2A125D` | Uniques/Sets: the same base, for the mouse |
| `+0x2A939D` | Maps: the base the page is drawn from |
| `+0x2A999F` | Maps: the same base, for the mouse |

Each one reads the shift through PD2's pointer: `mov eax, [pointer]`, then `mov reg, [eax]` and `add reg, 0x64`. In those five instructions the pointer is replaced by one of ours. Its value is `shift + height - 600`: the shift itself at 600, and -160 + 200 = 40 at 800. The bootstrap loop updates the value every 15 ms.

**The Maps page's clicks.** A sixth place uses the same wrong base without reading it, so a search for the shift does not find it. The fix of the five above made the Maps page look right, but clicks still landed 200 pixels higher (2026-12-05).

- `+0x2A7660` is PD2's hit test for the pages of its materials stash. It is called with the click's position, and a jump table (`+0x2A7BBC`) picks a branch by page, 0xC to 0x10.
- It measures y from the panel's bottom, `rel = y - (height + shift - 0x1EC)`, which is right. The other pages' branches use `rel` as it is.
- The Maps branch (`+0x2A7A80`) adds `height - 0x250` to `rel`, with the height still in `ecx` from the start of the function. The height cancels out, which leaves `y - shift - 0x64`: the old base again.
- Its `add ecx, -0x250` becomes `mov ecx, 8`. That leaves `y - (height + shift - 500)`, which is the same number at 600 and at 800 is the base the page is now drawn from.

Checked in a test that runs PD2's own function on a fake D2Client: at 800, a click inside each drawn map cell picks that cell, with the same edges as PD2 has at 600.

The drawing and the mouse move together, so either all six are changed or none. Each place is checked first. For the five, that is the `A1` opcode, PD2's pointer and the `add reg, 0x64` after it. For the hit test, it is:

- the load of the height into `ecx`;
- the `sub edx, ecx` and the shift's pointer after it;
- the Maps entry of the jump table;
- the branch's own bytes.

The Uniques and Sets pages have no such second path. Their mouse checks compare the cursor with positions worked out from the base the page is drawn from (`+0x29F0C8`, passed on to `+0x29F500`, `+0x29F750`, `+0x2A0390`), or from the two patched mouse sites. All 93 reads of the height were also checked for `c - height`. This is the only one.

## Rooms at the edges

At 1068x800 the corners of the screen showed black floor, which filled in as the player walked closer.

**Why.** D2Client draws the floor of the rooms near the player's room, and nothing else. The floor pass (D2Client `+0x14050`) takes the player's room (D2Common #10331) and walks its list of near rooms (#10383). D2Common builds that list once per room (`+0x44DF0`). It holds every room of the same level whose gap to this one is under 6 tiles on both axes: the room itself and the ring around it. Outdoors a room is 8x8 tiles, so the floor reaches at least 8 tiles past the player's room.

A tile is 160x80 pixels. With the player at the centre, the corner of a 1068x600 screen is 7.1 tiles away along a tile axis. The corner of a 1068x800 screen is 8.3 tiles away, and further when the player is not exactly at the centre.

**What this does.** When the picture is taller than 600, the client's rooms get wider lists: a gap under 10 tiles, which outdoors is a second ring. Only the client's lists change. In single player the server keeps its own rooms in a separate DRLG in the same process. So the active monsters, what the server sends and everything else about play stay as they are.

The wider lists work through D2's own machinery:

- **The second ring gets loaded.** When the server sends the first ring, D2Common's status propagation marks the rooms in the lists as "out of sight". D2Client's tick preloads those (D2Common #10715, `+0x7C170`). It builds one waiting room every 5 ticks. With wider lists more rooms wait, so for the client the countdown is cut to one tick, and a fresh area fills in within about a second.
- **The floor pass draws it.** It draws every room in the list that has been built.
- **The floor crosses level borders.** Outdoor levels such as Blood Moor and Cold Plains meet without a warp. D2 links the rooms along such a border through the levels' `Vis` and `Warp` entries. The same is done here at the wider gap. A neighbouring level that D2 has placed but not filled yet is filled, which is what D2 itself does for the rooms along the border.

**How the lists are widened.** D2Common's builder (`+0x45550`) runs unchanged. Its two callers (`+0x7BFB6` and `+0x7C0F9`) go through a thunk, which appends the extra rooms afterwards. The list is reallocated in the pool D2 used and sorted with D2's own rule (`+0x445A0`). A list is never changed after it is built. D2 counts each room's references through these lists (`wRoomsInList`) and undoes them through the same lists.

**What it does not change.** Monsters in the second ring are not sent until they are in the server's first ring, as before. They can now appear on floor that is already drawn, where before the floor there was black. The automap reveals the second ring too, because D2Client reveals the rooms in the same list.

`rooms = normal` in `aspect.cfg` turns this off. It takes effect on the next game. Before hooking anything the plugin checks the builder, its callers, the gap of 6, the preload countdown, the level lookups and D2Client's call to the preload. If any differs, the log says so and the rooms load as the game loads them. After each game the log says how many lists were widened.

## Seen in a game

On 2026-12-04, at 1068x800 on the iPad: the picture fills the screen, and the panels and the frame sit right. Two defects were found then and fixed the same day, not yet seen in a game:

- **The controller hints.** They were drawn at the 600-high positions. See "PD2's controller hints" above.
- **Black floor at the edges.** It filled in only as the player walked closer. See "Rooms at the edges" above.

On 2026-12-05 the waypoint list turned out to have the same fault as the hints: PD2's buttons beside its rows were drawn at the 600-high positions. That place, and LB/RB over the stash tabs, were added the same day, and the waypoint list was then seen right in a game. The same day the Uniques, Sets and Maps pages of the stash were found shifted. See "PD2's stash pages" above. After the first fix they were seen drawn right in a game, but on the Maps page clicks still landed at the old place. The Maps hit test was fixed the same day; that is not yet seen in a game.
