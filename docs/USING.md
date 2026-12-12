# Using G4 Linux

A short guide to G4 Linux on a PowerBook G4 or iBook G4.

## Starting

- **From the disc:** put it in and hold **C** as the Mac chimes. Choose **Try
  it** to run G4 Linux from the disc (the Dock's first icon installs it), or
  **Install G4 Linux** for the installer straight away.
- **Installing** asks for a disk (erase one, or use free space beside Mac OS
  X), your name, login and password, the keyboard and the time zone. Nothing
  changes until you confirm. A disc from a newer release **upgrades** an
  installed G4 Linux instead, keeping everyone's files and settings.
- **After installing,** the Mac starts G4 Linux at its login window. To choose
  between G4 Linux and Mac OS X, hold **Option** as it chimes.
- **Safe graphics:** if the screen stays dark, start the disc again and choose
  **safe graphics**, which uses Open Firmware's own screen.

## The desktop

- **The menu bar.** The **G4 menu** has About This PowerBook (or iBook),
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

On the public disc, the AirPort Extreme's firmware arrives by itself the first
time the Mac is online by Ethernet or by a phone plugged in by USB with
tethering on (or choose **Get Wi-Fi Firmware…** in the Wi-Fi menu). USB Wi-Fi
sticks from Ralink, Atheros, Realtek and MediaTek work straight away.

## Software Update

Choose **Software Update…** in the G4 menu. It shows the newest release and
what's in it; **Update Now** asks for your password and installs only what
changed, ready-built for the G4 and signed with G4 Linux's release key. When a
new kernel arrives, it offers to restart. Between discs, updated packages
arrive the same way.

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
- **Files**, **Terminal**, **Text Editor**, **Pictures**, **Calculator**.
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
