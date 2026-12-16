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
