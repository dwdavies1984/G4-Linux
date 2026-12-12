# What the first real PowerBook taught G4 Linux

G4 Linux was built and tested in an emulated G4 (QEMU's `mac99`) on an iMac. On 12 December
2026 it met its first real Mac, a 12-inch PowerBook G4 (PowerBook6,2: a 1 GHz 7447A,
1.25 GB, a GeForce FX Go5200 and an AirPort Extreme). Its owner burned the disc, installed
G4 Linux, and then opened the machine up to Claude over SSH, from the iMac beside it, so
that every device could be driven, measured and fixed on the real thing. This is what that
found, in the order it was found.

## Starting up

- **The installed system didn't start: a flashing folder.** The emulator's tests had handed
  its firmware GRUB's path directly, so they never noticed that the folder Open Firmware
  looks in was never blessed: GRUB blesses it, but the kernel's copy of the HFS header,
  written back as the partition is unmounted, undid that. The installer now blesses it with
  hfsutils with nothing mounted, sets `boot-device` itself to the firmware's own name for
  the internal disk (`hd:2,\System\Library\CoreServices\grub.elf`), checks it took, and
  saves it to the firmware's flash at once. The full test now inspects the installed disk
  as Open Firmware would.

## The desktop

- **The desktop shell was killed at every login,** and silently restarted: Window Maker's
  wallpaper helper frees the old background by killing its owner, which was the shell. The
  wallpaper now lives on a retained connection of its own, the way wallpaper programs have
  agreed to do it for decades, and Window Maker no longer sets one.
- **The Wi-Fi menu was hidden until a network was joined:** the kernel lists a card in the
  file the menu read only once it's connected. It now looks for the card itself.
- **The volume keys did nothing:** the PowerBook's buttons service had its F-keys set to F1
  to F12 first, and its own volume handling. Now F1 to F5 brighten, dim and change the
  volume as Mac OS X had them, and the volume appears in the Mac's own picture: a dark
  rounded square with a speaker and sixteen blocks.
- **The live disc's installer was hard to find.** The live desktop now opens with a welcome
  window offering *Try G4 Linux* or *Install G4 Linux*.

## Sound

- **No sound at all.** Linux's modern Apple sound driver only takes Macs whose sound chip
  carries a `layout-id`, or one of five known `device-id`s. This PowerBook's TAS3004
  ("snapper", device-id 40) needs the older `snd-powermac`, which nothing loaded. A small
  service now reads the device tree and loads the driver each Mac needs, and on a first
  start sets levels to hear by: the driver starts with its PCM level at 0. The first sound
  heard was G4 Linux's own welcome chime.

## Wi-Fi

- **iwd, which joins networks, wouldn't start:** "Module rfkill failed to start: -2". The
  kernel had been built without the radio switch it needs. (A stand-in got the PowerBook
  online that evening; the kernel now has it.) The tests now run the real iwd against
  simulated radios in the emulator, where before they used a stand-in for iwd itself.
- **A kernel warning at every connection:** the AirPort's DMA engine reaches only the first
  gigabyte of memory, and G4 Linux maps all 1.25 GB directly for speed. b43 now keeps its
  buffers within reach from the start, rather than finding out from a failed mapping.

## Video

- **DVDs played as a black window.** VLC drew through OpenGL, which these graphics chips
  can't accelerate. It now uses XVideo, which the GeForce scales and colour-converts in
  hardware; and without deinterlacing, which has no AltiVec code in VLC (its automatic
  choice dropped 425 frames in 20 seconds; none dropped without it).
- **FFmpeg was built without AltiVec.** Gentoo disables FFmpeg's assembly on every
  PowerPC, for problems on 64-bit POWER. With the G4's AltiVec code switched back on, the
  PowerBook decodes DVD video 1.74 times faster and H.264 1.31 times faster, and every frame
  of H.264, VP9, AV1, MPEG-2, AAC, Opus and Dolby Digital samples is bit-identical to the
  plain C build's.
- **YouTube was slow in the browser.** YouTube sends browsers AV1 or VP9 when they say they
  can play them, and neither has AltiVec code: AV1 decodes at barely real time on a G4. The
  browser now asks for H.264, and a *Watch in mpv* button plays the video through XVideo at
  480p, with no frames dropped.

## Brightness

- **The brightness keys did nothing:** nouveau, the GeForce driver, supports the backlight
  only on GeForce 6 and later. The 12-inch PowerBooks' GeForce4 Go and GeForce FX Go dim
  through one register, as the old `nvidiafb` driver knew; G4 Linux's kernel now has that,
  in sixteen steps, as the Mac had.
