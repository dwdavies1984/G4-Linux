# The screen changing size: what g4-shell and g4-compositor need

For the shell and compositor builders, from the g4-wm work of 17 December (plan-27,
"Games and full screen").

**Why it happens.** An SDL game switches mode to go full screen (Chromium B.S.U.: 800x600)
and back when it quits. The same happens with a projector, or a size chosen in Displays.

**What X tells us.** The root window gets a ConfigureNotify with the new size (GDK:
GdkScreen "size-changed"). Xlib's DisplayWidth/DisplayHeight stay at the old size unless
XRRUpdateConfiguration() is called on RRScreenChangeNotify, so take the size from the
event. SDL changes the size twice in quick succession (at start and at quit), so wait about
300 ms after the last change before redrawing anything costly.

**g4-wm follows it now.** Full-screen, zoomed and snapped windows refit. The others are
fitted to the new size, on every Space: made smaller if too large, moved wholly onto the
screen if they fit. Each is given its place back when the screen returns to the size it
was arranged at, unless it was moved meanwhile. The work area follows the struts. In the
VM, with chromium-bsu going full screen at 800x600 and quitting, every window came back to
the pixel (overlay/.shchk/games/sdl-fullscreen.sh). To test the same way: a nested
`Xephyr -resizeable` and `xrandr -s 800x600`, then back (apps/wm/tests/wmtest.py,
t_screen_restore).

## g4-shell (shell/g4-shell.c and its headers)

It reads the size once, at start (g4-shell.c:4908, SW and SH), and nothing follows a
change. On a change, after updating SW and SH:

1. **Wallpaper.** `picture()` (glass.h:19-23) cuts the wallpaper to SW x SH, and
   `picture_for_screen()` takes the large/ copy above 1024x768: make `wall` again.
   `put_on_root()` (g4-shell.c:290) makes an SW x SH pixmap for `_XROOTPMAP_ID`: make a
   new one at the new size, set the property (the compositor follows it), then free the
   old pixmap.
2. **Menu bar.**
   - The window is SW x BAR (4422): resize it.
   - `bar_glass = frost(0, 0, SW, BAR, ...)` (4353) and the hairline (4362): frost again
     and redraw.
   - Its strut (`set_strut`, 233: the range ends at SW - 1): set
     `_NET_WM_STRUT_PARTIAL` again.
3. **Dock.**
   - The window: x 0, y SH - DOCK_H - DOCK_UP, width SW (655); `dock_win_x()` (641) and
     `dock_win_y()`: move and resize it.
   - Its glass, `frost(x, y, w, DOCK_H, ...)` (657): frost again.
   - Its strut (233): set it again.
   - The minimise targets (`_NET_WM_ICON_GEOMETRY`, from (SW - dock_w)/2 and
     SH - DOCK_H - DOCK_UP, 4519): set them again.
4. **Hot corners** (hotcorners.h:39, 100): their windows sit at SW - 1 and SH - 1, so
   move them. The pointer test (74, 107) reads SW and SH as it runs, which is fine once
   they're current.
5. **Launchpad** (launchpad.h): the grid comes from SW and SH (322-328), and `lp.back` is
   SW x SH (496) and `lp.small` SW/4 x SH/4 (454). Drop the kept surfaces and lay it out
   again when it next opens. If it is open, close it.
6. **Screenshots** (capture.h): the root capture is SW x SH (295), and the floating
   thumbnail sits at SW + 8, SW - th.w - 14 and SH - th.h - 14 (369, 535-539). These read
   SW and SH as they run. If the Command-Shift-5 toolbar or a selection is up, cancel it.
7. **Notifications** (notify.h): move the banners on screen to the new top right.
8. **Search** (search.h:1958) and **Stacks** (stacks.h:452-584, 867) work out their
   places when they open. Close them if they are open.
9. **The volume and brightness bezel** (3826) is placed as it shows, which is fine.

Test: in the Xephyr above, after `xrandr -s 800x600` check that the menu bar is 800 wide,
the Dock is centred at the bottom, `_NET_WM_STRUT_PARTIAL` is right, and the
`_XROOTPMAP_ID` pixmap is 800x600. Then check all of it again on the way back.

## g4-compositor (shell/g4-compositor.c)

It already follows the root's ConfigureNotify in part (3157-3163): sw and sh, the
viewport and projection, root_tex dropped, scene_ok = 0 and a full redraw.

1. **The overlay window** is resized by the X server itself. I checked this in a
   resizable Xephyr, from 1024x768 to 800x600 and back: the overlay followed the root both
   ways. The GLX drawable follows it. Nothing to do.
2. **scene_tex** (3086: `new_texture(sw, sh)`, attached to scene_fbo) is made once and
   never again. Make it again at the new size, attach it again, and check the
   framebuffer's completeness before turning scene_ok back on.
3. **root_tex** is made again at the next draw (1117). Until g4-shell sets a new
   `_XROOTPMAP_ID`, though, `root_pixmap` is still the old size, and
   `copy_rect(root_pixmap, ..., sw, sh)` reads past a smaller pixmap: BadMatch. Copy at
   most the pixmap's own size (read its geometry when the property changes), and draw
   again when the new pixmap comes.
4. **The backdrops.** `bd_desk` is made again when bd_w or bd_h differ from sw and sh
   (2085-2090), which is right. `bd_bar` is keyed on its height only (2108) but is sw
   wide: key it on sw too.
5. **Spaces and Mission Control.** `sp.half` and `sp.quarter` are made again when sp.fw
   differs from sw, and the thumbnails dropped (1850-1856), which is right. The overview's
   layout is worked out from sw and sh as it draws. If Mission Control or the Spaces bar
   is open, close it: its targets were for the old size.
6. **Setting itself aside** for a full-screen window (fills_screen) uses sw and sh. After
   a change, check it again when the game's window is configured to the new size (its
   ConfigureNotify).
7. Window textures follow on their own (ConfigureNotify, resized: free_pixmap). The cube
   and the overview take sw and sh as they draw.

Test: `apps/wm/tests/run.sh comp` style, with the compositor on llvmpipe in the resizable
Xephyr. `xrandr -s 800x600` and back, and screenshots each time: no strips of the old
size, the wallpaper whole, the kept scene right after the change.

## The default for games (not set)

SDL_VIDEO_X11_XRANDR=0 keeps SDL from changing the mode. SDL2 2.32 and SDL3 3.4 both read
it, and SDL 1.2 games run on SDL2 here (sdl12-compat). XVidMode is gone from SDL2 2.32's
code and from SDL3, so SDL_VIDEO_X11_XVIDMODE does nothing.

With it set, Chromium B.S.U.'s window filled the 1024x768 screen, but the game still drew
at its 800x600, in the bottom left corner (out/g4-wm/games-no-xrandr.png). Without it, the
game switches to 800x600 and fills the screen (games-as-it-is.png); on the PowerBook's
panel that is scaled up, and a G4 draws 40% fewer pixels. With g4-wm (and, once done,
g4-shell and g4-compositor) following the change, the desktop comes back as it was. So
the mode switch is kept: no line in g4-session for now.
