# Archive Utility (apps/archive, g4-archive): finished 2026-12-17

## Done and verified
- **Builds:** warning-free (-Wall -Wextra) in the VM (x86-64, libarchive 3.7.4) and in the PPC build root (libarchive 3.8.11, -mcpu=7450 -maltivec). Its --version and --help run there under qemu-user.
- **Ebuild:** overlay/g4linux/archive/archive-1.ebuild, metadata.xml and Manifest (from the final sources).
  - The ebuild trial passes in the build root: `ebuild clean install` into the scratch image installs /usr/bin/g4-archive and /usr/share/applications/g4-archive.desktop. Nothing is merged.
- **Packing:** forge/overlay.sh has `pack g4linux/archive "g4-archive-@PV@.tar.gz" "$ROOT/apps" archive`.
- **.desktop file:** passes desktop-file-validate.
- **VM tests** (overlay/.shchk/utils/archive/vmtest.sh): 52 of 52 pass.
  - Every format: zip, tar and its gz/bz2/xz/zst/lz4 forms, 7z, cpio and iso. RAR 3 and RAR 5 (solid too) through libarchive alone.
  - Single compressed files (.gz .xz .zst .bz2).
  - Naming: numbering, a single top folder, a one-file zip.
  - __MACOSX and ._ files dropped.
  - CP437 and Mac Roman names; macOS's decomposed names made NFC.
  - Path traversal refused.
  - Errors leave nothing behind.
  - Compress: file, folder, several; UTF-8 flag; numbering; round trip.
  - StuffIt through unar: SIT! 4.5, SIT5, MacBinary, Windows. A partial .sitx keeps what expanded and gives a warning.
  - No unar: a clear message. (Since 18 December, StuffIt 1.5 to 5 no longer need unar: see below.)
  - DMG: HFS+ (UDZO, UDRO, GPT, MBR, no partition map) and APFS; an encrypted DMG is refused.
  - Password zips (ZipCrypto and AES-256): a wrong password is asked again, the right one expands; Escape stops with nothing left and no error.
- **By hand:**
  - Stop button: cleans up; the window shrinks; the app exits after the last job.
  - Single instance over D-Bus: a second launch hands its job over.
  - SIGTERM, SIGINT and SIGHUP stop the jobs cleanly (hidden folders removed) and the app exits.
  - Open dialog: 760×500, centred, starts in Downloads, archives filter. Expand works, and so does "Compress Files…" (makes Letter.txt.zip).
- **Screenshots** in out/utils/: archive-progress.png, archive-error.png, archive-sit-missing.png, archive-password.png, archive-open.png

## Not tested
- .hqx: no fixture (Python no longer has binhex). It went the same unar path as .sit; now
  it is Archive Utility's own (below), tested with BinHex files made by its own encoder.
- The DMG partition second pass: 7-Zip 25 and 26 open every layout directly, so the second pass only runs for raw partition dumps.
- Disk-full errors.
- Speed on a real G4.

## Integration still needed (not applied: shared files)
- desktop-4.ebuild: `g4linux/archive` in place of `app-arch/xarchiver`.
- shell/menu.conf [Writing and Pictures]: replace `Archives=xarchiver` with `Archive Utility=g4-archive`.
- shell/store.conf: replace [Archives] with

  ```
  [Archive Utility]
  package=g4linux/archive
  category=System
  blurb=G4 Linux's own: open an archive and it's expanded beside it; compress files into a zip. StuffIt too, with unar.
  icon=g4-archives
  open=g4-archive
  ```

- branding/desktop/applications/Utilities/Archives.desktop: change to `Name=Archive Utility`, `Exec=g4-archive %F`, `Icon=g4-archives`. Renaming the file to "Archive Utility.desktop" is optional.
- branding/desktop/mimeapps.list: add `TYPE=g4-archive.desktop` for each of these types:
  - application/zip, application/x-tar
  - application/x-compressed-tar, application/x-bzip2-compressed-tar, application/x-xz-compressed-tar, application/x-zstd-compressed-tar
  - application/gzip, application/x-bzip2, application/x-xz, application/zstd
  - application/x-7z-compressed, application/vnd.rar, application/x-cpio
  - application/x-stuffit, application/x-stuffitx, application/mac-binhex40, application/x-macbinary
  - application/x-apple-diskimage, application/x-lha, application/vnd.ms-cab-compressed

  Leave ISO out: a .iso is more often burnt or mounted.
- apps/files: offer "Compress" by running `g4-archive --compress PATH...`.
- scripts/tests/apps-smoke.sh: an entry `archive|g4-archive|g4-archive|60` (opens the Open dialog).
- Build root: `unar` is missing (Gentoo keywords it amd64 only; it needs gnustep-base, gnustep-make and gcc[objc]). `zip` isn't needed.

## The classic Mac's formats, without unar (18 December)

unar is keyworded amd64 only in Gentoo and needs GNUstep, so on G4 Linux StuffIt never
opened. Archive Utility now reads the classic Mac's archives and disks itself, in plain
C, with nothing new to depend on:

- **macarc.c** (GPL-2.0-or-later, ours): StuffIt 1.5 to 4 ("SIT!") and StuffIt 5, with
  .sea apps around them, Compact Pro, BinHex 4, MacBinary I to III, AppleSingle, and HFS
  disk images.
  - The disk images can be raw (.dsk, .img, .hfv), DiskCopy 4.2 (.image), or have an
    Apple partition map (.toast and other CD images).
  - The HFS reader goes through the catalog B-tree and the extents overflow file. The
    Finder's invisible files at a volume's top are left out.
  - A wrapper around an archive (.sit.hqx, a .sea in a .bin) opens in one go.
