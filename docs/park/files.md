# Files (apps/files): the modern Finder's layout, done 2026-12-17

Not committed. Builds warning-free for PowerPC (`bin/forge br /var/db/repos/g4linux/.shchk/files/build.sh clean`) and natively.
`out/park/files-wip/` and `docs/park/files-wip/` are superseded: their code is now in apps/files.

## In the tree
- Step 1 (committed by the coordinator as 9bbf585): narrow windows. Minimum 320 px; the toolbar folds into »; search becomes a button; the sidebar auto-hides (⌥⌘S).
- New files:
  - gallery.c: the Gallery view.
  - preview.c: the preview pane.
  - tags.c: tags in user.xdg.tags.
  - search.c: Recents and the tag places.
  - media.c: dimensions and lengths.
- Changed: window.c (tabs, toolbar, sidebar, grouped List, menus), loader.c (tags, Group By, search-backed places), grid.c (sections, dots), columns.c (pane as the preview column), thumbs.c (plain strip previews), ops.c (tags, Rotate Left, tag drops), info.c (Tags row), main.c (glyphs, CSS, categories), covers.c (type renamed), volumes.c.
- files-1.ebuild: RDEPEND gains media-libs/libjpeg-turbo, for jpegtran.

## Left out, as asked
Markup (Pictures can't mark up) and Share (Mail isn't ready).

## Known limits
- Group By shows sections in Icons and List only.
  - Columns keeps the grouped order without titles.
  - Gallery and Cover Flow have no groups, as on the Mac.
  - A grouped List view is flat: folders don't open in place.
- Only the seven colours can be set as tags. Other tags are kept and shown as a hollow dot.
- Rotate Left on JPEG:
  - Lossless with jpegtran -perfect.
  - Odd-sized JPEGs: if the file has an EXIF orientation, only that tag changes.
  - Otherwise jpegtran -trim, which drops the partial edge blocks.
- Rotate Left on PNG:
  - 8-bit only; 16-bit is refused.
  - Text chunks and the ICC profile aren't kept.
- Timings are from the x86 forge VM only.

## Test scripts (git-ignored)
In overlay/.shchk/files/vm/:
- cat.sh: Xvfb :93 plus a scratch home.
- data.sh: test data.
- t1.sh–t15.sh, narrow.sh, stress.sh, memcheck.sh.
- bigtime*.sh, firstframe.sh, prof*.sh: timing and profiling.
- mediatest.sh: lengths against ffprobe.
- sbs.sh: side-by-side comparisons.

Screenshots are in out/catalina-apps/files-*.png.
