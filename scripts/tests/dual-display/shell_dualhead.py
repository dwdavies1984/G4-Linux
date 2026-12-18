# SPDX-License-Identifier: GPL-2.0-or-later
"""g4-shell and g4-wm on two displays (forge VM): an Xvfb screen of 2304x1024 split by RandR 1.5
monitors into a 1024x768 display and a 1280x1024 one, as a desktop G4 with an ADC panel and a
second monitor has them; RandR's primary output marks the main display. The menu bar and Dock
must sit on the main display, reserve their room there only, the wallpaper must cover each
display, and g4-wm's zoom must fill the main display between them. Cases: one display (as
before), the main display on the left, the main display on the right.
   python3 shell_dualhead.py SHELL WM            """
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from own_procs import start, stop_all
from Xlib import display, X, Xatom

SHELL, WM = sys.argv[1], sys.argv[2]
T = '/tmp/g4-dual-display'
BR = [d for d in ('/home/dylandavies.guest/work/buildroot-ppc', '/home/dylandavies.linux/work/buildroot-ppc') if os.path.isdir(d)][0]
os.makedirs(T + '/home', exist_ok=True); os.makedirs(T + '/run', exist_ok=True); os.chmod(T + '/run', 0o700)
fails = 0


def check(ok, what):
    global fails
    print(('ok   ' if ok else 'FAIL ') + what)
    fails += not ok


