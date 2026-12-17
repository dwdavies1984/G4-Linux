# G4 Linux 27: the performance pass

Measured by scripts/perf/measure.sh on 17 December 2026, 09:15–09:43, on Dylan's 12" PowerBook (PowerBook6,2,
998 MHz, 1246 MB), running G4 Linux 2026.12.5 with 27's apps installed, Linux 7.3.9-g4linux, through a help session.
Targets: docs/plan-27.md, section 4.

- **Start-up:** from starting a program to its first window mapped and drawn. "Drawn" uses X Damage: the last drawing
  into the window before 300 ms without any. G4 Linux's window manager has no _NET_WM_FRAME_DRAWN.
- **Cold:** after the page cache is dropped (`echo 3 > /proc/sys/vm/drop_caches`), once per program.
- **Memory:** PSS (smaps_rollup), 2 s after the window is drawn, and again after the idle minute.
- **Idle:** the processor over 60 s with nothing happening, from /proc/PID/stat (G4 Linux's kernel keeps no
  schedstat). Wake-ups a second are voluntary context switches. Idle shows 0.00% when it is under 0.005%.

**Read with care.** Another session was working on this Mac at the same time. It replaced and restarted g4-shell
four times (`/var/tmp/g4-shell-*`; "Terminated g4-shell" in session.log), played a DVD, took screenshots, and
opened Music and Files windows. The programs' start-ups and memory hold up; their idle figures are mostly sound. The
whole desktop's idle processor could not be measured cleanly: see the end. Every start was measured once, and the
same warm start varies by about ±0.5 s on a G4 (Calculator: 1.78 s, 1.26 s, 2.25 s in three runs).

## Programs

| Program | Class | Warm start | Cold start | PSS: start / after 60 s | Idle processor | Wake-ups/s | Result |
|---|---|---|---|---|---|---|---|
| Calculator | small | 2.25 s | 1.34 s | 9.2 MB / 9.7 MB | 0.70% | 6.0 | over: warm start, idle processor, wake-ups |
| Stickies | small | 1.05 s | 1.50 s | 9.0 MB / 9.0 MB | 0.37% | 1.0 | over: warm start, idle processor, wake-ups |
| Notes | small | 1.89 s | 2.18 s | 18.0 MB / 18.0 MB | 0.05% | 0.4 | over: warm start, cold start, idle processor |
| Voice Memos | small | 2.06 s | 2.64 s | 25.3 MB / – | – | – | over: warm start, cold start, memory; it quit within the idle minute (no crash logged), so no idle figure |
| Disk Utility | small | 2.94 s | 2.67 s | 21.4 MB / 21.2 MB | 1.10% | 1.8 | over: warm start, cold start, memory, idle processor, wake-ups |
| Activity Monitor | small | 2.75 s | 2.51 s | 12.9 MB / 14.2 MB | 8.28% | 18.1 | over: warm start, cold start, idle processor, wake-ups (it samples every 2 s by design) |
| Text | small | 1.58 s | 1.84 s | 11.1 MB / 10.4 MB | 0.28% | 1.6 | over: warm start, idle processor, wake-ups |
| Terminal | small | 2.75 s | 2.51 s | 13.8 MB / 13.9 MB | 0.17% | 1.9 | over: warm start, cold start, idle processor, wake-ups |
| Help | small | – | – | 17.5 MB | 7.05% | 1.2 | open already (it runs the help session): start-up not measured; its idle includes showing this session's work |
| Reminders | small | – | – | – | – | – | **doesn't start:** `libical.so.3: cannot open shared object file` (its login daemon fails the same way) |
| Pictures | big | 2.28 s | 3.53 s | 32.0 MB / 32.6 MB | 0.10% | 1.0 | over: warm start, idle processor |
| Files | big | 1.90 s | 3.24 s | 26.2 MB / 26.2 MB | 1.32% | 2.7 | over: idle processor (its window, from the running daemon) |
| Music | big | – | – | 28.9 MB | 0.22% | 5.6 | opened by the other session meanwhile: measured in place, start-up not measured |

