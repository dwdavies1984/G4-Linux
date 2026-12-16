# Parked: screenshots and recording, Search, Stacks (g4-shell, G4 Linux 27 "Tasman")

Parked 2026-12-17 on the coordinator's word (usage). Nothing committed.

## State of the tree

- Builds natively in the forge VM (x86-64, GCC, GTK 3.24.49) with `-Wall -Wextra`: **0 warnings**
  (`bin/forge run scripts/tests/shell-u27.sh build`).
- Builds for PowerPC in the build root (`bin/forge br /var/db/repos/g4linux/.shchk/u27b.sh`,
  `-O2 -pipe -mcpu=7450 -maltivec`): **make exit 0, 0 warnings**. g4-shell, g4-login, g4-welcome
  and g4-store all build (g4-shell is 467 KB, a 32-bit big-endian PowerPC ELF).
- **Nothing has been run on a screen yet.** All of it compiles; none of it has been tested.

## Files

New:
- `shell/capture.h` (~2450 lines): Cmd-Shift-3/4/5, the region/window picker, the Catalina-style
  toolbar with Options, the floating thumbnail, saving, the timer, screen recording through ffmpeg,
  click rings, the menu-bar stop button, the mic list and level meter, and the root key grabs
  (`grab_desktop_keys`, `desktop_key`).
- `shell/search.h` (~1820 lines): Search (Cmd-Space). A Catalina-style wide field with a list and a
  preview pane. Programs (from /Applications and menu.conf/menu.d/App Store), System Settings panes,
  a calculator, unit conversion, files and folders from the home index, and the web (DuckDuckGo).
  The index keeps `~/.cache/g4linux/search.db`, is walked by a thread at nice 19 with idle I/O,
  and is kept current by inotify. The magnifier menu-bar item is here too.
- `shell/stacks.h` (~1240 lines): folders in the Dock. Catalina-style fan and grid, a composed
  stack icon, Files' thumbnail cache (filled when empty), a GFileMonitor, the right-click menu
  (Sort by / Display as / View content as / Open / Remove from Dock), drops onto the Dock's right
  end (XDND, text/uri-list), and `dock_save()` writing ~/.config/g4linux/dock.conf.
- `shell/shutter.wav`: 0.26 s, 22 kHz mono, synthesised. `shell/make-shutter.py` makes it.
- `scripts/tests/shell-u27.sh`: the native test harness (build, home, start [fx], shot, x, stop,
  log), on Xvfb :83 with g4-wm and the build root's data.
- `overlay/.shchk/u27/` (a copy of shell/), `overlay/.shchk/u27b.sh` (the PPC build),
  `overlay/.shchk/u27chk.sh` and `u27chk2.sh` (checks of what the build root has).
- `out/shell-u27/bench/codecs.sh` and `codecs2.sh`: the encoder benchmark.

Changed:
- `shell/g4-shell.c`:
  - `Item` gains `Stack *stack`, with forward declarations for the stack functions.
  - `item_free` frees the stack.
  - `layout_dock` draws a rule before the right-hand end (folders and Trash).
  - `on_dock_draw` draws the drop marker.
  - `click_item` opens a stack.
  - `item_menu` appends the stack menu.
  - `update_windows` inserts visiting programs at `right_start()`.
  - `make_dock` reads `Folder=`, `Sort=`, `Display=`, `View=` and calls `stacks_accept_drops()`.
  - The three headers are included after notify.h.
  - `make_bar` adds the stop button first on the right, and the magnifier before notifications.
  - `on_root_event` calls `desktop_key()`; `_G4_OPEN` accepts `search` and `screenshot`.
  - New `on_any_event`: a global filter that grabs the keys again on MappingNotify.
  - `main` calls `grab_desktop_keys()`.
  - CSS for `.g4-search entry`.
  - The header comment.
- `shell/Makefile`: pkg-config adds `xcomposite xext`; g4-shell's rule depends on the three new headers.

## Findings that shaped it

- **Build root:** ffmpeg 8.1.3 is there and in the image (VLC pulls it in), with x11grab, alsa,
  mpeg4 and aac. It has **no libx264**, and it's built with **`--disable-asm`**: no AltiVec in
  ffmpeg on the G4. Also present: libcanberra 0.30 (pulled in only by vim's sound support and
  gnubg), aplay and arecord (alsa-utils, in the system set), libXi, and libXtst.
- **Sound:** played with `aplay -q DATA/sounds/shutter.wav` through `run()`, so g4-shell links
  no new library.
