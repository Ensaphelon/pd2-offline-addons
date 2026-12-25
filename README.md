# pd2-offline-addons

Add-ons for Project Diablo 2 in offline single-player: one DLL, one patch to `Game.exe`, and each
feature turned on or off from the in-game pause menu.

Merged from three separate projects, whose histories are preserved here in full — the commit
messages carry the reverse engineering each feature rests on, which is the part that would be
expensive to rediscover:

| Feature | Was | What it does |
|---|---|---|
| Quick Restart | `pd2-quick-restart` | A `RESTART` line in the ESC menu that drops and remakes the game |
| Holy Grail beam | `pd2-holy-grail-tracker` | A shaft of light over a drop that would be new to the collection |
| Offline DPS meter | `pd2-dps-meter-offline` | Makes PD2's own DPS counter work without a realm server, and writes each area's best down for `pd2-holy-inventory` |
| Quick exit | — | Leaving a game in its first seconds no longer stalls on sounds still loading: Storm's background reader runs without Fog's 256 KB/s brake — [docs](docs/exit-stall.md) |
| Straight to characters | — | The character screen where the main menu used to be — at launch with `-skiptobnet` (no title screen, no Battle.net logon) and on leaving a game — by pointing D2Launch's two calls at Single Player's own handler. Hold Shift to get the old behaviour — [docs](docs/charselect.md) |
| Automap on join | — | The automap — PD2's corner mini map — open from the first frame of every game, by the game's own toggle, so its arrow-key panning works too — [docs](docs/automap.md) |
| Pad in front only | — | PD2 reads the controller only while its window is the one in front, so a pad shared with an emulator does not play both — [docs](docs/controller-focus.md) |
| Item menu | — | LB on the pad or ~ over an item opens a menu of what can be done to it right there: craft it with each of its recipes (ingredients as pictures with counts, and what the recipe is sure to add), put random sockets in a clean base with the cube's socket recipe, make a runeword of a socketed base (a list of every runeword it takes, the runes out of the material tab), turn a magic or rare jewel into a Jewel Fragment (its key comes back), corrupt it, sell it — at a vendor or anywhere, if the game would buy it (Space, or Y / triangle on the pad) — or put it on the first shared-stash page with room, from anywhere, skipping the pages pd2-holy-inventory's settings leave alone. Only what applies to the item is listed; lines are chosen with the pad, the arrows or the mouse — [docs](docs/item-menu.md) |
| Deposit button everywhere | — | PD2's button that puts every material from the inventory into the material tab, and the gold carried into the stash, is there whenever the inventory is open, not only at the stash. Click it, or press PD2's hotkey for it (B) — [docs](docs/deposit-button.md) |
| Favourite items | — | Any item, a rune or a gem too, marked as a favourite from the item menu or on pd2-holy-inventory's site. The mark is a spare bit of the item's own flag word, so it travels with the item in the save; a favourite gets a gold "Favorite" line in its tooltip — [docs](docs/favorites.md) |
| Craft from the item | — | Crafts the hovered magic or rare item with any of its recipes, or corrupts it, and leaves the result in the same slot. Ingredients come from the inventory, the cube or the material tab, so there is no walk to the stash. Weapons and quivers included. Picked from the item menu — [docs](docs/craft-from-item.md) |
| Pad cursor guard | — | While the pad drives the cursor, the mouse does not move it until PD2 switches to the mouse, so a `WM_MOUSEMOVE` Windows sends on its own no longer throws the cursor to the pointer, and a nudged mouse no longer leaves it on the control panel where casts do nothing — [docs](docs/pad-cursor.md) |
| Pad trace | — | A diagnostic, off unless `pad-trace.cfg` turns it on. It records the controller's input, PD2's mode changes, its synthetic cursor moves and clicks, and the cursor every frame. When the cursor jumps, PD2 switches to mouse mode, a right click casts nothing, or on Pause, it writes the 20 s around that moment to `pad-trace\` — [docs](docs/pad-trace.md) |
| Object guard | — | An object PD2 still points at after it is gone (the hovered-object label) is answered with 0 by D2Common instead of crashing the game — [docs](docs/object-guard.md) |
| Glide cache guard | — | D2Glide's texture cache kept whole. A picture whose cache entry names a slot that is not its own (the cause of "Unrecoverable internal error 6f8574ae") is logged with where it was drawn from and given a fresh slot. The pools are walked between frames, and a count that has drifted is set right — [docs](docs/glide-cache.md) |
| Crash watch | — | One line per game session in `pd2addons-exits.log`: who closed the game and with what code, or the crash (with a minidump in `crashes\`), or that it vanished without a trace. The previous session's log is kept as `pd2addons.prev.log` — [docs](docs/crash-watch.md) |
| Screen-shaped picture | — | On a 4:3 screen (an iPad through Sunshine and Moonlight) the game fills the screen instead of showing black bars: the width stays 1068 and the height follows the monitor's shape, 1068x800 at 4:3 and 1068x600 at 16:9 as before. PD2's resolution mod forces 1068x600 in code, so this sets the height in memory. On the taller picture PD2's pad hints follow the panels, and the client loads a second ring of rooms so the floor reaches the corners — [docs](docs/aspect.md) |
| Larger panels | — | A prototype, off unless `aspect.cfg` says `panels = stretch`. While a panel is open, the panels alone are drawn larger: x1.2 at 1068x800, as much as fits above the control bar. The world, the bar and PD2's pad hints stay as they are. D2GL's HD text, HD cursor and item quantities stay on and move with the panels. The mouse is turned back into D2's coordinates, so every click lands where it did — [docs](docs/ui-zoom.md) |
| Addon Options | — | A line of our own in the game's Options, after PD2 Options, with FONT SETTINGS: sliders for the names of dropped items, tooltips and an NPC's windows, 50% to 300% of D2GL's own text size, past its limit of 120% for all text at once; TOOLTIP SETTINGS, an item's tooltip in two columns; MAP SETTINGS, a dark background under the corner map ([docs](docs/map-shade.md)); and INVENTORY SETTINGS, the pad's Inventory tab as two larger ones and PD2's list of buttons hidden ([docs](docs/inventory-tabs.md)); and HUD SETTINGS, the bottom of the screen in another style ([docs](docs/hud.md)); and WORLD SETTINGS, the world closer with the interface as it is ([docs](docs/world-zoom.md)) — [docs](docs/addon-menu.md), [sizes](docs/text-size.md) |
| Items off a mule | — | An item off one of pd2-holy-inventory's mules put on the character in the game that is running, and back onto its mule, without leaving: `tools/give_item.py find`, `give`, `back`. A move, not a copy; a line on the screen says what went where — [docs](docs/give.md) |
| HD item pictures | — | A test, off unless `aspect.cfg` says `hd_items = on`. Item pictures with an AI-upscaled copy in `hd-items\` (made by `tools/hd_items.py`) are drawn from it at the window's resolution, just before D2GL's HD text and cursor, on D2GL's own render thread; a picture without a copy is drawn as the game draws it — [docs](docs/hd-items.md) |
| Vendor restock | — | PD2's gamble-window refresh button and hotkey on an ordinary vendor's trade window too, restocking it the way the game's own four-minute timer does — [docs](docs/vendor-restock.md) |

Two add-ons are not in the DLL at all, because they do not need to be — one edits a game table
inside its archive, the other generates rules into the loot filter:

| Feature | What it does |
|---|---|
| Item colours | Draws a unique item in another of the game's own 21 colours, by the column PD2's table already uses for it — [docs](docs/item-colours.md) |
| Affix ranges | Writes which affix gave a line of an item's tooltip, and what it could have rolled, at the end of that line — including a crafted item's recipe, identified by fingerprint — [docs](docs/affix-ranges.md) |
| Affix labels | The same answer as a block of loot-filter rules, for playing without the plugin. Superseded by the above, which can reach the stat line itself — [docs](docs/affix-labels.md) |

## Why one repository, and one DLL

Three reasons, in ascending order of how much they force the issue.

**The import-table patcher had been copied three times** and had already drifted to 479 / 382 /
385 lines. Each copy patches `Game.exe` the same way and every copy is a place the next fix has
to be remembered.

**The backups stacked.** Each installer kept its own backup of "the exe as it was before *I*
touched it", so removing the one installed first would restore a file that never knew about the
others and silently take them with it. A real installation reached
`61440 / 65536 / 69632 / 73728` bytes across three backups and the live file, with the pristine
original recoverable from exactly one of them.

**The ESC menu cannot have three owners.** The mechanism works by pointing the game's own menu
globals at a replacement array. Two plugins doing that independently means whichever ran last
wins and the other's entries vanish — with no error, because nothing failed. This one is not
untidiness; it is a resource that admits exactly one owner, and it is the reason the features
share a binary rather than merely a repository.

So: one patch, one backup, one DLL, one menu.

## Layout

```
beam.txt        the beam's default config — read from beside the DLL, re-read while the game runs
src/            one DLL: main.c drives menu/restart, the beam, and the DPS meter
pd2_offline_addons/   the installer — one patcher, one backup, one import entry, and the MPQ
                reader/writer the label and the item colours both go through