- **Targets:** small apps warm ≤ 1 s, cold ≤ 2 s, ≤ 20 MB, idle 0.0% and under 1 wake-up a second; big apps ≤ 2 s /
  4 s, ≤ 45 MB, idle 0.0%.
- **Second copies:** Disk Utility was measured as a second copy, as Dylan had it open. A second copy's PSS is lower
  than a lone copy's, as it shares its pages with the first.
- **Stickies:** quit with SIGTERM (closing a note's window deletes the note), and the first-run notes it made were
  removed afterwards.
- **Files:** opened at /usr/share/g4linux, in the daemon that is always running. Its cold start (3.24 s) is a window
  at the home folder, from the run before.
- **Cold starts:** Calculator's cold start is from the first run; the other six from the second (before the idle
  reading was fixed). Their warm starts and idle are from the third run.

### Where the start-up time goes

From starting each program: its window mapped, first drawn into, and drawn for the last time before 300 ms without
drawing.

| Program | Start | Mapped | First drawn | Drawn |
|---|---|---|---|---|
| Calculator | warm | 1.38 s | 1.55 s | 2.25 s |
| Stickies | warm | 0.94 s | 1.05 s | 1.05 s |
| Notes | warm | 1.35 s | 1.89 s | 1.89 s |
| Voice Memos | cold | 2.07 s | 2.64 s | 2.64 s |
| Voice Memos | warm | 1.62 s | 2.06 s | 2.06 s |
| Disk Utility | warm | 1.50 s | 2.78 s | 2.94 s |
| Activity Monitor | warm | 1.76 s | 2.75 s | 2.75 s |
| Text | warm | 1.14 s | 1.43 s | 1.58 s |
| Terminal | warm | 2.20 s | 2.36 s | 2.75 s |
| Pictures | cold | 2.30 s | 3.24 s | 3.53 s |
| Pictures | warm | 1.34 s | 2.28 s | 2.28 s |
| Files (home folder) | cold | 1.93 s | 3.24 s | 3.24 s |
| Files (/usr/share/g4linux) | warm | 0.74 s | 1.60 s | 1.90 s |

Most of a warm start comes before the window is mapped. That's 0.9–2.2 s of loading GTK, its theme and fonts, and
building the window, with every small app over the 1 s target before it draws anything. That part is the first
place to cut: libraries loaded lazily, and fewer fonts and icon sizes.

## Always running (measured in place over 120 s; not restarted)

| Part | Processes | PSS | Idle processor | Wake-ups/s | Target | Result |
|---|---|---|---|---|---|---|
| the window manager | g4-wm | 6.9 MB | 0.02% | 3.4 | ≤ 15 MB | pass |
| the menu bar and Dock, with notifications | g4-shell | 23.3 MB | 0.40% | 7.4 | ≤ 50 MB | memory passes; idle over (0.0%) |
| the compositor | g4-compositor (2) | 10.9 MB | 1.21% | 88.1 | ≤ 15 MB | memory passes; idle over |
| the settings daemon | not installed | – | – | – | – | – |
| the files daemon | g4-files --daemon | 25.6 MB | 0.01% | 0.1 | ≤ 15 MB | over: memory |
| the reminders daemon | not running (libical.so.3 missing) | – | – | – | – | – |
| the lock screen | g4-lock | 1.1 MB | 0.01% | 0.9 | ≤ 15 MB | pass |
| the polkit agent | g4-polkit-agent | 17.6 MB | 0.00% | 0.0 | ≤ 15 MB | over: memory |
| the X server (for reference) | X | 27.4 MB | 6.45% | 74.2 | – | – |
| **together** | | | **1.65%** | | under 1% | over |

- **g4-shell:** the other session restarted it inside the 120 s, so its row is a separate 60 s reading at 09:42 of
  the build then running (PID 9220).
- **Compositor and X server:** both are busy for a desktop with nothing moving. That's 88 and 74 wake-ups a second,
  6.45% for X. Part of it is the help app redrawing as this session's commands run.

