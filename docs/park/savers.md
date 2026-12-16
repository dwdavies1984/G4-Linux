# Screen savers: parked 17 December, 07:45

Nothing is committed. Only the files listed below have changed. The tree builds without
warnings: apps/savers and apps/lock natively (forge VM); apps/savers and saverbench in
the PowerPC build root (before Tasman was removed; rebuild there to confirm).

## Done and verified

**Tasman removed** (Dylan: "tasman one looks bad").
- apps/savers/tasman.c and tasman.saver deleted (not staged).
- Its mentions are gone from:
  - apps/savers/Makefile, apps/savers/saver.h (comment), .gitignore;
  - scripts/tests/savers.sh, scripts/tests/saverbench.c (comment), out/savers/gallery.sh;
  - overlay/.shchk/savers.sh and savers-be.sh;
  - overlay/g4linux/savers/savers-1.ebuild and metadata.xml;
  - docs/plan-27.md (its row says Tasman was tried on the 12-inch and dropped).
- Tasman screenshots deleted from out/savers.
- overlay/g4linux/savers/Manifest is now stale: run `bin/forge overlay` (or
  out/savers/pack-savers.sh) before the next package build.

**Aurora is the lock screen's default, with drift where it can't run**
(apps/lock, a small change):
- saver.c: a new `instead()`. `choose()` calls it when the chosen saver's .saver file
  says OpenGL=yes and the session has no 3D, or when the saver isn't installed. It runs
  drift, or goes black only if drift is missing too. The file's header comment says so.
- settings.c: the default is `.saver = "aurora"` (and its comment).
- lock.conf: `saver=aurora`, with a note that drift runs when a saver can't.
- SAVERS.md: drift and the savers in apps/savers are described, the OpenGL=yes
  paragraph now says drift runs instead of black, and the example says `saver=aurora`.
- Verified in the forge VM (no /dev/dri) with out/savers/lock-fallback.sh:
  - saver=aurora logs "the aurora saver needs 3D, which this session hasn't: drift
    instead", and drift runs;
  - saver=nosuch logs "there's no saver …: drift instead".
- Builds warning-free natively. Not yet built in the PowerPC build root.

**What drawing costs on the 12-inch's NV34** (scripts/tests/saverbench.c, three runs).
Milliseconds for one pass over a 1024x768 screen:

| What | ms |
|---|---|
| glClear (colour) | 8.1 |
| glClear (depth) | 8.0 (scissor is honoured: 1.8 for a quarter) |
| Plain opaque quad | 4.2 |
| Depth-only quad | 4.2 |
| Any blended layer | about 8.4–8.7 |
| One texture, MODULATE/REPLACE | 5.8 (cube map REPLACE 4.6; power-of-two 1:1 5.7) |
| Classic GL_ADD | 9.5 |
| COMBINE ADD_SIGNED | 12.3 |
| Two texture units | 12.2 (each extra unit about +6) |
| Fog | about +11 (MODULATE plus fog: 16.7) |
| Rectangle texture, 1:1 | 8.7 (1.25 texels a pixel: 9.3) |
| Crossfade, two passes (rectangle) | 18.6 |
| Crossfade, one pass, two textures | 19.3 |
| 1000 additive 24-pixel sprites, with their upload | 2.5 for all |
| 256 KB of vertices uploaded | 0.7 |
| 27,000 vertices with cube-map texgen | 2.5 a pass (no texgen: 0.6) |
| glCopyTexSubImage2D, 512x384 | 1.05 |

- **glCopyTexSubImage2D gives BLACK on the NV34**, into RGB or RGBA textures (it's right
  on llvmpipe). Reading the screen back with glReadPixels is right. So no half-resolution
  layers made by copying: use FBOs if wanted (fbotest says they work on NV34), or skip
  them.
- **Composited versus full screen** (flipbench), a frame that only clears:
  - in a window, composited: 19.8 fps (50 ms a frame, 48 in glFinish);
  - full screen (the compositor stands aside, as under the lock screen): 30 fps with swap
    interval 2, 1 or 0, and when shown by copying.
- The first fps table (Aurora 12.8, Glass 17.7, …) was taken in composited --test
  windows, so it carries the compositor's cost. saver.c's --test now goes full screen
  when the screen is no bigger than the window, so it measures what the lock screen
  sees. "Before" and "after" therefore differ in method as well as code; say so.
- One full-screen-at-map run (the first saverbench) showed 1.3–2 s frames that didn't
  recur. Watch for it when trying the savers with --test.

**Other changes to apps/savers/saver.c** (built and tested on the PC):
- --test goes full screen as above (_NET_WM_STATE_FULLSCREEN before mapping).
- `S.copy_present` and `present()`: shows frames with glXCopySubBufferMESA, paced by
  glXWaitForMscOML (never a page flip). Off unless set; only saverbench sets it so far.
- `saver_fullscreen()` and `saver_swap_interval()` (for saverbench).

## In progress

