# The inventory as two tabs, and the list of buttons

Status: seen in a game 2026-12-25 and liked; what that found is fixed below, not yet seen again. Code: `src/inv_tabs.c`; the drawing is `src/ui_zoom.c`'s.

On a phone the inventory is small: a panel 320 wide on a screen 1068 wide, with a list of the pad's buttons beside it.
In pad mode the Inventory tab is now two, and each shows one half of the panel as large as fits:

- **Equipment**: what is worn;
- **Inventory**: the grid and the gold.

LB and RB go through both, in the strip's order. The panel stays open on the way, so an item in hand stays there. Each
half is as high as the room between the strip of tabs and the control bar, and grows from the screen's right edge to
the left, over the world: at 1068x600 Equipment x2.29 and Inventory x1.81. A quarter of the screen stays the world's.

The other tabs are as they were. So is the inventory beside a stash, a cube or a vendor, and with mouse and keyboard.

Options > ADDON OPTIONS > INVENTORY SETTINGS, kept in `text-size.cfg`:

| Line | Key | Without the key |
|---|---|---|
| TWO TABS | `inventory_tabs` | on |
| BUTTON HINTS | `button_hints` | off: PD2's list of buttons beside the panels is hidden, on every tab |

PD2's help overlay is drawn by the same function as the list and stays.

## How

- **LB and RB.** PD2 works out the new tab (ProjectDiablo.dll +0x29AAF8, 1 to 7, Inventory is 4) and plays a sound
  before it closes one set of panels and opens the next. The sound's call (+0x29AB25) comes through here. A step
  between the halves plays the sound and leaves PD2's function there.
- **The strip** (+0x2ED720) has seven tabs, 98 apart. Its six drawing calls come through here: the tabs before
  Inventory move 49 left, those after it 49 right, and Inventory is drawn twice.
- **The half** is the stretch `ui_zoom.c` has for open panels, for a part of the panel only. Pictures are cut at the
  part's edge, their texture with them. The rest of the panel is not drawn, nor is text that others put where the part
  now is (the level's name, the time).
- **D2 and PD2 know nothing of it.** Cells, tooltips and clicks go by D2's own coordinates. In pad mode PD2 moves D2's
  cursor directly, so only where the cursor is drawn has to follow.
- **The cursor.** PD2's pad cursor walks over the whole panel. When it crosses from one half into the other, the view
  goes with it. LB and RB put it where it last was in the half they open.

Everything is checked before it is changed. If PD2 is not as read, the inventory stays one tab and `pd2addons.log` says
so under `inventory tabs:`.

## Found in a game

- 2026-12-25: both halves were as wide as the right side of the screen, so Equipment left a black band under it. The
  height decides now.
- 2026-12-25: the item menu was stretched with the half and went off the screen to the left. It is placed on the
  screen now, beside the cursor ([item-menu.md](item-menu.md)).

## To check in a game

- No black is left under either half. The lower corner of the boots is under the mana orb's statue.
- LB with the cursor on an item opens the item menu (item-menu.md), so it does not go back a tab from there.
- An item carried from one half to the other. The item menu and tooltips over a half.