- **Encoder benchmark.** The VM is a native i7-10700K. Run with `-cpuflags 0`, one thread, on
  1024x768 frames of a busy desktop. Cost per frame:

  | Encoder | ms per frame | Note |
  |---|---|---|
  | mpeg4 q5 | 24.3 | about 16 of that is BGR→YUV conversion |
  | qtrle (QuickTime Animation) | 5.7 | |
  | zmbv | 12.1 | tiny files |
  | ffvhuff | 16.2 | |
  | x264 ultrafast | 18.1 | not available on the G4 |

  Scaled to a 1.5 GHz G4 (about 12 times slower), full-screen MPEG-4 live would run at about 3 fps.
- **`rec_plan()` in capture.h:**
  - On PowerPC, MPEG-4 is encoded live only up to 1500 px/s per MHz (small parts of the screen).
  - Anything bigger records QuickTime Animation at up to 4500 px/s per MHz. That is about 8 fps
    for the 12" screen at 1.5 GHz and 6 fps at 1 GHz. It is made into an .mp4 after stopping,
    by `nice -n 19 ffmpeg`, and the menu bar says "Saving…" meanwhile.
  - Elsewhere: 15 fps for a part, 10 for the whole screen, encoded live.
  - Overrides in ~/.config/g4linux/screenshot: `Encode=live|later`, `Fps=`.
  - Encoder settings: mpeg4 `-q:v 5 -bf 0 -mbd simple -g fps*10 -threads 1`; aac 64k mono.
  - **These numbers are estimates.** They need measuring on the PowerBook.
- **g4-settings takes the pane as a plain argument** (`g4-settings wifi`), not `--pane`.
  search.h uses that. Its pane table is copied from apps/settings/main.c, so keep the two in step.
- **Keys:**
  - Mod4+Shift+3/4/5, each with and without Control.
  - Mod4+Space.
  - Mod4+Control+Escape.
  - Each is grabbed with the Lock and Num Lock variants; the Num Lock mask is read as g4-wm reads it.
  - None clash with g4-wm (Mod4+Mod1+…, M, W, H, Tab, `) or the compositor (F9–F11).
  - GTK has no default accelerators on these. IBus uses Super+Space, but G4 Linux doesn't run it.

## Next steps, in order

1. (Done: the PPC build is warning-free. Re-run `u27b.sh` after any change.)
2. Native tests: `scripts/tests/shell-u27.sh home && … start`. Then use xdotool
   (`key super+shift+3`, `super+shift+4` with a mouse drag, `space`, `super+shift+5`,
   `super+space` then type, clicks on Downloads and Documents in the Dock) and take shots to
   out/shell-u27/. Run once with `start fx` (g4-compositor) for window shots with shadows.
   Things most likely to need fixing:
   - whether the GtkEntry in Search's POPUP window gets focus and a caret under the seat grab;
   - the toolbar's keyboard grab when there's no picker;
   - the stack fan's shape without the compositor;
   - the Options menu's re-grab after the menu closes.
3. Recording test in the VM: record a part and the whole screen. Check that the .mp4 lands on
   the Desktop, then the thumbnail, then the stop button. Force `Encode=later` to test the
   qtrle-then-encode path. The VM has no sound card, so the mic list and meter are untested;
   try `modprobe snd-aloop` if that's allowed.
4. Drag-and-drop test: a small GTK drag source plus xdotool, dropping a folder on the Dock's
   right end. Then check ~/.config/g4linux/dock.conf.
5. Copy shell/ to overlay/.shchk/u27 again and rebuild on PPC after any fixes.

## Integration still needed (not done)

- **`shell/dock.conf` defaults:** add these before `[Trash]`, then refresh the
  `scripts/tests/shell-u27.sh build` copy:
  ```
  [Downloads]
  Folder=xdg:DOWNLOAD
  Sort=added
  Display=fan
  View=stack

  [Documents]
  Folder=xdg:DOCUMENTS
  Sort=added
  Display=auto
  View=stack
  ```
  Anyone with their own ~/.config/g4linux/dock.conf won't get these until they drag the
  folders onto the Dock.
- **The ebuild** (overlay/g4linux/shell, which would become shell-9):
  - install the shutter sound: `insinto /usr/share/g4linux/sounds; doins shutter.wav`;
  - RDEPEND `media-video/ffmpeg[X,alsa]` (recording) and `media-sound/alsa-utils` (aplay);
    both are already in the image through VLC and the system set;
  - no new DEPEND: libXcomposite and libXext are already listed.
- **Releases:** forge/overlay.sh packs shell/, so the new headers and the WAV go with it.
  Check that the tarball includes `*.h` and `*.wav`.
- **Possibly:** a "Screenshot" entry in the Programs menu (`g4-shell --open screenshot`) and
  one for Search (`--open search`).
- **Possibly:** ffmpeg with AltiVec. out/ff-alti.tar.xz and out/ff-build.sh show someone
  started a build with the PowerPC Ports patches; it would make live encoding possible on more
  of the screen.
