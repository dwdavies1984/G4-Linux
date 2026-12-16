# Parked: Notes, Reminders, Stickies, Voice Memos (G4 Linux 27 Tasman)

Parked 2026-12-17. Nothing committed. Nothing left running in the forge VM.

## Done and verified

**Notes (apps/notes, g4-notes): working.**
- Files: notes.h, store.c (SQLite), editor.c (the rich-text view), window.c, main.c, Makefile, g4-notes.desktop, g4-notes.png.
- Storage: SQLite (the build root has 3.53.4) at ~/.local/share/g4linux/notes/notes.db, with pictures in pictures/ (the original plus a view- copy up to 380 px). Recently Deleted keeps notes for 30 days. The settings file is ~/.config/g4linux/notes.ini.
- Features: three panes (folders, notes, note), pinned notes under a "Pinned" heading, sorting by date edited, date created or title, and search across every folder. Formatting: title, heading, subheading, body, monostyled, bulleted, dashed and numbered lists, and checklists (round boxes that tick when clicked). Lists indent 0 to 3 levels. Bold, italic, underline and strikethrough. Pictures go in by drag and drop, by paste or from the toolbar. Undo and redo cover formatting too, because they work from snapshots. Notes save 0.7 s after each change. Export as text or as HTML with the pictures embedded. Ctrl and Super shortcuts follow Catalina's.
- Verified in the VM (Xvfb with g4-wm and the G4 theme, 1024x768): scripted steps, real xdotool typing and clicks, export, undo and redo.
- PowerPC build-root build: warning-free (`-mcpu=7450 -maltivec`). Run it again now that the icon exists, so `make install` and desktop-file-validate also run.
- Screenshots in out/catalina-apps/: notes-main, notes-scrolled, notes-styles, notes-keys, notes-search, notes-deleted. icons.png shows the four new icons.

**Icons:** notes, reminders, stickies and voicememos were added to branding/art/apps/make-icons.py. The SVGs and the 128/ and dock/ PNGs are rendered. The apps install their own copy to hicolor/128x128/apps/g4-APP.png; only Notes has its copy so far.

**Test tools** in overlay/.shchk/capps/:
- vm.sh: build, start, shot, stop and reset on Xvfb :93, with g4-wm, the Tasman wallpaper, a private D-Bus and the en_NZ locale.
- sync.sh copies apps/APP into src/APP. build.sh builds and installs in the build root.
- notes-keys.sh and notes-click.sh drive Notes with xdotool.
- stop.sh stops everything vm.sh started.
- probe.sh and probe2.sh report what the build root has: sqlite, libical 3.0.20, GStreamer 1.26 with alsasrc, opusenc, vorbisenc, oggmux, appsink and level. gst-plugins-base has USE `alsa ogg vorbis`; opus is media-plugins/gst-plugins-opus. The VM now has the GStreamer dev packages, desktop-file-utils and the en_NZ locale.

## In progress

**Reminders (apps/reminders):** reminders.h, store.c and daemon.c are written and compile warning-free on x86 against libical and GIO. Nothing else is written yet: there is no window.c, main.c, Makefile, .desktop or icon copy, so nothing builds or references it.
- store.c: one vdir folder per list (`displayname`, `color`, and one VTODO in each UID.ics), read and written with libical. Unknown properties are kept. It writes floating DUE (VALUE=DATE when all-day), a VALARM at the due time, STATUS, COMPLETED, PRIORITY, X-G4LINUX-FLAGGED and RELATED-TO for subtasks. It also has a file watcher and reload.
- daemon.c: `--daemon` owns org.g4linux.Reminders.Daemon. It notifies through org.freedesktop.Notifications with the actions Completed and "In an Hour" (a snooze), and the default action opens `g4-reminders --show UID`. Its state is kept in ~/.local/state/g4linux/reminders.ini. It retries every 30 s while no notification server is up.

