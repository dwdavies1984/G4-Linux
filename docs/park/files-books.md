# Parked 2026-12-17: Finder Preferences + Books

Nothing is committed. Both apps build in the VM with no warnings.

## Done: Part 1, Files › Preferences and View Options (ready to commit)

Files: `apps/files/prefs.c` (new), plus changes to files.h, desktop.c, window.c, grid.c, tags.c, columns.c, loader.c, ops.c, gallery.c, main.c, Makefile and g4-files.desktop.

- **Preferences (Cmd-,)** has four tabs, and every option works:
  - General: which disks, CDs and servers show on the desktop; what new windows show; open folders in tabs.
  - Tags: which tags show in the sidebar and in the menus.
  - Sidebar: which places show.
  - Advanced:
    - Show all file extensions. Hidden extensions are kept when you rename, and changing one asks first.
    - Warn before emptying the Trash.
    - Remove items from the Trash after 30 days. This reads `~/.local/share/Trash/info` directly.
    - Keep folders on top, for windows and the desktop.
- **View Options (Cmd-J)**, for the desktop and for windows: sort by, icon size, grid spacing, text size, label at the bottom or right, icon preview, and Use as Defaults.
- Settings are saved in `~/.config/g4linux/files.conf`.
- Screenshots: `out/catalina-apps/prefs-*.png` and `viewopts-*.png`.
- The PowerPC build had no warnings.
- **g4-shell** needs `out/files-prefs/g4-shell-app-preferences.patch`, so that Files › Preferences… calls the app's desktop action "preferences".
- Not tested: emptying the Trash without the warning. The VM has no gvfs.

## In progress: Part 2, Books (`apps/books`, g4-books)

Written:
- `epub.c` reads the book with libarchive and libxml2.
- `render.c` lays the text out with Pango, a page at a time.
- `reader.c`, `library.c`, `state.c`, `main.c` and `books.h`.
- `g4-books.desktop` and `g4-books.png`. The icon is a new entry in `branding/art/apps/make-icons.py`; only `books.svg` and its PNGs were rendered.

Tested by clicking on :147. Screenshots are in `out/catalina-apps/books-*.png`.
- Library, with covers and a NEW or percentage badge.
- Opening a book; a two-page spread with turns by click and key.
- Contents, with the current entry highlighted.
- Bookmarks (Cmd-D).
- The Aa menu: text size; White, Sepia, Gray and Night; five fonts; Justified text; Scrolling View.
- The place is kept: it is saved on every turn and on SIGTERM, and a reopened book comes back to the same page.

The last test run, `bk9.sh`, was going when I parked: Reading Now, right-click menu, Authors, PDFs, search and Sort By. Its screenshots have not been checked yet.

### Cost: WebKitGTK compared with our own Pango engine (decided: Pango)

| | WebKitGTK | Our Pango engine |
|---|---|---|
| First page, x86 | 330–660 ms | 50–190 ms |
| Memory, x86 | about 210 MB private (270 MB PSS) | 7–17 MB anon RSS |
| Open, PowerPC (qemu) | | 53–111 ms |
| First pages, PowerPC (qemu) | | about 0.5 s, including loading fonts |
| One page drawn, PowerPC (qemu) | | 25–58 ms |
| Rest of the book, PowerPC (qemu) | | laid out in idle steps, 2–8 s |

## Next steps

1. Check the `bk9` screenshots: books-now-1, library-3, context, authors, author-one, pdfs, search, sortby and sorted-author. Fix what they show.
2. Test that a PDF opens in g4-pictures, and measure g4-books' own open time and memory on x86.
3. Build for PowerPC: `sync.sh books`, then `build.sh`. Confirm there are no warnings.
4. Write the ebuild, `overlay/g4linux/books/books-1.ebuild`, with metadata.xml and a Manifest.
   - Dependencies: gtk+:3, libarchive, libxml2, and the URW fonts (P052, C059).
   - Optional: mupdf (`mutool`) for PDF covers.
   - At run time: g4linux/pictures for PDFs.
   - Then add the pack line in `forge/overlay.sh`.
5. Give the coordinator these shared changes:
   - mimeapps.list: `application/epub+zip=g4-books.desktop;`
   - menu.conf, dock.conf, store.conf: Books.
   - desktop-4/apps-4: `g4linux/books`.
6. Stop the processes on :147 and report.

Test scripts are git-ignored, in `overlay/.shchk/capps/`:
- `bk.sh` takes build, books, start or stop.
- `bk1.sh` to `bk9.sh` are the click tests.
- Run them with `bin/forge run bash -c 'cd …/capps && sh vm.sh run bash bkN.sh'`.