assets/         the ESC-menu label graphics, and the generator that sets them from D2's own font
docs/           each feature's own write-up, including the disassembly the offsets rest on
tools-beam/     the DCC->DC6 pipeline that produced the beam's artwork
```

`docs/` is worth keeping: the DPS meter's page carries the disassembly of PD2's own accumulator
and the gate that made it read zero offline, and the beam's carries what it took to get a real
game sprite drawn over a dropped item. Those are the expensive parts to rediscover.

## Building and installing

The game is a 32-bit process, so the target is i686 and that is not negotiable.

- **macOS** — `brew install mingw-w64`, then `./build.sh`
- **Windows** — install MSYS2 and `pacman -S mingw-w64-i686-gcc`, then run `./build.sh` from the
  **MINGW32** shell. The script already honours `CC`, so a differently-named compiler is
  `CC=gcc ./build.sh`.

```sh
./build.sh
python3 -m pd2_offline_addons status    --game "<path to>/ProjectD2/Game.exe"
python3 -m pd2_offline_addons install   --game "<path to>/ProjectD2/Game.exe"
python3 -m pd2_offline_addons uninstall --game "<path to>/ProjectD2/Game.exe"
```

Item colours are their own pair, because a colour is a matter of taste and should not arrive with
an install nobody asked it of. `--colour` is repeatable and omitting it means this project's own
choices; `uncolour` puts the data archive back.

```sh
python3 -m pd2_offline_addons recolour --game "…" --colour Toothrow=dgry
python3 -m pd2_offline_addons uncolour --game "…"
```

Affix labels are their own pair too, because they are written into `loot.filter` — a file
PD2Launcher rewrites from whichever filter is selected, which drops the block silently, so this
one needs putting back after a filter update.

```sh
python3 -m pd2_offline_addons affixes   --game "…"
python3 -m pd2_offline_addons unaffixes --game "…"
```

`./build.sh` comes first and is not optional: `pd2addons.dll` is ignored by git rather than
committed, so a fresh clone has no binary for `install` to copy.

The game must not be running, and the installer checks rather than taking anyone's word for it
(`tasklist` on Windows, `pgrep` elsewhere — an inability to tell counts as running). `status`
reads the real import table rather than remembering what it did last time, because a PD2 update
replaces `Game.exe` and silently takes the install with it.

`beam.txt` is not something the installer copies — the beam runs on the values compiled into it.
Copy it next to `pd2addons.dll` in `ProjectD2/` to get the tunable version back, which is the
whole point of it being re-read while the game runs.

## Status

Merged and building: one DLL, one patch, one backup. The development probes that used to answer
F1..F12 are off by default — those are the skill hotkeys, and a plugin that responds to one by
playing a sound and dumping memory is not something to ship by accident. Build with
`-DADDONS_DEV=1` to get them back.

Still to come: the per-feature on/off entries in the pause menu. Today Quick Restart owns the one
menu line there is; the mechanism already keeps its own array with room for twelve, so the work
is generalising it from one inserted entry to several — plus a label graphic per entry, which
`assets/make_restart_dc6.py` can now typeset from the game's own font.

One constraint that shapes that UI, discovered the hard way and worth repeating here: **Escape
activates the LAST entry in the menu** — that is how "Return to Game" doubles as the close key.
Anything placed last will fire on a second Escape.
