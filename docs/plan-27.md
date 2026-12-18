# G4 Linux 27 Tasman: the plan

G4 Linux 27, the first release of 2027: a bigger release, built over a longer stretch and tested by more people before it ships.
It has two aims. Every G4 Mac (the laptops, the iMac G4 and eMac, every Power Mac G4, the Cube and the Mac mini) should work as well as the 12-inch
PowerBook does. And everything on screen, from login to shutdown, should be G4 Linux's
own.

Status: `planned`, `in progress`, `testing`, `done`.

## Its name and version

"G4 Linux 27 Tasman" (or just "G4 Linux 27") is the name everywhere people see it: About This Mac, the website, the disc and the film. Underneath, its version is **2027**, and later ones are 2027.1, 2027.2 and so on, shown as 27.1 and 27.2. Software Update on Macs running 2026.12.x compares versions with `sort -V`, where a bare "27" would sort below "2026.12.5"; "2027" sorts above it, so they're offered the new release without needing a newer Software Update first. In /etc/os-release: VERSION_ID="2027", VERSION="27", PRETTY_NAME="G4 Linux 27 Tasman", VERSION_CODENAME=tasman.

Versions from now on, as the Mac does them: one big release a year named for it (27, then 28), feature releases through the year (27.1, 27.2: underneath 2027.1, 2027.2) and small fixes through Software Update (27.1.1: 2027.1.1). Each year's release is named for a place in Aotearoa New Zealand: 27 is Tasman, and 28 (2028) will be Central, for Central Otago.

## 1. Every G4

