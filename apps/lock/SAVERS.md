# Writing a screen saver for G4 Linux

A screen saver is a program of its own that the lock screen (`g4-lock`) runs while
the Mac is left alone. It draws into a window the lock screen gives it, and that's
all it does: it never sees the keyboard, the pointer or the password, and nothing it
does can unlock the screen or keep it from locking. The lock screen brings one, `drift`
(the wallpaper, drifting slowly), in `apps/lock/savers/drift.c`: a short example of
everything below. G4 Linux's own 3D ones (Aurora, the default; Southern Cross, Glass G4)
and Photos are in `apps/savers`, sharing `saver.c`.

## Where it lives

```
/usr/libexec/g4linux/savers/NAME          the program (executable)
/usr/libexec/g4linux/savers/NAME.saver    a description of it
```

`NAME` is lower case: letters, digits, `-` and `_`. The lock screen runs only
programs from this folder, never from a home folder. `blank` is a name of its own: no
program, a black screen.

`NAME.saver` is a few `key=value` lines:

```
[Saver]
Name=Drifting Wallpaper
Comment=Your wallpaper, drifting slowly.
OpenGL=no
```

`OpenGL=yes` says the saver needs 3D. Where there's none (no graphics driver, a
basic session started with Shift held at the login screen, or the
`g4linux.graphics=safe`, `basic` or `soft` start-up modes) the saver isn't run:
`drift` runs instead, which needs no 3D. So does it when the chosen saver isn't
installed. (If `drift` isn't there either, the screen goes black.)

## Choosing one

In `~/.config/g4linux/lock` (a future System Settings will write these):

```
screen-saver=5         minutes without use before it begins (0: none)
saver=aurora           which one (the default)
saver-on-battery=no    on battery the screen just goes black, unless this is yes
drift.speed=2          a saver's own settings: NAME.SETTING=value
```

## How it's run

```
NAME --window 0x2400007
```

with `G4_SAVER_WINDOW=0x2400007` in its environment too (the same window), and
`DISPLAY` as usual. Its own settings come as environment variables: `drift.speed=2`
in the lock file becomes `G4_SAVER_SPEED=2` (the part after the dot, in capitals,
with `-` as `_`). Read them with defaults: the person may have set none.

Standard input is `/dev/null`; standard output and error go to the session's log
(`~/.xsession-errors`).

## The window

- It's an ordinary window inside the lock screen's cover: the default visual, black,
  the size of the screen. Draw with Xlib, cairo, OpenGL (GLX on that window), or
  anything else that can draw into an X window.
- Watch it for `ConfigureNotify` (select `StructureNotifyMask`): a screen plugged in
  while locked makes it bigger. Select `ExposureMask` if you don't redraw every frame.
- Need another visual (a different depth for OpenGL, say)? Make a child window of it
  with that visual, the same size, and draw there. Never make a top-level window.
- Don't map, unmap, move, raise or change any other window; don't grab the keyboard,
  pointer or server; don't change the screen's mode, gamma or DPMS.
- When the window goes, you're done: exit on a `BadWindow` error or `DestroyNotify`.

## Being stopped

- Someone is back: the saver is frozen at once (`SIGSTOP`), its window is destroyed,
  then it's sent `SIGTERM` and `SIGCONT`. Exit promptly on `SIGTERM`. A second later
  it's killed (`SIGKILL`), and so is its whole process group.
- Exit status 3 means "I can't run here" (no OpenGL, say): the screen goes black and
  the saver isn't started again until the next time. Exit 0 also leaves the screen
  black.
- Any other end (a crash) and it's started again, three times a minute at most; then
  black.

## Being a good citizen on a G4

The lock screen protects itself, and the Mac, from a saver:

- It runs with `SCHED_IDLE` and `nice 19` (only time nothing else wants), in a process
  group of its own, first in line if memory runs out (`oom_score_adj` 1000).
- Using the whole processor for a minute, or more than 256 MB of memory, gets it
  killed, and the screen goes black.
- If the lock screen itself is held up for 8 seconds (a saver that grabbed the X
  server, say), a watchdog kills the saver.

So aim well under those. A G4 is 1 to 1.8 GHz with 512 MB to 2 GB of memory: draw at
a modest frame rate (15 to 30 fps is plenty for something gentle), keep pictures on
the X server or the graphics chip rather than sending them each frame, and sleep
between frames rather than spinning. On a 12-inch PowerBook the screen is 1024x768.

## Trying one

Run it in a window of your own, or under the lock screen:

```
printf 'screen-saver=10s\nsaver=NAME\nsaver-on-battery=yes\nrequire-password=never\n' > ~/.config/g4linux/lock
```

then leave the Mac alone for ten seconds (move the mouse to stop it). `drift --window
0xID --test` draws for three seconds and exits, for a quick look in any window.
