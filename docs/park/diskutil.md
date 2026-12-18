# Disk Utility (g4-diskutil): done, 17 December

The app is built and tested in the forge VM, on image files only. Nothing is committed. No real disk was touched, and the PowerBook wasn't used.

## Done and verified

- **apps/diskutil/**, a window in the modern layout:
  - A toolbar: Image (new and open), First Aid, Partition, Erase, Restore, Burn, Mount/Unmount, Eject and Info.
  - A sidebar of disks and their volumes, under Internal, External, Disc and Disk Images, with eject buttons.
  - Details: the disk's picture, name and kind, its size in a box, a usage bar with a legend, and an info grid.
  - In-window sheets for every question, each with a progress bar and a log under Show Details.
  - Our own drawn icons, and a program icon (g4-diskutil.png).
- **Builds:** warning-free (-Wall -Wextra) natively at -O1, -O2 and -Os, and in the PowerPC build root (gcc, -mcpu=7450, against GTK 3.24.52 and udisks 2.11.2). This covers the app, the helper and both test builds.
- **Helper tests:** scripts/tests/diskutil-helper.sh runs the helper through real pkexec and polkit, and passes 73 of 73 (out/diskutil/helper-tests.log).
  - Refusals: the VM's own disk, anyone else's loop devices, bad names and arguments, overlong UTF-8, mounted volumes, a stick posing as the system, too big an image, and loop devices refused by the real (non-test) helper.
  - Erase: MBR exFAT, GPT ext4 (top folder owned by the person), a single volume, and Mac OS Extended without mkfs.hfsplus (it says so).
  - Restore, with read-back verification.
  - First Aid: finds and repairs a damaged FAT, with repeat passes.
  - Discs: burn at 4× with verification; a used CD-R refused; CD-RW blank-and-burn; blank; simulate; disc-info.
  - Stopping: when the app goes away, the helper exits 3 and logs it.
  - Each polkit action named as expected.
- **UI tests** (scripts/tests/diskutil-app.sh, screenshots in out/diskutil/):
  - Erase a whole card (udisks, MBR FAT), and erase a single volume as ext4 (the GPT type updated).
  - Partition: delete, grow ext4 (fsck clean afterwards), add a volume.
  - First Aid through udisks.
  - Restore through the helper, with the Open Firmware note at the end.
  - Burn through the helper, verified.
  - New Image: from a volume (OpenForBackup, byte-identical) and from a folder (.iso and ext4 .img).
  - Open Image read-only, then eject it.
  - Mount and Unmount, and eject from the sidebar.
  - Startup disk refusals: greyed tools with explanation tooltips, and a lock banner.
- **Packaging:**
  - overlay/g4linux/diskutil/ holds diskutil-1.ebuild, metadata.xml and the Manifest (only diskutil was packed).
  - forge/overlay.sh has the pack line.
  - `make install` into a scratch DESTDIR in the build root is good. Nothing was emerged.

## Not tested

- On real hardware: a real USB stick, a real disc drive (cdrskin on /dev/srN, check_media read-back), SMART on ATA, and the polkit password prompts as the person sees them.
- Apple Partition Map end to end: the VM's kernel can't read APM partitions, so the parted map was checked but not the volume on it. G4 Linux's kernel can.
- Mac OS Extended: mkfs.hfsplus isn't in the VM or the build root, so this needs sys-fs/diskdev_cmds.
- Light appearance only: no Dark yet.

## Shared files, for the coordinator to apply

1. **branding/system/polkit.rules:** replace it with out/diskutil/polkit.rules.proposed, and bump branding to branding-12.
   - The change makes modify-device*, open-device*, modify-system-configuration, manage-md-raid, ata-secure-erase and nvme-sanitize/format-namespace return AUTH_ADMIN_KEEP (at the Mac) or AUTH_ADMIN, before the wheel YES rule.
   - Without it, udisks Format never asks for a password: its default for removable disks is `yes`, and the current rule says YES to every udisks2 action for wheel.
   - Checked under Node with a mocked polkit (16 of 16), and loaded into the VM's polkitd without errors.
2. **branding/desktop/applications/Utilities/Disk Utility.desktop:** contents in out/diskutil/Disk Utility.desktop.proposed.
3. **overlay/g4linux/desktop:** add `g4linux/diskutil` to RDEPEND (after `g4linux/terminal`), in desktop-5.
4. **overlay/profiles/g4linux/powerbook-g4/package.use:** add `sys-fs/udisks smart` and `sys-libs/libblockdev smart`, so udisks reads SMART on the ATA disk.
5. **docs/plan-27.md:** the Disk Utility row is now done; testing on real hardware remains.