| Work | Status | Notes |
|---|---|---|
| Sleep that works | in progress | **What we know so far.** On G4 laptops the kernel allows real sleep (the PMU's, which Mac OS X uses) only after the graphics driver says it can bring the chip back: PowerBooks are flagged PMAC_MB_MAY_SLEEP, and only the old framebuffer drivers (radeonfb's radeon_pm.c and aty128fb) call PMAC_FTR_DEVICE_CAN_WAKE to turn that into CAN_SLEEP. Today's drivers, nouveau and radeon's KMS, never do, so /sys/power/mem_sleep offers only s2idle (freeze), and that hung a 12-inch and a reader's PowerBook. **The work.** Teach radeon's KMS driver the Mac-specific chip restore radeonfb had (radeon_pm.c: M9/M10/M11 memory and clock re-init), then make it call DEVICE_CAN_WAKE. Do the same for nouveau on the NV34 (re-running the init tables from Open Firmware's copy of the video BIOS). Find hangs with pm_test levels (freezer, devices, platform), no_console_suspend on a text console, and netconsole over Ethernet. The lid sleeps again only on models where this is proven. |
| Rot watch | planned | A script run with each release: everything G4 Linux uses that Gentoo plans to remove, that has lost (or never had) PowerPC keywords, or that its makers have ended (Mesa Amber first). Each gets a decision: pin it in our overlay, replace it, or own it. |
| A log that survives a freeze | planned | pstore/ramoops where the hardware allows, and netconsole when Help is running. |
| Effects on the Radeons | in progress | Compositor sized to the card's video memory (-11, c7ec129 onward); needs a Radeon tester. The Mac mini's Radeon 9200 takes 150–800 ms a frame at 1920x1080 (it should take about 10), and the kernel logs radeon_cs_ioctl "relocation -4" (EINTR). Find the stall, then try r300 (Radeon 9600/9700: 15" and 17" PowerBooks, some iBooks). Turn the effects on by default where they're proven. |
| An effects tier without 3D | planned | Draw shadows, fades and rounded corners with XRender (2D, which every chip accelerates) where OpenGL is missing or slow. No cube or Genie there. |
| Trackpads | in progress | docs/models.md §2. The 2005 PowerBooks' and iBook's USB pads (appletouch): their keyboard known as built in, so typing pauses the pad as Mac OS X's "Ignore accidental trackpad input" did (libinput quirks, validated). Mike's jitter (12" 1.5 GHz): since 2014 every sensor's noise counts towards the position; a kernel patch to test with him (kernel/patches/to-test/0012), and the threshold tried live. The ADB pads (every earlier G4): System Settings' Tap to click sets them through pbbuttonsd, and taps are ignored while typing (NoTapTyping), to confirm on the 12-inch; the 15/17-inch keyboard light gets i2c-dev where Open Firmware has an LMU. |
| Fans and temperatures | in progress | docs/models.md §3. Mac OS X left the fan chip as Open Firmware set it (fans from about 60°C on a 15"); the driver starts them at 50°C. g4-thermal: 5 degrees later on the 15- and 17-inch aluminium models, the 12-inch and iBook as they are. g4-report --facts reads Apple's own settings from the chip on a tester's Mac to settle the rest. |
| Mac mini DVI | in progress | docs/models.md §4. Safe graphics works today. A Graphics menu entry forcing the DVI port's digital output (video=DVI-I-1:D radeon.tv=0), and a kernel patch to test keeping Open Firmware's TMDS PLL setting where radeon writes a PC card's (to-test/0011). Needs a mini with a digital screen in a Help session. |
| The disc's size, and reading it | done | About 470 MB after the moves to the App Store; forge/iso.sh refuses a disc over 700 MiB (1b4ed37). A CD avoids the Combo drive's DVD-R trouble. 2026.12.5's disc is 768 MB, too big for a CD, and a 12-inch's Combo drive couldn't read parts of a burned DVD-R (I/O errors in /var/db/repos/gentoo; the installer stopped at "101%"). Leave Gentoo's package tree off the disc (tens of thousands of small files; Software Update fetches it anyway) to get back under a CD's 737 MB, which these drives read best. The installer retries a bad read and names the file, and shows a true percentage (it counts the system's size itself). Suggest a USB stick or a slow burn on the website. |
| Graphics start-up menu | planned | One kernel argument, `g4linux.graphics=`, read by g4-graphics and g4-session. Values: `safe` (Open Firmware's screen, no driver), `basic` (the driver, but X unaccelerated), `noeffects` (accelerated, no compositor), `2d` (the XRender effects), `soft` (software OpenGL, to compare), plus `agp=` and DRI2/DRI3 for testing. GRUB gets a "Graphics" submenu with these on installed Macs (/etc/grub.d/41_g4linux) and on the CD, and Help sessions can choose one for the next start. |
| Check the disc before it ships | done | Every release: unsquashfs unpacks the whole root.sfs (it understands xz's PowerPC filter; the build VM's kernel doesn't, CONFIG_XZ_DEC_POWERPC unset, so mounting it there gives false "I/O errors"), and the checksum inside the ISO is compared. On 2026.12.5 a mounted test wrongly said the image was damaged; unsquashfs proved it good. |
| Quieter live CD | planned | No "/dev/sr0: can't open blockdev" lines while the drive spins up. |
| A kernel for every G4 | testing | Two kernels from the same settings: one for every G4 with one processor (the laptops, iMac G4, eMac, Cube, Mac mini and single towers), and one for the dual Power Mac G4s and the Xserve (kernel/config/smp/, `bin/forge kernel --flavour smp`). Measured in the emulated G4 by instructions run, the dual kernel would cost a one-processor Mac 0.6% on a system call, 4 to 11% on files, pipes, page faults and new processes, 3.8% on start-up and 1.8% on a compile, before the extra `sync` instructions a real G4 waits on; so each Mac gets its own. g4-install picks by the processors Open Firmware lists, and Software Update keeps it (installer/g4-kernel-flavour). The desktops' own hardware as modules (kernel/config/35-desktops.config): Promise, Acard, Silicon Image and Marvell ATA and SATA cards, Adaptec and LSI SCSI cards, VIA USB 2.0 cards, Intel gigabit cards, the PCI Graphics G4's CMD646 and BMAC, the Mirrored Drive Doors' fan controller (therm_windtunnel), the 7400's temperature (TAU). The disc carries both kernels (11 MB more). In QEMU, both processors of the dual kernel came up and started the system. Needs a dual Power Mac tester. |
| Starting on Boot ROM 4.8.7f1 | testing | docs/models.md §6. GRUB keeps its heap above 1.5 MiB on Macs (a 2004 iBook G4 14" stopped at "Invalid memory access" in Open Firmware). In QEMU the heap moves as intended and Linux starts. Needs the iBook (axizhe's) or another 4.8.7f1 Mac. |

## 2. All ours, from login to shutdown: the Minerale desktop

**Minerale** is the name of G4 Linux's own look and feel as a whole, as Aqua was the Mac's: Aqua's water become *acqua minerale*, sparkling. It covers the window manager (g4-wm), the compositor, the menu bar and Dock (g4-shell), the login (g4-dm and g4-login), the lock screen, notifications and password prompts. The programs keep their plain names; "Minerale" is what people see: About This Mac and System Information ("Desktop: Minerale"), fastfetch's Desktop line, the website and the film. "G4 Linux 27 Tasman, with the Minerale desktop."


| Work | Status | Notes |
|---|---|---|
| **g4-wm**, G4 Linux's window manager | done, testing on hardware | Committed through 35674fa/9ba053a: parked windows, _G4_MOVE_TO, screen-size changes, Force Quit from the menu bar; 68 tests. v1 in apps/wm: 42 automated tests pass (native and PowerPC); integrated with g4-session, the compositor (_G4_FRAME) and desktop-4. Next: weeks on real G4s. | Replaces Window Maker. Frames are drawn with cairo (works with or without the compositor). Traffic lights show their symbols on hover. Zoom fits the content. Double-clicking the title bar minimises. Sheets come out of the title bar. Cmd+` cycles a program's windows. Minimised windows go to the Dock. Workspaces, EWMH/ICCCM, struts for the menu bar and Dock, full screen, dialogs. The compositor learns each window's shape from it instead of guessing. Window Maker leaves G4 Linux in 27, and 27 doesn't ship until g4-wm is solid. On the 12-inch since 15 December, with the compositor fixed for it (the Genie both ways, no flashes coming back from the Dock or opening). |
| Lock screen | testing | Replaces xscreensaver: the user's picture over a blurred wallpaper, with the password asked as on the Mac. On the 12-inch PowerBook since 15 December: locks and unlocks. |
| Password prompts | testing | Replaces polkit-gnome: a sheet over the window that asked, in the Mac's words. On the 12-inch since 15 December: works. |
| Notifications | testing | Replaces dunst: banners at the top right, and a list of the day's notifications from the menu bar. On the 12-inch since 15 December: banners and the list work. |
| Login | testing | g4-dm, G4 Linux's own display manager, in place of WDM: starts X, runs g4-login (already ours), checks the password with PAM (faillock kept here), opens the session through elogind, and starts afresh at logout. WDM was the last user of Window Maker's WINGs library, so with it Window Maker leaves the system entirely. On the 12-inch since 15 December, through Gentoo's display-manager service (DISPLAYMANAGER=g4-dm): logging in works; WDM and Window Maker uninstalled there. |
| System Settings | done | Built (apps/settings), with g4-settingsd serving XSETTINGS; on the 12-inch since 18 December. One window for Displays (an external screen and mirroring), Sound, Keyboard & Trackpad, Desktop & Dock, Energy Saver, Wi-Fi, Users and Software Update. |
| Calculator | done | apps/calculator. G4 Linux's own. |
| Screensavers that show off the chip | done | Aurora is the default; Tasman removed. G4 Linux's own, written for GL 1.x on a GeForce FX or Radeon, each its own program plugged into g4-lock: **Aurora** (glowing ribbons and particles, our answer to Flurry), **Southern Cross** (a flight through the stars), **Glass G4** (the rainbow G4 in glass, light bending through it), **Photos** (pan-and-zoom slideshow), **Cube** (the live workspaces on the see-through cube). Gentler versions on battery or without good 3D, as Energy Saver says. Maybe the original Flurry too, open source, credited to Calum Robinson. Done on 15 December: Aurora, Southern Cross, Glass G4 and Photos in apps/savers (package g4linux/savers, in desktop-4; Tasman, the sea, was tried on the 12-inch and dropped), OpenGL 1.3 with no shaders, at most 30 frames a second in step with the screen, drawing less by themselves if they can't keep up, and a gentle cairo version where there's no 3D or only a software one. Tried on a PC (scripts/tests/savers.sh: a stand-in for g4-lock hands each a window, shrinks it and stops it) and as PowerPC programs, big-endian: the same picture to the pixel. On 17 December, on the 12-inch's GeForce FX under a cover as g4-lock runs them, all three 3D savers hold their full level at 30 frames a second (a whole frame 2–6 ms of the 33): no clears, the first layer opaque, one texture where possible, no depth buffer for Glass G4 (2,500 vertices, from 27,000). Aurora is the lock screen's default; drift runs where there's no 3D. Photos reads gently: a cache of screen-sized copies, JPEGs at libjpeg's own scale, an idle-priority thread (the whole Mac 24% busy on average, 98% at peak, became 10% and at most 23% once cached). Cube not started. |
| Mac-style icons built in; the Mac Look add-on goes | done | The user's decision: WhiteSur (Vince Liu's GPL-3 icon theme, today fetched by the Mac Look) becomes part of the system, as its own package (WhiteSur at /usr/share/icons/WhiteSur, the G4 theme inheriting it, the Dock's 128-pixel pictures made at build time), credited with its licence. The Mac Look package leaves: out of the App Store, and a blocker in desktop-4 removes it at Software Update, its own pkg_prerm taking away Apple's fonts and wallpapers it fetched. Use a different theme name from the Mac Look's G4-MacLook, so its removal can't take the new icons with it. Tahoe leaves default_wallpaper's list. |
| Tasman wallpapers | done | Nine Commons photographs chosen by Dylan (CREDITS.md); default Aoraki at sunset (e86dc41). The user's call: every wallpaper is on the disc, and they're all Tasman's, plus the G4 processor (AltiVec). Silk, Dunes, Iris, Southern Alps, Southern Lights and the PowerBook render have gone, and so has Get More Wallpapers (Apple's, downloaded). Still to do: a few stunning photographs of the Tasman (Abel Tasman's beaches, Golden Bay, the Tasman Glacier, Aoraki, the Tasman Sea at sunset) under a licence that lets G4 Linux pass them on (CC0, Unsplash or Pexels), credited in the wallpaper chooser, at 1024x768 and 1680x1260; and AltiVec at 1680x1260. |
| Archive Utility | done | apps/archive. Opens and makes .zip, .tar, .sit (StuffIt, for old Mac files) and .dmg where possible; replaces xarchiver. |

## 2a. The direction: the modern Mac (10.15), not Leopard (the user's call, 17 December)

Dylan wants G4 Linux 27 to look and work like macOS 10.15, "a nice version of OS X", modern and useful, rather than a Leopard clone, as far as a G4 can manage today. The guide is 512 Pixels' 10.15 screenshot library, downloaded to out/reference/catalina/ (294 screens, light and dark; kept out of git). Our own artwork and words throughout, never Apple's.

**The look (Minerale, in the modern layout)**
- Title bars unified with toolbars, flat and light grey.
- Translucent sidebars (the frosted glass we already draw).
- Large, soft window shadows.
- Light and Dark appearance, plus Auto, with an accent colour (the Mac's eight).
- Inter for San Francisco.
- WhiteSur's flat icons.
- The Dock: the modern Mac's is our Modern style. Classic stays as Dylan's choice.

**The shell**

| macOS 10.15 | G4 Linux 27 |
|---|---|
| Notification Center with Today widgets | Our notifications get a Today view: date, calendar, weather, stocks, world clock, Night Shift and Do Not Disturb. Replaces the Dashboard idea. |
| Mission Control with the Spaces bar | All Windows plus a bar of workspaces along the top, with thumbnails and + to add one. |
| Launchpad | A full-screen grid of programs, with folders and pages. |
| Spotlight (the bar) | Search: done |
| Command-Tab switcher, Force Quit window, Fast User Switching | Command-Tab and Force Quit done in g4-wm; Fast User Switching not in Tasman |
| Split View, full-screen apps | Snapping in g4-wm: done |
| Screenshot toolbar with screen recording | Done, with the microphone (Dylan's ask) |

**The menu bar, to redo as the modern Mac's** (Dylan, 17 December): the battery shows its icon only, with "Show Percentage" an option, off by default, and the processor's load and temperature reading becomes an option, off by default, since both widen the bar and break its layout. Both are kept in System Settings (Battery, and Dock & Menu Bar).

**Games and full screen** (Dylan, 17 December; low priority): a game going full screen (SDL's mode switch, Chromium B.S.U. to 800x600) left the desktop broken until the screen was set back to 1024x768. To do:
- the desktop (g4-shell, g4-wm, the compositor) follows screen-size changes and restores itself;
- games that ask to change mode get the desktop's size instead (SDL's fullscreen-desktop, via SDL_VIDEO_X11_XRANDR=0 or our own default);
- the compositor stands aside for windows that set _NET_WM_BYPASS_COMPOSITOR, as SDL games do, not only full-screen ones. Windowed, the game ran at ~20 fps with the processor 71% idle: the extra full-screen pass per frame is what the GeForce FX can't spare.

**Apps that make sense on a G4**

| macOS 10.15 | G4 Linux 27 |
|---|---|
| Finder (Gallery view, tags, tabs) | Files: add Gallery, tags and tabs |
| Music, Podcasts | Music, with a Podcasts section (RSS) |
| TV, QuickTime | A Videos library and a simple player over mpv |
| Preview | Pictures, plus PDF (MuPDF) and Markup |
| TextEdit | Text |
| Notes, Reminders, Stickies, Voice Memos | New, local first |
| Calendar, Contacts | New, local plus CalDAV/CardDAV |
| Mail | Done |
| Books | An EPUB reader (light) |
| Photos | Light albums over Pictures |
| Calculator, Activity Monitor, Disk Utility | Done |
| Chess, Dictionary, Font Book, Console | Dictionary, Font Book and Console done; Chess not in Tasman |
| Keychain Access | Passwords, on G4 Linux's own login keychain (OpenSSL and SQLite, no libsecret): done |
| System Preferences | System Settings: done |

**Left out (no G4 can do them, or they need Apple's services):** Maps, News, Stocks as an app, FaceTime, Photo Booth, Siri, Find My, Screen Time, Sidecar, Touch ID, Automator, Time Machine and Front Row.

## 2b. Everything Leopard had (the user's call: all of it but Front Row and Time Machine)

| Work | Status | Notes |
|---|---|---|
| Screenshots | done | In g4-shell (capture.h), with recording and the microphone. Cmd+Shift+3 (the screen), Cmd+Shift+4 (a region, or Space for a window), Cmd+Shift+5 (options); a camera sound, files on the Desktop named by date, a floating thumbnail. In g4-shell. |
| Spotlight | done | Search (search.h), with Dictionary definitions. Cmd+Space: programs, files (names, searched as you type, no nightly indexer), settings panes, quick sums and conversions, the web. In g4-shell. |
| Stacks in the Dock | done | stacks.h. Downloads and Documents (and any folder dropped on the Dock) fanning out or as a grid, as Leopard's. In g4-shell. |
| Disk Utility | done | apps/diskutil. Erase and format (FAT32, exFAT, HFS+, ext4), partition, check, eject; burn an ISO to CD or DVD at a chosen (slow) speed; make a USB start-up stick from an ISO. Through udisks and a narrow helper. |
| Activity Monitor | done | apps/activity. Every process: CPU, memory, energy, disk and network; Force Quit; graphs. |
| Calculator | done | apps/calculator. Basic, scientific and programmer, with a paper tape. |
| Archive Utility | planned | Open and make .zip, .tar(.gz/.xz/.bz2), .7z, .sit and .sitx (old Mac files), .dmg where possible. |
| Mail | done | apps/mail; WebKit only for HTML messages (ca6f7ec); passwords in the keychain. IMAP and SMTP (TLS), a light G4 Linux client: three panes, threads, search, attachments opened in our apps. |
| Calendar and Contacts | done | apps/calendar, apps/contacts, apps/dav. Local, with CalDAV and CardDAV (iCloud, Fastmail, Google): month, week and day; people with pictures. |
| Dashboard and Stickies | done | Today panel (apps/today) in place of Dashboard; apps/stickies. Widgets over a dimmed desktop on a key (clock, weather, calculator, dictionary, unit converter), and Stickies notes. |
| Printing and Bluetooth | in progress | Dylan (18 December): essential for a real OS, so both are in Tasman. Printing: CUPS with driverless printing (IPP Everywhere, AirPrint), rendering through MuPDF, a Printers & Scanners pane, File > Print in our apps. Bluetooth: BlueZ with bluez-alsa (ALSA, no sound server), a Bluetooth pane and menu-bar item, mice, keyboards and headphones. |

## 3. Polish what 2026.12.5 brought

| Work | Status | Notes |
|---|---|---|
| All Windows | planned | Titles under each window, a better grid, smoother motion. |
| Files | planned | Test Empty Trash, Put Back and the automatic opening of USB drives on real hardware; remove the pause on very big folders; Covers at 30 fps. |
| Music | planned | Test CD import with a real CD; playlists; iPod sync (the classic iPods G4s were made for). |
| Text | planned | Printing, spelling, dropping a file on the window. |
| Pictures | planned | WebP; PDFs (taking MuPDF's place as the viewer). |
| Browser | in progress | JavaScript 5-13% faster (e38fb88); PGO under way; Cloudflare needs WebAssembly, which needs a JIT. Cloudflare's "checking your browser" page (Mike); JavaScript speed without a JIT. |

## 3a. One stack, minimal libraries (Dylan's rule, 17 December)

"We minimise bringing in new libraries unless genuinely needed on a wider front: we are aiming for a unified, fast desktop." One toolkit (GTK 3 with GLib, cairo, Pango); shared engines used by several parts (SQLite, libarchive, MuPDF, libmpv, GStreamer, OpenSSL/libcurl; WebKitGTK only for the Browser and Mail's HTML). A program that brings its own stack is replaced: VLC and qBittorrent brought Qt 6, and both are gone. Every new dependency names the other parts that use it, or it doesn't come in. The disc should fit a CD-R again.


**Release checklist additions (18 December):** the website's store.conf (site/public/store.conf) gets the Dictionary Words entry (g4linux/dictionary-data) and Transmission's, and the package repo carries both, before Tasman ships without them on the disc.

**Where Tasman stands (18 December):** the desktop and about thirty apps of G4 Linux's own are built and committed, every effect runs at or near 30 fps on the 12-inch, and the disc is about 470 MB. Left: tests with Dylan at the PowerBook (keychain and login, lock screen, sleep, the vblank kernel), the full disc built and installed (emulated, then real), the update from 2026.12.5, other G4s through testers, the platform items above, and the launch (website, notes, film).

**How people get Tasman (Dylan, 18 December):** a fresh install from the CD only. There is no in-place update from 2026.12.x and no keep-my-files installer path; from Tasman on, every release, major ones included (28 Central and after), arrives through Software Update, so the update system must handle a major version's changes (sets, blockers, migrations) in place. Tasman's release notes say so: this is the last clean install. G4 Linux's own code is GPL-2.0-or-later (kernel patches GPL-2.0-only).

## 4. The performance pass: a release gate (the user's call, 17 December)

Before Tasman is released, once everything is built and working, every app and every part of the desktop gets measured and trimmed. A fast desktop is the sum of every small program, applet and daemon that runs, so the whole set is checked. This runs on the 12" PowerBook (1 GHz, 1.25 GB): the slowest common G4, so others only do better. A Mac mini with a Radeon 9200 is checked too, for the graphics.

**What is measured, for each program**
- **Start-up time:** from launch to its first window fully drawn, both cold (first run after boot) and warm.
- **Memory:** PSS from /proc/PID/smaps_rollup (shared libraries split fairly), after start and after ten minutes of use.
- **Processor when idle:** the % over 5 minutes with nothing happening, and wake-ups a second (/proc/PID/schedstat). The aim is truly asleep: no polling timers and no redraws that nobody sees.
- **Processor in use:** the typical action of each (opening a 1,000-file folder, scrolling a 5,000-song library, a 70/30 snap drag) against frames per second or time taken.

**Targets on the 1 GHz PowerBook**

| | Start (warm / cold) | Memory (PSS) | Idle processor |
|---|---|---|---|
| Small apps (Calculator, Stickies, Notes, Archive Utility…) | ≤ 1 s / 2 s | ≤ 20 MB | 0.0%, under 1 wake-up a second |
| Big apps (Files, Music, Mail, Calendar, Settings) | ≤ 2 s / 4 s | ≤ 45 MB | 0.0% |
| Always running (g4-wm, g4-shell, compositor, g4-settingsd, the files and calendar daemons, the lock, notifications, polkit agent) | – | ≤ 15 MB each; shell ≤ 50 MB | together under 1% |
| The whole desktop after login, nothing open | login to usable ≤ 10 s | ≤ 200 MB used in all (2026.12.5's measured 168 MB) | under 1% |

**Frame rates (the user's call: "the Dock is not butter yet")**

Every moving thing holds a steady rate on the 12" PowerBook's GeForce FX Go5200 and on the Mac mini's Radeon 9200: steady, with no dropped frames during the motion, not just a good average. Measured with the compositor's own frame timing (its --debug output) and a frame-time graph per effect.

| Effect | Target |
|---|---|
| Dock magnification as the pointer moves along it, and its bounce | 30 fps, every frame |
| Genie minimise and restore, windows opening and closing | 30 fps |
| All Windows (Exposé) in and out, the workspace slide | 30 fps |
| Snap preview and 70/30 drags, window moves | follows the pointer, 30 fps |
| Menus, Stacks fan and grid, notifications sliding, Search appearing | 30 fps |
| Scrolling in Files, Music and Text | 30 fps |
| Screensavers | 30 fps from the first second |

The screensaver work's findings set the rules: no needless clears, an opaque first layer, one texture unit where possible, nothing redrawn that didn't change, and work cut by measuring, not by guessing.

**How**
- One script, scripts/perf/measure.sh, runs everything on the PowerBook and writes a table to docs/perf-27.md, so later releases are compared with this one.
- Each program over its target gets fixed, or the reason why not is written down.
- Usual fixes: libraries loaded lazily, fewer fonts and icon sizes, timers only while visible, and caches with limits.

## How it's tested

- Testers get each part early, on their own Macs, through Help sessions and test builds, so it's had weeks of use, not days, before anyone else sees it. 2026.12.5 stays the release on Software Update meanwhile.
- Help sessions on every model that connects. The Mac mini, Mike's PowerBook and the 12-inch are the first three.
- 27 ships only when it's solid: g4-wm with every program people use (dialogs, menus, full-screen games and video, old Java and Tk programs), sleep, and the Radeons, each used for a while on more than one model. No date until then.
