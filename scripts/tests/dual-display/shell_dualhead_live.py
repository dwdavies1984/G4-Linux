# SPDX-License-Identifier: GPL-2.0-or-later
"""The main display changed while g4-shell runs (forge VM, Xorg's dummy driver, two RandR
outputs): another output made primary (what Settings > Displays does when the white bar is
dragged to another display), then the displays swapped round with the screen the same size.
The menu bar and the Dock must follow each time. Then Settings' Displays pane, for a picture.
   python3 shell_dualhead_live.py SHELL WM SETTINGS"""
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from own_procs import start, stop_all
from Xlib import display, Xatom

SHELL, WM, SETTINGS = sys.argv[1:4]
T = '/tmp/g4-dual-display'
BR = [d for d in ('/home/dylandavies.guest/work/buildroot-ppc', '/home/dylandavies.linux/work/buildroot-ppc') if os.path.isdir(d)][0]
os.makedirs(T + '/home', exist_ok=True); os.makedirs(T + '/run', exist_ok=True); os.chmod(T + '/run', 0o700)
dpy_n = ':189'
env = dict(os.environ, DISPLAY=dpy_n, HOME=T + '/home', XDG_CONFIG_HOME=T + '/home/.config', XDG_RUNTIME_DIR=T + '/run',
           XDG_DATA_DIRS=BR + '/usr/share:/usr/share', G4_ROOT=BR, NO_AT_BRIDGE='1', LANG='C.UTF-8')
fails = 0


def check(ok, what):
    global fails
    print(('ok   ' if ok else 'FAIL ') + what)
    fails += not ok


def xr(*a):
    subprocess.run(['xrandr'] + list(a), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def bars(d):
    root = d.screen().root
    A = lambda n: d.intern_atom(n)
    out = []
    for c in root.get_full_property(A('_NET_CLIENT_LIST'), Xatom.WINDOW).value:
        w = d.create_resource_object('window', c)
        t = w.get_full_property(A('_NET_WM_WINDOW_TYPE'), Xatom.ATOM)
        if t and A('_NET_WM_WINDOW_TYPE_DOCK') in t.value:
            g = w.get_geometry()
            p = w.translate_coords(root, 0, 0)
            out.append((-p.x, -p.y, g.width, g.height))
    return sorted(out, key=lambda g: g[3])     # the menu bar first, then the Dock


conf = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dummy.conf')
procs = [start(['Xorg', dpy_n, '-config', conf, '-noreset', '-nolisten', 'tcp', '-novtswitch', '-sharevts',
                           '-logfile', T + '/xorg-live.log'], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)]
time.sleep(3)
try:
    xr('--newmode', '1024x768_d', '65', '1024', '1048', '1184', '1344', '768', '771', '777', '806')
    xr('--newmode', '1280x1024_d', '108', '1280', '1328', '1440', '1688', '1024', '1025', '1028', '1066')
    xr('--addmode', 'DUMMY0', '1024x768_d'); xr('--addmode', 'DUMMY1', '1280x1024_d')
    xr('--fb', '2304x1024', '--output', 'DUMMY0', '--mode', '1024x768_d', '--pos', '0x0', '--primary',
       '--output', 'DUMMY1', '--mode', '1280x1024_d', '--pos', '1024x0')
    procs.append(start(['dbus-run-session', '--', SHELL], env=env, stdout=open(T + '/shell-live.log', 'w'), stderr=subprocess.STDOUT))
    time.sleep(6)
    procs.append(start([WM], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(3)
    d = display.Display(dpy_n)
    b = bars(d)
    check(b and b[0][:3] == (0, 0, 1024) and 0 <= b[1][0] and b[1][0] + b[1][2] <= 1024,
          'DUMMY0 (left, 1024x768) primary: the menu bar and Dock on it: %r' % (b,))
    xr('--output', 'DUMMY1', '--primary')
    time.sleep(3)
    b = bars(d)
    check(b and b[0][:3] == (1024, 0, 1280) and 1024 <= b[1][0] and b[1][1] + b[1][3] == 1024,
          'DUMMY1 made primary (as Displays does): they move to it: %r' % (b,))
    xr('--output', 'DUMMY1', '--pos', '0x0', '--output', 'DUMMY0', '--pos', '1280x0')
    time.sleep(3)
    b = bars(d)
    check(b and b[0][:3] == (0, 0, 1280) and b[1][0] + b[1][2] <= 1280,
          'the displays swapped round, the screen the same size: they follow DUMMY1 to the left: %r' % (b,))
    # g4-wm too: a window zoomed on the main display (now the left one, 1280x1024) fills it
    # between the menu bar and the Dock, not the old left display's 1024x768.
    subprocess.run(['xdotool', 'mousemove', '640', '500'], env=env)
    procs.append(start(['xterm', '-title', 'ZoomMain', '-geometry', '40x10'], env=env))
    time.sleep(2.5)
    subprocess.run(['wmctrl', '-r', 'ZoomMain', '-b', 'add,maximized_vert,maximized_horz'], env=env)
    time.sleep(1.5)
    geo = subprocess.run(['xdotool', 'search', '--name', 'ZoomMain', 'getwindowgeometry'], env=env, capture_output=True, text=True).stdout.split()
    try:
        gx, gy = [int(v) for v in geo[geo.index('Position:') + 1].split(',')]
        gw, gh = [int(v) for v in geo[geo.index('Geometry:') + 1].split('x')]
    except (ValueError, IndexError):
        gx = gy = gw = gh = -1
    # (xdotool's position counts the frame oddly: the size is the measure. 1280x1024 less the
    # menu bar, the Dock's room and the title bar: as the static tall-main case gives.)
    check(gx >= 0 and gx + gw <= 1280 and gw >= 1270 and 900 < gh <= 1024 - 22 - 52,
          'g4-wm zooms on the main display as it now is: %r' % ((gx, gy, gw, gh),))
    subprocess.run(['import', '-window', 'root', T + '/live-after.png'], env=env)
    # Settings' Displays pane: the white bar on the main display's picture.
    procs.append(start(['dbus-run-session', '--', SETTINGS, 'displays'], env=env,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(8)
    subprocess.run(['import', '-window', 'root', T + '/live-settings.png'], env=env)
    print('pictures:', T + '/live-after.png', T + '/live-settings.png')
    check(open(T + '/shell-live.log').read().count('CRITICAL') == 0, 'no GTK criticals from g4-shell')
finally:
    stop_all(procs)
    time.sleep(1)
print('%d failed' % fails)
sys.exit(1 if fails else 0)
