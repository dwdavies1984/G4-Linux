# SPDX-License-Identifier: GPL-2.0-or-later
"""g4-shell's full-screen and pop-up windows on the main display, wherever it sits (forge VM,
Xorg's dummy driver): with the main display on the right (1024x768 at 1280,0, a 1280x1024
display on its left), Launchpad, Search, a stack from the Dock and the screenshot toolbar
(with its picking window) must each open on the main display, not at the screen's top left.
   python3 shell_popups.py SHELL WM          (run by scripts/tests/dual-display.sh)"""
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from own_procs import start, stop_all
from Xlib import display, X, Xatom
from Xlib.ext import shape

SHELL, WM = sys.argv[1:3]
T = '/tmp/g4-dual-display'
BR = [d for d in ('/home/dylandavies.guest/work/buildroot-ppc', '/home/dylandavies.linux/work/buildroot-ppc') if os.path.isdir(d)][0]
for d in ('/home', '/home/Documents', '/home/Downloads', '/run'):
    os.makedirs(T + d, exist_ok=True)
os.chmod(T + '/run', 0o700)
for i in range(3):     # (something in the folders, so their stacks have a picture to show)
    open(T + '/home/Documents/note-%d.txt' % i, 'w').write('G4\n')
    open(T + '/home/Downloads/file-%d.txt' % i, 'w').write('G4\n')
dpy_n = ':190'
env = dict(os.environ, DISPLAY=dpy_n, HOME=T + '/home', XDG_CONFIG_HOME=T + '/home/.config', XDG_RUNTIME_DIR=T + '/run',
           XDG_DATA_DIRS=BR + '/usr/share:/usr/share', G4_ROOT=BR, NO_AT_BRIDGE='1', LANG='C.UTF-8',
           XDG_DOCUMENTS_DIR=T + '/home/Documents', XDG_DOWNLOAD_DIR=T + '/home/Downloads')
MAIN = (1280, 0, 1024, 768)
fails = 0


def check(ok, what):
    global fails
    print(('ok   ' if ok else 'FAIL ') + what)
    fails += not ok


def xr(*a):
    subprocess.run(['xrandr'] + list(a), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def shown(d):
    """The mapped windows at the top of the stack: {id: (x, y, w, h)}."""
    out = {}
    for w in d.screen().root.query_tree().children:
        try:
            a = w.get_attributes()
            if a.map_state != X.IsViewable:
                continue
            g = w.get_geometry()
            if g.width > 4 and g.height > 4:
                out[w.id] = (g.x, g.y, g.width, g.height)
        except Exception:
            pass
    return out


def on_main(g):
    x, y, w, h = g
    return MAIN[0] <= x and x + w <= MAIN[0] + MAIN[2] and MAIN[1] <= y and y + h <= MAIN[1] + MAIN[3]


def opened(d, before, what):
    time.sleep(2.5)
    new = {k: g for k, g in shown(d).items() if k not in before}
    check(new and all(on_main(g) for g in new.values()), '%s: on the main display: %r' % (what, sorted(new.values())))
    return new


def g4_open(what):
    subprocess.run(['xprop', '-root', '-f', '_G4_OPEN', '8s', '-set', '_G4_OPEN', what], env=env)


conf = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dummy.conf')
procs = [start(['Xorg', dpy_n, '-config', conf, '-noreset', '-nolisten', 'tcp', '-novtswitch', '-sharevts',
                           '-logfile', T + '/xorg-popups.log'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)]
time.sleep(3)
try:
    xr('--newmode', '1024x768_d', '65', '1024', '1048', '1184', '1344', '768', '771', '777', '806')
    xr('--newmode', '1280x1024_d', '108', '1280', '1328', '1440', '1688', '1024', '1025', '1028', '1066')
    xr('--addmode', 'DUMMY0', '1280x1024_d'); xr('--addmode', 'DUMMY1', '1024x768_d')
    xr('--fb', '2304x1024', '--output', 'DUMMY0', '--mode', '1280x1024_d', '--pos', '0x0',
       '--output', 'DUMMY1', '--mode', '1024x768_d', '--pos', '1280x0', '--primary')
    procs.append(start(['dbus-run-session', '--', SHELL], env=env, stdout=open(T + '/shell-popups.log', 'w'),
                                  stderr=subprocess.STDOUT))
    time.sleep(6)
    procs.append(start([WM], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(3)
    d = display.Display(dpy_n)
    xdo = lambda *a: subprocess.run(['xdotool'] + [str(v) for v in a], env=env)

    before = shown(d); g4_open('launchpad'); opened(d, before, 'Launchpad')
    g4_open('launchpad'); time.sleep(1.5)                     # (closed again)

    before = shown(d); g4_open('search'); opened(d, before, 'Search')
    xdo('key', 'Escape'); g4_open('search'); time.sleep(1.5)

    before = shown(d); g4_open('screenshot'); opened(d, before, 'the screenshot toolbar and its picking window')
    xdo('key', 'Escape'); time.sleep(1.5)

    # A stack: a folder in the Dock, clicked (the folders sit at its right, before the Trash).
    dock = None
    for c in d.screen().root.get_full_property(d.intern_atom('_NET_CLIENT_LIST'), Xatom.WINDOW).value:
        w = d.create_resource_object('window', c)
        t = w.get_full_property(d.intern_atom('_NET_WM_WINDOW_TYPE'), Xatom.ATOM)
        if t and d.intern_atom('_NET_WM_WINDOW_TYPE_DOCK') in t.value and w.get_geometry().height > 40:
            dock = w
    p = dock.translate_coords(d.screen().root, 0, 0)
    dx, dy = -p.x, -p.y
    rects = dock.shape_get_rectangles(shape.SK.Bounding).rectangles
    right = max((r.x + r.width for r in rects), default=dock.get_geometry().width) + dx
    bottom = max((r.y + r.height for r in rects), default=dock.get_geometry().height) + dy
    found = False
    for k in range(2, 8):
        before = shown(d)
        xdo('mousemove', right - 30 - 44 * (k - 1), bottom - 30); time.sleep(0.4); xdo('click', 1)
        time.sleep(2.5)
        new = {i: g for i, g in shown(d).items() if i not in before and g[3] > 60}
        if new:
            found = True
            check(all(on_main(g) for g in new.values()), 'a stack from the Dock: on the main display: %r' % (sorted(new.values()),))
            xdo('key', 'Escape')
            break
    check(found, 'a folder in the Dock opened its stack')
    subprocess.run(['import', '-window', 'root', T + '/popups.png'], env=env)
    d.close()
except Exception as e:
    check(False, 'the test itself: %r' % (e,))
finally:
    stop_all(procs)
    time.sleep(1)
print('%d failed' % fails)
sys.exit(1 if fails else 0)
