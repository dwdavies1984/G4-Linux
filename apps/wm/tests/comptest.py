#!/usr/bin/env python3
"""g4-wm with g4-compositor (a copy built for the VM, allowed llvmpipe): does the
compositor see what it needs? The Genie on minimising and restoring, the cube on a
workspace switch, a full-screen window drawn straight to the screen, and no stalls.
Screenshots part-way through the effects go to out/g4-wm/. Not part of the main suite (it
needs the compositor's copy: run.sh comp)."""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wmtest as w
from wmtest import check, wait_for, xdo

COMP = os.environ.get('G4WM_COMP', w.T + '/comp/g4-compositor')


def main():
    s = w.Session()
    s.start_x()
    s.start_wm()
    log = open(w.T + '/comp.log', 'w')
    env = dict(os.environ, G4_EFFECTS_SLOW='4')
    comp = subprocess.Popen([COMP, '--debug'], stdout=log, stderr=subprocess.STDOUT, env=env, start_new_session=True)
    ok = True
    try:
        time.sleep(1.5)
        check(comp.poll() is None, 'the compositor runs: %s' % open(w.T + '/comp.log').read()[-500:])
        w.dock(s, 'Menu Bar', 0, 24, top=24)
        s.spawn([w.GTK, 'normal', 'Composited GTK'], 'cg')
        a = s.find('Composited GTK')
        s.spawn(['xterm', '-geometry', '70x18', '-title', 'Composited XTerm'], 'cx')
        b = s.find('Composited XTerm')
        time.sleep(1.5)
        s.shot('comp-windows')
        geo = [s.atom('_NET_WM_ICON_GEOMETRY')]
        s.win(b).change_property(geo[0], w.Xatom.CARDINAL, 32, [480, 700, 48, 48])
        s.d.flush()
        s.message(b, 'WM_CHANGE_STATE', 3)
        time.sleep(0.9)
        s.shot('comp-genie-mid')
        time.sleep(2.5)
        check(s.wm_state(b) == 3, 'minimised')
        s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
        time.sleep(3)
        check(s.viewable(b), 'restored')
        s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
        time.sleep(1.2)
        s.shot('comp-cube-mid')
        time.sleep(3)
        s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
        time.sleep(4)
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'add,fullscreen'])
        time.sleep(2)
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'remove,fullscreen'])
        time.sleep(2)
        s.shot('comp-after')
        check(comp.poll() is None, 'the compositor still runs')
        check(s.wm.poll() is None, 'g4-wm still runs')
        text = open(w.T + '/comp.log').read()
        for want in ('cube 0 -> 1', 'fills the screen', 'compositing again'):
            check(want in text, 'the compositor: "%s"' % want)
        print('compositor log:')
        print('\n'.join(l for l in text.splitlines() if 'frame' not in l and 'frames a second' not in l)[-2500:])
    except w.Fail as e:
        print('FAIL', e)
        ok = False
    finally:
        comp.terminate()
        s.stop()
    print('PASS' if ok else 'FAIL')
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