**Photos' processor bursts.** The "before" measurement on the PowerBook (installed
Photos, 62 s, `top -b -d 2`) was running at parking time: see the end of this file. No
code changes for it yet. The plan:
1. Cache screen-size copies in ~/.cache/g4linux/saver-photos (XDG_CACHE_HOME), keyed
   by a hash of path, size, mtime and screen size, as JPEG quality 90. Cap it at about
   500 files, removing the oldest.
2. Decode JPEGs at libjpeg's own scale. In size-prepared, ask for exactly
   ceil(w/d) x ceil(h/d) for the d in 1, 2, 4, 8 whose output is at least 0.9 x the
   screen (cover). gdk-pixbuf then picks that scale_denom and does no extra rescale.
   - Drop the "cover however it's turned" doubling.
   - Upload the result as it is (rectangle textures take any size).
3. Run the reader thread at nice 19 and SCHED_IDLE (setpriority on gettid,
   pthread_setschedparam).
4. Pace the work: feed the loader 16 KB at a time with short sleeps (about 25% of a
   core), and convert rows to words in chunks. Ask for the next picture as soon as one
   is taken (as now), so there are about 10 s to do it slowly.
5. Measure with out/savers/photos-top.sh, passing the new build as $1: a cold-cache run,
   then a warm one.

**30 fps for Aurora, Southern Cross and Glass G4.** Not started in code. The plan, from
the costs above (the frame budget is about 30 ms; GPU estimates for each):

- **Aurora** (now roughly: clear 8 + two additive curtains 8 + glow ribbons 4 + the rest;
  own processor time 14.7 ms):
  - No glClear. The far curtain's strip, extended with black rows above and below so it
    covers the screen, is drawn opaque (one texture, MODULATE: 5.9). The near curtain is
    added over its band (about 3.9).
  - Glow ribbons narrower (0.85 → 0.65); sparks a little fewer and smaller (rate 70 → 55,
    growth x3.2 → x2.4).
  - Processor: tables for the ribbons' width and alpha by trail index (no powf); a fast
    inverse square root; fold angles turned step by step (no sinf/cosf per point);
    sparks' swirl noise refreshed every 2nd–4th frame per spark.
  - Expected: about 18 ms GPU, about 5 ms processor.
- **Southern Cross** (now: clear 8 + Milky Way added 8.7 + stars and glows on two units):
  - No glClear. The Milky Way band, extended to ±90° (texture clamped to black in
    latitude), is drawn opaque, 5.9.
  - Glows, rays and the Magellanic Clouds on one unit (no twinkle). The twinkle unit
    only for star cores.
  - Expected: about 12 ms.
- **Glass G4** (now: depth clear 8 + cube background 4.6 + four passes over a
  27,000-vertex mesh, the glass on two units):
  - Mesh: link the marching-squares segments into loops, simplify them
    (Douglas–Peucker, about 0.02 units) and ear-clip the faces (bridging the 4's hole).
    That gives about 3–4k vertices instead of 27k.
  - Depth: a scissored glClear(DEPTH) of the glass's projected bounding box (about 35%:
    about 2.8 ms).
  - Back faces on one unit (stripes only, darker).
  - Floor reflection on one unit, its fade from a static per-vertex alpha array instead
    of the second unit's texgen.
  - Expected: about 17 ms.
- **The adaptive level** (all savers): replace `S.strain` with `S.level`, 0–3.
  - It starts where the chip can hold 30 fps: NV34 3 (full), r200/RV2xx 1, r300+ 3,
    unknown 2.
  - Down a step if fps stays under 27 for 3 s; then no step up for 20 s.
  - Up a step only when below 3: sample one frame with glFinish before and after every
    3 s; if it takes under 20 ms twice in a row, step up.
- **Then:** tests (scripts/tests/savers.sh), the PowerPC build root
  (`bin/forge br /var/db/repos/g4linux/.shchk/savers.sh`), and one saver at a time on the
  PowerBook (at most a run a minute) for the before/after table.

## fps so far

No new saver figures yet: the redesign above isn't written. The only new numbers are the
bench costs and flipbench (above).

## Exact next steps

1. Photos: cache, scaled JPEG decode, low-priority paced reader (plan above). Measure
   cold and warm with photos-top.sh. Compare with the "before" figures below.
2. Aurora, Southern Cross and Glass G4 changes, and the level controller (plan above).
3. Native tests, the PowerPC build, `bin/forge overlay` for the Manifest, then the
   PowerBook runs. Report the before/after table, noting that "before" was composited.
4. Build apps/lock in the PowerPC build root too.

## Where things are

- **scripts/tests/saverbench.c** (new): the bench; named flipbench, it times frames instead.
- **out/savers/:**
  - photos-top.sh: the PowerBook processor measurement;
  - lock-fallback.sh: the g4-lock fallback test (VM);
  - gallery.sh, pack-savers.sh, be-xvfb.sh.
