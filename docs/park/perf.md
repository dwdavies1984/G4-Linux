# Perf builder: parked 2026-12-17 (after 257aee8)

Nothing is committed. Everything below builds for the G4 in the build root with no warnings
(overlay/.shchk/utils/linger/build.sh, "shell" builds the Dock change too). Nothing of mine is
running in the VM or on the PowerBook.

## Done

### 3. XDamage (finished; reported)
XDamage works with the -3 compositor and with no compositor. The missing reports came from the
locked screen: since 10:20 the "Lock Screen" window covered everything and DPMS was off, so no
window drew and none reported damage. The compositor was restarted as it was
(`g4-compositor --debug >> /tmp/g4-compositor.log`, as Dylan).
- scripts/perf/measure.sh: `screen_check` now refuses to measure while the screen is locked
  (`$XDG_RUNTIME_DIR/g4-lock/locked*`) or the display is asleep (`xset q`: "Monitor is Off").

### 1. D: the first text and style, split (measured on the PowerBook, 3 runs, warm)
- scripts/perf/gtkstart.c has a new `--split` mode.
- PowerBook results, median:

  | Step | Time |
  |---|---|
  | The theme CSS (G4, 12 kB) parsed again | 443–874 ms |
  | Of which Adwaita's gtk-contained.css, which G4 imports whole | 212–513 ms |
  | Font map | 0 ms |
  | Context | 0 ms |
  | Default font load / fontconfig match ("Inter 10") | 6–13 ms |
  | First shaping (harfbuzz) | 33–73 ms |
  | First GTK style (CSS cascade) | 12–25 ms |

- Conclusion: it is almost all CSS parsing. Fonts and Pango are small, and there is no
  non-CSS fix worth making there.
- Note: the default font is "Inter 10", but the fonts step loaded SF-Pro-Text-Regular.otf
  (g4-mac-look). Worth checking whose fontconfig rule maps Inter to SF Pro. It is cheap
  either way.
- The CSS fix belongs to the Appearance builder: don't import Adwaita's gtk-contained.css
  whole, and parse once.

### 2. A: stay running for 5 minutes (Calculator, Notes, Stickies, Text)
- apps/{calculator,notes,stickies,text}/linger.h (identical copies; each app packs its own
  folder), hooked in each main()/stickies.c, and `main.o: linger.h` in the Makefiles.
