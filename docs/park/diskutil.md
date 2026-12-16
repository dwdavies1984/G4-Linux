# Disk Utility (g4-diskutil): parked 17 December

Parked part-way through the app. Nothing is committed, and nothing is wired into a build: there's no Makefile, ebuild or overlay.sh line yet. So no existing build is affected. The app sources in apps/diskutil/ don't compile together yet; the helper does.

## Done and verified

- **apps/diskutil/helper.c** (`g4-diskutil-helper`, libc only, run through pkexec).
  - Subcommands: `erase DEVICE mbr|gpt|apm|- fat32|exfat|hfsplus|ext4 NAME`, `restore DISK [verify]` (image on stdin), `burn DRIVE SPEED [blank] [verify] [eject] [simulate]` (image on stdin), `blank DRIVE`, `disc-info DRIVE` and `first-aid DEVICE check|repair`.
  - Output is line-based on stdout: `P permille text`, `L log line`, `I key value`. Errors go to stderr. Exit codes: 1 for a failure, 2 for a bad request, 3 when stopped because the app closed the pipe.
  - Safety checks:
    - Device names must match a strict pattern (sdX[N], srN, mmcblkN[pN]); the device must be a block device, and sysfs must agree on its disk.
    - The disk must be removable (sysfs removable flag, or on a USB, MMC or FireWire path) or optical; loop devices are refused.
    - It refuses any disk with a mount in a system place (/, /boot*, /usr, /var, /home, /mnt/live*...), swap, device-mapper or RAID holders, or a disk image whose file lives on it.
    - The target itself must be unmounted, and writes open the device with O_EXCL plus a check that the device number hasn't changed.
  - Images arrive on stdin, opened by the app as the user, so the helper never opens user paths as root.
  - Tools are taken from fixed directories and run with argv, never a shell, in a clean environment.
  - Every task is logged to syslog and to /var/log/g4-diskutil.log.
  - **Verified:** compiles warning-free with gcc -Wall -Wextra at -O1, -O2 and -Os (natively in the forge VM), in both the production build and the test build (`-DTEST_DIR=...`). It refuses to run without pkexec. Not yet run against loop devices, and not yet built for PowerPC.
- **Probed in the VM** with stdio pseudo-drives:
  - `cdrskin --allow_emulated_drives dev=stdio:F speed= tsize= -` burns a file correctly.
  - `xorriso -check_media use=outdev what=disc max_lba= data_to=FILE` reads back sequentially into a regular file. It cannot write to a pipe (it seeks), so the helper compares the scratch file with the image as it grows and punches holes behind its reading.
- **The build root** (read-only check) has udisks 2.11.2 with udisks2.pc, xorriso and cdrskin (libisoburn and libburn), dosfstools, exfatprogs, e2fsprogs, parted, hfsutils (hformat and hfsck), wipefs, blkid and pkexec.
  - It **lacks** mkfs.hfsplus and fsck.hfsplus (sys-fs/diskdev_cmds) and smartctl.
  - udisksd has no libblockdev SMART plugin, so SMART will read "Not read".

## In progress: the app, written but not yet compiled

- `diskutil.h`: shared types and prototypes.
- `model.c`: udisks to disks and volumes, plus the system-disk, bootstrap and "mounted elsewhere" locking.
- `draw.c`: toolbar glyphs, colour and outline disk icons, the app icon.
- `sheet.c`: in-window Catalina-style sheets with a progress bar, Show Details log and Stop.
- `run.c`: pkexec helper runner (cancel by closing the pipe), and udisks unmount, mount and eject.
- `window.c`: toolbar, sidebar tree, header, usage bar, info grid, Info sheet, test hook `window_open_sheet`.
- `erase.c`: the Erase sheet; udisks Format or CreatePartitionAndFormat for MBR/GPT with FAT32, exFAT or ext4; the helper for APM, HFS+ and blanking RW discs; mounts the new volume afterwards.

## Next steps, exactly

1. Fix the known compile gaps.
   - erase.c calls `mount_volume_path()`: add it to run.c (mount by udisks object path) and to diskutil.h.
   - Declare `volume_name_for()` in diskutil.h.
   - Remove the stray `udisks_client_get_block_for_dev(c, 0)` lines in erase.c `wait_volume`.
   - Remove the unused `m` in run.c `udisks_error`.
   - In model.c `fill_disk`, set `d->disc` for real drives from Drive.Media (optical_cd_rw becomes "CD-RW" and so on, adding ", blank" when OpticalBlank is set).