- **overlay/.shchk/:** savers.sh (builds the savers and saverbench for PowerPC),
  savers-be.sh, savers-ebuild.sh; sources copied to overlay/.shchk/savers/src and
  tests/.
- **PowerBook, /var/tmp/savers-test:** saverbench, flipbench, photos-top.sh, top.txt and
  photos.log. Only files are left there: every run ended by itself (timeout 14, timeout
  62, top -n 32), and nothing is running.
- **VM:** my leftover Xvfb servers (:71–:73) are stopped. :5, :77 and :78 aren't mine.

## Photos "before" (installed Photos, 62 s, whole system, top every 2 s)

Measured 07:41, on the 12-inch PowerBook. ~/Pictures is empty there, so it showed
/usr/share/g4linux/wallpapers: eight JPEGs of 43–66 KB.

- **Whole system busy** (100 − idle), 31 samples: **average 18.3%, peak 62.6%** (the
  first sample, at start-up).
- **Samples, in order:** 63 15 12 11 13 18 13 15 18 17 19 17 16 16 18 21 15 16 17 17 18
  16 15 19 15 20 15 16 16 16 33.
- **The photos process:** average 6.7%, peak 29.3%.
- **Photos' own --debug:** 29.8 / 20.8 / 29.6 fps (frames 31–43 ms with glFinish). That
  was the installed build, in a composited window.

These wallpapers are small, so they don't show the bursts Dylan saw with big pictures.
For a fair "after", also try a folder of a few big photos: set G4_SAVER_FOLDER, or put
them in ~/Pictures, only if Dylan agrees.

---

# Finished 17 December, 08:30 (after the commit 3b8c3d4)

All measured on the 12-inch PowerBook under `saver-host --cover`. That is an
override-redirect black window over the whole screen, marked _NET_WM_BYPASS_COMPOSITOR
as g4-lock's cover is, so the compositor stands aside. The saver is started in it with
`--window` and runs at SCHED_IDLE and nice 19, then is stopped as g4-lock stops it.

| Saver | Before (installed build) | After (level 3 from the start) | A whole frame now |
|---|---|---|---|
| Aurora | 17.3 fps, stepping down to 20.1 | 28.4 (first 5 s, with start-up), then 29.6 | 5.7 ms |
| Southern Cross | 29.8 / 29.7 | 29.9 / 29.6 | 2.3 ms |
| Glass G4 | 27.1 / 28.6 | 28.7 (first 5 s), then 29.6 | 3.2 ms |
| Photos | 29.7 / 29.5 / 29.8 | 29.7 / 29.5 / 29.6 | — |

- The "after" runs show about 1 late frame in 5 s. Half of that is the start-to-finish
  timing frame (one every 10 s with --debug).
- "Before" used the old --debug, which did a glFinish every frame, so it reads a little
  low. The first table (composited --test windows) also carried the compositor's cost.

Photos with six big pictures (4–5k JPEGs and a 2560 PNG), 62 s, top every 2 s, whole
system:

| | Whole system, average | Whole system, peak | The photos process |
|---|---|---|---|
| Before | 24.4% | 98.5%, with bursts of 40–62% at each picture | 20.5% average, 87% peak |
| After, cache empty | 13.6% | 39.3% at start-up, then 28% at most | 10.6%, 29.7% |
| After, cache warm | 9.7% | 44.1% at start-up, then 23% at most | 5.8%, 23.7% |

What changed since parking:
- **Level:** S.level 0–3 steps down below 27 fps and back up when a timed frame takes
  under 20 ms.
- **--debug:** no longer serialises every frame. It counts late frames and samples a
  whole frame now and then. --profile gives each part's cost.
- **Aurora:**
  - the far curtain is opaque and untextured, its black rows just past the screen's
    edges, so there's no clear;
  - the rays texture is magnified rather than minified;
  - sparks fewer and smaller; glow ribbons narrower;
  - tables instead of powf; fast inverse square root; spark noise refreshed every
    fourth step.
- **Southern Cross:** the band is extended to the poles and drawn opaque (no clear);
  glows and rays on one texture unit.
- **Glass G4:**
  - 2,494 vertices (loops traced, simplified, faces ear-clipped);
  - no depth buffer (sides before faces); the backdrop as coloured vertices; the floor
    reflection on one unit with per-vertex fade; back faces on one unit.
- **Photos:** the cache (XDG_CACHE_HOME/g4linux/saver-photos), JPEGs at libjpeg's own
  scale, the reader at SCHED_IDLE and nice 19, paced reading and conversion.
- **Tests:** scripts/tests/saver-host.c has the --cover mode. overlay/g4linux/savers/
  Manifest is regenerated. The PowerPC savers, lock, saverbench and saver-host build
  warning-free.
- **Lesson for the Dock:** on NV34 a textured layer stretched far past the screen was
  the single biggest cost (Aurora's frame went from about 30 ms to 6 ms without it).
  Clears and depth cost 8 ms a screen each.