- **macdecomp.c** (LGPL-2.1-or-later, ported from XADMaster, The Unarchiver's engine):
  StuffIt methods 0 (none), 1 (RLE90), 2 (LZW), 3 (Huffman), 13 (LZ+Huffman, fixed and
  dynamic tables) and 15 (Arsenic: BWT, MTF, arithmetic coding, randomised blocks), and
  Compact Pro's RLE and LZH. Every read and write is bounds-checked.
- **Resource forks and Finder details** (type, creator, flags) go into an AppleDouble
  "._NAME" file beside each file, as macOS, unar and netatalk write them.
  - Files hides them, a Mac reads them back, and the Classic Mac emulators can use them.
  - A file with only a resource fork still gets its (empty) data file.
  - Single items are placed with their "._" file; tidy_tree keeps a "._" file only where
    it has its own file beside it.
- **Still unar's:** StuffIt X (.sitx), StuffIt's rare old methods 5, 8 and 14, password-
  protected items, MFS floppies, and Disk Copy 6 (NDIF) images. Each is named in the
  message or warning.
- **Names** are converted from Mac OS Roman, and "/" becomes ":", as macOS shows it.
  Times are the Mac's (local time).
- **Double-click:** g4-archive-mac.xml (shared-mime-info) names .cpt, .sea, AppleSingle
  and .dsk/.image/.toast/.hfv/.dc42. g4-archive.desktop claims those and .img
  (application/vnd.efi.img).

**Tests** (scripts/tests/archive-mac.sh, in the VM):
- Every file is made from scratch by archive-mac/macfiles.py, by encoders for each method
  and container, the Arsenic one an exact big-integer arithmetic coder.
- The HFS volumes are written by hfsutils in the build root, an independent writer. One
  is filled and fragmented, so a file and the catalog itself spill into the extents
  overflow file.
- unar reads each made file the same, so the files are right.
- macarc reads all 28 cases byte for byte (data forks, resource forks, type and creator)
  under AddressSanitizer and UBSan, and again built for the G4 (big-endian, GCC 16,
  -mcpu=7450).
- Damaged copies (bit flips, cuts, huge lengths) end in a message, never a crash or a
  hang.
- The real g4-archive puts all 28 in place under Xvfb.
- Stephan Sokolow's CC0 StuffIt 4.5 Deluxe and StuffIt 7 test archives (fixtures here)
  come out exactly as unar gives them, method 13 and resource forks included.
- vmtest.sh's "nounar" case now expects StuffIt 4.5 to expand without unar, and StuffIt X
  to say it needs it.

mimeapps.list defaults for the new types and archive-1-r1 came with the commit (3b179cf).

## Files and the "._" companions

Files (apps/files) treats a "._NAME" file as part of NAME, as the Finder does on disks
without forks:
- Moving, copying, duplicating, renaming, Keep Both, a move to another disk (a copy),
  sending to the Trash, Put Back and dragging out of the Trash all take it along.
- Replace sends the old item's companion to the Trash with the old item. A stray "._NAME"
  where an item arrives without one goes to the Trash too, so it can't seem to be the new
  item's.
- A companion dragged in along with its own file is handled once, with the file.
- Companions are never shown: not in any view, not on the desktop, not in the Trash, and
  not when hidden files are showing.
  - Get Info's folder item counts and Empty Trash's count leave them out. Their bytes
    still count, because they take up space.
- Get Info has a "Mac File:" section when the companion has Finder info: type and creator
  as ‘TEXT’ and ‘MSWD’, with a name for well-known codes (Microsoft Word, SimpleText...),
  the resource fork's size, and the Finder's invisible flag.
- A trashed companion is found on disk, from the Trash folders' .trashinfo files
  (freedesktop.org Trash spec), not through gvfs's trash:///.
- Put Back and dragging out of the Trash move the item's own file out of the Trash folder
  on disk, and remove its .trashinfo, as gvfs's trash_item_restore does. Files no longer
  moves it through trash:///.
  - The reason is a gvfs bug, still in 1.60.3 (Gentoo's) and in upstream master.
    trash_item_restore drops the item from the root's item table, but not from its
    TrashDir's list of names.
  - If nothing watches trash:///, nothing corrects that. A later rescan sees the name
    in both the old list and the new one, so the next item trashed under that name is
    never listed, Put Back can't find it, and Empty Trash leaves it on disk.
  - In a session this rarely shows. Files' first window puts a monitor on trash:/// and
    keeps it, and gvfs 1.60.3 keeps watching from then on, so a Put Back from the Trash
    window is seen.
  - It does show for anything that runs without a window: scripts, `gio`, `g4-files --op`.
    Upstream master (2026) also stops watching once the last monitor is gone
    (trash_watcher_unwatch), which makes it easier to reach. Files no longer depends on
    either.
  - The root fix belongs upstream: trash_item_restore should drop the name from its
    TrashDir as well, or leave the removal to the rescan.

scripts/tests/files-trash.sh tests the Trash with no Files window open:
- trash, Put Back and trash again, three times over, then Empty Trash
- dragging out of the Trash
- Keep Both on Put Back
- names gvfs escapes (` and \)
- a disk's own .Trash-UID, on an ext4 image it mounts
- the Trash window listing the item afterwards

It passes 8/8. Files at 242ae47 fails all 8.
- The test checks Put Back on disk rather than by listing trash:///. A listing makes
  gvfs rescan, and that repairs its lists and hides the bug.

scripts/tests/files-appledouble.sh runs every one of these with companions macarc made
from macfiles.py's archives, through `g4-files --op`: 16/16 in the forge VM.
- `--op` runs one operation as a window runs it, with no dialogs.
- It only works in a copy of its own (G4_FILES_NO_UNIQUE=1). The copy already running
  for the session refuses it, and the test checks that it does.
