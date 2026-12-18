#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""g4-wm with the real menu bar and Dock (g4-shell, a copy built for the VM): its struts
make the work area; windows get Dock icons (_NET_WM_ICON_GEOMETRY); a click on a Dock
icon minimises the window in front into the Dock (XIconifyWindow) and brings it back
(_NET_ACTIVE_WINDOW); the menu bar's Window menu zooms (_NET_WM_STATE). Screenshots of the
whole desktop go to out/g4-wm/. Run by run.sh shell (optionally with the compositor)."""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wmtest as w
from wmtest import check, wait_for, xdo

SHELL = w.T + '/shell/g4-shell'
COMP = w.T + '/comp/g4-compositor'


def icon_centre(s, c):
    g = s.prop(s.win(c), '_NET_WM_ICON_GEOMETRY')
    return (g[0] + g[2] // 2, g[1] + g[3] // 2) if g else None


def main():
    with_comp = '--comp' in sys.argv
    s = w.Session()
    s.start_x()
    # As g4-session does it: the shell first (its menu bar and Dock mapped with no window
    # manager yet), then g4-wm, which takes them in.
    sh = s.spawn([SHELL], 'g4-shell')
    time.sleep(3)
    s.start_wm()
    ok = True
    comp = None
    try:
        check(wait_for(lambda: len([c for c in s.clients() if '_NET_WM_WINDOW_TYPE_DOCK' in
                                    [s.name(a) for a in (s.prop(s.win(c), '_NET_WM_WINDOW_TYPE') or [])]]) >= 2, 20),
              'the menu bar and Dock are up')
        time.sleep(1)
        wa = s.prop(s.root, '_NET_WORKAREA')[:4]
        print('      work area', wa)
        check(wa[1] > 0 and wa[1] + wa[3] < w.SH, 'the menu bar and Dock reserve their room')
        if with_comp:
            comp = subprocess.Popen([COMP], stdout=open(w.T + '/comp.log', 'w'), stderr=subprocess.STDOUT,
                                    start_new_session=True)
            time.sleep(1.5)
        s.spawn([w.GTK, 'normal', 'A GTK Window'], 'sg')
        a = s.find('A GTK Window')
        s.spawn(['xterm', '-geometry', '72x20', '-title', 'Terminal Window'], 'sx')
        b = s.find('Terminal Window')
        check(wait_for(lambda: icon_centre(s, b) is not None, 5), 'the Dock says where its icon is')
        fa, fb = s.geom(s.frame(a)), s.geom(s.frame(b))
        for f in (fa, fb):
            check(f[1] >= wa[1] and f[1] + f[3] <= wa[1] + wa[3], 'between the menu bar and Dock: %r' % (f,))
        check(wait_for(lambda: s.active() == b), 'the terminal in front')
        time.sleep(1.5)
        s.shot('desktop-shell' + ('-comp' if with_comp else ''))
        # Its Dock icon, clicked while it's in front: into the Dock.
        x, y = icon_centre(s, b)
        xdo('mousemove', x, y)
        time.sleep(0.3)
        xdo('click', 1)
        check(wait_for(lambda: s.wm_state(b) == 3, 5), 'Dock click: minimised into the Dock')
        check(wait_for(lambda: s.active() == a), 'the GTK window in front now')
        time.sleep(0.6)
        xdo('click', 1)
        check(wait_for(lambda: s.wm_state(b) == 1 and s.viewable(b), 5), 'Dock click again: back')
        check(wait_for(lambda: s.active() == b), 'and in front')
        check(sh.poll() is None, 'g4-shell still running')
        check(s.wm.poll() is None, 'g4-wm still running')
        time.sleep(1)
        s.shot('desktop-shell-after' + ('-comp' if with_comp else ''))
        # Full screen, Catalina's way: the real menu bar brought over it at the top edge,
        # staying while one of its menus is open.
        bar = [c for c in s.clients() if '_NET_WM_WINDOW_TYPE_DOCK' in
               [s.name(a) for a in (s.prop(s.win(c), '_NET_WM_WINDOW_TYPE') or [])] and s.geom(c)[1] == 0][0]
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'add,fullscreen'])
        check(wait_for(lambda: s.geom(b) == (0, 0, w.SW, w.SH)), 'the terminal full screen')
        above = lambda: s.stacking().index(bar) > s.stacking().index(b)
        xdo('mousemove', 600, 400)
        check(wait_for(lambda: not above()), 'the menu bar under it')
        xdo('mousemove', 600, 0)
        check(wait_for(lambda: above()), 'the pointer at the top: the menu bar over it')
        time.sleep(0.5)
        xdo('mousemove', 245, 10)          # the Window menu
        xdo('click', 1)
        time.sleep(0.8)
        xdo('mousemove', 260, 60)
        time.sleep(0.6)
        check(above(), 'its Window menu open: it stays')
        s.shot('fullscreen-reveal' + ('-comp' if with_comp else ''))
        xdo('key', 'Escape')
        xdo('mousemove', 600, 400)
        check(wait_for(lambda: not above(), 3), 'menu closed, pointer away: under again')
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'remove,fullscreen'])
    except w.Fail as e:
        print('FAIL', e)
        ok = False
    finally:
        if comp:
            comp.terminate()
        s.stop()
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