def run_case(name, size, monitors):
    """monitors: [(name, w, h, x, y, primary)]"""
    names = ['one', 'short-main', 'main-right', 'tall-main']
    dpy_n = ':%d' % (182 + names.index(name))
    env = dict(os.environ, DISPLAY=dpy_n, HOME=T + '/home', XDG_CONFIG_HOME=T + '/home/.config', XDG_RUNTIME_DIR=T + '/run',
               XDG_DATA_DIRS=BR + '/usr/share:/usr/share', G4_ROOT=BR, NO_AT_BRIDGE='1', GTK_OVERLAY_SCROLLING='0', LANG='C.UTF-8')
    procs = []
    # Xorg's dummy driver: real RandR outputs and CRTCs (DUMMY0, DUMMY1), as KMS gives a
    # Mac with two displays. (Xvfb takes no RandR monitors; GTK has no Xinerama.)
    conf = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'dummy.conf')
    procs.append(start(['Xorg', dpy_n, '-config', conf, '-noreset', '-nolisten', 'tcp', '-novtswitch', '-sharevts',
                                   '-logfile', T + '/xorg-%s.log' % name], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
    time.sleep(3)
    try:
        x = lambda *a: subprocess.run(['xrandr'] + list(a), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        x('--newmode', '1024x768_d', '65', '1024', '1048', '1184', '1344', '768', '771', '777', '806')
        x('--newmode', '1280x1024_d', '108', '1280', '1328', '1440', '1688', '1024', '1025', '1028', '1066')
        cmd = ['--fb', size]
        for i, (mn, w, h, mx, my, prim) in enumerate(monitors):
            o = 'DUMMY%d' % i
            x('--addmode', o, '%dx%d_d' % (w, h))
            cmd += ['--output', o, '--mode', '%dx%d_d' % (w, h), '--pos', '%dx%d' % (mx, my)] + (['--primary'] if prim else [])
        if len(monitors) == 1:
            cmd += ['--output', 'DUMMY1', '--off']
        x(*cmd)
        print('== %s: %s' % (name, subprocess.run(['xrandr', '--listmonitors'], env=env, capture_output=True, text=True).stdout.replace('\n', ' | ')))
        sh = start(['dbus-run-session', '--', SHELL], env=env, stdout=open(T + '/shell-%s.log' % name, 'w'), stderr=subprocess.STDOUT)
        procs.append(sh)
        time.sleep(6)
        wm = start([WM], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        procs.append(wm)
        time.sleep(4)
        d = display.Display(dpy_n)
        root = d.screen().root
        A = lambda n: d.intern_atom(n)
        docks = []
        for c in (root.get_full_property(A('_NET_CLIENT_LIST'), Xatom.WINDOW) or type('', (), {'value': []})).value:
            w = d.create_resource_object('window', c)
            t = w.get_full_property(A('_NET_WM_WINDOW_TYPE'), Xatom.ATOM)
            if t and A('_NET_WM_WINDOW_TYPE_DOCK') in t.value:
                g = w.get_geometry()
                p = g.root.translate_coords(w, 0, 0) if False else w.translate_coords(root, 0, 0)
                s = w.get_full_property(A('_NET_WM_STRUT_PARTIAL'), Xatom.CARDINAL)
                docks.append(((-p.x, -p.y, g.width, g.height), list(s.value) if s else None))
        main = [m for m in monitors if m[5]][0]
        mw, mh, mx, my = main[1], main[2], main[3], main[4]
        bar = [g for g in docks if g[0][3] < 40]
        dock = [g for g in docks if g[0][3] >= 40]
        check(len(bar) == 1 and len(dock) == 1, '%s: a menu bar and a Dock: %r' % (name, docks))
        if bar:
            (bx, by, bw, bh), bs = bar[0]
            check((bx, by, bw) == (mx, my, mw), '%s: the menu bar across the main display: %r' % (name, (bx, by, bw, bh)))
            check(bs and bs[2] == my + bh and bs[8] == mx and bs[9] == mx + mw - 1, '%s: its room at the main display\'s top: %r' % (name, bs))
        if dock:
            (dx, dy, dw, dh), ds = dock[0]
            check(mx <= dx and dx + dw <= mx + mw and my <= dy and dy + dh <= my + mh,
                  '%s: the Dock on the main display: %r' % (name, (dx, dy, dw, dh)))
            rh = d.screen().height_in_pixels
            check(ds and ds[3] >= rh - (my + mh) and ds[10] == mx and ds[11] == mx + mw - 1,
                  '%s: its room at the main display\'s foot, counted from the screen\'s: %r' % (name, ds))
        pm = root.get_full_property(A('_XROOTPMAP_ID'), Xatom.PIXMAP)
        if pm:
            g = d.create_resource_object('pixmap', pm.value[0]).get_geometry()
            check((g.width, g.height) == (d.screen().width_in_pixels, d.screen().height_in_pixels),
                  '%s: the wallpaper covers the whole screen: %dx%d' % (name, g.width, g.height))
        # g4-wm's zoom on the main display: between the menu bar and Dock.
        z = start(['xterm', '-title', 'Zoomed', '-geometry', '40x10+%d+%d' % (mx + 100, my + 100)], env=env)
        procs.append(z)
        time.sleep(2.5)
        subprocess.run(['wmctrl', '-r', 'Zoomed', '-b', 'add,maximized_vert,maximized_horz'], env=env)
        time.sleep(1.5)
        geo = subprocess.run(['xdotool', 'search', '--name', 'Zoomed', 'getwindowgeometry'], env=env, capture_output=True, text=True).stdout
        print('     zoomed:', ' '.join(geo.split()))
        subprocess.run(['import', '-window', 'root', T + '/%s.png' % name], env=env)
        print('     picture:', T + '/%s.png' % name)
        d.close()
    finally:
        stop_all(procs)
        time.sleep(1)


run_case('one', '1024x768', [('main', 1024, 768, 0, 0, True)])
run_case('short-main', '2304x1024', [('main', 1024, 768, 0, 0, True), ('second', 1280, 1024, 1024, 0, False)])
run_case('main-right', '2304x1024', [('second', 1280, 1024, 0, 0, False), ('main', 1024, 768, 1280, 0, True)])
run_case('tall-main', '2304x1024', [('main', 1280, 1024, 0, 0, True), ('second', 1024, 768, 1280, 0, False)])
print('%d failed' % fails)
sys.exit(1 if fails else 0)
