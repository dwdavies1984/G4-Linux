# Files (apps/files) — Catalina Finder work, parked 2026-12-17

## State of the tree
- `apps/files` is exactly at HEAD (e6ad1dc's sidebar plus later commits). Nothing is committed and nothing is half-applied. The native build in the forge VM is warning-free (`bin/forge run sh overlay/.shchk/files/vm/run.sh build`).
- All the work in progress is in `out/park/files-wip/`:
  - `tags.c` (new, complete draft): the tag names and colours, reading and escaping `user.xdg.tags` (GIO's `xattr::xdg.tags`, `\xNN`-escaped), the colour dots, a pixbuf cache for list rows, the context menu's row of 7 colours, the Tags popover, and the row of 7 dots for Get Info and the preview pane.
  - `search.c` (new, complete draft): Recents and the tag places as virtual GFiles (`g4-recents:///`, `g4-tag:///Red`, made with `g_vfs_get_local()` so gvfs never sees them). Recents comes from GtkRecentManager plus files changed in the last 30 days (home, and the XDG folders two levels down). The tag search walks home with getxattr and keeps the results as an index for 60 s, updated when Files sets a tag. Searches run in a GTask thread and hand back through `loader_search_done()`.
  - `media.c` (new, complete draft): picture dimensions (corrected for EXIF orientation), and length for FLAC, WAV, MP3 (Xing, VBRI or CBR), Ogg (Vorbis, Opus, FLAC), MP4/M4A/MOV, Matroska/WebM and AVI, with ffprobe as a fallback. Also `media_jpeg_orientation()` for Rotate Left.
  - `files.h`, `loader.c` (edited copies) plus `files-h-loader.patch` (the diff against HEAD):
    - `files.h`: new declarations for everything planned.
    - `loader.c`: tags added to the read attributes; Entry gets `tags`, `cat` and `thumb_px`; Group By ranks and titles (Name, Kind, Date Modified, Size, Tags), with groups sorted first; `store_new(sort, order, group)`; `store_set_group`; search-backed loaders keyed by path; `entries_set_tags`.
- None of this is compiled yet. The parked header changes the `Win` struct (tabs, preview, gallery fields) and `store_new`'s signature, so window.c, columns.c, main.c and the rest must be updated in the same pass.

## Verified
- Build root (PowerPC): **jpegtran is present** (media-libs/libjpeg-turbo). **exiftran is missing**. mutool, ffprobe, gst-discoverer-1.0, libexif and taglib are present. g4-mail is not installed yet, and apps/mail has no command line yet. Pictures (apps/pictures) **cannot mark up**, so the Markup quick action will be left out.
- The rotate-left transform table for jpegtran, by EXIF orientation 1–8 (then set the tag to 1): 1 rotate 270, 2 transpose, 3 rotate 90, 4 transverse, 5 flip vertical, 6 none, 7 flip horizontal, 8 rotate 180. Use `-perfect`; if that fails, fall back to `-trim`.
- Forge VM: installed jpegtran, mutool, ffmpeg and attr with apt. Test data is in `/tmp/g4f/home/G4Test`: 500 JPEGs (Photos), Mixed (PNG, a 16-bit PNG, a portrait JPEG, an odd-size JPEG), PDFs, 7 music formats, 4 video formats, and "Big Folder" with 3000 files. Made by `overlay/.shchk/files/vm/data.sh`. Note that /tmp in the VM is tmpfs (kernel 6.12, so user xattrs work).
- Scripts (git-ignored): `overlay/.shchk/files/chk.sh` (build-root tool check), `vm/apt.sh`, `vm/data.sh`, `vm/which.sh`. The existing `vm/run.sh` does build, start, shot and so on; its screenshots go to out/files/ and need pointing at out/catalina-apps/.

## Not started
- gallery.c, preview.c, and the window.c rewrite (tabs, toolbar, sidebar Recents and Tags, Show Preview, Group By menu, narrow windows).
- Changes to grid.c (group sections, tag dots), columns.c (Preview instance as the preview column, dots, new `store_new`), covers.c and info.c (Tags section), thumbs.c (`thumbs_request_plain`, ignore stale `thumb_px`), ops.c (`ops_set_tag`, `ops_rotate_left`, `ops_mail`, guards on virtual places), and main.c (glyphs, CSS, `kind_category`, `surface_from_pixbuf`, `have_jpegtran`/`have_mail`, `--view gallery`).
- Makefile SRCS, and RDEPEND `media-libs/libjpeg-turbo` in overlay/g4linux/files/files-1.ebuild.

## Next steps, in order
1. Put the parked files back: copy `out/park/files-wip/{tags,search,media}.c` into apps/files and apply `files-h-loader.patch` (or copy over files.h and loader.c). Add tags.c, search.c, media.c, gallery.c and preview.c to the Makefile's SRCS.
2. main.c:
   - `have_jpegtran`, `have_mail` (g_find_program_in_path at startup);
   - `kind_category(type, is_dir, is_app)` returning CAT_* values;
   - `surface_from_pixbuf`;
   - glyphs: gallery view, group, share, tag, recents (clock), rotate-left, more, search, sidebar, overflow »; `tag:N` dots in `draw_glyph`;
   - Catalina CSS: flat toolbar, selected view button dark grey with a white glyph, search field radius 5, the tab bar, the preview pane;
   - `--view gallery|covers`.
3. thumbs.c: `thumbs_request_plain` (a `plain` flag in TJob, with no `decorate()`), record `e->thumb_px`, and drop deliveries whose px ≠ `e->thumb_px`. In grid.c, request a thumbnail when `!thumb_asked || thumb_px != icon`.
4. ops.c:
   - `ops_set_tag`: read via GIO, write with `g_file_set_attribute_string(TAGS_ATTR)`, `removexattr` when empty. On NOT_SUPPORTED, say "Tags can't be kept on this disk". Then `entries_set_tags` and `search_tags_changed`.
   - `ops_rotate_left`: in a thread. JPEG goes through jpegtran with the table above, then patch the orientation to 1 at the offset `media_jpeg_orientation` gives. PNG must be 8-bit (read IHDR byte 24) and goes through `gdk_pixbuf_rotate_simple`. Write to a temp file in the same folder, copy the mode, then `g_file_move` with OVERWRITE.
   - `ops_mail`: `g4-mail --attach FILE...` (tell Mail's author).
   - Guard New Folder, Paste and drops on `file_is_virtual`.
5. preview.c, the pane:
   - Header: big-picture variant for icons, list and columns; compact icon + name + "Kind — size" for gallery.
   - Information, with Show More: Created, Modified, Last opened, Dimensions, Duration. Async: `g_file_query_info_async` plus a GTask for the media_* calls, debounced 150 ms, with a generation counter.
   - Tags: `tags_editor`, plus "Add Tags…" (popover).
   - Quick actions: Rotate Left (`ops_can_rotate`), More… (an Open With menu). No Markup.
6. gallery.c:
   - The big area, plus a strip of plain thumbnails (about 56 px) drawn by hand with `Entry.sel` bits.
   - Display-size decode in its own one-thread pool, newest first, with a per-gallery epoch to drop stale jobs. JPEG via `gdk_pixbuf_new_from_file_at_scale` (box max(W,H), then orientation, then fit). PDF via `mutool draw -w W -h H`. Keep a cache of 6 surfaces and preload neighbours.
   - Request big thumbnails only after an 80 ms rest. While moving, show the strip thumbnail scaled up.
   - `--fps` logging: first paint, steps/s, draw ms.
7. window.c:
   - Tabs: a Frame holds the GtkWindow and a GtkStack of tab pages. Each Win is a full page with its own toolbar and sidebar; the tab bar is rebuilt in the active page. The key, destroy and focus handlers move onto the Frame. Add ⌘T, ⌘W closes a tab, ⌃Tab. ⌘-double-click or middle-click on a folder, and ⌘-click on the sidebar, open a new tab. Tab buttons are drop targets. Add Merge All Windows and Move Tab to New Window (reparent pages).
   - VIEW_GALLERY is the 4th button; Cover Flow is in the gear menu's View submenu ("as Cover Flow").
   - Show Preview (⇧⌘P), per view, as a pane to the right of the stack (columns uses its own preview column).
   - Group By button: None, Name, Kind, Date Modified, Size, Tags, plus Sort By. In List view, use a flat grouped GtkListStore copy with header Entries.
   - Toolbar: back/forward, views, Group, gear, Share (only if g4-mail), Tags, Search. Remove the eye button.
   - Sidebar: Recents first in Favourites, and a Tags section.
   - Tag dots in list and columns rows (a pixbuf cell after the name). Tags menu item and "Tags…" in the context menu. Get Info Tags row (info.c).
8. **Narrow windows (coordinator's requirement, not started):**
   - Minimum width ≤ 340 px.
   - Wrap the toolbar in a GtkScrolledWindow with GTK_POLICY_EXTERNAL and propagate-natural-width, so its minimum is small. On size-allocate, in an idle, hide toolbar items by priority into a » overflow menu.
   - Below about 480 px the search entry becomes a search button that expands it.
   - Sidebar: `gtk_paned_pack1(side, FALSE, TRUE)`; View > Hide Sidebar, ⌥⌘S; auto-hide below about 560 px of window with hysteresis (show again above 600 unless the user hid it).
   - Path bar inside an EXTERNAL scrolled window, scrolled to the end. Hide the status bar's size slider when narrow. Hide the preview pane automatically when the content is narrow.
   - Test at 340, 510 and 1022 px (`xdotool windowsize`) with screenshots.
9. grid.c: group sections (per-group y offsets, `hit` and `cell_rect` by group, up/down across groups, headers drawn), and tag dots before labels.
10. Build in the PowerPC build root: copy into overlay/.shchk/files/ and run `bin/forge br /var/db/repos/g4linux/.shchk/files/build.sh`. It must be warning-free.
11. Tests in the VM, and measure:
    - Gallery first paint;
    - `xdotool key --delay 33 --repeat 500 Right` through Photos;
    - Big Folder open time with tags in the read attributes, compared with HEAD.
    - Screenshots to out/catalina-apps/files-*.png beside the Catalina references.