**Stickies and Voice Memos:** not started. The design is settled:
- Stickies: undecorated windows with an RGBA visual when composited (g4-compositor blends ARGB windows; _NET_WM_WINDOW_OPACITY is ignored). A thin drag bar using begin_move_drag; double-click to collapse; colours with Ctrl+1–6; float on top plus translucent; notes kept in ~/.local/share/g4linux/stickies/stickies.ini; `--login` restores the notes only if Stickies was open at logout.
- Voice Memos: alsasrc → appsink. Our own timestamps go to appsrc → opusenc (voice, complexity 4, 32 kb/s) → oggmux → filesink, with a vorbisenc fallback. Pause is clean. Peaks are cached in ~/.cache. Playback uses playbin. Trim decodes, keeps the range and re-encodes through the same appsrc encoder. Files go to ~/Music/Voice Memos/*.opus. For tests use audiotestsrc, or ALSA's userspace `file` plugin with `infile`; the VM kernel has no snd-aloop.

## Next steps, in order

1. Reminders: write window.c (sidebar with search, 2×2 smart tiles for Today/Scheduled/All/Flagged, My Lists and Add List; a big coloured title and count; rows with a ring checkbox, inline title entry, due/notes line, flag and an info popover for date, time, priority, list and notes; subtasks with Ctrl+] and Ctrl+[; Show Completed). Then main.c (`--daemon` goes to daemon_run() before GTK starts; `--show UID`), Makefile (pkgs gtk+-3.0 libical), .desktop and a copy of the icon (branding/art/apps/128/reminders.png → apps/reminders/g4-reminders.png). Test the daemon with a Python fake notification server on the vm.sh bus.
2. Stickies (apps/stickies), then Voice Memos (apps/voicememos), each with screenshots.
3. Ebuilds modelled on overlay/g4linux/terminal/terminal-1.ebuild, plus metadata.xml:
   - notes-1: DEPEND gtk+:3[X], dev-db/sqlite:3.
   - reminders-1: gtk+:3[X], dev-libs/libical.
   - stickies-1: gtk+:3[X].
   - voicememos-1: gtk+:3[X], media-libs/gstreamer:1.0, media-libs/gst-plugins-base:1.0[alsa,ogg,vorbis]; RDEPEND adds media-plugins/gst-plugins-opus:1.0.
   - Add pack lines to forge/overlay.sh after `text`: `pack g4linux/notes "g4-notes-@PV@.tar.gz" "$ROOT/apps" notes`, and the same for reminders, stickies and voicememos. Then run `bin/forge overlay`.
4. Change Notes' Categories to `GTK;Utility;` (desktop-file-validate hints that Utility and Office are both main categories).

## Integration changes still needed (none applied)

- **apps-4.ebuild** (recommended, beside g4linux/music): add `g4linux/notes`, `g4linux/reminders`, `g4linux/stickies` and `g4linux/voicememos`. These become apps-5, with a comment line.
- **shell/menu.conf**: under [Writing and Pictures] add `Notes=g4-notes`, `Reminders=g4-reminders` and `Stickies=g4-stickies`. Under [Music and Video] add `Voice Memos=g4-run apps g4-voicememos`.
- **shell/store.conf**: add four groups (package=g4linux/..., category Writing and Pictures or Music and Video, icon=g4-notes and so on, open=g4-...).
- **branding/desktop/mimeapps.list**: no change.
- **branding/desktop/g4-session**, after the `g4-files --daemon` line:
  ```
  # Reminders' notifications at their times, and the Stickies left on the desktop.
  command -v g4-reminders >/dev/null && g4-reminders --daemon > /dev/null 2>&1 &
  command -v g4-stickies >/dev/null && g4-stickies --login > /dev/null 2>&1 &
  ```
- Optional: launchers in branding/desktop/applications/ for /Applications (branding ebuild bump), and Dock pictures (branding/art/apps/dock/*.png are rendered).
