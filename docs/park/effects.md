# Parked: the desktop's effects (compositor, Dock), 17 December

## Done and verified

- **g4-compositor -5** (committed 494b50d; on the PowerBook as /usr/bin/g4-compositor,
  c29a799d, `--debug`, /tmp/g4-compositor.log):
  - **Lock screen:** while g4-lock's 32-bit cover is up it draws nothing and never
    sets itself aside. Dylan locked and unlocked on the PowerBook with -5: it worked.
  - **The open/close stall:** window pictures are attached again only after new
    drawing (`G4_TFP_REBIND=1` gives the old way), and X serves the compositor first
    (SYNC priority).
    - Binding under -4 cost up to 95 ms a frame; under -5 it is at most 16 ms, apart
      from the new window's first attach (29 ms).
    - What's left is X busy with the program's own start (xterm's fonts: about
      160 ms of X processor; screen updates wait up to 98 ms).
  - **Separate damage boxes:** off unless `G4_BOXES=1`. They draw correctly in the VM
    (scripts/tests/compositor-truth.sh). The black/grey Activity Monitor of -4 was
    never reproduced.
  - **Spaces bar in All Windows (F9):**
    - a thumbnail and name per desktop;
    - drag a window onto a desktop to move it there, or onto + for a new one;
    - + adds a desktop; the x on the last one removes it;
    - a click goes to that desktop, with the cube.
    - VM test out/savers/spacestest.sh: all steps pass.
  - Also folded in: the Files desktop-window patch, the perf builder's wake-up fix,
    and shadows off by default.
- **Screen check on his desktop** (screentruth, 20 s): 3 windows, 38 readings, the
  pictures changed 9 times, 0 wrong. See-through windows are compared only where
  they are opaque.
- **The Dock sweep on the PowerBook** (warm; the shell is the Launchpad build bf73b4):
  - 29.4 to 30.1 frames a second, about 6 ms drawing a frame, 0 to 3 late frames
    in 55;
  - processor over 6.5 s: X 1200 ms, g4-shell 530, the compositor 270.
- **Dock name tags** are in the working tree's g4-shell.c (HEAD's doesn't have them;
  they come with the shell builder's next handover).
  - g4-shell-4b (HEAD d977bcf + the Dock hunks) is in /var/tmp/dock-test.
  - Idle in the VM: 0 ConfigureWindow, the same as HEAD. The 62 a second wasn't
    reproduced; the shell's 16 ms timers are notify.h's and capture.h's, not the
    Dock's.
- **Gate scripts (in the VM):**
  - scripts/tests/compositor-gate.sh runs the lock, unlock and saver test and the
    screen-correctness test at two pacings. Passed on -5.
  - The screen test is proven able to fail: it catches a planted box fault and a
    build that draws no windows.
  - scripts/tests/screentruth.c runs on the PowerBook too.
- **Damage reports:** under the compositor, xactivity gets them the same as without
  it (in the VM), so the perf builder's empty counts come from elsewhere.

## In progress (uncommitted, in shell/g4-compositor.c)

- **The overview's keys**, in the shell builder's format (shortcuts.h):
  - the file: ~/.config/g4linux/shortcuts, with `mission-control=`,
    `application-windows=` and `show-desktop=`;
  - each value: keys with spaces between them, written like `Control+Up`, or `none`.
  - Defaults:
    - PowerBook5,x (a lit keyboard): Control+Up, Control+Down, F11;
    - every other Mac: F9 or Control+Up, F10 or Control+Down, F11.
  - Re-read when g4-shell sets `_G4_SHORTCUTS` on the root window, or on SIGUSR1.
    Shift with a key still plays it slowly.
  - It builds without warnings. **Untested:** scripts/tests/compositor-keys.sh is
    written but was stopped before it printed anything.
  - The PowerBook5,1 to 5,9 list matches shortcuts.h; the coordinator's own list
    hasn't been asked for yet.

## Next

1. Run scripts/tests/compositor-keys.sh in the VM, then compositor-gate.sh. Only
   after both pass, build -6 for the PowerBook.
2. A cold first Dock sweep needs a g4-shell restart (ask first). Measure the Spaces
   bar's cost on the GeForce (All Windows was 29.6 frames a second before the bar).
3. If the stall still matters: X's own work while a program starts (not the
   compositor's).

## Test builds on the PowerBook (/var/tmp/dock-test)

- **Running:** g4-compositor (c29a799d, gated -5). Don't swap in the old
  `g4-compositor-5` there (832881c1, from before the lock fix); `-5-gated` is the
  right one.
- **Spare:** g4-shell-4b (24a5012a).
- **Tools:** screentruth (22289ae8), cpusample, xpointer, trace-oc3.sh, sweep2.sh.
- **Nothing running.** The trace flag is off.

Local G4 builds: out/savers/g4-compositor-5-ppc and out/savers/screentruth-ppc.
