# Compositing on the Radeons: why the Radeon 9200 was slow, and what to do

For the effects builder (shell/g4-compositor.c), 17 December. Research only. The Mac
mini isn't connected, so the measurements in section 4 are still to make.

## 1. What the compositor asks of GL, and what r200 does with it

Mesa Amber's r200 (mesa-21.3.9, src/mesa/drivers/dri/r200) does everything
g4-compositor uses in hardware. None of the compositor's paths falls back to software:

| The compositor uses | r200 |
|---|---|
| GL_TEXTURE_RECTANGLE_ARB everywhere | yes, NV_texture_rectangle, natively (R200_TXFORMAT_NON_POWER2) |
| GLX_EXT_texture_from_pixmap, rectangle target | yes, r200SetTexBuffer2: the pixmap's own buffer, no copy |
| GL_CLAMP_TO_EDGE | yes (the border fallback is only for GL_CLAMP with a border colour) |
| The corner mask: GL_TEXTURE1, MODULATE, ALPHA8/INTENSITY8 | yes: 6 units, ARB_texture_env_combine |
| Blending, scissor, quads, polygons | yes |
| The Genie mesh (glMap2/glEvalMesh2) | evaluated by Mesa on the CPU, then ordinary vertices (15x15: cheap) |
| EXT_framebuffer_object (scene, glass, Spaces) | yes. On Amber (DRI2) GLX_MESA_copy_sub_buffer is there, so the kept scene isn't used |
| GLX_MESA_query_renderer: video memory | yes (radeonQueryRendererInteger, VRAM in MB) |

So nothing in the compositor sends r200 to software. Neither the smooth corners nor
rectangle textures are the cost: the frame times were the same with corners on and off.
Power-of-two textures, plain alpha, or no multitexture would not help.

Two costs are real but small:
- Each glXBindTexImageEXT asks X for the pixmap's buffer again (DRI2 GetBuffers, a round
  trip). That's a millisecond or so per bind, and binds happen only on damage.
- The kernel's "radeon_cs_ioctl: Failed to parse relocation -4" is EINTR: a command
  submission interrupted by a signal. The compositor sets no periodic signals (only
  SIGUSR1 and SIGUSR2, by hand), so this is from killing it, as was suspected.

## 2. The cause: video memory at 1920x1080 on a 32 MB card

The mini drove a 1920x1080 screen from a 32 MB Radeon 9200. Every full-screen 32-bit
buffer there is 7.9 MiB (3.0 MiB at 1024x768). Colour and depth buffers must be in
video memory. Textures may sit in GTT (system memory), and r200 then fetches them across
the bus every time it draws.

| Full-screen buffer | 1920x1080 | 1024x768 |
|---|---|---|
| X's scanout (the screen) | 7.9 | 3.0 |
| The compositor's back buffer | 7.9 | 3.0 |
| Its depth and stencil buffer, unasked for (see 3a) | 7.9 | 3.0 |
| root_tex, the wallpaper copied in | 7.9 | 3.0 |
| bd_desk, the glass's backdrop (when the glass is used) | 7.9 | 3.0 |
| **Subtotal, before a single window** | **39.5 MiB** | **15 MiB** |

At 1080p, the first three alone take 24 of the card's 32 MB. The wallpaper and every
window's picture end up in GTT, and are fetched across the bus at each redraw. The bus
is PCI, not AGP: our GRUB line has `radeon.agpmode=-1`. That is at best about 100 MB/s,
so a full redraw at 1080p (at least 8 MB of wallpaper plus the windows) costs 100 to
250 ms. When buffers move between video and system memory as it fills, it spikes
further. That matches the 150–1600 ms seen, with or without smooth corners.

At 1024x768 (the iBook G4s, and a mini on a smaller display), the same set is 15 MB and
fits, with room for the windows. The 12-inch PowerBook's NV34 has the same 32 MB at
1024x768, and it holds 30 fps.

## 3. The plan: compositing that fits the card (option 1 of the brief)

The compositor's code paths are already fine for r200 in hardware. What it needs is
discipline about memory.

a. **No depth or stencil buffer, on every GPU.** The FBConfig asks for no depth
   (g4-compositor.c:3134). glXChooseFBConfig sorts configs with a larger depth first,
   so fc[0] very likely has a 24/8 depth-stencil buffer the compositor never uses. Pick
   the config whose GLX_DEPTH_SIZE and GLX_STENCIL_SIZE are 0 (r200 offers one, and so
   does nouveau). That saves a full-screen buffer of video memory on every Mac,
   including the 12-inch: 3 MB of its 32.

b. **The wallpaper by texture-from-pixmap.** Bind `_XROOTPMAP_ID`'s pixmap as windows
   are bound, rather than copying it into root_tex with XShmGetImage (1117-1118). That
   saves a full-screen texture and a read back from X at start and on each wallpaper
   change. Keep root_tex only where TFP is off.

