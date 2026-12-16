# Screenshots and recording, Search, Stacks (g4-shell, G4 Linux 27 "Tasman")

Updated 2026-12-17: run on a screen and fixed. Ready for the PowerBook. Not committed.

## State

- `shell/capture.h`, `shell/search.h` and `shell/stacks.h`, included by g4-shell.c. They build
  with `-Wall -Wextra` and no warnings, natively (forge VM, GCC) and for PowerPC (build root,
  `-O2 -mcpu=7450 -maltivec`), together with the System Settings builder's edits to g4-shell.c.
- `shell/dock.conf`: Documents (`Display=auto`) and Downloads (`Display=fan`), both `View=stack`
  and `Sort=added`, on the right before the Trash.
- `overlay/g4linux/shell/shell-9.ebuild` (was shell-8; the packer names the tarball by version,
  so a version bump, not `-r1`):
  - installs `/usr/share/g4linux/sounds/shutter.wav`;
  - RDEPEND gains `media-video/ffmpeg[X,alsa]` and `media-sound/alsa-utils`.

  The Manifest has `g4-shell-9.tar.gz`, packed from shell/ as it was then. `bin/forge overlay`
  packs it again if shell/ changes (other builders are editing g4-shell.c).
- `scripts/tests/shell-u27.sh`: the test harness (build, home, start, shot, x, stop, log) on
  Xvfb :83 with g4-wm, using the build root's data. Stand-ins in /tmp/u27/bin note what
  things open with. Helper scripts are in out/shell-u27/bench/.

## Verified on a screen (forge VM, 1024x768): shots in out/shell-u27/

| | Shots |
|---|---|
| Desktop: magnifier at the menu bar's right; Documents and Downloads on the Dock's right | 00 |
| Search: keyboard focus, programs, a sum (`2*(3+4)^2` = 98), a conversion (30 °C = 86 °F) | 10–13 |
| Search: files newest first, a pane (wifi finds Wi-Fi), a picture's preview | 14–18 |
| Search opens: Return (`g4-settings wifi`); Command-Return reveals in Files; the web row (`g4-run web g4-browser https://duckduckgo.com/?q=…`) | (log) |
| Fan (Catalina's lean, picture prints, hover, "3 More in Files"); grid with scrolling; stack menu | 20–24 |
| A folder dragged onto the Dock's right end: drop marker; the new stack; dock.conf rewritten; survives a restart; Remove from Dock | 70–74 |
| Command-Shift-3 (thumbnail slides in; click opens g4-pictures) | 30, 31 |
| Command-Shift-4 (drag with size readout); Space for a window; window shot with the compositor | 32, 33, saved/ |
| Command-Control-Shift-3: no file, a 1024x768 image on the clipboard | (log) |
| Command-Shift-5 toolbar; Options menu; record a part or the screen; click rings | 40–54 |
| Stop from the menu bar or Command-Control-Escape; thumbnail with a play mark | 53 |
| `Encode=later`: QuickTime Animation into ~/.cache, MPEG-4 after, raw file removed | (log) |
| The 5-second timer: count down, then the shot without it | 58 |

## Fixed in this round

- **Keys held as a person holds them.** GDK grabs with XInput 2, and X refuses that while the
  hotkey's own core grab (XGrabKey) lasts. xdotool releases at once, which hid it. Also, keys
  went to whichever of g4-shell's windows had the X focus (the Dock under PointerRoot).
  - New `grab_hold()` in capture.h: the keyboard with owner_events off, the pointer with it on,
    retried every 25 ms until the key is let go.
  - Used by the picker, the toolbar, Search and the stacks.
- **The click after the Options menu closed was lost** (my re-grab ran before GTK's own
  ungrab). The re-grab now runs at idle.
- **Window shots with the compositor:** the shadow and the window's clip were drawn 30 px off
  (missing margin). The shadow is now a little deeper.
- **Search:**
  - the globe icon's path leaked a line across the list;
  - the selection jumped to the web row when the file results came late (it now stays on the
    first row unless you'd chosen one);
  - "wifi" found nothing (names are now also compared on letters and digits only);
  - Page Up and Page Down did nothing near the ends.
- **Stacks:**
  - things that came at the same moment are sorted by name as people count ("Draft 2"
    before "Draft 10");
  - the "More in Files" button had a refresh-like arrow; it now has a forward arrow.
- **The floating thumbnail** goes above the Dock if the Dock reaches under it.
- **Microphone (from the real-hardware finding):**
  - The built-in card (snd-powermac or snd-aoa: id, name or driver names Snapper, Tumbler,
    PMac, AOA and so on) gets `-af volume=20dB,alimiter=limit=0.9:level=false` in
    recordings. In "later" mode it's applied at the encode. A USB microphone gets none.
  - The mixer is never touched (its "Mic" is playback, and would howl).
  - Cost, measured on the PC with SIMD off and scaled to a G4:
    | Filter | Share of the processor |
    |---|---|
    | volume + limiter | about 0.3% |
    | speechnorm | about 1.7% |
    | dynaudnorm | about 2.5% (and it raises the hiss between words) |
    | AAC encoding itself | about 15% |
- **Meters:** there is now a live meter row in Options, under the microphone choices, as well
  as the toolbar's. Both show the level after the gain.

## Not verified

- **Microphone:** the forge VM has no sound card (no /proc/asound), so the microphone list,
  both meters and recording with sound are untested. On the PowerBook:
  1. Options › Microphone should list "Built-in Microphone".
  2. The meter should move with speech.
  3. A recording's sound should be at a normal level.
- **G4 speeds** for recording are estimates (rec_plan in capture.h; the earlier benchmark is in
  the commit's park note): MPEG-4 live only for small parts; otherwise QuickTime Animation at
  about 8 fps for the 12" screen at 1.5 GHz (6 at 1 GHz), encoded afterwards at nice 19.
  Worth timing on the PowerBook: a full-screen recording, and the "Saving…" time after it.
- **g4-compositor** won't run on Xvfb's software OpenGL. Window shots "with the compositor"
  were tested with out/shell-u27/bench/fakecm.c, which owns `_NET_WM_CM_S0` and redirects
  windows automatically. That is the same path g4-shell takes (XCompositeNameWindowPixmap).
- **The fan's arc** follows Catalina's (leaning towards the nearer screen edge). Without the
  compositor it's shaped from its own alpha over a copy of the screen under it; this was
  tested without a compositor only.

## Keys

| Key | Does |
|---|---|
| Command-Shift-3 | Screenshot of the whole screen |
| Command-Shift-4 | Drag out a part (Space for a window, Escape to cancel) |
| Command-Shift-5 | The toolbar |
| Control with any of these | To the clipboard instead of a file |
| Command-Space | Search |
| Command-Control-Escape | Stop recording |

No clash with g4-wm (its new Force Quit is Command-Option-Escape) or g4-compositor (F9–F11).

## Next, if wanted

- Search could put pictures under their own "Pictures" heading (they're under Documents now).
- A Programs-menu entry for the toolbar (`g4-shell --open screenshot`).
- ffmpeg with AltiVec (out/ff-alti.tar.xz shows a start) would allow live MPEG-4 for more of
  the screen.
