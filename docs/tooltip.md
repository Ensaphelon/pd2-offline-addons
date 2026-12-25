# Tooltips: two columns, and too tall ones

Status: seen working in a game 2026-12-25. Code: `src/tooltip.c`.

## Two columns

Options > ADDON OPTIONS > TOOLTIP SETTINGS > SPLIT TOOLTIPS (`tooltip_columns = on` in `text-size.cfg`, off by default).
An item's tooltip is drawn as two boxes of the same height, side by side: the name and base stats on the left, the
properties on the right. Skills and other tooltips stay as they are.

The cut is found from the colours. D2 keeps the text bottom line first. From the top: the name (blue on a magic item),
then lines that are not blue, then the first blue line, where the properties begin. Everything from there down goes to
the right, whatever its colour (set bonuses, corruption). Fewer than 3 such lines are not cut. A long item tooltip with
no place to cut is logged with its colours, up to 5 a session.

## Too tall for the screen

D2GL draws a tooltip taller than the screen less 40 with font 15, at one small size. So with TOOLTIPS at 130% a long
one came out smaller than at 120%. Now font 14 is made as large as still fits, for that tooltip only, unless that is
smaller than font 15. Two columns that would be too wide or too tall are fitted the same way, and drawn as one when
that is smaller than font 15.

## How

D2GL draws all framed text in one function, by a detour on D2Win 10085. The jump there goes to `tooltip_draw` first. It
is put in before `ui_zoom.c`'s thunk, so it gets positions already moved for the larger panels.

D2GL places a tooltip by y and by the height it last told D2 (`HDText` +0x14). Both are set for each of the two boxes
so that either way it works out the same top, and put back after.
