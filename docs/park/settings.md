# System Settings (g4-settings): parked 2026-12-17, updated after the coordinator's go-again

Since parking: committed as 32da02e; five integration patches applied by the coordinator
(cdc95cd). The g4-shell part is now made directly in shell/g4-shell.c (uncommitted, my parts
only; diff in out/settings/integration/g4-shell.patch): the G4 menu's "System Settings…",
`--open wifi|dock|clock`, and the 24-hour clock with the zone re-read. g4-shell builds
warning-free natively and for PowerPC (`overlay/.shchk/settings/shellb.sh`). Not yet run on a
screen (the shell builder's own new parts are also unrun).


Nothing committed. The tree builds warning-free: `make` natively (x86-64, forge VM) and for
PowerPC in the build root (`overlay/.shchk/settings/build.sh`: 0 warnings; the helper links
libc only). Every test process I started is stopped; the VM's test polkit files are removed
(`out/settings/vm/cleanup.sh`). The VM keeps three packages I installed for the tests:
libxkbfile-dev, xinput, x11-utils.

## Done and verified

**The app**, `apps/settings/` (C, GTK 3, plain Makefile with PREFIX/DESTDIR/LIBEXECDIR):

- Window after Mac OS X 10.15: a toolbar with back/forward, Show All, the pane's name and
  search; Show All is a grid (an account band, then personal and computer bands); panes open
  in place; the window takes each pane's height and stays inside the screen's work area.
  Panes are forms with right-aligned "Name:" captions, checkboxes and sunken group boxes.
  Our own icons (symbol tiles) and words. Command-[ / ] / L / F / W / Q.
- Panes: Desktop & Dock (wallpaper; Dock size, magnification, **Style Classic/Modern** and
  **Glass Light…Dark** in `~/.config/g4linux/dock-style`, restarting the Dock (SIGTERM to
  this account's g4-shell) on release, or once arrow keys rest; effects), Displays (XRandR
  size and refresh with a 15-second Keep/Go Back, drag-to-arrange with snapping, mirroring,
  brightness via elogind with helper fallback, night tint via CRTC gamma with schedule),
  Sound (ALSA output card via `~/.asoundrc`, volume/mute with volume.h's top, alert volume),
  Keyboard & Trackpad (XKB repeat, layout as setxkbmap does, libinput props via XI2),
  Energy Saver (pkexec g4-power --set; display sleep; require password), Lock Screen (live
  saver preview in a child X window, nice 19, own process group), Users & Login (picture,
  name, password via passwd in a pty, autologin), Wi-Fi (opens g4-shell's window), Date &
  Time (zone, network time, set by hand, 24-hour clock), Software Update.
- `g4-settingsd` (Xlib+GLib): applies input/screens/night tint/bell/sound output at login and
  keeps them applied (XI2 hierarchy, RandR, inotify on the config dir and /dev/snd).
- `g4-settings-helper` (libc only, via pkexec), `org.g4linux.settings.policy` (one action per
  task, `exec.argv1`), `g4-settings.desktop` (Icon=g4-settings).

**Tests (forge VM; all passing at the end):**

- `scripts/tests/settings-helper.sh`: 71/71 through real pkexec + polkit (each argv1 maps to
  its own action; unknown ones fall to pkexec's admin action and are refused; hostile
  arguments refused).
- `scripts/tests/settings-checks.sh`: every pane driven under g4-wm in Xvfb, files checked
  (desktop 12, effects 8, keyboard 8, energy 6, lock 13, users 6, password 4, datetime 7,
  wifi/update 4, Show All/back/forward/search 9). Real g4-power used for Energy Saver.
- `scripts/tests/settings-displays.sh start|checks|lower`: two real RandR outputs on Xorg's
  dummy driver: 18/18 (resize+Keep, unanswered revert, drag, mirror on/off, brightness via
  helper, night tint gamma incl. schedule).
- `scripts/tests/settings-daemon.sh`: 18/18 (--once, only-what's-set, watch, a new input
  device, sound output following a card, a screen plugged in gets its saved place, tint).
- g4-lock's own parser reads the lock file the panes write as intended.
- PowerPC: `bin/forge br /var/db/repos/g4linux/.shchk/settings/build.sh`: 0 warnings.
- Package: `overlay/g4linux/settings/settings-1.ebuild` + metadata.xml + Manifest (packed by
  `overlay/.shchk/settings/pack.sh`); `ebuild ... install` in the build root installs the five
  files, no QA notices. `forge/overlay.sh` has the pack line.

## In progress (not finished)

- `scripts/tests/settings-gallery.sh` is written but has not been run: it would make the
  numbered screenshots (01-show-all … 14-software-update, 05b keep question, 11 password).
  Current screenshots: `out/settings/cat-*.png` (each pane, new look) and `check-*.png`.

## Next steps, exactly

1. In the VM: `scripts/tests/settings-app.sh build && … root && … polkit-on`,
   `scripts/tests/settings-displays.sh start`, then `scripts/tests/settings-gallery.sh`;
   afterwards `out/settings/vm/cleanup.sh`.
2. Re-pack if `apps/settings` changes: `bin/forge run overlay/.shchk/settings/pack.sh`.
3. Not verifiable in the VM: real ALSA cards (the Sound pane's card list and mixer), libinput
   tapping on real hardware, elogind SetBrightness on a real backlight, real VGA hotplug.
   Check those on the PowerBook when Dylan says so.
4. Possible later polish: Catalina-style tabs inside panes (Displays: Display/Arrangement/
   Night Tint; Date & Time: Date & Time/Time Zone/Clock).

## Integration still needed (patches in out/settings/integration/, not applied)

All six apply cleanly to today's files (`patch -p1 --dry-run`); patched g4-shell and g4-login
build warning-free natively and for PowerPC (`overlay/.shchk/settings/shell.sh`).

- `g4-shell.patch`: G4 menu "System Settings…" (also on the live disc); `_G4_OPEN` messages
  `wifi` (Wi-Fi window), `dock` (re-read dock-size and relayout), `clock` (re-read
  `~/.config/g4linux/clock` 24-hour=, and the zone from /etc/timezone, since GLib caches the
  local zone); clock format `%H:%M` when 24-hour. Dock style/shade need nothing: g4-shell
  reads dock-style at start and System Settings restarts it. Optional: point "Dock
  Preferences…" at `g4-settings desktop` and remove g4-shell's own Dock window.
- `g4-session.patch`: start `/usr/libexec/g4-settingsd &` before g4-shell; kill it and
  `pkill -u $(id -u) -x g4-settingsd` at the end.
- `desktop-4.ebuild.patch`: RDEPEND `g4linux/settings` (+ comment).
- `dock.conf.patch`: `[System Settings]` Icon=settings, Exec=g4-settings, Match=g4-settings.
- `menu.conf.patch`: `[System]` `System Settings=g4-settings`.
- `g4-login.c.patch`: draw `/var/lib/g4linux/pictures/LOGIN.png` (root-owned, ≤1 MB) in the
  login circle, the copy the helper writes.

## Security notes on the helper

Runs only as root via pkexec; reads PKEXEC_UID first, then clearenv() and umask 022. Exact
argument counts per action; strict validation (zone charset + realpath inside zoneinfo + TZif
magic; dates 2020–2100 and refused while chronyd runs; UTF-8 name, no `:,=\` or controls;
backlight name charset and ≤ max; layouts from g4-setup's list only). Picture, name and
autologin act only on the calling account (uid 1000–59999, valid login). Picture from stdin:
≤1 MB, whole PNG chunk walk, IHDR first and ≤1024², IEND last. Writes: temp file with
O_EXCL|O_NOFOLLOW in the same root-owned, non-writable directory, fchown/fchmod/fsync, rename;
/etc/localtime replaced via symlink+rename. Execs with fixed absolute paths and argv (usermod
with `--` before the login), clean env. Policy: brightness and own picture "yes" for the
active session; own name auth_self_keep; zone, network time, set time, autologin, login
keyboard auth_admin_keep.

## For the PowerBook (Dylan's list; nothing here has run on G4 hardware yet)

Install g4linux/settings (and the applied session, dock, menu, login patches, and today's
g4-shell). Then:

1. **Sound (12-inch: snd-powermac, TAS3004).** Sound pane: the built-in card listed and chosen.
   Output volume: the slider follows the volume keys while open; its top matches the menu bar's
   (+12 dB); Mute toggles and the menu bar icon follows. Alert volume: the note should say the
   alert plays through the speakers (a `Beep` control: `amixer scontrols`); moving the slider
   should beep at that level (`amixer sget Beep` changes). If silent, send `amixer scontrols`.
   With a USB headset: it appears; choosing it writes `~/.asoundrc` (card id); `aplay
   /usr/share/g4linux/sounds/welcome.wav` plays through it; unplugging removes `~/.asoundrc`
   within about 2 s (sound back to the speakers); plugging in again brings it back.
2. **Trackpad and keyboard.** `xinput list` for the trackpad's name. Keyboard & Trackpad's note
   should name it ("Trackpad: ...") if libinput can tap it; an ADB trackpad shows the "taps by
   itself" note instead. Tap to click on/off (`xinput list-props NAME | grep Tapping`) and try
   tapping; Tracking speed changes the pointer's speed (Accel Speed); Natural scrolling flips
   two-finger scrolling. New Zealand layout: right Option+a gives ā. Key repeat sliders. Log
   out and in: all kept (g4-settingsd). "Use at the Login Screen Too…" asks for the password
   and rewrites /etc/X11/xorg.conf.d/00-keyboard.conf.
3. **Brightness.** Displays shows Brightness for the built-in screen; dragging changes it
   with no password (elogind SetBrightness; else the helper, also no password for the person
   at the Mac). `cat /sys/class/backlight/*/brightness` follows; the brightness keys move the
   slider within a second.
4. **VGA (mini-VGA/DVI adapter).** Plug in a monitor: within a second or so it should come on
   to the right of the built-in (g4-settingsd), named from its EDID in Displays; if the port
   has no hot-plug detection, Detect Displays finds it. Change its resolution: Keep, and once
   leave it 15 s to go back. Drag it below or left; Mirror on and off (NV34's size limit and a
   common size). Unplug: the desktop shrinks back to 1024 x 768, no windows left off-screen.
   Log out and in with it connected: the arrangement comes back. Night tint on, then change a
   resolution: the tint stays.
5. **Also worth a look:** time to open System Settings and each pane on a G4; Energy Saver
   modes (no password); the drift preview's processor use; your picture at the lock screen and
   login window; Change Password with a weak one (passwdqc's message) and a good one; time zone
   change updates the menu bar clock at once; 24-hour clock in the menu bar; network time
   off/on; G4 menu "System Settings…"; Wi-Fi pane opens the menu bar's Wi-Fi window; Dock size
   changes live; Dock Style and Glass restart the Dock once.
