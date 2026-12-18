# Parked 2026-12-17 ~11:35: lock fail-safe, App Store, Software Update

Nothing committed. The tree builds (x86 and PowerPC, no warnings). No processes of
mine are left running in the VM.

## 1. Lock fail-safe: done, waiting on the PowerBook test (needs Dylan's go-ahead)

**Why the desktop showed:** the cover was mapped, on top, override-redirect, 24-bit,
with `_NET_WM_BYPASS_COMPOSITOR=1`. g4-compositor never reads that property. It relied
on its own full-screen bypass, and the -3 build drew neither the cover nor the UI. The
old UI was invisible too. The UI itself was not at fault: run unlocked on the Mac, the
new g4-lock-ui is ready in 1.3 s and answers ping.

**Fix (apps/lock/locker.c, Makefile +xcomposite, lock-1.ebuild +libXcomposite):**
- When a compositor owns `_NET_WM_CM_S0`, the locker holds the Composite overlay window
  and puts an opaque black cover inside it (`Lock Screen (over the compositor)`). X draws
  that window straight to the screen, above anything the compositor draws or fails to
  draw. g4-lock-ui and the screen saver now draw in that window (`host()`).
- The top-level cover is then 32-bit opaque black, so a compositor never steps aside for
  it. 494b50d relies on this: it stops drawing while a mapped 32-bit g4-lock cover is up.
- Both covers go up black the moment the screen locks (the 1.5 s `map_by` wait is gone).
  The plain cover's colour is black (was navy).
- If anything unmaps the overlay window, the locker maps it again at once; it also checks
  every second that its cover is still on top there. If the cover is destroyed, the
  locker makes it again and restarts the UI and saver in it. If a compositor starts while
  the screen is locked, the locker moves the UI into the overlay. It releases the overlay
  on unlock.
- The UI's restart and ping logic is unchanged (it already restarted a UI that crashed or
  stopped answering).

**Tests (VM):**
- New `overlay/.shchk/lock/vm/failsafe.sh [COMMIT]`: 24/0 with 73806bd. Covers locking
  with and without the compositor; the UI killed (black at once) and stopped (never the
  desktop); the compositor frozen, then its overlay unmapped; a full-screen window the
  compositor had stepped aside for.
- New `overlay/.shchk/lock/vm/mac-rehearsal.sh [COMMIT]`: 16/0 with 494b50d. It rehearses
  the PowerBook steps below exactly.
