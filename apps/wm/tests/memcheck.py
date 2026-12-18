#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Does g4-wm's memory stay put over a long session? A plain build (no sanitizers),
2000 windows opened and closed in rounds, GTK windows with titles and icons among them,
workspaces switched and windows minimised; its resident memory after each round."""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wmtest as w

def main():
    s = w.Session()
    s.start_x()
    s.start_wm()
    plain = os.environ['G4WM_BIN']
    print('g4-wm', plain)
    sizes = []
    for r in range(10):
        p = s.spawn([sys.executable, w.HERE + '/xclient.py', 'stress', '200'], 'mstress')
        p.wait(60)
        g = [s.spawn([w.GTK, 'normal', 'Round %d window %d' % (r, i)], 'mgtk%d' % i) for i in range(4)]
        time.sleep(1.2)
        for c in list(s.clients()):
            s.message(c, 'WM_CHANGE_STATE', 3)
        time.sleep(0.2)
        for c in list(s.clients()):
            s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
        for d in (1, 2, 3, 0):
            s.message(0, '_NET_CURRENT_DESKTOP', d, 0)
            time.sleep(0.05)
        for p in g:
            p.kill()
            p.wait()
        time.sleep(0.5)
        sizes.append(w.rss(s.wm.pid))
        print('round %d: %d kB, %d windows managed' % (r + 1, sizes[-1], len(s.clients())), flush=True)
    s.stop()
    growth = sizes[-1] - sizes[2]
    print('growth after warming up (rounds 3 to 10): %d kB' % growth)
    return 0 if growth < 512 else 1

if __name__ == '__main__':
    sys.exit(main())
