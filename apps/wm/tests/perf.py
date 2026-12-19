#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""g4-wm's memory and idle wake-ups, as the performance pass measures them (docs/plan-27.md,
section 4): a plain build (-O2, no sanitizers, no debug log), a menu bar and six windows
(GTK and xterm), then over a quiet minute: its PSS, its wake-ups (/proc/PID/schedstat),
its context switches and the processor time it used. Then the same after using the
switcher and Force Quit (if this build has them), to see that they leave nothing running.

  G4WM_BIN=... python3 perf.py [SECONDS]"""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import wmtest as w
from wmtest import xdo

TICK = os.sysconf('SC_CLK_TCK')


def sample(pid):
    st = open('/proc/%d/stat' % pid).read().rsplit(')', 1)[1].split()
    cpu = (int(st[11]) + int(st[12])) / TICK                # utime + stime, seconds
    sched = open('/proc/%d/schedstat' % pid).read().split()
    wakes = int(sched[2])                                    # times run on a processor
    vol = 0
    for line in open('/proc/%d/status' % pid):
        if line.startswith('voluntary_ctxt_switches'):
            vol = int(line.split()[1])
    pss = rss = 0
    for line in open('/proc/%d/smaps_rollup' % pid):
        if line.startswith('Pss:'):
            pss = int(line.split()[1])
        elif line.startswith('Rss:'):
            rss = int(line.split()[1])
    return dict(cpu=cpu, wakes=wakes, vol=vol, pss=pss, rss=rss)


def idle(pid, seconds, label):
    a = sample(pid)
    time.sleep(seconds)
    b = sample(pid)
    print('%-34s PSS %6d kB  RSS %6d kB  wake-ups %4d (%.2f/s)  switches %4d  processor %.2fs (%.2f%%)' %
          (label, b['pss'], b['rss'], b['wakes'] - a['wakes'], (b['wakes'] - a['wakes']) / seconds,
           b['vol'] - a['vol'], b['cpu'] - a['cpu'], 100 * (b['cpu'] - a['cpu']) / seconds), flush=True)
    return b['wakes'] - a['wakes']


def main():
    seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 60
    s = w.Session()
    s.start_x()
    f = open(os.path.join(w.T, 'perf-wm.log'), 'w')
    s.wm = w.own_procs.start([w.WM], stdout=f, stderr=subprocess.STDOUT, env=s.env)
    s.wms.append(s.wm)     # (stopped with the session's, by its group)
    if not w.wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') and s.wm.poll() is None, 5):
        print('g4-wm did not start')
        return 1
    pid = s.wm.pid
    print('g4-wm', w.WM, 'pid', pid)
    w.bars(s)
    for i in range(4):
        s.spawn([w.GTK, 'normal', 'Perf GTK %d' % i], 'pg%d' % i)
    for i in range(2):
        s.spawn(['xterm', '-title', 'Perf XTerm %d' % i], 'px%d' % i)
    w.wait_for(lambda: len(s.clients()) >= 7, 15)
    time.sleep(3)
    idle(pid, seconds, 'six windows, nothing happening')
    # Used: the switcher (Command-Tab, held, Tab, let go), Force Quit (opened, closed),
    # a window closed by its close button; then quiet again.
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    time.sleep(0.5)
    xdo('key', 'Tab')
    time.sleep(0.3)
    xdo('keyup', 'super')
    time.sleep(0.5)
    xdo('key', 'super+alt+Escape')
    time.sleep(1.5)
    xdo('key', 'Escape')
    time.sleep(0.5)
    fq = [c for c in s.clients() if s.prop(s.win(c), '_NET_WM_NAME') == 'Force Quit Applications']
    for c in fq:
        s.message(c, '_NET_CLOSE_WINDOW', 0, 2)
    time.sleep(8)                     # (past any wait g4-wm keeps: pings, a close watched)
    idle(pid, seconds, 'after the switcher and Force Quit')
    s.stop()
    return 0


if __name__ == '__main__':
    sys.exit(main())
