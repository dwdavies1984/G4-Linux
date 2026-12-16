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
  - No unar: a clear message.
  - DMG: HFS+ (UDZO, UDRO, GPT, MBR, no partition map) and APFS; an encrypted DMG is refused.
  - Password zips (ZipCrypto and AES-256): a wrong password is asked again, the right one expands; Escape stops with nothing left and no error.
- **By hand:**
  - Stop button: cleans up; the window shrinks; the app exits after the last job.
  - Single instance over D-Bus: a second launch hands its job over.
  - SIGTERM, SIGINT and SIGHUP stop the jobs cleanly (hidden folders removed) and the app exits.
  - Open dialog: 760×500, centred, starts in Downloads, archives filter. Expand works, and so does "Compress Files…" (makes Letter.txt.zip).
- **Screenshots** in out/utils/: archive-progress.png, archive-error.png, archive-sit-missing.png, archive-password.png, archive-open.png

## Not tested
- .hqx: no fixture (Python no longer has binhex). It goes the same unar path as .sit.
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
