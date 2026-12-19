# Craft from the item

You point at a magic or rare item, pick a recipe, and the crafted item lies where the first one lay. The ingredients come from wherever they are: the inventory, the cube, or PD2's material tab. You do not have to walk to the stash.

The recipe is picked from the [item menu](item-menu.md): LB or ~ over the item.

The recipes come from `craft.txt` beside the DLL. That file maps a base item code to a category, and a category and family to a rune and a gem. `tools/make_craft_table.py` writes it from pd2-holy-inventory's Craft Center catalog, and the weapons and quivers, which the catalog leaves out, straight from the game's CubeMain, Weapons and ItemTypes tables in `pd2data.mpq`.

## Requirements

- The Horadric Cube is empty and nothing is on the cursor.
- Away from the stash, the cube must be in the inventory. PD2 refuses the material tab otherwise. At the stash, the cube can be in the stash.
- Ingredients are taken one of each, in this order:
  1. A single one lying in the inventory, the cube, or the stash while it is open. Taking it frees a cell.
  2. The material tab, which gives exactly one. It is the same packet 0x42 the manual shift-click sends, and it works anywhere.
  3. A stack. PD2 stacks gems, runes and Jewel Fragments up to 50, and the game moves an item only whole. So the stack goes into the cube, the recipe takes one, and what is left goes back to where the stack lay.
- Jewel Fragments are preferred, and a whole Jewel is used only if there are no fragments. The menu counts a stack by its size.

Everything is planned before anything moves. If an ingredient is missing, the log says so and nothing is touched. If a step fails after the item has gone into the cube, the item and every ingredient taken from a grid are put back where they lay. An ingredient taken from the material tab stays in the cube.

## How it works

The craft runs on the game server, which offline runs inside the game process. It is a sequence of the game's own packet handlers, called with packets built by the plugin. The client therefore hears about every move just as it does when the moves are made by hand. Every step is logged in `pd2addons.log` under `craft:`.

**1. Getting onto the server thread**

- The client sends packet 0x4F (button) with button `0x7A00 + action` and the item id as the 32-bit parameter.
- D2Game's client packet table sits at `+0xFA078` and has one `{handler, flag}` entry per packet id. Entry 0x4F (D2Game `+0xD1470`) is pointed at the plugin's handler.
- That handler keeps its own buttons and passes every other button to the original.

**2. Moving items**

- D2Game's 0x19 handler (`+0xD1370`, buffer to cursor) and 0x18 handler (`+0xCF0E0`, cursor to buffer at x,y) do the moving.
- The buffers are 0 for the inventory, 3 for the cube and 4 for the stash, the same numbers as an item's page byte (ItemData `+0x45`).

**3. Interacting**

- The server lets an item be picked from the cube or the stash only while the player is interacting with something: unit `+0x6C` is set, and `+0x68` and `+0x64` give the type and id of what with.
- With nothing open, the plugin sets the state a right click on the cube would set: type 4, the cube's id. It restores the old state afterwards.
- At a vendor the player interacts with the NPC (type 1), which the cube's checks do not accept. So the plugin does the same there: the cube for the length of the craft, then the vendor again. The whole craft is one call on the server thread, so no game tick sees the swap. Until 2026-11-27 a craft at a vendor was refused, and only the log said so.
- On 2026-11-26 an item was put into a closed cube without this. It went in, because an item on the cursor passes the check too, but it could not be got out.

**4. Materials**

- PD2's packet 0x42 handler (`+0x395AC0`) takes `[WORD material][0][0][4][8]`, the same packet the manual "RT+LT+X" sends.
- `material` is the item's row among the misc items: its ItemsTxt index less the elixir's. Counted in the game's own table, there is no "Expansion" marker row, so a parse of Misc.txt is one higher past that point.
- The handler wants the player's current stash tab, player data `+0x1B4`, to be a material tab (0x0C–0x10, checked by PD2 `+0x2A6BE0`). The plugin sets one for the length of the craft and restores the old one.
- The handler also wants a cube: PD2 `+0x380FB0` finds one in the inventory, or anywhere while a PD2 flag is up. That flag is up at the stash.