2. Write the remaining files:
   - `partition.c`: removable disks and disk images only, MBR/GPT via udisks. Partition editor with add (CreatePartitionAndFormat), delete (Partition.Delete) and resize (Manager.CanResize, then Filesystem.Resize and Partition.Resize).
   - `firstaid.c`: udisks Check/Repair when Manager.CanCheck/CanRepair allow, otherwise the helper's `first-aid`. Show the log, then remount.
   - `burn.c`: file chooser, helper `disc-info` (fill the speed menu with the slowest first and make it the default), checkboxes for blank, verify and eject, then helper `burn`.
   - `restore.c`: stick plus image; unmount, then helper `restore DEV verify`; finish with the Open Firmware note from site.json: hold Cmd-Option-O-F, type `boot ud:,\\:tbxi`, and the devalias fallback.
   - `image.c`: a disk image via Block.OpenForBackup, copied in a thread; a folder via `xorriso -as mkisofs` (.iso) or `mke2fs -d` (.img); and Open Image via Manager.LoopSetup read-only, then mount.
   - `main.c`: GtkApplication; CSS for the du-* classes in the Catalina light look (#ececec pane, gradient toolbar, blue #0a78f0 selection); options `--select`, `--sheet` and `--size`, and `--write-icon FILE`.
   - `Makefile`: PREFIX, LIBEXECDIR and DESTDIR; packages gtk+-3.0, udisks2 and gio-unix-2.0; `-DHELPER`; a test target with `-DTEST_HOOKS` and `-DTEST_DIR=/tmp/g4du/sticks`.
   - `g4-diskutil.desktop` (Name=Disk Utility).
   - `org.g4linux.diskutil.policy`: one action per argv1. erase, restore, burn, blank and first-aid use auth_admin_keep; disc-info allows active sessions without a password. All use exec.path /usr/libexec/g4-diskutil-helper.
   - The icon PNG.
3. Add scripts/tests/diskutil-app.sh, modelled on settings-app.sh. Run it in the forge VM:
   - udisks2 and libudisks2-dev are installed there, as are cdrskin and exfatprogs (the daemon has been stopped).
   - Create loop "sticks" from /tmp/g4du/sticks/*.img with `udisksctl loop-setup`, and a stdio disc at /tmp/g4du/sticks/*.cdr.disc.
   - Install the test helper and policy, plus a test polkit rule.
   - Test erase, partition, first aid, restore, burn and simulate.
   - Check the refusals: /dev/vda, loops in the production helper, and a stick mounted under /tmp/g4du/sticks/system.
   - Check the polkit prompt with pkcheck.
   - Take screenshots into out/diskutil/, compared against out/reference/catalina/10-15-Catalina-*-Disk-Utility.png.
4. Do the PowerPC build: copy the sources to overlay/.shchk/diskutil/, add a build.sh like the one in overlay/.shchk/files/, then run `bin/forge br /var/db/repos/g4linux/.shchk/diskutil/build.sh`. It must be warning-free.

## Integration changes still needed (none made yet)

- `forge/overlay.sh`: add `pack g4linux/diskutil "g4-diskutil-@PV@.tar.gz" "$ROOT/apps" diskutil`.
- `overlay/g4linux/diskutil/`: add diskutil-1.ebuild (modelled on terminal-1), metadata.xml, and a Manifest made by `bin/forge overlay`.
  - DEPEND: gtk+:3[X] and sys-fs/udisks:2.
  - RDEPEND: sys-auth/polkit, dev-libs/libisoburn, dev-libs/libburn, sys-fs/dosfstools, sys-fs/exfatprogs, sys-fs/e2fsprogs, sys-block/parted, sys-apps/util-linux, sys-fs/hfsutils and media-fonts/inter. Optionally sys-fs/diskdev_cmds.
- `branding/system/polkit.rules`: the wheel rule currently grants **every** org.freedesktop.udisks2.* action with no password, and udisks' own default for `modify-device` is `yes` anyway. So Format would never ask. Make modify-device*, open-device*, ata-secure-erase and nvme-sanitize/format return AUTH_ADMIN_KEEP (local, active session) or AUTH_ADMIN otherwise, and keep YES for mount, unmount, eject and power-off. This needs a branding revision bump.
- Add `branding/desktop/applications/Utilities/Disk Utility.desktop` (Exec=g4-diskutil, Icon=g4-diskutil).
- Add g4linux/diskutil to the desktop package's RDEPEND (desktop-4 needs a bump).
- Packages for G4 Linux:
  - sys-fs/diskdev_cmds, for Mac OS Extended erase and check.
  - sys-libs/libblockdev with SMART support (USE=smart), for udisks to read SMART.
- Update the plan doc's Disk Utility row once it runs.

## Left in the forge VM

- apt-installed: udisks2, libudisks2-dev, cdrskin, exfatprogs. The udisks2 daemon has been stopped.
- Scratch files in /tmp/g4du: probe images and test helper binaries.
- No loop devices, polkit rules or kernel modules were added.
