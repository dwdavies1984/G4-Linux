# g4-wm snapping: overlap / 70-30 / fill-exactly fixes (parked)

State: **no code changed yet for this round.** apps/wm is exactly commit 7573b52, which
builds warning-free (native and PowerPC) and passed its suite (50 tests natively; PowerPC
49 + the one test-only fix rerun). Nothing running in the forge VM.

## Done (analysis only)
Causes of what Dylan saw, from apps/wm/snap.c as committed:
- **Overlap:** `fit_region()` honours each window's own minimum and places it against
  its screen edge. Nothing reconciles two tiles: Files (min 555) on the left runs past 512
  over the Terminal.
- **Gap:** `fit_region()` calls `constrain_size(..., by_user=true)`, which applies resize
  increments. So the Terminal (10x20 steps) is up to one character short of its tile: the
  18 px gap above the work area's bottom.
- **No 70/30:** shared edges are found by exact fraction equality (`same()`). Once the
  windows overlap, their fractions don't meet, so `split_begin()` finds no shared line.
  The grab area is also only each frame's 6 px grip, on one side of the seam, whichever
  window is in front.

## Plan (next steps, in order)
1. **fit_region:** ignore increments for tiles and zoom. Use the min/max only (a
   `constrain_size` mode without increments; also in `refit()` for maximised windows).
   Honour max always. Honour min unless the tile is marked squeezed (below).
2. **Newest-first record:** add `c->snap_serial` (a global counter set in `snap_to_on`).
3. **tidy_place(ref):** for the tiles at one place (same desktop, not sticky, same
   monitor, not minimised), per axis, up to 3 passes:
   - lines = distinct inner fractions among tile edges;
   - each member's allowed range from its frame min/max as fractions
     (side 0, line on its right/bottom: [lo+mn, lo+mx]; side 1: [hi-mx, hi-mn]; fixed-size
     windows mn = mx = their size);
   - shared line (an overlapping pair across it): f = clamp to the intersection; if that's
     empty, clamp to the newest member's range alone (the others are squeezed below their
     minimum: no overlap; say so in the report);
   - lone inner edge: each member clamps its own edge (so a lone Files-left region grows
     to 557, and a max-limited window's region shrinks to its size);
   - pixel-round f = round(f*len)/len;
   - then set `c->squeeze_w/h` = region below its min, and apply every changed tile
     (no glide, except the one being snapped).
   Run it after: `snap_to_on`, a WM_NORMAL_HINTS change on a tile (`property_changed`),
   work-area change (`refit`/`update_workarea`), restore from minimise, and
   `send_to_desktop` (for both places).
4. **Snapping beside tiles** (in `snap_to_on`, before tidy), for each inner edge of the
   new region:
   - if W was a tile and its old edge was shared, its neighbours follow W's new edge (so
     cycling 1/2 -> 1/3 -> 2/3 moves the neighbour too);
   - otherwise W adopts the facing edge of the tiles on the far side that overlap it
     (right edge: min N.x0 over N with N.x0 > W.x0 and N.x1 > W.x1; mirror for the
     others). A window snapped into the free side then fills exactly the space left.
5. **Seams:** a pool of InputOnly override-redirect windows, 10 px across each shared
   line, over the span where tiles face each other, with col-resize/row-resize cursors
   (Xcursor; fall back to XC_sb_h/v_double_arrow).
   - Stack each just above the higher member's frame.
   - Update them at the end of `restack()` (beside `reveal_update()`) and after each
     `split_motion()`.
   - A press starts `start_drag(member on side 0, E_RIGHT or E_BOTTOM, false, ...)`, so
     the existing split drag moves the whole line.
   - Hook it into input.c `handle_button` before `find_client`.
   - Grip drags on an inner edge already go through `split_begin`.
6. **Split drag clamp** (`move_line`): use the same min/max ranges (no increments). If
   the intersection is empty, hold the line.
7. **Optional Snap Assist:** only after 1-6 pass.

## Tests to add (apps/wm/tests/wmtest.py), with real programs
- Build in the VM: g4-terminal needs `libvte-2.91-dev` (not installed yet), g4-text
  needs `libgtksourceview-4-dev`, g4-files builds already (see
  overlay/.shchk/files/vm/run.sh).
- Pairs, each checked to the pixel (frame A right == frame B left; both span the work
  area; no gap at the bottom):
  - Files+Terminal, Files+Files (sum of minimums > 1024: newest wins), Terminal+Text;
  - a fixed-size dialog + Terminal (the line moves to the dialog's width);
  - a min-size test window bigger than half + a test window.
- 70/30 both ways through the seam window (whichever is in front), clamped at each
  minimum; inner-edge grip drags too; quarters by rows and columns.
- The terminal at a non-character size: screenshot its right and bottom edges and check
  VTE pads them cleanly. If not, report what apps/terminal needs (don't change it).
- Don't edit apps/files: Files' minimum may change under another builder, so the tests
  must read it from WM_NORMAL_HINTS.
- PowerPC: copy apps/wm to overlay/.shchk/wmtest/wm and run `bin/forge br
  /var/db/repos/g4linux/.shchk/wmb.sh` (must print no warnings); then
  `bin/forge run apps/wm/tests/run.sh ppc`.