**5. Transmute**

- PD2's own transmute, `+0x3670B0(game, player)`, is called directly.
- Its inputs are the player's items on page 3.
- The button's "cube or stash open" check is not involved.

**6. The result**

The only item left on page 3 is the result. It is picked and put at the original page and x,y.

## Sockets on a clean base

The cube's socket recipes add a random number of sockets to a clean base: a normal or superior item with no sockets yet. The Socket line runs them the same way as a craft. The item ends up where it lay, now with its sockets.

`tools/make_craft_table.py` writes them into `craft.txt` from CubeMain as `socket` lines. It takes the rows that hand back the same item (`useitem`), whose only mod is `sock`, and whose base must be `nor` or `hiq` with `nos`. Larzuk's Puzzlebox and the corruptions take any quality, so they are not among them.

| Type | Ingredients | Sockets rolled |
|---|---|---|
| Body armour | Tal, Thul, Perfect Topaz | 1–4 |
| Weapon | Ral, Amn, Perfect Amethyst | 1–6 |
| Helm | Ral, Thul, Perfect Sapphire | 1–3 |
| Shield | Tal, Amn, Perfect Ruby | 1–4 |
| Quiver, normal only | Tal, Amn, Perfect Ruby | 1–2 |

**How many.** The recipe's output carries the `sock` property. D2Common sets it with property function 14 (`+0x46830`), read on 2026-11-27:

1. It rolls `min + rand % (max - min + 1)` on the item's own seed, so every count in the range is equally likely.
2. It caps that by the item's size: inventory width × height, at most 6.
3. It caps it again by `#11151`. That is ItemTypes' MaxSock1, MaxSock25 or MaxSock40 by item level (up to 25, up to 40, above), capped by the base's own gemsockets.

The menu reads the same cap before anything moves. It shows the range this item can get, and how likely the top count is when the cap cuts the roll short: "1-4 sockets at random, 4 at 50%".

A cap of 0 sets nothing: the ingredients would be used up and the item stay as it was. So such a base is shown greyed out with "this base takes no sockets", and the server refuses it too.

## A jewel into a fragment

A magic or rare jewel gets a Fragment line (added 2026-12-16). It runs PD2's CubeMain row 1494, "Jewel -> Jewel Fragments", the same way as a craft:
- **Inputs.** A key (`key,qty=1`) and one jewel of any quality (`jew`).
- **Outputs.** The key itself (`useitem`) and one Jewel Fragment (`output b`).
- **Other rows.** The rows above it, 1480–1493, take 2 to 15 jewels at once. With one jewel in the cube only row 1494 fits, and no other two-input row takes a key and one jewel.

The menu leaves the line out for any other quality, though the recipe would take one: the user asked for magic and rare jewels only.

**The key.** PD2 does not keep keys in its material tabs. Its material lookup (`+0x37E630`) has no slot for the key's misc row (35), and its second list (`+0x37DEE0`) names only map items. So the key comes from the inventory, the cube, or the stash while it is open. It can be a single key or a stack. It goes back where it lay, with its count unchanged. If the key comes out of the transmute as another unit, that unit is taken for it and goes back to the key's place.

**Where things end up.** The fragment goes where the jewel lay, and the line says "a Jewel Fragment where the jewel was". With no key, the line is grey with a key count of 0. If the game makes nothing of it, the jewel and the key both go back.

**Checked in a harness** on 2026-12-16, with the moves and the transmute faked as row 1494 does them:
- the line shows for magic and rare jewels only;
- a stack of keys comes back with its count;
- a key that comes back as another unit goes to the key's place;
- no key moves nothing;
- a unique jewel is refused;
- a transmute that makes nothing puts both back.

PD2's own transmute has not yet been run with it in the game.

## Checked against

Every address is compared against the bytes it was read from before it is used. A PD2 update turns the feature off and says so in the log, rather than calling into the wrong place. The socket cap, D2Common `#11151`, is checked the same way, and without it the Socket line is left out.
