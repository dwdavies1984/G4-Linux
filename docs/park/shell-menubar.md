# Parked: the menu bar as the modern Mac's, Launchpad's keys, Hot Corners (2026-12-17)

**Not committed.** The working tree's shell builds with 0 warnings: native in the VM, and
System Settings too. The PowerPC build hasn't been run since this work began.

## Ready to commit together

These go in one commit. g4-shell.c includes the two new headers, so it doesn't build
without them.

- `shell/g4-shell.c`. Others' edits in it, to keep: the effects builder's in-Dock name tags.
- `shell/shortcuts.h` and `shell/hotcorners.h`: new.
- `shell/capture.h`, `shell/stats.h`, `shell/search.h`, `shell/notify.h`, `shell/launchpad.h`.
- `shell/Makefile`: the g4-shell line now lists shortcuts.h and hotcorners.h. The compositor
  line is someone else's.
- System Settings: `apps/settings/pane-datetime.c`, `pane-energy.c`, `pane-desktop.c` and
  `pane-input.c`.
  - None of the Software Update builder's files are touched (Makefile, helper.c, policy,
    pane-update.c, settings.h, ui.c).

## Done and tested on screen (VM)

Tests are in `out/shell-u27/bench/`. Screenshots are `out/shell-u27/m*.png`, `m-options.png`
and `m1-compare.png` (the Mac's bar above ours).

**Menu bar** (`menubar-test.sh`: 16/16)

- **Order.** The recording's stop button, Help and the processor come first. Then Wi-Fi,
  Sound, Battery, the clock, Search and ☰.
- **Spacing.** Every gap is 16 px ±1, as measured by `bar-gaps.py`. The Mac's are about
  15 px.
- **Glyph sizes.** Wi-Fi is 20×14 and the battery 24×12; ☰ is 18 wide.
- **Steady figures.** The clock and the percentage use tabular figures, so they don't move
  as the minutes change.

**Battery**

- The picture only, by default. There's a bolt while charging, and it turns red at 10% or
  under.
- Its menu ends as the Mac's does: "Show Percentage" and "Open Energy Saver Preferences…".
- Energy Saver has a "Menu Bar" group:
  - "Show battery status in the menu bar" (`battery=`).
  - "Show the percentage" (`battery-percentage=`).
- These are stored in `~/.config/g4linux/menubar` and applied with `g4-shell --open menubar`.

**Clock**

- "Thu 9:46 AM" by default.
- Date & Time has a "Clock" group with these options, stored in `~/.config/g4linux/clock`:
  - `show-clock=`
  - `show-weekday=`
  - `show-date=`
  - `24-hour=` (moved into the group)
  - `flash-separators=`
- The group shows a preview of what the menu bar will say.
- Flashing hides the colon in alternate seconds, and nothing moves. It uses a 1 s timer,
  only while it's on.

**Processor item**

- Off by default. Desktop & Dock has a "Menu Bar" group with "Show the processor and
  temperature" (`processor=`).
- It's sampled every 2 s only while it's shown. HEAD sampled all the time.
- Its width follows what it shows: the bars, plus "35°" where a sensor exists.
- `--open activity` opens Activity Monitor when the item is off.

**Idle cost** (`idle-bar.sh`, VM, 60 s)

| Build | CPU | Wakeups |
|---|---|---|
| HEAD | 140 ms | 106 |
| This tree, as it starts | 100 ms | 56 |
| Processor and flashing clock on | 190 ms | 211 |

**Launchpad's keys** (`shortcuts.h`)

- F4 is no longer grabbed.
- The keys live in `~/.config/g4linux/shortcuts` and are set in System Settings › Keyboard ›
  Shortcuts (`pane-input.c`). The choices depend on the model.
- Default on the 12-inch, the iBooks, the Titaniums and the mini: F8.
- Default on PowerBook5,x (lit keyboard): no key. Option-Command-L is offered.
- `--open shortcuts` grabs the keys again and sets `_G4_SHORTCUTS` on the root window for
  the compositor.
- Tested: F4 doesn't open Launchpad, F8 does, a key set in the file works, and a 5,8 model
  doesn't open it on F8.

**Launchpad elsewhere**

- It's the first item in the Programs menu, and a Search hit (tested).
- `run()` now handles `g4-shell --open X` in-process. A second g4-shell would cost about
  0.2 s on a G4.

**Hot Corners** (`hotcorners.h`, `corners-test.sh`: 5/6)

- Set in Desktop & Dock › "Hot Corners…", stored in `~/.config/g4linux/hot-corners`.
- Each assigned corner gets one named 1×1 input-only window. With none set there are no
  windows and no cost.
- Tested: Launchpad from the top-right corner works, nothing fires while a button is held,
  and setting a corner back to none removes its window.
- **Failing: bottom-left → Lock Screen.** The window exists at +0+767, but the stub
  `g4-lock` was never run. Next: find out why; possibly no EnterNotify from the xdotool warp
  at the bottom edge, or the Dock's strut.

## Next steps

1. Fix and re-test the bottom-left corner.
2. Screenshot the Settings panes:
   - Date & Time › Clock
   - Energy Saver › Menu Bar
   - Desktop & Dock › Menu Bar and Hot Corners
   - Keyboard › Shortcuts
3. Build for PowerPC (u27b.sh) and put a test binary in `/var/tmp/g4-shell-menubar`.
4. Re-run `launchpad.sh`, `toolbar-test.sh` and `history-test.sh`. `run()` and the bar
   changed.
5. Make a patch against HEAD for the coordinator.

## For the compositor builder (not done: their file)

**Keys.** Read `~/.config/g4linux/shortcuts`:
- Keys: `mission-control`, `application-windows`, `show-desktop`.
- Format: keys separated by spaces, each written as `Control+Up` or `F9`, or `none`.
- When a key is missing, use the defaults in `shell/shortcuts.h`'s `shortcut_default()`.

**Defaults by model** (`/proc/device-tree/model`):

| Model | All windows | App windows | Show Desktop |
|---|---|---|---|
| PowerBook5,x (lit keyboard) | Control-Up | Control-Down | F11 |
| Every other G4 | F9 and Control-Up | F10 and Control-Down | F11 |

- On PowerBook5,x, F9 and F10 must **not** be grabbed: they dim and brighten the keyboard
  light.
- Keep the Shift variants for slow motion.
- Read the file again on PropertyNotify of `_G4_SHORTCUTS`.

**Hot Corners.** On PropertyNotify of root `_G4_OVERVIEW` ("all", "app" or "desktop"),
start that overview.

## Key audit

- **F4 for Launchpad** collided with volume down (fixed: removed).
- **g4-shell's other keys** don't collide. They are Cmd-Shift-3/4/5 (with Ctrl),
  Cmd-Space, Cmd-Ctrl-Esc and the XF86 volume keys.
- **g4-wm** (`apps/wm/input.c`) doesn't collide. Its keys are Cmd- and Ctrl-combinations;
  none are function keys, and Ctrl-Up and Ctrl-Down are free.
- **g4-compositor's F9–F11** collide on PowerBook5,x (F9 and F10 are the keyboard light).
  Fixed by the scheme above, once the compositor builder applies it.
- **Option-Command-L** is free in Files: Files uses Shift-Command-L for Downloads.
