#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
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
        # Another workspace's window, parked (still mapped, below everything): not drawn over
        # this one; back, drawn in its place, its program not asked to draw it again.
        red = s.make('Parked Red', 200, 150, x=700, y=300, hints=dict(flags=w.Xutil.USPosition, x=700, y=300))
        s.win(red).change_attributes(background_pixel=0xd02020)
        s.win(red).clear_area()
        s.d.flush()
        rx, ry, rw, rh = s.geom(red)
        cx, cy = rx + rw // 2, ry + rh // 2
        is_red = lambda: w.look_px(s, cx, cy) == (0xd0, 0x20, 0x20)
        check(wait_for(is_red, 5), 'the red window drawn: %r' % (w.look_px(s, cx, cy),))
        d2 = w.display.Display(w.DPY)
        d2.create_resource_object('window', red).change_attributes(event_mask=w.X.StructureNotifyMask | w.X.ExposureMask)
        d2.sync()
        s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
        time.sleep(4)
        check(s.viewable(red), 'on desktop 2: the red window still mapped (parked)')
        check(not is_red(), 'and not drawn there: %r' % (w.look_px(s, cx, cy),))
        s.shot('comp-parked-away')
        s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
        time.sleep(1.2)
        s.shot('comp-parked-cube-back')
        time.sleep(3)
        check(wait_for(is_red, 3), 'back on desktop 1: drawn again: %r' % (w.look_px(s, cx, cy),))
        seen = []
        while d2.pending_events():
            e = d2.next_event()
            if e.type in (w.X.MapNotify, w.X.UnmapNotify, w.X.Expose):
                seen.append(e.type)
        check(not seen, 'no unmapping, mapping or Expose on the way: %r' % (seen,))
        d2.close()
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'add,fullscreen'])
        time.sleep(2)
        subprocess.run(['wmctrl', '-i', '-r', hex(b), '-b', 'remove,fullscreen'])
        time.sleep(2)
        s.shot('comp-after')
        # Snapping with the compositor: the see-through preview, mid-drag, and a split.
        s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
        time.sleep(0.5)
        fx, fy, fw, fh = s.geom(s.frame(a))
        xdo('mousemove', fx + fw // 2, fy + 12)
        xdo('mousedown', 1)
        for i in range(1, 9):
            xdo('mousemove', fx + fw // 2 + (2 - fx - fw // 2) * i // 8, fy + 12 + (300 - fy - 12) * i // 8)
            time.sleep(0.02)
        time.sleep(0.8)
        s.shot('comp-snap-preview')
        xdo('mouseup', 1)
        time.sleep(1)
        # Snap Assist's cards over the empty half, the desktop through them.
        check(w.assist(s) is not None, 'Snap Assist after the drag to the left')
        s.shot('comp-snap-assist')
        xdo('key', 'Escape')
        check(w.wait_for(lambda: w.assist(s) is None), 'Escape: put away')
        s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
        time.sleep(0.3)
        xdo('key', 'super+alt+Right')
        time.sleep(1)
        bx = s.geom(s.frame(b))[0]
        xdo('mousemove', bx - 3, 400)
        xdo('mousedown', 1)
        for i in range(1, 7):
            xdo('mousemove', bx - 3 + 15 * i, 400)
            time.sleep(0.02)
        xdo('mouseup', 1)
        time.sleep(1.5)
        s.shot('comp-snap-split')
        # The switcher, see-through over them.
        xdo('keydown', 'super')
        xdo('key', 'Tab')
        check(w.wait_for(lambda: w.switcher(s) is not None), 'the switcher')
        time.sleep(0.8)
        sw = w.switcher(s)
        px, py, pw, ph = sw['rect']
        s.shot('comp-switcher', (px - 40, py - 40, pw + 80, ph + 80))
        xdo('keyup', 'super')
        check(w.wait_for(lambda: w.switcher(s) is None), 'gone')
        # And in Dark, the accent orange.
        w.appearance(s, 'dark accent=#ff9f0a mode=dark')
        time.sleep(0.5)
        xdo('keydown', 'super')
        xdo('key', 'Tab')
        check(w.wait_for(lambda: w.switcher(s) is not None), 'the switcher, Dark')
        time.sleep(0.8)
        sw = w.switcher(s)
        px, py, pw, ph = sw['rect']
        s.shot('comp-switcher-dark', (px - 40, py - 40, pw + 80, ph + 80))
        xdo('keyup', 'super')
        check(w.wait_for(lambda: w.switcher(s) is None), 'gone')
        s.shot('comp-dark')
        w.appearance(s, 'light accent=#007aff mode=light')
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
