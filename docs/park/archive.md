# Archive Utility (apps/archive, g4-archive): parked 2026-12-17

## Done and verified
- Source: apps/archive/{arc.h, main.c, jobs.c, window.c, Makefile, g4-archive.desktop}. C gnu11, GTK 3 + libarchive.
  The Makefile stops with a clear message if libarchive's pkg-config file is missing.
- Builds warning-free with -Wall -Wextra in both places:
  - VM (x86-64, libarchive 3.7.4)
  - PPC build root (libarchive 3.8.11, -mcpu=7450 -maltivec). There, `g4-archive --version` and `--help` run under qemu-user.
- Ebuild files: overlay/g4linux/archive/{archive-1.ebuild, metadata.xml}. No Manifest yet (see next steps).
- VM tests: overlay/.shchk/utils/archive/vmtest.sh. All 43 pass:
  - formats: zip, tar, .tar.gz, .tgz, .tar.bz2, .tar.xz, .tar.zst, .tar.lz4, 7z, cpio, iso
  - single compressed files: .gz, .xz, .zst, .bz2 (each comes out as the file itself)
  - names: numbering when taken ("basic 2", "solo 2.txt"); a single top folder comes out as that folder; a one-file zip comes out as the file
  - Mac leftovers: __MACOSX and ._ files are dropped
  - encodings: CP437 and Mac Roman names come out readable; macOS's decomposed names are composed (NFC)
  - path traversal (.., absolute paths, writing through a symlink): refused
  - errors: random data and a truncated zip each give an error and leave nothing behind
  - compress: a file, a folder and several items (UTF-8 flag set; numbering; round trip keeps symlinks; 7-Zip says the zips are sound; no temp files left)
  - StuffIt via unar: SIT! 4.5, SIT5, MacBinary-wrapped and Windows .sit files all work. The .sitx expands only partly (unar can't decode one method), and the person is told which item failed.
  - without unar: a clear message
  - .dmg via 7-Zip: HFS+ UDZO and UDRO, and APFS, work, and HFS+'s private folders are dropped. An encrypted .dmg is refused with a password message.
- Running: the progress window appears after 0.5 s and Stop works (its hidden folder is removed and the window shrinks). The app exits after the last job. Single instance over D-Bus works: a second launch hands its job over and exits.
- Screenshots:
  - out/utils/archive-progress.png (expand and compress at once)
  - out/utils/archive-error.png
  - out/utils/archive-sit-missing.png
- Test fixtures: overlay/.shchk/utils/archive/fixtures/
  - .dmg files made with hdiutil
  - .sit files from github.com/ssokolow/stuffit-test-files, with its licence

## In progress / not done
- Ebuild trial in the build root has not run yet: packtest.sh, then ebuildtest.sh, which writes the Manifest.
- Password prompt for encrypted zips (libarchive's passphrase callback, with a dialog): written but not tested.
- The no-arguments Open dialog: written but not tested or photographed.
- Not tried: .hqx (no fixture); RAR (no way to make one); dmg nested-partition fallback (volume_file); disk-full errors.
- Test-only environment variables in the code: G4_ARCHIVE_TEST_SLOW (µs per block) and G4_ARCHIVE_SAY (prints results and errors).

## Exact next steps
1. `bin/forge run overlay/.shchk/utils/archive/packtest.sh`
2. `sh overlay/.shchk/utils/archive/sync.sh`
3. `bin/forge br /var/db/repos/g4linux/.shchk/utils/archive/ebuildtest.sh` (check that image/ has /usr/bin/g4-archive and the .desktop file)
4. Test the password prompt (`zip -e`) and the Open dialog. Photograph them.
5. Optional: measure on a real G4 how long a 50 MB zip takes.

## Integration still needed (not applied)
- forge/overlay.sh: `pack g4linux/archive "g4-archive-@PV@.tar.gz" "$ROOT/apps" archive`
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

  Leave ISO out: a .iso is more often burnt or mounted than expanded.
- apps/files: offer "Compress" by running `g4-archive --compress PATH...` (one item makes NAME.zip; several make Archive.zip in the first item's folder). Opening an archive goes through mimeapps.list.
- Build root: `unar` is missing. Gentoo's app-arch/unar is keyworded amd64 only and needs gnustep-base/gnustep-base, gnustep-make and gcc[objc]. It would need ~ppc keywords added in the overlay, or the feature stays absent. `zip` isn't needed: compressing uses libarchive.