## The whole desktop

| Memory used (MemTotal − MemAvailable) | Processor busy | Programs open | Target | Result |
|---|---|---|---|---|
| 179.6 MB (09:43) | not measured cleanly (28–37% while the other session restarted g4-shell) | Files (3 windows), Help, Music | ≤ 200 MB, under 1% | memory passes, with three programs open |

The measuring itself (the script, awk and perfwin) used 3–10 s of processor per run of 4–20 minutes: under 0.1%.

## After the first pass: fixes, measured before and after (17 December, 10:00–10:20)

| What | Before | After | Where measured |
|---|---|---|---|
| Activity Monitor, idle (its main thread) | 4.33%, 3.2 wake-ups/s (2 s updates, sorted GTK list) | **1.52%, 0.5 wake-ups/s** (5 s updates as the Mac's "Normally", rows as places, theme colours looked up once) | the PowerBook, 40 s each |
| Activity Monitor, drawing a sample | ~80 ms, every sample (the whole table redrawn as rows re-sort) | 17–27 ms; 60–89 ms when processes come and go | the PowerBook (G4_ACTIVITY_DEBUG) |
| The compositor with --debug, a window redrawing 4 times a second | main 86, watchdog 65 wake-ups/s (10 ms polling to close each run of frames) | **main 33, watchdog 6** (asleep until the next thing is due) | the VM (llvmpipe); not yet on the PowerBook |
| The compositor without --debug | main 28, watchdog 6 | the same | the VM |
| measure.sh's warm starts | one start (±0.5 s) | the median of three | – |
| The polkit agent, idle all session | 18.6 MB PSS (GTK, fonts, theme and Mesa loaded) | **0.8 MB PSS** (GLib, GIO and polkit-agent-1; its window is g4-polkit-dialog, run only while asking) | the PowerBook |
| The password prompt appearing | at once (GTK already in memory) | 1.05–1.3 s (the dialog starts GTK) | the PowerBook |
| Text: a window | a fresh start: mapped at 0.93–1.95 s | a window from a running Text: 0.41–0.58 s | the PowerBook |

The table's 88 compositor wake-ups a second were its --debug build, which the effects work runs. The X server's idle
6.45% follows whoever draws: at 09:49 the Dock redrew 4 times a second (g4-shell: 176 X requests a second), at 09:57 a
g4-shell build sent 62 ConfigureWindow a second, and at 10:16, with only an Activity Monitor open (2 s updates), X was
at 4.30% and 5.4 wake-ups a second. `scripts/perf/xactivity` names the client and the kind of request.

## Effects: frame rates (18 December, 02:50–04:10)

Measured on the same 12" PowerBook (GeForce FX Go5200, 1024x768, refresh 60 Hz) with the compositor's per-frame trace
(`--debug` and `/var/tmp/dock-test/trace`; drawing times include waiting for the graphics chip) by
`out/savers/fxmeasure.sh`, with his display woken first and nobody else measuring or playing video. Target: 30 frames a
second, steady (docs/plan-27.md). **Rate** is the compositor's own count for the effect's run of frames; **late** is
frames more than 41.7 ms after the one before (a refresh pair missed). Per frame: the compositor's drawing, and the
processor X and the program used since the frame before. Before: compositor -12 or -14 with the g4-shell then installed (the
Dock as committed on 18 December); after: compositor -15, and Launchpad as in `out/savers/launchpad-fade.patch`.

| Effect | Before | After | Late (after) | Per frame (after) | Result | Where the time goes / owner |
|---|---|---|---|---|---|---|
| Window opening (a window that draws at once) | **no fade played** | 32.1 fps | 0 of 10 | drawing 11 ms, X 3 ms | pass | Fixed: a new frame already mapped when the compositor read it was taken as shown before, and never faded in or waited for its program to draw (compositor -15). |
| Window opening (xterm starting: the test window, not G4 Linux's Terminal) | no fade | 17.2 fps | 5 of 6 | drawing 29 ms, X 19 ms, binding 3 ms | under | The program starting: X and xterm busy drawing its first frames while it fades in. |
| Window closing | 30.4 fps | – | 1 of 8 | drawing 8 ms | pass | |
| Genie into the Dock | 31.1 fps | – | 0 of 17 | drawing 7 ms | pass | |
| Genie out of the Dock | 30.6 fps | – | 1 of 15 | drawing 8 ms | pass | |
| All Windows, in and out, with the Spaces bar | 29.9 fps | – | 1 of 75 | drawing 17 ms | pass | The first frame in waits 178 ms for the backdrop and the Spaces bar's pictures (made once). |
| The cube by keys (Control-Right) | 23.3–23.7 fps | 27.4 fps | 1 of 11 | drawing 26 ms, X 33 ms | close | Each side drew Files' whole desktop window, a blended pass of the screen, for its icons: now just the icons (compositor -15). |
| The cube by keys, back to a desktop of large windows | 19.7–19.8 fps | 19.3 fps | 2 of 7 | drawing 40 ms, X 55 ms | under | X: g4-wm unmaps the windows of other desktops and maps them again on the way back, so X and every program draw them anew mid-turn (X 55 ms a frame). Owner: g4-wm (hide them without unmapping). |
| The cube by hand (Control-Option-drag) | 17.8–18.7 fps | 29.2 fps | 1 of 39 | drawing 26 ms, X 11 ms | pass | See-through while held drew every side and both lids, blended (52 ms a frame): now solid, the sides facing the eye only (compositor -15; G4_SPIN_SEE=1 for see-through, 23.6 fps). |
| Wobbly window moving | 28.1 fps | – | 1 of 14 | drawing 21 ms, X 38 ms | close | X moving the window (ConfigureWindow and exposures) each step. Owner: g4-wm / X. |
| Launchpad opening | 3.8–3.9 fps | 23–25 ms a frame through the fade (after an 80 ms start) | – | drawing 1 ms, shell 4 ms, X 9 ms | pass | g4-shell drew the whole screen each frame, its page dots and the search field's curves in software on the X server (X 134 ms, shell 47–63 ms a frame). Now drawn once and faded and zoomed by the compositor (_NET_WM_WINDOW_OPACITY, _G4_WINDOW_ZOOM), with what's under it kept as one texture (compositor -15, launchpad.h). |
| Launchpad closing | at once (no motion) | 29.1–32.2 fps | 1 of 7 | drawing 14 ms | pass | As opening, fading out. |
| Dock magnification (a sweep along it) | 29.9 fps | – | 4 of 118 | drawing 7 ms, X 10 ms, shell 5 ms | pass | The Dock as committed on 18 December (half the shell's time of before). |
| Notification banner sliding in | 32.2 fps | – | 0 of 8 | drawing 3 ms, shell 12 ms | pass | |
| The lock screen | – | – | – | – | n/a | No fade, by design: black at once, never the desktop. The dim before the display sleeps is g4-lock's gamma ramp, not compositor frames. Not run on his Mac: undoing a lock needs his password. |

Also found and fixed on the way (compositor -14, committed): while the display slept, X's own screen-saver window was
taken for a full-screen game and the desktop set aside, so on waking X and every program redrew every window, and a
Command-Shift-3 pressed as the key woke the display caught them black. Screenshots taken remotely while the display
sleeps show X's screen-saver window (the root's background) whatever the compositor does: wake it first
(`xset dpms force on; sleep 1`).

Still under the target, with owners: the cube back to a desktop of large windows (g4-wm: windows of other desktops
unmapped), a program's window fading in while it starts (the program's start-up; measured with xterm), wobbly moves at
28 (X).

## The PowerBook at idle, and today's new apps (18 December, 01:52–03:00)

On Dylan's PowerBook through help session G4-RPG2-476P, with every app installed from HEAD on 17 December. At
01:52 the Mac had been up 10 hours, with Help open and nothing else; its display was asleep (DPMS) and it was
unlocked. Measured with scripts/perf's tools, and `idle.sh` and `threads2.sh` (in `overlay/.shchk/utils/perf`):
processor time and wake-ups (voluntary and involuntary switches, every thread) from /proc, over 60 s, and X requests
and drawing by client over 20 s (`xactivity`).

**Read with care.** Another builder's tests came and went through the night. From about 21:30 to 21:50 and again
at 01:55, a DVD played in Videos for 30 s at a time. From 01:52 to 02:08, a Dock test moved the pointer and
restarted the compositor and the shell. The table below was taken in a quiet minute (01:52), but g4-shell had been
restarted 15 s before, so its row is its start-up, not its idle.

### Every process over 60 s with nothing happening (01:52, the display asleep)

| Process | Processor | Wake-ups/s | Whose | Notes |
|---|---|---|---|---|
| g4-shell | 4.27% | 8.6 | shell | restarted 15 s before by another builder: start-up (Launchpad and icon warm-up), not idle. In the VM, the tree's g4-shell settled at 0.43 wake-ups/s and 2 ticks a minute |
| X | 0.27% | 7.6 | – | answering the lock's and the compositor's questions below |
| pbbuttonsd | 0.22% | 13.1 | system (app-laptop/pbbuttonsd) | polls the PMU and keys about 13 times a second |
| b43 interrupt thread | 0.15% | 24.7 | kernel | Wi-Fi, with the help session's traffic |
| g4-power | 0.12% | 1.2 | shell (g4-power) | by design: Energy Saver's "Automatic" looks at the load every second; it also rewrites /run/g4linux/power every second |
| g4-help | 0.10% | 1.8 | help | looked at the session's files every second: fixed, see below |
| g4-compositor | 0.05% | 5.2 | effects | asks the X server for DPMS 1.1 times a second, and a property 0.5 times |
| g4-lock | 0.05% | 4.6 | lock | asks the X server for the idle time (MIT-SCREEN-SAVER, 2.5 a second) while the display sleeps |
| dbus-daemon, udisksd, polkitd, kernel threads | ≤ 0.05% | ≤ 0.5 each | – | – |

No window drew while nothing happened (Damage: 0.1 a second each for the menu bar, Dock, Files' desktop and Help,
all while xactivity itself ran).

**The 819×460 window drawing continuously at 21:35** was Videos playing the DVD in the drive (`g4-videos
/dev/sr0`). The window was mpv's (xv) inside Videos' "TGIS2_D1", with sound running and 25 frames a second; it was
another builder's test. While it played: g4-videos about 46%, X 9% (467 wake-ups/s: XVideo and Present 25 a second),
the compositor 2.9% (157/s). That's expected for a film, not a fault.

### Help sessions: the agent and the window

| What | Before | After | Where |
|---|---|---|---|
| g4-help-agent while a session is on | 6.33%, 55 wake-ups/s (a new HTTPS connection, with its TLS handshake, for every poll every 2 s; it woke 4 times a second to look for Stop) | **0.85%, 15.2 wake-ups/s** over 120 s that held four commands, a file copy and a note (one connection kept open; asleep until the next poll or a signal) | the PowerBook, 02:08–02:10 |
| the same, polling only | 0.42%, 6.6 wake-ups/s | **0.05%, 0.9 wake-ups/s** | the VM, a test session (TEST forge VM), 60 s each |
| Stop pressed: the agent gone | up to 0.25 s | 0.6 s with the website told (woken at once by the signal) | the VM |
| The Help window with no session | 1 wake-up a second (it looked at the files every second) | **0 in 30 s** (the session's folder watched with inotify; a 30 s timer only while a session is on) | the VM |
| The Help window, a session waiting | about 1/s | 0.27/s (the agent now writes its state when it says something new, or every 30 s, not at every poll) | the VM |

The new agent went onto the PowerBook at 02:08 without ending the session. The old agent was stopped as at a
shutdown ("paused"), the new one resumed it, and it was checked to poll within 30 s; if it hadn't, the old one would
have come back by itself (`swap.sh`, tried both ways in the VM first). The new Help window is at
/var/tmp/perf/help/final2-g4-help on the Mac, not yet installed: the swap is as before (rename into /usr/bin, then
reopen the window; the agent carries on).

### Today's new apps (02:31–02:53; measure.sh, warm, median of three, the display kept awake)

All 13 were installed from HEAD on 17 December. measure.sh started each one with G4_NO_LINGER, kept its window open
only for the measurement, and posted a Note first. Nothing else was running: no video, no other builder's tests.
"Late idle" is a second pass (`lateidle.sh`): each app left 90 s, then its processor and wake-ups over 60 s. measure.sh's
idle minute starts 2 s after the window is drawn, so it includes what an app does after it starts; the late pass
shows what the app keeps doing.

| Program | Warm start (mapped / drawn) | PSS | Idle, first minute | Idle, late (90–150 s) | Over budget |
|---|---|---|---|---|---|
| Mail | 1.19 / 2.20 s | 33.4 MB | 0.37%, 1.2/s | 0.07%, 1.0/s | start; doesn't quit when its window closes (still running 15 s later, three times out of three) |
| Calendar | 1.35 / 2.16 s | 17.7 MB | 0.60%, 1.0/s | **0.58%, 2.6/s** | start, idle |
| Contacts | 1.02 / 1.34 s | 14.8 MB | 0.00% | – | – |
| Photos | 1.03 / 1.43 s | 15.9 MB | 0.00% | – | – |
| Books | 0.84 / 1.40 s | 13.9 MB | 0.00% | – | – |
| Dictionary | 0.86 / 1.35 s | 18.8 MB | 0.12%, 0.5/s | 0.00% | – (its first minute only) |
| Font Book | 1.05 / 1.78 s | 16.6 MB | 0.00% | – | – |
| Archive Utility | 2.09 / 2.09 s | 17.5 MB | 0.00% | – | start (the window maps late) |
| Disk Utility | 1.17 / 1.93 s | 21.4 MB | 1.12%, 2.3/s | **1.17%, 4.3/s** | idle |
| System Settings | 1.37 / 2.26 s | 15.6 MB | 0.13%, 0.6/s | 0.00%, 0.05/s | start |
| Console | 1.09 / 1.62 s | 15.4 MB | 0.22%, 0.4/s | 0.00% | – (its first minute only) |
| Reminders | 1.03 / 1.43 s | 15.9 MB | 0.00% | – | – |
| Videos | 1.17 / 1.50 s | 23.9 MB | 0.00% | – | – |

None is near 40 MB; the largest is Mail at 33 MB. Every app's start includes GTK's theme CSS, 0.4–0.9 s of it on a
G4 (the theme's trim will take some of that off all of them). Full table and timings:
`out/perf/powerbook-27new.md` and `out/perf/powerbook-27new.log`.

### Over budget, ranked (start over 2 s warm, idle over 0.1%, PSS over 40 MB)

1. **Disk Utility, idle 1.17%, 4.3 wake-ups/s (11× the budget).**
   - Every 5 s it laid the details out again and redrew them: every label set, a style class changed, and the icon
     and usage bar redrawn, whether or not anything had changed.
   - **Patch:** `out/perf/patches/diskutil-usage-tick.patch`. It refreshes only when the shown used/free figures
     change. VM: 1.80 → 0.20 wake-ups/s, 6 → 0 ticks a minute. PowerBook (late idle): **1.17% → 0.00%, 4.3 → 0.25 wake-ups/s**.
   - Owner: Disk Utility's builder.
2. **Calendar, idle 0.58%, 2.6 wake-ups/s.**
   - The week grid set its scroll bar's range at every drawing. In the VM, at some window sizes, this became a
     redraw loop (121 wake-ups/s, 11% of the processor).
   - Separately, it redrew the whole grid every 30 s for the red "now" line, whatever was shown. That takes about a
     sixth of a second on a G4.
   - **Patch:** `out/perf/patches/calendar-redraw.patch`.
     - The scroll range is set only when it changes.
     - The tick comes once a minute, on the minute.
     - The grid is redrawn only when the now line is on the screen.
   - VM, with the PowerBook's Calendar settings: 121 → 0.08 wake-ups/s. On the PowerBook the loop didn't occur,
     and the patched copy still used 0.97% (5.1/s). Started with `NO_AT_BRIDGE=1`, it used **0.03%, 0.07/s**: the
     rest is GTK's accessibility bridge (see below).
   - What's left, while the now line is in view, is a full redraw a minute. The owner could cache the grid and draw
     only the line.
   - Owner: Calendar and Contacts' builder.
3. **System Settings, start 2.26 s.** It's first drawn at 1.3–1.6 s and keeps drawing until 2.0–2.3 s, so its first
   pane fills in over 0.7 s after it appears. Owner: Settings' builder.
4. **Mail, start 2.20 s, and it doesn't quit.**
   - Its window maps at 1.2 s but is first drawn at 2.0–2.7 s: 0.8–1.0 s for its first frame.
   - It is still running 15 s after its window closes, likely waiting on its IMAP sync threads. That held true all
     three times.
   - Owner: Mail's builder.
5. **Calendar, start 2.16 s** (2.29 s mapped once, at 4.14 s). It loads the store before showing; see 2. Owner:
   Calendar's builder.
6. **Archive Utility, start 2.09 s.** Its window maps late (1.85–2.09 s), with drawing done 0.1 s after. The work
   happens before the window is shown. Owner: Archive Utility's builder.

Over budget for their first minute only (work after starting, then nothing): Dictionary (0.12%), Console (0.22%),
System Settings (0.13%), Mail (0.37%). That's not a fault, though Console and Mail could start that work after their
first frame.

### The desktop's always-running parts (at idle, 01:52; for their owners)

| Part | Idle | What wakes it | Owner | Cheap fix? |
|---|---|---|---|---|
| pbbuttonsd | 0.22%, 13/s | polls the PMU and keys about 13 times a second | system (app-laptop/pbbuttonsd) | look at its poll interval in /etc/pbbuttonsd.cnf; otherwise a patch |
| g4-lock | 0.05%, 0.8–4.6/s | asks the X server for the idle time: every 5 s, every 1 s with the display asleep, 10/s while dimming | lock | XScreenSaverSelectInput or XInput2 raw events while asleep; watch its settings file instead of rereading them every 5 s |
| g4-compositor | 0.05%, 5/s | asks for DPMS 1.1 times a second, a property 0.5 times | effects | follow DPMS by event (it changes only when g4-lock or X switches it) |
| g4-power | 0.12%, 1.2–2/s | its 1 s loop (by design, for "Automatic") | shell (g4-power) | write /run/g4linux/power only when it changes; in "Highest" and "Reduced", sleep longer |
| g4-shell | 4/s on the Mac; 0.43/s in the VM | the Mac has a battery, Wi-Fi, a help session and Dylan's menu bar settings, where the VM has none | shell | measure again on the Mac when quiet |
| g4-wm | 1.5–2.2/s | not found yet | wm | – |

### GTK's accessibility bridge (all our GTK apps; for the session's owner)

Every GTK app on the PowerBook connects to the accessibility bus (`at-spi2-registryd` runs), and the bridge
(at-spi2-atk) passes on changes as the app makes them.
- Calendar left alone used 0.97% and 5.1 wake-ups/s with the bridge, and 0.03% and 0.07/s without it (`NO_AT_BRIDGE=1`).
- Everything else measured was already near 0 at idle, so the bridge costs most where an app keeps changing.
- It also costs every app's start a connection to that bus.
- G4 Linux has no screen reader set up. The session could start apps with `NO_AT_BRIDGE=1` (as it does
  `GTK_OVERLAY_SCROLLING=0`), and leave it out once someone turns accessibility on.
- I haven't changed any system file. Owner: the session's (with Settings' Accessibility, if it has one).
