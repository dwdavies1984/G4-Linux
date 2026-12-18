# G4 Linux

[![Check](https://github.com/dwdavies1984/G4-Linux/actions/workflows/check.yml/badge.svg)](https://github.com/dwdavies1984/G4-Linux/actions/workflows/check.yml) · [Homepage](https://g4linux.com) · [Using G4 Linux](docs/USING.md) · [Discussions](https://github.com/dwdavies1984/G4-Linux/discussions)

**The AI-built Linux for every G4 Mac**: the PowerBook G4 and iBook G4, the iMac G4 and eMac, every Power Mac G4, the G4 Cube and the Mac mini G4.
G4 Linux is developed with Claude, an AI from Anthropic, and orchestrated by
Dylan Davies: Claude reads decades-old driver code, finds the bugs, writes the
fixes and proves them on a real PowerBook. It stands on Linux, Gentoo and
thousands of upstream projects; the G4-specific work on top (kernel and
graphics-driver patches, the installer, the desktop, the App Store, updates)
is AI-built.

What you get: the latest kernel, accelerated graphics, Wi-Fi, modern TLS and
networking, and Minerale, G4 Linux's own Mac-style desktop (menu bar, Dock, windows,
login screen and apps), compiled for the G4 and its AltiVec unit.
G4 Linux is an independent project, not affiliated with Apple or Anthropic.
It is built from Gentoo. (Its early codename was Velocity, Apple's name for
AltiVec; the build VM is still called velocity-forge.)

**The first release is out:
[G4 Linux 2026.12.0](https://github.com/dwdavies1984/G4-Linux/releases/latest).**
It is made for the 12-inch PowerBook G4 first, and tested from disc to desktop
in QEMU's emulated G4. Every other G4 Mac has its drivers built in:
[tell us how yours runs](https://github.com/dwdavies1984/G4-Linux/discussions).

## Which Macs

| Machine | Graphics | Notes |
| --- | --- | --- |
| PowerBook G4 12-inch (2003-2005) | NVIDIA GeForce4 420 Go / FX Go5200 (nouveau) | The machine it is made for |
| PowerBook G4 15- and 17-inch aluminium (2003-2005) | ATI Mobility Radeon 9600/9700 (radeon) | Up to 2 GB of memory |
| iBook G4 (2003-2005) | ATI Radeon 9200/9550 (radeon) | |
| PowerBook G4 Titanium (2001-2002) | ATI Rage 128 (framebuffer) or Radeon 7500/9000 (radeon) | The first models' original AirPort card has no Linux driver any more: use Ethernet or a USB Wi-Fi stick |
| iMac G4 (2002-2004) | NVIDIA GeForce2 MX / GeForce4 MX (nouveau) or GeForce FX 5200 (nouveau, as the 12-inch PowerBook) | |
| eMac (2002-2005) | NVIDIA GeForce2 MX, or ATI Radeon 7500/9200/9600 (radeon) | |
| Power Mac G4 (1999-2004) | Whatever card it has: ATI Rage 128 to Radeon 9800, NVIDIA GeForce2 MX to GeForce4 Ti | Dual processors too |
| Power Mac G4 Cube (2000) | ATI Rage 128 Pro or the optional Radeon / GeForce2 MX | No fan: keep it cool; its speakers are USB |
| Mac mini G4 (2005) | ATI Radeon 9200 (radeon) | |

The installer and the desktop work out which machine they are on from its
firmware. The screen's size comes from the panel itself, 1024x768 to 1680x1050.

## How it works

The PowerBook never compiles anything. A Linux VM on the iMac (the *forge*)
builds the kernel and every package for the G4, assembles them into a live CD
with an installer, and boot-tests it in an emulated G4 (QEMU `mac99`).

```
iMac (macOS) ── Lima VM "velocity-forge" (Debian 13)
                 ├── kernel build   kernel.org GCC 15.3 cross-compiler
                 ├── build root     Gentoo ppc stage3 (64-bit time, OpenRC) under qemu-user,
                 │                  emulating the G4's 7447A so AltiVec code runs
                 ├── distcc helper  native GCC 16 cross-compiler: compile jobs run at full speed
                 ├── image + CD     squashfs system + busybox initramfs + GRUB -> g4linux.iso
                 └── QEMU mac99     emulated G4 with a PMU, 1.25 GB RAM, boots the CD
```

## What's on it

| Area | Programs |
| --- | --- |
| Desktop | A Mac-style menu bar and Dock (`g4-shell`) with an Applications folder, Window Maker 0.96 patched for Mac-style windows and a Genie minimise, a Mac-style login screen (`g4-login`), a welcome at the first login (`g4-welcome`), a light GTK theme, the Mac pointer, and a boot splash that fills the G4 logo with the rainbow |
| Files and USB | Files, G4 Linux's own; USB drives mount by themselves, including NTFS (ntfs-3g), HFS+, exFAT and APFS (modern Macs, read-only) |
| Web | G4 Linux's browser (WebKitGTK 2.52, Safari's engine: tabs, an ad and tracker blocker, sound and video, post-quantum TLS), NetSurf for light pages |
| Claude | `claude-g4`, G4 Linux's own Claude client in C, with tools that ask before they act |
| JavaScript | QuickJS-ng (`qjs`), modern JavaScript |
| Music and video | Audacious (MP3, AAC, FLAC, Ogg, Opus, tracker and game music), VLC with DVD playback, mpv, cmus; FFmpeg 8 with AV1 (dav1d); AVIF and HEIC pictures |
| Downloads | qBittorrent with its search engine; curl with HTTP/3 and Encrypted Client Hello; yt-dlp |
| Chat | WeeChat (IRC) |
| Documents | MuPDF, Text (G4 Linux's own), Geany, a calculator |
| System | Linux 7.3, GCC 16, OpenSSL 4.1 with post-quantum TLS 1.3, iwd Wi-Fi, an nftables firewall, zram swap, Software Update with signed packages, fastfetch |

## Getting started

Lima (the VM manager) is unpacked into `.tools/lima/`; nothing is installed
system-wide. Homebrew ships no prebuilt Lima/QEMU/Docker for Intel Macs, so
we use Lima's signed release binary. To set it up on a fresh checkout:

```sh
V=2.3.1
curl -fsSLO https://github.com/lima-vm/lima/releases/download/v$V/lima-$V-Darwin-x86_64.tar.gz
curl -fsSLO https://github.com/lima-vm/lima/releases/download/v$V/SHA256SUMS
grep " lima-$V-Darwin-x86_64.tar.gz\$" SHA256SUMS | shasum -a 256 -c -
mkdir -p .tools/lima && tar -xzf lima-$V-Darwin-x86_64.tar.gz -C .tools/lima
```

Then:

```sh
bin/forge up              # create/start the build VM (first run: ~3 min)
bin/forge kernel          # build the PowerBook kernel  -> out/kernel/<version>/
bin/forge buildroot       # the Gentoo PowerPC build root, once
bin/forge distcc          # the cross-compiling helper, once
bin/forge build           # every package, in stages (hours under emulation)
bin/forge image           # assemble the system      -> root.sfs
bin/forge iso             # make the boot CD         -> out/g4linux.iso
bin/forge qemu-cd --check # boot the CD unattended, with screenshots in out/screens/
bin/forge qemu-cd         # boot it interactively: watch at vnc://localhost:5901
```

## Installing on the PowerBook

1. Burn `out/g4linux.iso` with the writer plugged into the iMac: a CD-R if it
   is under 700 MB, otherwise a DVD-R. In Terminal, `hdiutil burn out/g4linux.iso`
   (it asks for a blank disc and checks it after writing).
2. Put the disc in the PowerBook and hold **C** as it chimes.
3. Pick from the menu. **Try it** starts the desktop from the CD, with an
   Install icon in the dock. **Install G4 Linux** goes straight to the
   installer, with no desktop.
4. The installer asks for a disk (erase it, or use free space beside Mac OS X),
   your name, login and password, the keyboard, the time zone, and whether to
   keep DVD playback. Nothing changes until you confirm.
5. Restart, holding the trackpad (or mouse) button so the CD comes out. G4 Linux starts at
   a graphical login.

### From a USB stick instead of a CD

The same ISO starts from a USB stick of 1 GB or more (it erases the stick).
On the Mac, with the stick plugged in (`diskN` is the stick in `diskutil list`;
if macOS asks to let Terminal use removable volumes, allow it):

```sh
diskutil list
diskutil unmountDisk /dev/diskN
sudo dd if=out/g4linux.iso of=/dev/rdiskN bs=4m
```

Plug the stick into the PowerBook, hold **⌘⌥OF** as it chimes, and at Open
Firmware's prompt type `boot ud:,\\:tbxi`. If it can't open `ud`, `devalias`
lists the USB ports: boot the one the stick is in, such as
`boot usb1/disk@1:,\\:tbxi`. The same menu appears, and the installer leaves
the stick alone (the kernel has USB storage built in for this).

If the PowerBook doesn't start G4 Linux by itself, hold **Option** as it chimes
and pick the disk. The installer says so when it couldn't set this up for you.

### If the disc is too big for a CD

An image over 700 MB needs a DVD-R. For a CD-R, make the smaller edition (the system
and desktop) and fetch the rest from the iMac after installing:

```sh
bin/forge run env G4_SETS="g4linux/system g4linux/desktop" forge/image.sh
bin/forge run env G4_ISO=out/g4linux-cd.iso forge/iso.sh
```

Then, with the PowerBook installed and on the same network as the iMac:

```sh
bin/forge serve           # on the iMac: shares the built packages on port 8080
g4-get              # on the PowerBook: finds the iMac, installs apps, media and web
```

It installs ready-built packages; nothing compiles on the G4. It is also in
the root menu (System, Get more programs from the iMac), and the dock and menu
entries for programs the CD left out offer it (through `g4-run`) instead
of doing nothing. Later, after the iMac has rebuilt with newer versions,
`g4-get --update` brings the PowerBook up to date the same way
(`--pretend` shows what it would do).

## Software Update

Each release on GitHub carries the CD and every package in it, ready-built for
the G4 and signed with G4 Linux's release key (fingerprint
`791F FE9B CB8C 8890 542A A352 8A4F BFA9 62F6 DEBC`), plus the package
settings they were built with. On an installed machine, **Software Update**
in the G4 menu (`g4-update`) installs a newer release's packages: it
checks the signatures, never compiles anything, and keeps the running kernel
beside a new one. A CD from a newer release can also upgrade an installed
machine in place, keeping files, accounts and settings.

## Editions and releases

`bin/forge image` makes the **personal** edition when the untracked
`personal/` folder exists: it adds Apple's wallpapers, icons and San
Francisco, and Broadcom's Wi-Fi firmware, none of which may be passed on.
`bin/forge image --public` makes the edition releases carry, and refuses an
image that still holds any of them. A release:

```sh
bin/forge image --public && bin/forge iso    # out/g4linux-public.iso
bin/forge run forge/release.sh 2026.12.0     # out/release/2026.12.0: signed packages, CD, update.json
scripts/publish-release.sh 2026.12.0         # on the Mac: puts it on GitHub
```

Public CDs get the AirPort Extreme's firmware by downloading it (as other
distributions do) as soon as the Mac is online by Ethernet or a phone's USB
tethering; common USB Wi-Fi sticks work at once.

## Layout

| Path | What |
| --- | --- |
| `bin/forge` | Drives the build VM from macOS |
| `forge/lima.yaml` | The build VM: Debian 13, 12 CPUs, 24 GB, Apple Virtualization |
| `forge/buildroot.sh`, `forge/portage/` | The Gentoo PowerPC build root and its Portage settings |
| `forge/build.sh` | Builds the package sets in stages, logging to `out/logs/build-*.log` |
| `forge/image.sh`, `forge/initramfs.sh`, `forge/iso.sh` | System image (personal or public edition), CD start-up program, boot CD |
| `forge/release.sh`, `forge/release-key.sh`, `scripts/publish-release.sh` | Releases: signed packages, the CD, update.json, and putting them on GitHub |
| `site/` | The homepage, https://g4linux.com (`site/update.sh`) |
| `overlay/` | G4 Linux's Gentoo profile and packages (`g4linux/*` sets, our programs, QuickJS-ng) |
| `kernel/kernel.env` | Pinned kernel and compiler versions |
| `kernel/config/*.config` | Kernel config layers on top of upstream `pmac32_defconfig` |
| `kernel/build.sh` | Fetch, verify, configure, check, build, collect |
| `kernel/check-config.sh` | Fails the build if Kconfig silently dropped any setting we asked for |
| `live/` | The CD's start-up program and GRUB menu |
| `installer/` | The installer (install or upgrade), the live session, Software Update, the Wi-Fi firmware fetcher |
| `branding/` | Artwork and wallpapers, the GTK theme, system settings, Window Maker defaults |
| `shell/` | The menu bar and Dock (`g4-shell`) and the login screen (`g4-login`) |
| `splash/` | The boot splash |
| `browser/` | g4-browser |
| `apps/claude-g4/` | The Claude client |
| `rootfs/make-test-image.sh` | Gentoo stage3 (signature-checked) -> ext4 test disk |
| `scripts/qemu-g4.sh`, `scripts/qemu-cd.sh` | Boot the emulated G4 from the test disk or the CD |
| `scripts/tests/` | Tests: booting and installing, updates, the browser (its features, by hand, and real sites) |
| `out/` | Build outputs (not in git) |
| `personal/` | Apple's wallpapers and icons for a personal build (not in git, never published) |

## Kernel config layers

| File | Purpose |
| --- | --- |
| `00-powerbook6_2.config` | The machines: G4 CPU, nouveau, radeon and aty128fb instead of the old fbdev drivers, b43, PMU, snd-aoa, CardBus, and removal of drivers for hardware no G4 laptop has |
| `10-lowmem.config` | 1.25 GB mapped directly (kernel at 0x90000000, 2 GB user space), HIGHMEM only for machines with more. GRUB needs our patch to start a kernel there (`forge/portage/patches/sys-boot/grub/`) |
| `20-performance.config` | zram, MGLRU, PSI, lazy preemption, init-system needs |
| `30-net-modern.config` | IPv6, BBR, fq_codel/CAKE, kTLS, WireGuard, nftables, iwd's crypto needs |
| `40-media.config` | The live CD (squashfs, overlayfs, loop, ISO 9660) and the file systems of USB drives and DVDs: HFS+, FAT, exFAT, UDF, FUSE for NTFS |
| (module) | APFS: linux-apfs-rw, built with the kernel and patched for big-endian CPUs (`kernel/patches/apfs/`) |
| `90-qemu.config` | Drivers only the emulator needs (as modules) |

## Thanks

G4 Linux stands on other people's work, and some of it is G4 work in its own right:

- **PowerPC Ports** (MacPorts for PowerPC), by Sergey Fedorov (barracuda156) and
  contributors: https://codeberg.org/macos-powerpc/powerpc-ports. G4 Linux's video speed is
  their AltiVec work: the FFmpeg patches (H.264, HEVC, VP9, AAC, Opus, audio resampling and
  scaling) and the dav1d AV1 kernels are theirs, taken as published with each author kept.
  Their FFmpeg set also carries ports of PowerVLC's patches (github.com/Olsro/powervlc).
- **Gentoo**, whose PowerPC packages and tools build every G4 Linux image.
- **Linux, Mesa, WebKitGTK, GTK** and the thousands of upstream projects G4 Linux installs.

## Licence

G4 Linux's own software is free software: you can redistribute it and/or modify it
under the GNU General Public License, version 2 or (at your option) any later version
(SPDX: `GPL-2.0-or-later`; the text of version 2 is in `LICENSE`). Its patches to the
Linux kernel (`kernel/`) are under version 2 only, as the kernel is, and its patches to
other projects follow those projects' licences. Its artwork is under Creative Commons
Attribution-ShareAlike 4.0 (`LICENSE-artwork`), like Gentoo's artwork; the wallpapers'
photographs are their photographers', under the licences listed in
`branding/art/wallpapers/g4/CREDITS.md`. The browser's ad and tracker lists are made
from EasyList and EasyPrivacy by the EasyList authors, under the GNU GPL version 3 or
Creative Commons Attribution-ShareAlike 3.0 (`browser/blocklist/LICENSE`). The programs
it installs keep their own licences.

Some things cannot be passed on, so they are not in this repository or in
public images: Apple's wallpapers, icons and system software, and the
firmware for Broadcom's Wi-Fi chips, which the installer fetches. G4 Linux is
not affiliated with Apple; Mac, PowerBook, iBook and AltiVec are Apple's
trademarks.
