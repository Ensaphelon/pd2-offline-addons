# Pad cursor guard

While the pad drives the cursor, the mouse does not move it until PD2 switches to the mouse. Two of the pad bugs turned out to have this one cause.

## What happened

**The cursor jumps.** Pad trace caught two jumps on 2026-11-26, at 18:59:31 and 19:00:12.
- **Where to.** Both went to (487..491, 0), the top edge of the 1068×600 game screen. That is exactly where the Windows pointer was lying, (1753,2) in the 3840×2160 window.
- **The message.** In both, a `WM_MOUSEMOVE` at that point reached the window while the mouse itself was not moving; the low-level mouse hook saw nothing.
- **When Windows sends one on its own:**
  - after an input device change;
  - after a click on a stash tab;
  - in a burst when a game is joined.
- **What follows.** D2's handler puts its cursor where the message says. At 19:00:12, PD2's stick code (`+0x299578`) then carried on from that point.

**Skills stop casting.** At 19:05, every LT+X and LT+Y went the same way:
1. PD2 put the skill in the right slot (packet 0x3C).
2. 200 ms later it took the skill back, with no cast in between.
3. All the while, D2's cursor sat at (0,583), on the control panel by the life orb. A cast there is a click on the panel.

**How the cursor got there.** The mouse had been pushed into that corner 13 s before. That made 13 moves, short of the 40 that switch PD2 to mouse mode. So the pad stayed in charge, and D2's cursor stayed on the panel. Moving the mouse "fixed" it by moving the cursor off.

## What the guard does

In a game, PD2's own cursor moves in pad mode never come through the window: they are handed to D2's handlers directly (`+0x2964E0`). So in a game in pad mode (ProjectDiablo.dll `+0x4AC2FE` = 1), a `WM_MOUSEMOVE` is kept from D2 altogether (`pad_cursor.c`).

**A move to where the cursor already is goes through.** After the pad sends an item to the stash (packet 0x4C), the game sends itself a `WM_MOUSEMOVE` to the cursor's own spot: in the 19:05 trace, (421,403) with the cursor at (422,403). That makes it look again at what is under the cursor. Kept back, the tooltip of the item that had gone stayed up (2026-11-26). So a move within 3 px of D2's cursor (D2Client `+0x11B828`/`+0x11B824`) goes through, and only a move that would take the cursor elsewhere is kept back.

**Not in the menus.** On the character screen PD2 moves the cursor with the stick through the window, by moving the Windows pointer. Keeping those moves back froze the cursor there (2026-11-26). So the guard acts only while there is a player unit (D2Client `+0x11BBFC`).

**Where it sits.** PD2 still sees each move first and counts it.
- PD2's window procedure (`+0x2EBDB0`) forwards with `CallWindowProcA` to the procedure it kept at `+0x5D5AF0`, stored at `+0x344CC3` after `GetWindowLongW`.
- The guard is put into that slot, right under PD2's procedure, whatever order the two were installed in. If PD2 puts its procedure in again, the guard goes back under it.
- So 40 real moves still switch PD2 to mouse mode, and after that moves go through as before.

**A click before the switch.** PD2 also switches to mouse mode on a mouse button. A button pressed before 40 moves first gets the last move that was kept back, so the click lands where the mouse is.

Each run of kept moves is logged once in `pd2addons.log`, under `pad cursor:`, with the last point.
