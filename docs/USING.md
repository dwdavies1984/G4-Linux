# Using G4 Linux

A short guide to G4 Linux on a PowerBook G4 or iBook G4.

## Starting

- **From the disc:** put it in and hold **C** as the Mac chimes. Choose **Try
  it** to run G4 Linux from the disc (the Dock's first icon installs it), or
  **Install G4 Linux** for the installer straight away.
- **From a USB stick:** write the CD's ISO to a stick of 1 GB or more
  (balenaEtcher, or `sudo dd if=g4linux-VERSION.iso of=/dev/rdiskN bs=4m` in
  Terminal on a Mac, where `diskN` is the stick in `diskutil list`). Plug it
  into the G4, hold **⌘⌥OF** as it chimes, and type `boot ud:,\\:tbxi`. If
  Open Firmware can't open `ud`, `devalias` lists the USB ports: boot the one
  the stick is in, such as `boot usb1/disk@1:,\\:tbxi`. The same menu appears.
- **Installing** asks for a disk (erase one, or use free space beside Mac OS
  X), your name, login and password, the keyboard and the time zone. Nothing
  changes until you confirm. A disc from a newer release **upgrades** an
  installed G4 Linux instead, keeping everyone's files and settings.
- **After installing,** G4 Linux is the Mac's startup disk: it starts at G4 Linux's
  login window. **Mac OS X stays one choice away** if it's on the same disk: a line at
  the top of the screen says "Press X for Mac OS X" for three seconds as the Mac starts
  (Open Firmware's own menu, which the installer writes; Mac OS 9 gets a 9 on the
  Titanium PowerBooks, which can start it). Holding **Option** as it chimes still shows
  every disk, as on any Mac. GRUB's menu lists Mac OS X too, but GRUB can't start it on
  these Macs: its entry stops at Open Firmware's prompt with the command to type.
- **Mac OS X every time instead,** or if its choice ever goes: in Mac OS X, **System
  Preferences > Startup Disk**, or at Open Firmware's prompt (hold **⌘⌥OF** as it
  chimes) `setenv boot-device hd:3,\\:tbxi` then `reset-all`, with Mac OS X's partition
  number for 3 (Mac OS X's Disk Utility shows it as disk0s3). G4 Linux is then started
  with Option. To have the firmware's own picker at every start, as some G4 owners do:
  `setenv boot-command multi-boot`, then `reset-all` (and `setenv boot-command mac-boot`
  to undo it).
- **Safe graphics:** if the screen stays dark, start the disc again and choose
  **safe graphics**, which uses Open Firmware's own screen.

## The desktop

- **The menu bar.** The **G4 menu** has About This PowerBook (or iBook, iMac, eMac,
  Power Mac, Cube or Mac mini),
  Software Update, Wallpaper, the minimise effect, Sleep, Restart, Shut Down,
  Lock Screen and Log Out. Next to it are the program in front (Hide, Hide
  Others, Quit), then **Programs**, **Go** and **Window**. On the right:
  the volume, Wi-Fi, the battery, and the clock (click it for a calendar).
- **The Dock** opens and switches programs. Right-click an icon for its
  windows, New Window and Quit. The folder beside the Trash is
  **Applications**, as on the Mac; Go ▸ Applications opens it too.
- **Windows** close, minimise and fill the screen with the three buttons at
  their top left. Minimised windows pour into their Dock icon.

## The trackpad and keyboard

- **Click** by tapping the trackpad or pressing its button.
- **Right-click:** point, then press the small **Enter** key beside the space
  bar. The **right ⌘** key is the middle button.
- **Scroll** with the arrow keys, or with two fingers on the 2005 models'
  trackpads.

| Keys | What they do |
| --- | --- |
| ⌘ W | Close the window |
| ⌘ M | Minimise it into the Dock |
| ⌘ H | Hide the program |
| ⌃ ⌘ F | Fill the screen with the window |
| ⌘ Tab, ⌘ ⇧ Tab | Next and previous window |
| ⌃ ←, ⌃ → | Previous and next workspace |
| F12, F11 | Window Maker's menu, and its list of windows |

Inside programs, **ctrl** does what ⌘ does on a Mac: ctrl-C copies, ctrl-V
pastes, ctrl-T opens a browser tab, ctrl-Q quits.

The keys along the top work as Mac OS X had them: **F1** and **F2** dim and
brighten the screen, **F3** mutes, **F4** and **F5** turn the volume down and up,
showing it as the Mac did. Hold **fn** with them for F1 to F12.

## Wi-Fi

Click the Wi-Fi icon in the menu bar, choose a network, and type its password.
**Wi-Fi Settings…** opens iwd's own tool for anything more.

The AirPort Extreme needs Broadcom's firmware, which isn't open source: G4
Linux carries it switched off. The installer asks, and if you say yes, Wi-Fi
works from the first start, with the networks you joined on the disc
remembered. Said no, or trying the disc? Choose **Turn On Wi-Fi…** in the Wi-Fi
menu.

**No AirPort Extreme?** The first PowerBook G4s, the Titaniums of 2001-2002, have
the original AirPort card (802.11b). It can only use WEP, which anyone nearby can
break, and Linux has dropped its driver, so G4 Linux doesn't use it. Many Power
Macs, iMacs and eMacs have no AirPort card at all. On any of them, use Ethernet,
or one of these:

- **A USB Wi-Fi adapter** with one of these chips, whose drivers and firmware are in
  G4 Linux and are at home on big-endian computers like the G4: Atheros AR9271
  (the Alfa AWUS036NHA, or the TP-Link TL-WN722N version 1), Ralink RT3070, RT3572
  or RT5370 (many small "RT5370" adapters, the Alfa AWUS036NH) and Atheros AR9170
  (the Netgear WNDA3100 v1, the TP-Link TL-WN821N v2). Plug it in and it appears in
  the Wi-Fi menu. Realtek RTL8188 and RTL8192 and MediaTek MT7601 adapters have
  drivers too, but the chips above are the surest. Skip adapters that need a driver
  from the maker's website (most "AC" adapters): there's none for PowerPC.
- **A Broadcom CardBus card** (BCM4306 or BCM4318, such as the Linksys WPC54G v1-v3)
  in a Titanium's PC Card slot: it uses the same driver and firmware as the AirPort
  Extreme.

## Sleep

Closing a PowerBook's or iBook's lid turns the screen off; the Mac sleeps where G4
Linux has proven it can wake it again, model by model. The first 17-inch PowerBook
(2003, with the GeForce4 graphics) can never sleep under Linux: its lid locks the
screen instead, and turns it off.

## Software Update

Choose **Software Update…** in the G4 menu. It shows the newest release and
what's in it; **Update Now** asks for your password and installs only what
changed, ready-built for the G4 and signed with G4 Linux's release key. When a
new kernel arrives, it offers to restart. Between discs, updated packages
arrive the same way.

## The App Store

Choose **App Store…** in the G4 menu, or click it in the Dock. **Get** installs
an app (it asks for your password), **Open** starts it, and **Installed** shows
what you have, with **Remove**. The search box looks through everything in G4
Linux's repository. Featured:

- **Mac Look**: Apple's San Francisco fonts and Mac wallpapers, fetched from
  Apple to your Mac for your own use (about 300 MB). Log out and in again to
  see it everywhere. Remove it and G4 Linux's own look comes back.
- **Help Improve G4 Linux**: see [Helping](#helping).

## Installing software

G4 Linux's repository has thousands of programs and libraries, ready-built for
the G4. In Terminal:

```
g4 search pdf          # what there is
g4 info mupdf          # what it is, and whether you have it
g4 install mupdf       # install it, with what it needs
g4 remove mupdf        # and remove it again
g4 upgrade             # everything up to date (Software Update)
```

Everything comes signed with G4 Linux's release key, and nothing is compiled on
the Mac.

## Programs

Everything is on the disc and in the Applications folder:

- **Browser**: G4 Linux's WebKit browser, with tabs and an ad and tracker blocker. Middle-click a
  link to open it in a new tab; downloads go to your Downloads folder.
- **Files**, **Terminal**, **Text**, **Pictures**, **Calculator**.
- **Claude**: G4 Linux's own Claude client. The first time, it asks for a
  Claude Console API key (console.anthropic.com, Settings ▸ API keys).
- **Music**: Audacious, in its classic skinned look. **VLC** plays videos and
  DVDs, with their menus.
- **Web video**: on a YouTube, Vimeo or Dailymotion page, **Watch in mpv** in
  the browser's toolbar plays the video in mpv, at a size the G4 plays smoothly.
  (The browser's menu has it for any page.) In Terminal: `g4-watch ADDRESS`.
- **Torrents**: qBittorrent. Its **Search** tab finds torrents once you add
  search plugins (Search plugins… ▸ Check for updates).
- **Chat**: WeeChat for IRC. **MuPDF** for PDFs.

## Wallpapers

**Wallpaper…** in the G4 menu shows them all. **Get More Wallpapers**
downloads Apple's Mac wallpapers, from 10.1 Puma to today, for your own use,
each fitted to your screen. Pictures you put in Pictures ▸ Wallpapers appear
there too.

## Disks and USB

USB drives and discs appear in Files by themselves: NTFS (Windows), HFS+
(older Macs), FAT and exFAT, and APFS (today's Macs, read-only).

## Help

Ask on the [Discussions](https://github.com/dwdavies1984/G4-Linux/discussions),
or report a problem in [Issues](https://github.com/dwdavies1984/G4-Linux/issues).
A hardware report for your model helps everyone.

## Helping

G4 Linux is tuned for each G4 Mac, model by model. **Help Improve G4 Linux**,
from the App Store, lets yours help:

- **Send a Report**: a few quick checks (sound, the keys, Wi-Fi, the trackpad,
  sleep), then a report of the Mac's hardware, drivers and error messages,
  without your name, files, passwords or network names.
- **A help session**: the G4 Linux team works on your Mac over the internet
  while you watch. The window shows whether they're connected, what they found
  and fixed, and every command they ran; a lifebuoy in the menu bar shows while
  it runs. Each command must carry the team's signature, which your Mac checks:
  not even G4 Linux's website can make it run anything. **Stop** ends it at
  once, and it ends by itself after four hours. It carries on if the Mac
  restarts, so the team can try a new kernel.