c. **A budget, from the card's own size.** Ask the card how much video memory it has:
   `glXQueryCurrentRendererIntegerMESA(GLX_RENDERER_VIDEO_MEMORY_MESA)`, which both
   Amber and today's Mesa answer. Let S be the screen's size in bytes, and need =
   S x (scanout + back + wallpaper) + 2S for the windows on show, + S with the glass.
   - need under 85% of the memory: full effects.
   - over that without the glass: a light mode with no glass backdrops (bd_desk and
     bd_bar), no blur, Mission Control without the Spaces thumbnails (sp.half,
     sp.quarter, thumbs), corners and shadows kept (they cost nothing in memory).
   - over even then: don't composite. Exit, and say why in the log. g4-session keeps
     effects off; g4-wm's own fallback is in 3f.

   On a 32 MB card that gives full effects at 1024x768, light at about 1280x1024, and
   none at 1920x1080. A later mini with 64 MB at 1080p gets the light mode.

d. **Partial redraws.** These are already there: on Amber the compositor copies only
   what changed (GLX_MESA_copy_sub_buffer). An idle desktop and small updates then touch
   little texture memory, even with textures in system memory. Effects (Genie, the
   cube, the overview) are the full-screen frames, and they need (a) to (c).

e. **AGP rather than PCI.** Try `radeon.agpmode=4` (then 2, then 1) on a mini or an
   iBook G4 against today's -1. -1 was chosen for safety on Apple's UniNorth AGP. If
   AGP holds up on the r200 Macs, the bus to system memory is several times faster, and
   so is anything that doesn't fit. This is a per-model decision, made by g4-graphics
   or the installer, never for everyone.

f. **If a composited r200 still can't hold 30 fps at 1024x768 after (a) to (e)**: stay
   uncomposited, and have g4-wm draw the minimise as outlined rectangles zooming to the
   Dock (Mac OS 9's zoom rectangles, XOR on the root, a dozen frames). It costs nothing
   on any chip.
   - A Genie through XRender is possible: horizontal strips of a snapshot, each
     composited with its own scale. But it needs a picture of the desktop under it,
     which is compositing by another name, and EXA on r200 does transforms with
     software fallbacks. Not worth it.
   - Fades likewise need what's under the window.

## 4. To measure, the next time a Radeon 9200 Mac connects (Help)

1. `RADEON_DEBUG=fall g4-compositor --debug`: expect no software fallbacks. Any "fallback"
   line overturns section 1.
2. The frame times (--debug) at 1920x1080 and at 1024x768 (`xrandr -s`). Expect the
   1024x768 ones to be roughly ten times shorter.
3. Where the buffers are: /sys/kernel/debug/dri/0/radeon_vram_mm and radeon_gtt_mm while
   an effect plays. Expect the windows in GTT at 1080p, and in VRAM at 1024x768.
4. The same with (a) applied as a test build. One buffer fewer should already show at
   1080p.
5. `radeon.agpmode=4`, one boot, with its owner's agreement: stable? And the frame times
   again.
6. The card's memory (glxinfo -B "Video memory"): 32 MB in the first mini; the late 2005
   1.5 GHz mini has 64.

## 5. The Radeon 9600 and 9700 (and the iBook G4's 9550)

- **The driver.** The aluminium 15- and 17-inch PowerBooks have the Mobility 9600 (M10)
  or 9700 (M11); the late iBook G4s have the 9550. All are RV350 or RV360, which the
  kernel names "RV350". Today's Mesa (26.2.7) draws them with gallium r300, and our
  build has it: r300_dri.so is in the build root, VIDEO_CARDS radeon. r300 is GL 2.1,
  with rectangle textures, framebuffer objects and GLSL, so the full effects.
- **Memory.** These PowerBooks have 64 or 128 MB of video memory, which is enough at
  their 1280x854 to 1680x1050 (by the budget in 3c).
- **Detection (branding/system/g4-graphics).** It picks right:
  - the kernel's family RV280 (the Radeon 9200 of the mini and most iBook G4s), like
    R100 to RS300, goes to Mesa Amber over DRI2;
  - RV350 and later go to today's Mesa over DRI3. xf86-video-ati uses EXA on these
    chips: glamor is off below R600, and its default is DRI2 without glamor. Our
    `Option "DRI" "3"` turns DRI3 on all the same, and xf86-video-ati 22.0.0's DRI3 has
    an EXA path (radeon_dri3.c: exaMoveInPixmap). That's what today's Mesa needs, as it
    has no DRI2. Not yet seen on hardware: check the X log ("DRI3 enabled") and
    `glxinfo -B` (renderer "ATI RV350", not llvmpipe) on the first 9600.
  - One fragility: the family comes from dmesg's "initializing kernel modesetting (...)"
    line. That's fine at start-up, which is when it runs. Were it ever run later, the
    line could have scrolled out of the ring buffer, and an r200 would get today's Mesa,
    which means software. A fallback from the PCI id would close that: 0x5960-0x5967
    and 0x5c61/0x5c63 are RV280; 0x4e50-0x4e56 and 0x4150-0x4157 are RV350.
- **Effects by default.** g4-session's gpu_proven trusts only the NV34 today. Add
  RV350/r300 once one aluminium PowerBook has run the effects at 30 fps.