- Existing suites: the look suite 9/0, extra (no FAIL), security 34/0, empty-password (no FAIL).
- `scripts/tests/compositor-lock.sh` (the effects builder's gate) passes with 73806bd.
  Note: it builds g4-lock from the working tree, so from now on it also tests this
  fail-safe.

Pictures: `out/login/failsafe-*.png`, `out/login/mac-rehearsal-*.png`.

**Staged on the PowerBook (no lock done):** `/var/tmp/g4-lock-test/{g4-lock,g4-lock-ui,g4-lock-auth}`,
root-owned, mode 755. This is the PowerPC test build (`overlay/.shchk/lock/mactest-build.sh`:
the helpers are in that folder, the savers are the installed ones).
SHA-256 prefixes: g4-lock 972c7386, g4-lock-ui 75cff34a, g4-lock-auth 0eee9a6a.
Help session G4-BXC3-87AX. The Mac was unlocked, running /usr/bin/g4-lock --session
(pid 1695) and g4-compositor --debug.

### PowerBook steps (each lock needs Dylan's password once)
The test build runs as `--now` in place of the session's locker. Do not use SIGTERM:
it makes `--session` exit 0, which ends g4-session's restart loop. Use SIGKILL: the
selection is freed, and g4-session starts the installed locker again 2 s later. That
locker waits for the test build to finish, then takes over.
1. **Lock** (go-ahead first):
   `node scripts/g4-remote.mjs run "/var/tmp/gpu/asuser.sh 'pkill -KILL -u dylan -x g4-lock; setsid /var/tmp/g4-lock-test/g4-lock --now > /tmp/g4-lock-test.log 2>&1 < /dev/null & sleep 1; scrot -o /tmp/lock-1s.png; sleep 2; scrot -o /tmp/lock-3s.png; g4-lock --status'"`
   Expect `locked`.
2. **Look:** `get /tmp/lock-1s.png` and `/tmp/lock-3s.png`. Expect the modern lock
   screen (frosted wallpaper, his picture, name, Enter Password) or plain black; never
   the desktop. In `/tmp/g4-lock-test.log`, expect "a compositor is drawing the screen:
   the lock screen goes in its overlay window too". In session.log, expect "g4-lock's
   cover is up: not drawing until it goes" and "waiting for the lock screen that's up to
   finish".
3. **Optional, about 20 s, the fail-safe live:**
   `run "pkill -STOP -x g4-lock-ui; sleep 8; /var/tmp/gpu/asuser.sh 'scrot -o /tmp/lock-stopped.png'; pkill -CONT -x g4-lock-ui; sleep 2; pkill -KILL -x g4-lock-ui; sleep 0.3; /var/tmp/gpu/asuser.sh 'scrot -o /tmp/lock-killed.png'; sleep 3; /var/tmp/gpu/asuser.sh 'scrot -o /tmp/lock-back.png'"`
   Expect: stopped = not the desktop; killed = black with "This computer is locked.";
   back = the lock screen again.
4. **Dylan types his password.** Then check with
   `run "pgrep -a g4-lock; /var/tmp/gpu/asuser.sh 'g4-lock --status'; tail -3 /tmp/g4-lock-test.log"`.
   Expect `unlocked`, the test build gone, and only `g4-lock --session` (the installed
   one) running.
   His password works on any of these screens. There is no remote unlock, by design:
   killing the locker leaves its cover up and the next locker locks again.
5. Afterwards: `rm -rf /var/tmp/g4-lock-test /tmp/lock-*.png /tmp/g4-lock-test.log`.
   Install from `overlay/.shchk/lock/src` (the normal PowerPC build, already made).

## 2. App Store (shell/g4-store.c): done apart from the timing comparison
- Done: sidebar (Search, Discover, Create, Work, Play, Develop, Categories, Updates).
  Discover has a hero card, featured cards and "Made for the G4" rows. Pills are
  GET/OPEN/UPDATE, with a progress ring and the activity line. App pages have
  screenshots, size, made by, licence and version. There are search and Updates pages;
  the system UPDATE opens `g4-settings update`. The catalogue is cached and the package
  index is read in a thread.
- Fixed this session:
  - the hero's GET was white on white;
  - category and group pages now refresh when the package index arrives (VLC used to say
    OPEN there);
  - the Updates card falls back to the `system-software-update` icon (`g4-update` is
    only in the Mac Look);
  - Updates no longer lists apps twice;
  - while a search shows, no sidebar row is marked; clearing the search goes back to the
    page before it.
- Screenshots: `shell/store-screens/*.jpg`. `shell-9.ebuild` installs them to
  /usr/share/g4linux/store/screens.
- store.conf keys `group=` and `screenshots=` are documented in shell/store.conf. That
  header change already went in with 397bffe (another builder's commit). Old releases
  read keys by name, so the new keys are safe. Proposal for the site copy (not
  published): add `group=` only where the guess is wrong, and `screenshots=` for
  add-ons such as Radio and Help.
- Tests: `overlay/.shchk/store/run.sh` harness (it now uses the repository's G4 theme
  and a root-owned scratch root), `shots.sh light|dark` (24 pages), `act.sh` (GET then
  ring then OPEN, UPDATE opens Software Update, search: 2/0). Pictures:
  `out/store/store-*.png`.
- Speed: 150 ms to show in the VM with the catalogue kept (859 ms the first time).
  PowerPC under qemu: about 2.8 s, but qemu-user is not a G4.
- **Next:** finish `S=old sh overlay/.shchk/store/ppc.sh` against `S=src` (I stopped it
  when parking) to compare with the committed store, or measure on the G4 at his next
  session.

## 3. Software Update pane (apps/settings): done
- `pane-update.c`: the Mac's layout and states (checking, available with notes, Update
  Now with progress, done with Restart… when g4-update installs a kernel, up to date,
  offline/Check Again), "Automatically keep my Mac up to date", and Advanced… (check now,
  the log, the standalone window).
- Fixed: a race where the exit was seen before g4-update's last lines, which lost
  "A new kernel… restart". The icon falls back as in the store.
- Also new: `helper.c` `auto-update on|off` (writes AUTO_UPDATE= in
  /etc/g4linux/update.conf and keeps its other lines), a polkit action, and
  `g4-auto-update.cron` in /etc/cron.daily: it runs `g4-update --yes` only if
  AUTO_UPDATE=yes, not on the live disc, and not on battery.
- Tests: `overlay/.shchk/store/su.sh`, 7 PASS, then I corrected one expectation (that
  run is not yet confirmed). Pictures: `out/store/su-*.png` (light and dark).
- PowerPC: g4-settings, g4-settingsd and g4-settings-helper have 0 warnings.
- **Next:** run su.sh once more. Regenerate the settings Manifest
  (`overlay/.shchk/settings/pack.sh`) only at commit time: ui.c, pane-datetime.c,
  pane-desktop.c, pane-energy.c and pane-input.c have other builders' uncommitted
  changes.

## Files I touched
apps/lock/{locker.c,Makefile}; overlay/g4linux/lock/lock-1.ebuild;
apps/settings/{pane-update.c,helper.c,Makefile,settings.h,org.g4linux.settings.policy,g4-auto-update.cron};
shell/g4-store.c, shell/store-screens/, overlay/g4linux/shell/shell-9.ebuild;
test scripts under overlay/.shchk/{lock/vm/failsafe.sh, lock/vm/mac-rehearsal.sh,
lock/mactest-build.sh, store/*}.