- How it works:
  - When the last window closes, the app calls g_application_hold and stays.
  - It quits by its own Quit after 300 s, or sooner if MemAvailable < max(48 MB, MemTotal/10).
  - Memory is checked when the last window closes and every 60 s while waiting. No timer runs
    otherwise.
  - A new window cancels the wait.
  - It adds an `app.quit` action (the app's own Quit where it has one).
  - Switches: G4_NO_LINGER, G4_LINGER_SECONDS, G4_LINGER_LOW_KB.
  - A NON_UNIQUE copy does not linger.
- Fixes this needed:
  - Notes: Quit (Ctrl-Q) now saves and ends the app (`notes_quit`); before, it only closed
    the window. The window can now be rebuilt: on destroy it saves and clears its state, and
    activate builds a new window.
  - Text: `cmd_quit` ends the app after closing every document (`text_quit`).
  - Stickies: its Quit is the linger quit (it also clears "open at login"). Opened again with
    every note deleted, it makes a new note.
- VM test overlay/.shchk/utils/linger/test.sh: all pass.
  - Covers: stays, next window comes from it, gone after the wait, quit action, low memory,
    G4_NO_LINGER, Ctrl-Q, no GTK warnings.
  - Stickies also: notes kept, the open flag, every note deleted then reopened.
  - Earlier "failures" came from the test, not the apps: xdotool left Ctrl+Q held after the
    window went, and Stickies asks before deleting a note with words in it.
- PowerBook, warm, window mapped (screen locked, so mapped not drawn), median of 3:

  | App | Fresh start | From the lingering copy | PSS while waiting |
  |---|---|---|---|
  | Calculator | 3.12 s | 0.99 s | 8.7 MB |
  | Text | 2.58 s | 0.61 s | 9.9 MB |
  | Notes | 4.15 s | not measured | 16.3 MB |

  Notes' reopen failed on the old build; that bug is fixed and passes in the VM. Re-measure
  Notes with overlay/.shchk/utils/linger/reopen.sh (on the Mac: /var/tmp/perf/linger/) after copying the new builds from
  overlay/.shchk/utils/linger/src/*/g4-*.

### Dock change needed (shell is not mine: proposal, not applied)
- Without it, the Dock drops the dot when the last window closes, and the Dock's or menu
  bar's "Quit X" only closes windows, so the app lingers.
- Patch: overlay/.shchk/utils/linger/shell/g4-shell.c (diff against shell/g4-shell.c, about
  200 lines).
  - Records each GTK app's `_GTK_UNIQUE_BUS_NAME` and `_GTK_APPLICATION_OBJECT_PATH` from its
    windows and watches that bus name.
  - Dot and item stay while the name exists (`item_running`).
  - Quit, from the Dock menu or the menu bar, calls `org.gtk.Actions.Activate("quit")` and
    falls back to closing windows if the app has no quit action.
  - Clicking a windowless running item calls `org.gtk.Application.Activate`, which is faster
    than exec'ing the launcher.
  - The Dock menu shows Quit for a windowless running item.
- Tested in the VM with screenshots out/utils/linger-1..8.png:
  - Dot stays after close.
  - A click reopens from the running copy.
  - Dock Quit and menu-bar Quit end it.
  - Item and dot go when the linger ends.
- Side effect to decide on: any GtkApplication that stays on the bus with no window keeps its
  dot. For example, if Files' desktop runs in the same process as its windows, Finder would
  always show a dot, as on a Mac.

### GDK_GL=disable (coordinator's request: measuring; nothing applied yet)
- The VM can't measure it: Xvfb has no GLX, so GDK loads no GL either way (glvm.sh: no change).
- The G4's Mesa, from the build root:
  - libGL 772 kB, 6.8k relocations.
  - libGLX_mesa 452 kB, 1.9k relocations.
  - libgallium-26.2.7.so: 25 MB, 64k relocations, needs libstdc++ and SPIRV-Tools.
  - nouveau_dri is a 772 kB stub.
  - Mesa is built without llvm on the disc: no libLLVM is needed, only USE llvm_slot_22.
  - Relocating libgallium alone is likely a large share of a G4 start. It must be measured
    on the PowerBook.
- Ready, not yet run: overlay/.shchk/utils/linger/gl.sh. Put it on the Mac as
  /var/tmp/perf/gl.sh and run it as root; it uses asuser.sh and perfwin.
  - For each app, with and without GDK_GL=disable: median of 3 mapped times, PSS 2 s after
    the start, and the GL libraries in /proc/PID/maps.
- Apps checked as safe for the two lines (setenv before g_application_run, unsetenv in
  startup):
  - Mail: WebKit with hardware acceleration NEVER.
  - Terminal: VTE, GTK3, cairo only.
  - No GtkGLArea in any listed app.
- Others have uncommitted changes in diskutil, mail/main.c, settings (7 files) and
  terminal/window.c: check before editing.

## Next
1. Measure GDK_GL=disable on the PowerBook (a new session G4-BXC3-87AX was up at parking;
   not used). Run it for calculator, text and activity, plus one big app.
2. If it saves time or memory, add to each listed app's main.c:
   `g_setenv("GDK_GL", "disable", FALSE);` before g_application_run, and
   `g_unsetenv("GDK_GL");` first thing in its startup handler (as Photos does).
   The apps: Calculator, Notes, Reminders, Stickies, Voice Memos, Text, Terminal, Disk Utility,
   Activity Monitor, Archive Utility, Mail, Calendar, Contacts, Settings, Today, Pictures.
3. Re-measure reopen times on the PowerBook with the new builds, Notes especially.
4. Coordinator: apply or hand on the Dock patch; the Appearance builder: Adwaita import in the
   theme CSS.

## Files (all uncommitted)
- apps/calculator/{linger.h,main.c,Makefile}
- apps/notes/{linger.h,main.c,notes.h,window.c,Makefile}
- apps/stickies/{linger.h,stickies.c,Makefile}
- apps/text/{linger.h,main.c,text.h,window.c,Makefile}
- scripts/perf/{gtkstart.c,measure.sh}
- shell/g4-compositor.c: my select deadline from before, left for the effects builder.
- Tests and tools: overlay/.shchk/utils/linger/
  - test.sh, shelltest.sh, build.sh, gl.sh, reopen.sh, glvm.sh, mesa.sh, textrepro.sh, dbg.sh
  - shell/g4-shell.c
