#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""g4-wm's tests: each starts a fresh Xvfb (:88) and g4-wm, does something a person or
a program would, and checks the result with the properties the EWMH and ICCCM define
(as xprop would show them) and the windows' geometry (as xwininfo would). Screenshots
of the frames go to out/g4-wm/. Run by run.sh (it sets up the environment):

    bin/forge run apps/wm/tests/run.sh test [NAME...]
"""
import math
import os
import re
import signal
import subprocess
import sys
import time
import traceback

from Xlib import X, Xatom, Xutil, display, error, protocol
from Xlib.ext import shape

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', '..', 'scripts', 'tests',
                                'dual-display'))
import own_procs   # (the processes the tests start: each in a group of its own, stopped only through that)

T = os.environ.get('G4WM_TMP', os.path.expanduser('~/work/g4wm'))     # (as run.sh has it)
OUT = os.environ.get('G4WM_OUT', os.path.join(T, 'out'))
WM = os.environ.get('G4WM_BIN', T + '/g4-wm')
GTK = os.environ.get('G4WM_GTKTEST', T + '/gtktest')
HERE = os.path.dirname(os.path.abspath(__file__))
DPY = ':88'
SW, SH = 1024, 768
FRAME = [10, 1, 26, 1]           # _G4_FRAME of a framed window
EXT = [1, 1, 26, 1]              # _NET_FRAME_EXTENTS: left right top bottom

XPID = os.path.join(T, 'xvfb.pid')   # (the tests' Xvfb on DPY: its pid, which is its process group)

os.environ['DISPLAY'] = DPY
SLOW = float(os.environ.get('G4WM_SLOW', '1'))     # the G4's build under qemu-user is slower


class Fail(Exception):
    pass


# ---------------------------------------------------------------- the processes the tests start

# Each is started in a process group of its own (start_new_session) and stopped only through the Popen kept
# for it, with whatever it started: never by name or pattern (the forge VM is shared, and a pattern can reach
# another builder's work: scripts/tests/own-procs.sh).

def stop_groups(procs, sig=signal.SIGTERM):
    """Each one's group: SIG (TERM unless said), up to 5 s, then KILL (own_procs.stop_all). A group whose
    leader was already waited for is left alone: its number may be another program's by now."""
    own_procs.stop_all([p for p in procs if p is not None and p.returncode is None], sig)


def free_display(n, saved):
    """Display :N made ready for an X server of the tests': one an earlier run left there (its pid, which is
    its group, kept in SAVED) stopped; one that isn't the tests' is left alone, and the tests stop."""
    lock, sock = '/tmp/.X%d-lock' % n, '/tmp/.X11-unix/X%d' % n
    try:
        owner = int(open(lock).read().split()[0])
    except (OSError, ValueError, IndexError):
        owner = 0
    if owner and os.path.exists('/proc/%d' % owner):
        try:
            ours = int(open(saved).read())
        except (OSError, ValueError):
            ours = 0
        try:
            prog = os.path.basename(open('/proc/%d/cmdline' % owner).read().split('\0')[0])
        except OSError:
            prog = '?'
        if owner != ours or prog not in ('Xvfb', 'Xephyr'):   # (pids come round again)
            raise Fail('display :%d is in use by another program (pid %d, %s): not ours to stop' % (n, owner, prog))
        for sig in (signal.SIGTERM, signal.SIGKILL):
            try:
                os.killpg(ours, sig)
            except ProcessLookupError:
                break
            for _ in range(50):
                if not os.path.exists('/proc/%d' % ours):
                    break
                time.sleep(0.1)
    for f in (lock, sock):   # (left by a server that's gone)
        try:
            os.unlink(f)
        except OSError:
            pass


# ---------------------------------------------------------------- the X server and g4-wm

class Session:
    def __init__(self, dpy=DPY):
        self.procs = []
        self.wm = None
        self.wms = []        # (every g4-wm this started: one replaced, or started again, stopped too)
        self.x = None
        self.xservers = []   # (this one's Xvfb, and a nested Xephyr: stopped last, with TERM, so they tidy up)
        self.d = None
        self.dpy = dpy
        self.env = dict(os.environ, DISPLAY=dpy, G4_FILES_NO_UNIQUE='1', G4_TEXT_NO_UNIQUE='1')

    def start_x(self):
        # (Its pid kept where run.sh keeps its own Xvfb's, so either finds the other's left over.)
        free_display(int(DPY[1:]), XPID)
        listen = ['-listen', 'tcp'] if os.environ.get('G4WM_XTCP') else ['-nolisten', 'tcp']
        self.x = own_procs.start(['Xvfb', DPY, '-screen', '0', '%dx%dx24' % (SW, SH)] + listen,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        with open(XPID, 'w') as f:
            f.write('%d\n' % self.x.pid)
        self.xservers.append(self.x)
        for _ in range(100):
            try:
                self.d = display.Display(DPY)
                break
            except Exception:
                time.sleep(0.05)
        else:
            raise Fail('Xvfb did not start')
        self.root = self.d.screen().root
        subprocess.run(['xsetroot', '-solid', '#4a6d94'])

    def start_wm(self, *args, log='wm.log'):
        f = open(os.path.join(T, log), 'a')
        p = own_procs.start([WM, '--debug'] + list(args), stdout=f, stderr=subprocess.STDOUT, env=self.env)
        self.wm = p
        self.wms.append(p)
        if not wait_for(lambda: self.prop(self.root, '_NET_SUPPORTING_WM_CHECK') and p.poll() is None, 5 * SLOW):
            raise Fail('g4-wm did not start (exit %s)' % p.poll())
        time.sleep(0.1)
        return p

    def spawn(self, cmd, name=None):
        out = open(os.path.join(T, (name or os.path.basename(cmd[0])) + '.out'), 'w')
        p = own_procs.start(cmd, stdout=out, stderr=subprocess.STDOUT, env=self.env)
        self.procs.append(p)
        return p

    def stop_wm_only(self):
        stop_groups(self.wms)
        try:
            self.d.close()
        except Exception:
            pass

    def stop(self):
        stop_groups(self.procs, signal.SIGKILL)    # (the programs: at once, as before)
        stop_groups(self.wms)                      # (g4-wm: TERM first, so it leaves the windows as they were)
        try:
            self.d.close()
        except Exception:
            pass
        stop_groups(self.xservers)
        for f in (XPID, os.path.join(T, 'xephyr.pid')):
            try:
                os.unlink(f)
            except OSError:
                pass

    # ---- properties and geometry ----

    def atom(self, name):
        return self.d.intern_atom(name)

    def name(self, atom):
        return self.d.get_atom_name(atom)

    def prop(self, w, name, kind=X.AnyPropertyType):
        try:
            # (In one request: read in two, a property g4-wm shrinks in between, as
            # _NET_WORKAREA when workspaces go, fails the second with BadValue.)
            p = w.get_full_property(self.atom(name), kind, sizehint=65536)
        except error.BadWindow:
            return None
        if p is None:
            return None
        if p.format == 8:
            return p.value.decode('utf-8', 'replace') if isinstance(p.value, bytes) else p.value
        return list(p.value)

    def win(self, wid):
        return self.d.create_resource_object('window', wid)

    def clients(self):
        return self.prop(self.root, '_NET_CLIENT_LIST') or []

    def stacking(self):
        return self.prop(self.root, '_NET_CLIENT_LIST_STACKING') or []

    def active(self):
        v = self.prop(self.root, '_NET_ACTIVE_WINDOW')
        return v[0] if v else 0

    def states(self, wid):
        return [self.name(a) for a in (self.prop(self.win(wid), '_NET_WM_STATE') or [])]

    def wm_state(self, wid):
        v = self.prop(self.win(wid), 'WM_STATE')
        return v[0] if v else None

    def parent(self, wid):
        return self.win(wid).query_tree().parent.id

    def frame(self, wid):
        p = self.parent(wid)
        return p if p != self.root.id else None

    def geom(self, wid):
        """(x, y, w, h) of a window on the root, as xwininfo shows it."""
        w = self.win(wid)
        g = w.get_geometry()
        t = self.root.translate_coords(w, 0, 0)
        return (t.x, t.y, g.width, g.height)

    def viewable(self, wid):
        return self.win(wid).get_attributes().map_state == X.IsViewable

    def find(self, title, timeout=8):
        """A managed window whose title contains this."""
        found = []

        def look():
            for c in self.clients():
                n = self.prop(self.win(c), '_NET_WM_NAME') or self.prop(self.win(c), 'WM_NAME') or ''
                if title in n:
                    found.append(c)
                    return True
            return False
        if not wait_for(look, timeout):
            raise Fail('no window "%s" appeared' % title)
        return found[0]

    def message(self, wid, kind, *data, mask=X.SubstructureRedirectMask | X.SubstructureNotifyMask):
        data = list(data) + [0] * (5 - len(data))
        ev = protocol.event.ClientMessage(window=self.win(wid) if wid else self.root,
                                          client_type=self.atom(kind), data=(32, data))
        self.root.send_event(ev, event_mask=mask)
        self.d.flush()

    def set_state(self, wid, action, *names):
        atoms = [self.atom(n) for n in names] + [0, 0]
        self.message(wid, '_NET_WM_STATE', action, atoms[0], atoms[1], 2)

    def make(self, name, w=300, h=200, x=0, y=0, cls='Pywin', protocols=True, hints=None, transient=None,
             kind=None, motif=None, wmhints=None, depth=None, props=None, mapit=True, wait=True, events=0):
        """A window of our own, made with whatever hints a test wants."""
        s = self.d.screen()
        kw = dict(background_pixel=s.white_pixel,
                  event_mask=X.StructureNotifyMask | X.PropertyChangeMask | X.FocusChangeMask | events)
        vis = X.CopyFromParent
        dep = s.root_depth
        if depth == 32:
            for dd in s.allowed_depths:
                if dd.depth == 32 and dd.visuals:
                    vis = dd.visuals[0].visual_id
                    dep = 32
                    break
            cmap = self.root.create_colormap(vis, X.AllocNone)
            kw.update(colormap=cmap, border_pixel=0, background_pixel=0xff808080)
        win = self.root.create_window(x, y, w, h, 0, dep, X.InputOutput, vis, **kw)
        win.set_wm_name(name)
        win.change_property(self.atom('_NET_WM_NAME'), self.atom('UTF8_STRING'), 8, name.encode())
        win.set_wm_class(name.lower(), cls)
        if protocols is True:
            win.set_wm_protocols([self.atom('WM_DELETE_WINDOW')])
        elif protocols:
            win.set_wm_protocols([self.atom(p) for p in protocols])
        if hints:
            win.set_wm_normal_hints(**hints)
        if transient:
            win.set_wm_transient_for(self.win(transient))
        if kind:
            win.change_property(self.atom('_NET_WM_WINDOW_TYPE'), Xatom.ATOM, 32,
                                [self.atom('_NET_WM_WINDOW_TYPE_' + kind)])
        if motif is not None:
            win.change_property(self.atom('_MOTIF_WM_HINTS'), self.atom('_MOTIF_WM_HINTS'), 32,
                                [2, 0, motif, 0, 0])
        if wmhints:
            win.set_wm_hints(**wmhints)
        for k, (t, f, v) in (props or {}).items():
            win.change_property(self.atom(k), t, f, v)
        if mapit:
            win.map()
            self.d.flush()
            if wait and not wait_for(lambda: win.id in self.clients(), 5):
                raise Fail('window "%s" was not managed' % name)
        return win.id

    def events(self):
        out = []
        while self.d.pending_events():
            out.append(self.d.next_event())
        return out

    def shot(self, name, area=None):
        path = os.path.join(OUT, name + '.png')
        cmd = ['import', '-window', 'root']
        if area:
            cmd += ['-crop', '%dx%d+%d+%d' % (area[2], area[3], area[0], area[1]), '+repage']
        subprocess.run(cmd + [path], stderr=subprocess.DEVNULL)
        return path


def wait_for(cond, timeout=3.0, step=0.02):
    end = time.monotonic() + timeout * SLOW       # (not the wall clock: the VM's jumps)
    while True:
        try:
            if cond():
                return True
        except (error.BadWindow, error.BadDrawable):
            pass
        if time.monotonic() > end:
            return False
        time.sleep(step)


def xdo(*args):
    subprocess.run(['xdotool'] + [str(a) for a in args], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def check(cond, what):
    if not cond:
        raise Fail(what)


def near(a, b, tol=2):
    return abs(a - b) <= tol


# ---------------------------------------------------------------- the tests

def t_startup(s):
    """The EWMH's signs of a window manager, WM_S0, and --replace refused without the flag."""
    w = s.prop(s.root, '_NET_SUPPORTING_WM_CHECK')[0]
    check(s.prop(s.win(w), '_NET_SUPPORTING_WM_CHECK') == [w], 'check window points to itself')
    check(s.prop(s.win(w), '_NET_WM_NAME') == 'g4-wm', '_NET_WM_NAME is g4-wm')
    check(s.d.get_selection_owner(s.atom('WM_S0')).id == w, 'WM_S0 owned by the check window')
    check(s.prop(s.root, '_NET_NUMBER_OF_DESKTOPS') == [4], '4 desktops')
    check(s.prop(s.root, '_NET_CURRENT_DESKTOP') == [0], 'on desktop 0')
    names = s.prop(s.root, '_NET_DESKTOP_NAMES')
    check(names and names.count('\0') >= 3, 'desktop names: %r' % names)
    sup = [s.name(a) for a in s.prop(s.root, '_NET_SUPPORTED')]
    for a in ('_NET_WM_STATE_FULLSCREEN', '_NET_WM_MOVERESIZE', '_NET_WM_STRUT_PARTIAL', '_NET_FRAME_EXTENTS',
              '_NET_REQUEST_FRAME_EXTENTS', '_NET_ACTIVE_WINDOW', '_NET_CLOSE_WINDOW', '_NET_WM_PING',
              '_NET_WM_USER_TIME', '_NET_WM_STATE_FOCUSED', '_NET_WORKAREA', '_NET_CLIENT_LIST_STACKING',
              '_NET_WM_STATE_DEMANDS_ATTENTION', '_NET_WM_WINDOW_TYPE_DOCK'):
        check(a in sup, a + ' in _NET_SUPPORTED')
    check('_GTK_FRAME_EXTENTS' not in sup, 'GTK not asked for its own shadows')
    r = subprocess.run([WM], capture_output=True, timeout=10)
    check(r.returncode != 0 and b'another window manager' in r.stderr, 'a second g4-wm refuses: %r' % r.stderr)
    check(s.wm.poll() is None, 'the first one still runs')


def t_xterm(s):
    """xterm: framed, focused, its properties, the frame's shape, resized in whole characters."""
    s.spawn(['xterm', '-geometry', '80x24', '-title', 'XTerm Test'], 'xterm')
    c = s.find('XTerm Test')
    f = s.frame(c)
    check(f, 'reparented into a frame')
    check(s.parent(f) == s.root.id, "the frame is the root's child")
    check(s.prop(s.win(f), '_G4_FRAME') == FRAME, '_G4_FRAME %r' % s.prop(s.win(f), '_G4_FRAME'))
    check(s.prop(s.win(c), '_NET_FRAME_EXTENTS') == EXT, '_NET_FRAME_EXTENTS')
    check(s.wm_state(c) == 1, 'WM_STATE Normal')
    check(s.prop(s.win(c), '_NET_WM_DESKTOP') == [0], '_NET_WM_DESKTOP 0')
    check(wait_for(lambda: s.active() == c), 'focused')
    check('_NET_WM_STATE_FOCUSED' in s.states(c), '_NET_WM_STATE_FOCUSED')
    fx, fy, fw, fh = s.geom(f)
    cx, cy, cw, ch = s.geom(c)
    check((cx - fx, cy - fy) == (1, 26) and (fw, fh) == (cw + 2, ch + 27), 'client inside the frame at 1,26')
    check(fx >= 0 and fy >= 0 and fx + fw <= SW and fy + fh <= SH, 'on screen')
    rects = s.win(f).shape_get_rectangles(shape.SK.Bounding).rectangles
    check(rects[0].x == 7 and rects[0].y == 0 and rects[0].width == fw - 14, 'top corners cut: %r' % rects[0])
    check(any(r.y == 10 and r.x == 0 and r.width == fw for r in rects), 'square below the corners')
    acts = [s.name(a) for a in s.prop(s.win(c), '_NET_WM_ALLOWED_ACTIONS')]
    check('_NET_WM_ACTION_RESIZE' in acts and '_NET_WM_ACTION_CLOSE' in acts, 'allowed actions')
    # Resize by the bottom right corner, outside the frame: whole characters.
    hints = s.win(c).get_wm_normal_hints()
    xdo('mousemove', fx + fw + 3, fy + fh + 3)
    xdo('mousedown', 1)
    for i in range(1, 6):
        xdo('mousemove', fx + fw + 3 + i * 9, fy + fh + 3 + i * 7)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(c)[2] > cw), 'resized wider by the corner')
    nw, nh = s.geom(c)[2:]
    check((nw - hints.base_width) % hints.width_inc == 0 and (nh - hints.base_height) % hints.height_inc == 0,
          'whole characters: %dx%d base %dx%d inc %dx%d' % (nw, nh, hints.base_width, hints.base_height,
                                                         hints.width_inc, hints.height_inc))


def t_gtk(s):
    """A GTK 3 window: framed, focused (GTK says so too), title drawn; then a second, behind."""
    s.spawn([GTK, 'normal', 'GTK Window'], 'gtk1')
    c = s.find('GTK Window')
    check(s.prop(s.win(s.frame(c)), '_G4_FRAME') == FRAME, 'framed')
    check(wait_for(lambda: s.active() == c), 'focused')
    check(wait_for(lambda: 'focused' in open(T + '/gtk1.out').read()), 'GTK knows it has the focus')
    s.spawn([GTK, 'normal', 'Second GTK'], 'gtk2')
    c2 = s.find('Second GTK')
    check(wait_for(lambda: s.active() == c2), 'the newer one in front')
    st = s.stacking()
    check(st.index(c2) > st.index(c), 'stacked above')
    time.sleep(0.3)
    s.shot('gtk-two-windows')


def t_chooser(s):
    """The GTK file chooser: a dialog for its window, in the middle of it, above it."""
    s.spawn([GTK, 'chooser', 'Chooser Parent'], 'chooser')
    p = s.find('Chooser Parent')
    dlg = s.find('Open a File')
    check(s.prop(s.win(dlg), 'WM_TRANSIENT_FOR') == [p], 'transient for its window')
    t = [s.name(a) for a in s.prop(s.win(dlg), '_NET_WM_WINDOW_TYPE')]
    check('_NET_WM_WINDOW_TYPE_DIALOG' in t, 'a dialog')
    check(wait_for(lambda: s.active() == dlg), 'the dialog has the focus')
    pf, df = s.geom(s.frame(p)), s.geom(s.frame(dlg))
    wa = s.prop(s.root, '_NET_WORKAREA')[:4]
    check(df[0] >= wa[0] and df[1] >= wa[1] and df[0] + df[2] <= wa[0] + wa[2] and df[1] + df[3] <= wa[1] + wa[3],
          'within the work area: %r' % (df,))
    # In the middle of its window, unless it had to be moved to fit on the screen.
    if df[2] < SW - 20 and df[3] < SH - 20:
        mid = (pf[0] + pf[2] // 2, pf[1] + pf[3] // 2)
        dmid = (df[0] + df[2] // 2, df[1] + df[3] // 2)
        check(near(mid[0], dmid[0], 2) or df[0] == wa[0] or df[0] + df[2] == wa[0] + wa[2],
              'centred across its window: %r %r' % (mid, dmid))
    st = s.stacking()
    check(st.index(dlg) > st.index(p), 'above its window')
    # Its window brought forward: the dialog stays above it.
    s.message(p, '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.3)
    st = s.stacking()
    check(st.index(dlg) > st.index(p), 'still above its window when that is activated')
    time.sleep(0.5)
    s.shot('gtk-file-chooser')


def t_csd(s):
    """A GTK header bar window draws its own frame: none from us, still managed; it moves by
    _NET_WM_MOVERESIZE when its header bar is dragged."""
    s.spawn([GTK, 'csd', 'CSD Window'], 'csd')
    c = s.find('CSD Window')
    f = s.frame(c)
    check(f, 'reparented (managed)')
    check(s.prop(s.win(f), '_G4_FRAME') == [0, 0, 0, 0], 'no frame drawn: %r' % s.prop(s.win(f), '_G4_FRAME'))
    check(s.prop(s.win(c), '_NET_FRAME_EXTENTS') == [0, 0, 0, 0], 'no frame extents')
    check(s.geom(f) == s.geom(c), 'frame and window the same')
    check(wait_for(lambda: s.active() == c), 'focused')
    x0, y0 = s.geom(c)[:2]
    wa = s.prop(s.root, '_NET_WORKAREA')[:4]
    check(y0 >= wa[1], 'not above the work area')
    time.sleep(0.4)
    # Drag the header bar (left of its title).
    xdo('mousemove', x0 + 80, y0 + 18)
    xdo('mousedown', 1)
    for i in range(1, 11):
        xdo('mousemove', x0 + 80 + i * 10, y0 + 18 + i * 5)
        time.sleep(0.02)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(c)[0] - x0 > 60), 'moved by its header bar: %r -> %r' % ((x0, y0), s.geom(c)[:2]))
    x1, y1 = s.geom(c)[:2]
    check(near(x1 - x0, 100, 12) and near(y1 - y0, 50, 12), 'moved with the pointer: %d,%d' % (x1 - x0, y1 - y0))
    s.shot('gtk-csd')


def t_tk(s):
    """Tk (wish): framed; its wrapper window managed and focused (it takes focus itself)."""
    script = os.path.join(T, 'tk.tcl')
    open(script, 'w').write('wm title . "Tk Window"\nwm geometry . 320x180\nlabel .l -text "Hello from Tk"\n'
                            'pack .l -expand 1\ntoplevel .t\nwm title .t "Tk Second"\nlabel .t.l -text two\n'
                            'pack .t.l\n')
    s.spawn(['wish', script], 'wish')
    c = s.find('Tk Window')
    c2 = s.find('Tk Second')
    check(s.prop(s.win(s.frame(c)), '_G4_FRAME') == FRAME, 'framed')
    check(wait_for(lambda: s.active() in (c, c2)), 'one has the focus')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == c), 'focused when activated')
    check(s.geom(c)[2:] == (320, 180), 'its size: %r' % (s.geom(c),))


def t_transient(s):
    """WM_TRANSIENT_FOR: a dialog, in the middle of its window, above it, on its desktop,
    minimised with it and back with it."""
    p = s.make('Parent', 500, 360)
    t = s.make('Child', 200, 100, transient=p)
    st = s.stacking()
    check(st.index(t) > st.index(p), 'above its window')
    pf, tf = s.geom(s.frame(p)), s.geom(s.frame(t))
    check(near(pf[0] + pf[2] // 2, tf[0] + tf[2] // 2, 2) and near(pf[1] + pf[3] // 2, tf[1] + tf[3] // 2, 2),
          'centred on its window: %r %r' % (pf, tf))
    q = s.make('Other', 300, 200)
    check(wait_for(lambda: s.stacking().index(q) > s.stacking().index(t)), 'another window above both')
    s.message(p, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.stacking().index(t) > s.stacking().index(p) > s.stacking().index(q)),
          'its window brought forward: the dialog with it, above it')
    s.message(p, 'WM_CHANGE_STATE', 3)       # XIconifyWindow
    check(wait_for(lambda: s.wm_state(p) == 3 and s.wm_state(t) == 3), 'minimised together')
    check(not s.viewable(t), 'the dialog hidden too')
    s.message(p, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.wm_state(p) == 1 and s.wm_state(t) == 1 and s.viewable(t)), 'back together')


def t_modal(s):
    """A GTK modal dialog: above its window, given the focus when its window is clicked,
    moving with its window."""
    s.spawn([GTK, 'modal', 'Modal Parent'], 'modal')
    p = s.find('Modal Parent')
    check(wait_for(lambda: any('_NET_WM_STATE_MODAL' in s.states(c) for c in s.clients()), 8), 'a modal dialog')
    m = [c for c in s.clients() if '_NET_WM_STATE_MODAL' in s.states(c)][0]
    check(s.stacking().index(m) > s.stacking().index(p), 'above its window')
    check(wait_for(lambda: s.active() == m), 'has the focus')
    pf = s.geom(s.frame(p))
    # A click on its window: the dialog keeps the keyboard.
    xdo('mousemove', pf[0] + 30, pf[1] + pf[3] - 20)
    xdo('click', 1)
    time.sleep(0.3)
    check(s.active() == m, 'its window clicked: the dialog keeps the focus (active %x)' % s.active())
    # Drag its window's title bar: the dialog goes along.
    mf0 = s.geom(s.frame(m))
    xdo('mousemove', pf[0] + pf[2] - 60, pf[1] + 12)
    xdo('mousedown', 1)
    for i in range(1, 9):
        xdo('mousemove', pf[0] + pf[2] - 60 - i * 8, pf[1] + 12 + i * 6)
        time.sleep(0.02)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(s.frame(p))[0] != pf[0]), 'its window moved')
    pf2, mf1 = s.geom(s.frame(p)), s.geom(s.frame(m))
    check((mf1[0] - mf0[0], mf1[1] - mf0[1]) == (pf2[0] - pf[0], pf2[1] - pf[1]),
          'moved together: window %r dialog %r' % ((pf2[0] - pf[0], pf2[1] - pf[1]), (mf1[0] - mf0[0], mf1[1] - mf0[1])))
    time.sleep(0.3)
    s.shot('gtk-modal')


def t_override(s):
    """Override-redirect windows (a GTK popup menu, one of ours) are left alone."""
    s.spawn([GTK, 'menu', 'Menu Window'], 'menu')
    c = s.find('Menu Window')
    check(wait_for(lambda: 'menu shown' in open(T + '/menu.out').read(), 5), 'the menu popped up')
    time.sleep(0.3)
    kids = s.root.query_tree().children
    ors = [k for k in kids if k.get_attributes().override_redirect and k.get_attributes().map_state == X.IsViewable
           and k.get_geometry().width > 20]
    check(ors, 'an override-redirect menu is showing')
    for k in ors:
        check(k.id not in s.clients(), 'not managed')
        check(s.parent(k.id) == s.root.id, 'not reparented')
    check(s.active() == c, 'focus unchanged by the menu')
    w = s.root.create_window(100, 100, 120, 80, 0, s.d.screen().root_depth, X.InputOutput, X.CopyFromParent,
                             override_redirect=True, background_pixel=0)
    w.map()
    s.d.sync()
    time.sleep(0.2)
    check(s.parent(w.id) == s.root.id and w.id not in s.clients(), 'our own override-redirect window left alone')
    check(s.geom(w.id) == (100, 100, 120, 80), 'where it was put')


def t_selfresize(s):
    """A window that keeps changing its own size: the frame always fits it."""
    s.spawn([GTK, 'selfresize', 'Resizer'], 'resizer')
    c = s.find('Resizer')
    sizes = set()
    for i in range(12):
        time.sleep(0.15)
        f = s.frame(c)
        cw, ch = s.geom(c)[2:]
        fw, fh = s.geom(f)[2:]
        sizes.add((cw, ch))
        if (fw, fh) != (cw + 2, ch + 27):
            # (It may be mid-change: look again a moment later.)
            check(wait_for(lambda: s.geom(f)[2:] == (s.geom(c)[2] + 2, s.geom(c)[3] + 27), 0.5),
                  'frame fits: frame %dx%d window %dx%d' % (fw, fh, cw, ch))
    check(len(sizes) >= 3, 'it did change size: %r' % sizes)
    check(s.wm.poll() is None, 'g4-wm still running')


def t_hints(s):
    """WM_NORMAL_HINTS: a minimum and maximum kept to (asked by the program, by zoom, and by
    the person dragging), a fixed size not zoomable."""
    hints = dict(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=200, min_height=150, max_width=400, max_height=300)
    c = s.make('Limits', 300, 200, hints=hints)
    s.win(c).configure(width=100, height=80)
    s.d.flush()
    check(wait_for(lambda: s.geom(c)[2:] == (200, 150)), 'held to its minimum: %r' % (s.geom(c),))
    s.win(c).configure(width=1000, height=900)
    s.d.flush()
    check(wait_for(lambda: s.geom(c)[2:] == (400, 300)), 'held to its maximum: %r' % (s.geom(c),))
    s.win(c).configure(width=300, height=200)
    s.d.flush()
    check(wait_for(lambda: s.geom(c)[2:] == (300, 200)), 'in between: as asked')
    s.set_state(c, 2, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
    check(wait_for(lambda: s.geom(c)[2:] == (400, 300)), 'zoomed: no larger than its maximum: %r' % (s.geom(c),))
    s.set_state(c, 2, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
    check(wait_for(lambda: s.geom(c)[2:] == (300, 200)), 'unzoomed: its size before')
    # Dragged by the corner: no smaller than its minimum.
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + fw + 2, fy + fh + 2)
    xdo('mousedown', 1)
    for i in range(1, 8):
        xdo('mousemove', fx + fw + 2 - i * 40, fy + fh + 2 - i * 40)
    xdo('mouseup', 1)
    time.sleep(0.3)
    check(s.geom(c)[2:] == (200, 150), 'dragged small: its minimum: %r' % (s.geom(c),))
    fixed = s.make('Fixed', 250, 120, hints=dict(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=250,
                                                  min_height=120, max_width=250, max_height=120))
    acts = [s.name(a) for a in s.prop(s.win(fixed), '_NET_WM_ALLOWED_ACTIONS')]
    check('_NET_WM_ACTION_RESIZE' not in acts and '_NET_WM_ACTION_MAXIMIZE_HORZ' not in acts, 'fixed: no resizing')
    s.set_state(fixed, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
    time.sleep(0.3)
    check(s.geom(fixed)[2:] == (250, 120), 'fixed: zoom does nothing')
    check('_NET_WM_STATE_MAXIMIZED_VERT' not in s.states(fixed), 'and says so')


def dock(s, name, y, h, top=0, bottom=0, events=0):
    strut = [0, 0, top, bottom, 0, 0, 0, 0, 0, SW - 1 if top else 0, 0, SW - 1 if bottom else 0]
    return s.make(name, SW, h, y=y, kind='DOCK', cls='G4-shell', events=events,
                  props={'_NET_WM_STRUT_PARTIAL': (Xatom.CARDINAL, 32, strut)},
                  wmhints=dict(flags=Xutil.InputHint, input=0), hints=dict(flags=Xutil.USPosition, x=0, y=y))


def t_fullscreen(s):
    """Full screen (asked by _NET_WM_STATE, as wmctrl and GTK do): no frame, the whole screen,
    above the menu bar and Dock; and back as it was."""
    bar = dock(s, 'Menu Bar', 0, 24, top=24)
    s.spawn(['xterm', '-geometry', '80x24', '-title', 'Full'], 'xtermfs')
    c = s.find('Full')
    f = s.frame(c)
    before = s.geom(c)
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'add,fullscreen'])
    check(wait_for(lambda: s.geom(c) == (0, 0, SW, SH)), 'the whole screen: %r' % (s.geom(c),))
    check(s.geom(f) == (0, 0, SW, SH), 'the frame too')
    check('_NET_WM_STATE_FULLSCREEN' in s.states(c), 'says so')
    check(s.prop(s.win(f), '_G4_FRAME') == [0, 0, 0, 0], '_G4_FRAME: no frame')
    check(s.prop(s.win(c), '_NET_FRAME_EXTENTS') == [0, 0, 0, 0], 'no extents')
    check(not s.win(f).shape_query_extents().bounding_shaped, 'not shaped (the compositor can bypass)')
    st = s.stacking()
    check(st.index(c) > st.index(bar), 'above the menu bar')
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'remove,fullscreen'])
    check(wait_for(lambda: s.geom(c) == before), 'back where it was: %r vs %r' % (s.geom(c), before))
    check(s.prop(s.win(f), '_G4_FRAME') == FRAME, 'framed again')
    # GTK asking itself.
    s.spawn([GTK, 'fullscreen', 'GTK Full'], 'gtkfs')
    g = s.find('GTK Full')
    gb = s.geom(g)
    check(wait_for(lambda: s.geom(g) == (0, 0, SW, SH), 3), 'GTK full screen: %r' % (s.geom(g),))
    check(wait_for(lambda: 'fullscreen' in open(T + '/gtkfs.out').read()), 'GTK told it is full screen')
    check(wait_for(lambda: s.geom(g) == gb, 4), 'GTK back: %r vs %r' % (s.geom(g), gb))


def t_minimise(s):
    """Minimising (WM_CHANGE_STATE as XIconifyWindow sends, Command-M, a double click on the
    title bar, the yellow light), and back by _NET_ACTIVE_WINDOW as the Dock does it."""
    a = s.make('Keep', 300, 200)
    c = s.make('Mini', 360, 220)
    check(wait_for(lambda: s.active() == c), 'in front')
    g = s.geom(c)
    s.message(c, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: s.wm_state(c) == 3), 'WM_STATE Iconic')
    check('_NET_WM_STATE_HIDDEN' in s.states(c), '_NET_WM_STATE_HIDDEN')
    check(not s.viewable(s.frame(c)) and not s.viewable(c), 'unmapped')
    check(c in s.clients(), 'still in the client list (the Dock shows it)')
    check(wait_for(lambda: s.active() == a), 'the other window has the focus')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.wm_state(c) == 1 and s.viewable(c)), 'back from the Dock')
    check('_NET_WM_STATE_HIDDEN' not in s.states(c), 'not hidden')
    check(wait_for(lambda: s.active() == c), 'in front again')
    check(s.geom(c) == g, 'where it was')
    xdo('key', 'super+m')
    check(wait_for(lambda: s.wm_state(c) == 3), 'Command-M minimises')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.wm_state(c) == 1), 'back')
    fx, fy, fw, fh = s.geom(s.frame(c))
    time.sleep(0.5)
    xdo('mousemove', fx + fw // 2, fy + 12)
    xdo('click', '--repeat', 2, '--delay', 80, 1)
    check(wait_for(lambda: s.wm_state(c) == 3), 'a double click on the title bar minimises')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.wm_state(c) == 1), 'back')
    time.sleep(0.5)
    xdo('mousemove', fx + 35, fy + 13)
    xdo('click', 1)
    check(wait_for(lambda: s.wm_state(c) == 3), 'the yellow light minimises')
    # Started minimised (WM_HINTS).
    m = s.make('Starts Minimised', 200, 100, wmhints=dict(flags=Xutil.StateHint, initial_state=Xutil.IconicState))
    check(wait_for(lambda: s.wm_state(m) == 3), 'WM_HINTS IconicState: starts minimised')
    s.win(m).map()
    s.d.flush()
    check(wait_for(lambda: s.wm_state(m) == 1 and s.viewable(m)), 'mapped by itself again: shown')


def t_show_desktop(s):
    """Showing the desktop without the compositor (_NET_SHOWING_DESKTOP, as Hot Corners'
    Desktop asks then): this workspace's windows hidden, minimised ones left in the Dock;
    and back on asking again, on one being chosen (the Dock), or on a new window."""
    a = s.make('Shown A', 300, 200)
    b = s.make('Shown B', 320, 220)
    m = s.make('Minimised', 200, 100)
    s.message(m, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: s.wm_state(m) == 3), 'one minimised')
    s.message(0, '_NET_SHOWING_DESKTOP', 1)
    check(wait_for(lambda: s.prop(s.root, '_NET_SHOWING_DESKTOP') == [1]), '_NET_SHOWING_DESKTOP 1')
    check(wait_for(lambda: not s.viewable(a) and not s.viewable(b)), 'the windows hidden')
    check(s.wm_state(m) == 3 and not s.viewable(m), 'the minimised one still in the Dock')
    s.message(0, '_NET_SHOWING_DESKTOP', 0)
    check(wait_for(lambda: s.viewable(a) and s.viewable(b)), 'back on asking again')
    check(wait_for(lambda: s.prop(s.root, '_NET_SHOWING_DESKTOP') == [0]), '_NET_SHOWING_DESKTOP 0')
    check(not s.viewable(m), 'the minimised one stays in the Dock')
    s.message(0, '_NET_SHOWING_DESKTOP', 1)
    check(wait_for(lambda: not s.viewable(a) and not s.viewable(b)), 'hidden again')
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.viewable(a) and s.viewable(b)), 'back when one is chosen (the Dock)')
    check(wait_for(lambda: s.active() == a), 'the chosen one in front')
    s.message(0, '_NET_SHOWING_DESKTOP', 1)
    check(wait_for(lambda: not s.viewable(a) and not s.viewable(b)), 'hidden once more')
    c = s.make('New', 200, 120)
    check(wait_for(lambda: s.viewable(a) and s.viewable(b) and s.viewable(c)), 'back when a new window comes')
    check(wait_for(lambda: s.prop(s.root, '_NET_SHOWING_DESKTOP') == [0]), 'and _NET_SHOWING_DESKTOP 0')


def t_desktops(s):
    """Workspaces: by message (the compositor's and the menu bar's), Control-arrows (round
    from 4 to 1), windows sent to one, and Control-Option-Shift-arrows taking one along."""
    a = s.make('On One', 300, 200)
    b = s.make('To Two', 300, 200)
    sticky = s.make('Sticky', 200, 100)
    s.message(sticky, '_NET_WM_DESKTOP', 0xFFFFFFFF, 2)
    s.message(b, '_NET_WM_DESKTOP', 1, 2)
    check(wait_for(lambda: s.prop(s.win(b), '_NET_WM_DESKTOP') == [1]), 'sent to desktop 2')
    check(wait_for(lambda: not s.viewable(b)), 'and hidden from this one')
    check(s.wm_state(b) == 1, 'hidden, not minimised (WM_STATE Normal)')
    s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1]), '_NET_CURRENT_DESKTOP 1')
    check(wait_for(lambda: s.viewable(b) and not s.viewable(a)), 'its windows shown, the others hidden')
    check(s.wm_state(a) == 1, 'hidden ones still Normal')
    check(s.viewable(sticky), 'a window on all desktops stays')
    check(wait_for(lambda: s.active() == b), 'its window has the focus')
    xdo('key', 'ctrl+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [2]), 'Control-Right: 3')
    xdo('key', 'ctrl+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [3]), 'Control-Right: 4')
    xdo('key', 'ctrl+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [0]), 'Control-Right from 4: 1')
    check(wait_for(lambda: s.viewable(a) and not s.viewable(b)), 'desktop 1 again')
    xdo('key', 'ctrl+Left')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [3]), 'Control-Left from 1: 4')
    xdo('key', 'ctrl+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [0]), 'back to 1')
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == a), 'focused')
    xdo('key', 'ctrl+alt+shift+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1]), 'Control-Option-Shift-Right: to 2')
    check(wait_for(lambda: s.prop(s.win(a), '_NET_WM_DESKTOP') == [1] and s.viewable(a)), 'the window came along')
    check(wait_for(lambda: s.active() == a), 'still in front')
    # A dialog opened for a window on a workspace not shown: there, asking for attention.
    s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [0]), 'back to 1')
    dlg = s.make('Elsewhere Dialog', 200, 100, transient=a)
    check(s.prop(s.win(dlg), '_NET_WM_DESKTOP') == [1], "on its window's desktop (2)")
    check(not s.viewable(dlg) and '_NET_WM_STATE_DEMANDS_ATTENTION' in s.states(dlg), 'hidden, asking for attention')
    s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1] and s.viewable(dlg)), 'shown on 2')
    s.message(0, '_NET_CURRENT_DESKTOP', 9, 0)
    time.sleep(0.2)
    check(s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1], 'a desktop that does not exist: ignored')
    # Activating a window on another desktop goes there.
    s.message(0, '_NET_CURRENT_DESKTOP', 3, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [3]), 'to 4')
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1] and s.active() == a),
          'the Dock activating a window on desktop 2 goes there')


def t_workarea_quiet(s):
    """_NET_WORKAREA and _NET_DESKTOP_GEOMETRY written only when they change: not on a
    desktop switch (rewritten with the same values, they had Files re-arrange and redraw
    its whole desktop each time the cube turned); a strut that changes, a desktop added
    or taken away, and the menu bar's strut arriving after the windows did still are."""
    d2 = display.Display(DPY)
    r2 = d2.screen().root
    r2.change_attributes(event_mask=X.PropertyChangeMask)
    d2.sync()
    wa, dg = s.atom('_NET_WORKAREA'), s.atom('_NET_DESKTOP_GEOMETRY')

    def writes():
        n = {wa: 0, dg: 0}
        while d2.pending_events():
            e = d2.next_event()
            if e.type == X.PropertyNotify and e.atom in n:
                n[e.atom] += 1
        return n[wa], n[dg]
    # The menu bar after a window (as at login): the window moved out from under it.
    c0 = s.make('Early', 300, 200, x=10, y=0, hints=dict(flags=Xutil.USPosition, x=10, y=0))
    bar = dock(s, 'Menu Bar', 0, 24, top=24)
    check(wait_for(lambda: s.prop(s.root, '_NET_WORKAREA')[:4] == [0, 24, SW, SH - 24]), 'the menu bar: the work area')
    check(wait_for(lambda: s.geom(s.frame(c0))[1] >= 24), 'a window there before it: moved out from under it')
    time.sleep(0.3)
    writes()
    for d in (1, 2, 0, 3, 0):
        s.message(0, '_NET_CURRENT_DESKTOP', d, 0)
        check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [d]), 'desktop %d' % (d + 1))
    time.sleep(0.3)
    check(writes() == (0, 0), 'five desktop switches: no rewrites')
    # The Dock comes: written once.
    dk = dock(s, 'Dock', SH - 70, 70, bottom=70)
    check(wait_for(lambda: s.prop(s.root, '_NET_WORKAREA')[:4] == [0, 24, SW, SH - 94]), 'the Dock: the work area')
    time.sleep(0.3)
    n = writes()
    check(n[0] >= 1, 'a strut changed: written (%d)' % n[0])
    # The same strut set again: nothing.
    s.win(dk).change_property(s.atom('_NET_WM_STRUT'), Xatom.CARDINAL, 32, [0, 0, 0, 70])
    s.d.flush()
    time.sleep(0.4)
    check(writes()[0] == 0, 'the same strut again: no rewrite')
    # A desktop more: written, for the new count.
    s.message(0, '_NET_NUMBER_OF_DESKTOPS', 5, 0)
    check(wait_for(lambda: len(s.prop(s.root, '_NET_WORKAREA') or []) == 20), 'five desktops: five work areas')
    s.message(0, '_NET_NUMBER_OF_DESKTOPS', 4, 0)
    check(wait_for(lambda: len(s.prop(s.root, '_NET_WORKAREA') or []) == 16), 'four again')
    d2.close()


def t_struts(s):
    """The menu bar and Dock's struts: the work area; new and zoomed windows within it; the
    panels unframed, unfocused, above windows."""
    c0 = s.make('Before', 300, 200, x=10, y=0, hints=dict(flags=Xutil.USPosition, x=10, y=0))
    bar = dock(s, 'Menu Bar', 0, 24, top=24)
    dk = dock(s, 'Dock', SH - 70, 70, bottom=70)
    check(wait_for(lambda: s.prop(s.root, '_NET_WORKAREA')[:4] == [0, 24, SW, SH - 94]),
          '_NET_WORKAREA %r' % s.prop(s.root, '_NET_WORKAREA'))
    for d in (bar, dk):
        check(s.prop(s.win(s.frame(d)), '_G4_FRAME') == [0, 0, 0, 0], 'a panel: no frame')
        check(s.prop(s.win(d), '_NET_WM_DESKTOP') == [0xFFFFFFFF], 'a panel: on all desktops')
    check(s.geom(bar)[:2] == (0, 0) and s.geom(dk)[:2] == (0, SH - 70), 'panels where they asked')
    check(s.active() == c0, 'the panels did not take the focus')
    check(wait_for(lambda: s.geom(s.frame(c0))[1] >= 24), 'a title bar left under the menu bar is moved out')
    s.spawn(['xterm', '-geometry', '80x60', '-title', 'Tall'], 'xtall')
    c = s.find('Tall')
    fx, fy, fw, fh = s.geom(s.frame(c))
    check(fy >= 24 and fy + fh <= SH - 70, 'a new window between them: %r' % ((fx, fy, fw, fh),))
    st = s.stacking()
    check(st.index(bar) > st.index(c) and st.index(dk) > st.index(c), 'panels above windows')
    s.set_state(c, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
    check(wait_for(lambda: s.geom(s.frame(c))[0] == 0 and s.geom(s.frame(c))[1] == 24), 'zoomed: under the menu bar')
    fx, fy, fw, fh = s.geom(s.frame(c))
    check(fx == 0 and fy + fh <= SH - 70 and fy + fh > SH - 70 - 20, 'zoomed: down to the Dock: %r' % ((fx, fy, fw, fh),))
    p = s.make('Asks For Top', 200, 100, x=300, y=0, hints=dict(flags=Xutil.USPosition, x=300, y=0))
    check(s.geom(s.frame(p))[1] >= 24, 'asking for the top: below the menu bar')
    s.win(dk).delete_property(s.atom('_NET_WM_STRUT_PARTIAL'))
    s.d.flush()
    check(wait_for(lambda: s.prop(s.root, '_NET_WORKAREA')[:4] == [0, 24, SW, SH - 24]), 'the Dock strut gone')
    check(wait_for(lambda: s.geom(s.frame(c))[1] + s.geom(s.frame(c))[3] > SH - 30), 'the zoomed window follows')


def t_crash(s):
    """Programs dying at any moment (before their window is managed, during, after): g4-wm
    carries on, and nothing of theirs is left behind."""
    base = set(s.clients())
    for seed in range(25):
        p = s.spawn([sys.executable, HERE + '/xclient.py', 'crash', '6', str(seed)], 'crash%d' % seed)
        if seed % 5 == 0:
            p.wait()
    for p in s.procs:
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            pass
    check(s.wm.poll() is None, 'g4-wm still running')
    check(wait_for(lambda: set(s.clients()) == base, 5), 'nothing left behind: %r' % (set(s.clients()) - base))
    # A running program killed outright.
    s.spawn(['xterm', '-title', 'Killed'], 'xkill')
    c = s.find('Killed')
    s.procs[-1].kill()
    check(wait_for(lambda: c not in s.clients()), 'a killed xterm let go of')
    kids = [k.id for k in s.root.query_tree().children]
    s.make('After', 200, 100)
    check(s.wm.poll() is None, 'still running')
    frames = [k for k in kids if s.prop(s.win(k), '_G4_FRAME')]
    check(len(frames) == len(base), 'no frames left over: %d' % len(frames))


def t_stress(s):
    """200 windows opened and closed as fast as X allows, twice; and one mapped and
    withdrawn 200 times."""
    base = set(s.clients())
    rss0 = rss(s.wm.pid)
    for i in range(2):
        p = s.spawn([sys.executable, HERE + '/xclient.py', 'stress', '200'], 'stress%d' % i)
        p.wait(60)
    p = s.spawn([sys.executable, HERE + '/xclient.py', 'flicker', '200'], 'flicker')
    check(wait_for(lambda: 'flickered' in open(T + '/flicker.out').read(), 30), 'flicker finished')
    check(wait_for(lambda: len(set(s.clients()) - base) == 1, 5), 'the flickering window managed once: %d' %
          len(set(s.clients()) - base))
    p.wait(10)
    check(s.wm.poll() is None, 'g4-wm still running')
    check(wait_for(lambda: set(s.clients()) == base, 5), 'all gone: %d left' % len(set(s.clients()) - base))
    t0 = time.monotonic()
    c = s.make('Responsive', 200, 100)
    check(time.monotonic() - t0 < 1.0, 'still quick to manage a window: %.2fs' % (time.monotonic() - t0))
    print('      (stress: %s; %s; memory %d kB -> %d kB, with the sanitizers)' %
          (open(T + '/stress0.out').read().strip(), open(T + '/stress1.out').read().strip(), rss0, rss(s.wm.pid)))


def rss(pid):
    for line in open('/proc/%d/status' % pid):
        if line.startswith('VmRSS'):
            return int(line.split()[1])
    return 0


def t_close(s):
    """Closing: the red light and _NET_CLOSE_WINDOW ask (WM_DELETE_WINDOW); Command-W too; a
    program that can't be asked is ended; one that has stopped is ended on a second close."""
    p = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Polite'], 'polite')
    c = s.find('Polite')
    fx, fy, fw, fh = s.geom(s.frame(c))
    time.sleep(0.3)
    xdo('mousemove', fx + 15, fy + 13)
    time.sleep(0.3)
    s.shot('frame-hover', (fx - 10, fy - 10, fw + 20, 60))
    xdo('click', 1)
    check(wait_for(lambda: 'delete' in open(T + '/polite.out').read()), 'the red light: WM_DELETE_WINDOW')
    check(wait_for(lambda: c not in s.clients()), 'and it went')
    s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Polite2'], 'polite2')
    c = s.find('Polite2')
    s.message(c, '_NET_CLOSE_WINDOW', 0, 2)
    check(wait_for(lambda: 'delete' in open(T + '/polite2.out').read()), '_NET_CLOSE_WINDOW: WM_DELETE_WINDOW')
    s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Polite3'], 'polite3')
    c = s.find('Polite3')
    check(wait_for(lambda: s.active() == c), 'focused')
    xdo('key', 'super+w')
    check(wait_for(lambda: 'delete' in open(T + '/polite3.out').read()), 'Command-W: WM_DELETE_WINDOW')
    rude = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Rude', '--no-delete'], 'rude')
    c = s.find('Rude')
    s.message(c, '_NET_CLOSE_WINDOW', 0, 2)
    check(wait_for(lambda: rude.poll() is not None and c not in s.clients(), 5),
          "can't be asked: its connection ended")
    hung = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Hung', '--hang'], 'hung')
    c = s.find('Hung')
    s.message(c, '_NET_CLOSE_WINDOW', 0, 2)
    time.sleep(0.5)
    check(hung.poll() is None, 'asked once: left to answer')
    time.sleep(3.2)
    check(c in s.clients(), 'still there')
    s.message(c, '_NET_CLOSE_WINDOW', 0, 2)
    # (Its connection is ended: its windows go. The program itself finds out when it next
    # talks to X; this one never does.)
    check(wait_for(lambda: c not in s.clients(), 5), 'stopped, asked again 3 s later: ended')


def t_focus_stealing(s):
    """A window opened with _NET_WM_USER_TIME 0, or older than the person's last input, waits
    behind, asking for attention; a program's request to come forward is held to the same."""
    a = s.make('Working', 400, 300, cls='Writer')
    check(wait_for(lambda: s.active() == a), 'focused')
    s.win(a).change_property(s.atom('_NET_WM_USER_TIME'), Xatom.CARDINAL, 32, [50000])
    s.d.flush()
    time.sleep(0.1)
    b = s.make('No Focus Please', 200, 100, cls='Quiet', props={'_NET_WM_USER_TIME': (Xatom.CARDINAL, 32, [0])})
    time.sleep(0.3)
    check(s.active() == a, 'user time 0: not focused')
    check(s.stacking().index(b) < s.stacking().index(a), 'behind the window in front')
    c = s.make('Late', 200, 100, cls='Slow', props={'_NET_WM_USER_TIME': (Xatom.CARDINAL, 32, [40000])})
    time.sleep(0.3)
    check(s.active() == a, 'opened before the last input: not focused')
    check('_NET_WM_STATE_DEMANDS_ATTENTION' in s.states(c), 'asks for attention')
    s.message(c, '_NET_ACTIVE_WINDOW', 1, 30000)
    time.sleep(0.3)
    check(s.active() == a, 'a program asking with an old time: refused')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == c), 'the Dock (a pager) asking: granted')
    check('_NET_WM_STATE_DEMANDS_ATTENTION' not in s.states(c), 'attention given')
    d = s.make('Fresh', 200, 100, cls='Quick', props={'_NET_WM_USER_TIME': (Xatom.CARDINAL, 32, [90000])})
    check(wait_for(lambda: s.active() == d), 'a newer time: focused')


def frames_snapshot(s):
    out = {}
    for c in s.clients():
        out[c] = (s.geom(c), s.prop(s.win(c), '_NET_WM_DESKTOP'), s.wm_state(c), sorted(s.states(c)))
    return out


def t_restart(s):
    """SIGHUP: g4-wm starts afresh and takes every window back as it was: place, desktop,
    minimised, zoomed; the workspace shown kept."""
    s.spawn(['xterm', '-title', 'Restart One'], 'xr1')
    a = s.find('Restart One')
    b = s.make('Restart Two', 300, 200)
    c = s.make('Restart Mini', 300, 200)
    d = s.make('Restart Zoom', 300, 200)
    e = s.make('Restart Desk', 300, 200)
    s.message(c, 'WM_CHANGE_STATE', 3)
    s.set_state(d, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
    s.message(e, '_NET_WM_DESKTOP', 2, 2)
    s.message(0, '_NET_CURRENT_DESKTOP', 2, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [2] and s.wm_state(c) == 3), 'set up')
    time.sleep(0.3)
    before = frames_snapshot(s)
    order = [w for w in s.stacking() if w in (a, b, d)]
    pid = s.wm.pid
    os.kill(pid, signal.SIGHUP)
    time.sleep(0.3)
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') and s.wm.poll() is None, 5), 'running again')
    check(wait_for(lambda: set(s.clients()) == set(before), 5), 'every window taken back')
    time.sleep(0.5)
    after = frames_snapshot(s)
    for w in before:
        b0 = list(before[w])
        a0 = list(after[w])
        b0[3] = [x for x in b0[3] if x != '_NET_WM_STATE_FOCUSED']
        a0[3] = [x for x in a0[3] if x != '_NET_WM_STATE_FOCUSED']
        check(b0 == a0, 'window %x as it was: %r -> %r' % (w, b0, a0))
    check(s.prop(s.root, '_NET_CURRENT_DESKTOP') == [2], 'the workspace kept')
    check(s.prop(s.win(s.frame(a)), '_G4_FRAME') == FRAME, 'framed again')
    check(s.prop(s.win(d), '_G4_WM_SNAP') is None, 'what it kept for the restart read, and taken away')
    check([w for w in s.stacking() if w in (a, b, d)] == order, 'the same order, front to back')
    check(s.wm.pid == pid, 'the same process (started afresh in place: the session goes on)')


def t_replace(s):
    """--replace: a new g4-wm takes over (WM_S0), every window kept; the old one stands by
    and takes them back when the new one leaves."""
    s.spawn(['xterm', '-title', 'Replace Me'], 'xrep')
    a = s.find('Replace Me')
    b = s.make('Replace Two', 300, 200)
    before = {w: s.geom(w) for w in s.clients()}
    old = s.wm
    oldcheck = s.prop(s.root, '_NET_SUPPORTING_WM_CHECK')
    new = s.start_wm('--replace', log='wm2.log')
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') not in (None, oldcheck), 10), 'the new one in charge')
    check(new.poll() is None, 'the new one runs')
    check(wait_for(lambda: set(s.clients()) == set(before) and all(s.frame(w) for w in before), 5),
          'it has every window, framed')
    for w, g in before.items():
        check(wait_for(lambda: s.geom(w) == g), 'window %x where it was: %r -> %r' % (w, g, s.geom(w)))
    # The old one (the session's) stands by, and takes the windows back when the new one goes.
    check(old.poll() is None, 'the old one stands by (the session goes on)')
    newcheck = s.prop(s.root, '_NET_SUPPORTING_WM_CHECK')
    new.terminate()
    check(new.wait(5) == 0, 'the new one left cleanly')
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') not in (None, newcheck), 10),
          'the old one back in charge')
    check(wait_for(lambda: all(s.frame(w) for w in before), 5), 'every window framed again')
    for w, g in before.items():
        check(wait_for(lambda: s.geom(w) == g), 'window %x where it was: %r -> %r' % (w, g, s.geom(w)))
    s.wm = old


def t_exit(s):
    """SIGTERM: g4-wm leaves every window on the root, mapped, where it was, minimised or not
    and on any desktop."""
    s.spawn(['xterm', '-title', 'Exit One'], 'xe1')
    a = s.find('Exit One')
    b = s.make('Exit Two', 300, 200)
    c = s.make('Exit Three', 300, 200)
    s.message(b, '_NET_WM_DESKTOP', 3, 2)
    s.message(c, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: s.wm_state(c) == 3 and not s.viewable(b)), 'set up')
    geoms = {w: s.geom(w) for w in (a, b, c)}
    s.wm.terminate()
    check(s.wm.wait(5) == 0, 'left cleanly')
    for w in (a, b, c):
        check(s.parent(w) == s.root.id, 'window %x back on the root' % w)
        check(s.viewable(w), 'window %x mapped' % w)
    for w in (a, b):
        g, g0 = s.geom(w), geoms[w]
        check(g[2:] == g0[2:], 'window %x its size' % w)
    check(not s.prop(s.root, '_NET_SUPPORTING_WM_CHECK'), 'no longer says a window manager is here')
    check(not s.prop(s.root, '_NET_CLIENT_LIST'), 'and manages no windows')
    # Taken back by a new g4-wm, in the same places.
    s.start_wm()
    check(wait_for(lambda: all(s.frame(w) for w in (a, b, c))), 'a new g4-wm takes them')
    time.sleep(0.3)
    for w in (a, b):
        check(s.geom(w) == geoms[w], 'window %x where it was: %r -> %r' % (w, geoms[w], s.geom(w)))
    check(s.wm_state(c) == 3, 'the minimised one minimised again')
    check(s.prop(s.win(b), '_NET_WM_DESKTOP') == [3] and not s.viewable(b), 'the one on desktop 4 there again')


def t_move(s):
    """Moving: by the title bar (snapping to the work area, never under the menu bar), and
    by Option-drag anywhere; the program told where it is (a synthetic ConfigureNotify)."""
    dock(s, 'Menu Bar', 0, 24, top=24)
    c = s.make('Mover', 300, 200)
    s.events()
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + 150, fy + 12)
    xdo('mousedown', 1)
    for i in range(1, 9):
        xdo('mousemove', fx + 150 + i * 10, fy + 12 + i * 5)
        time.sleep(0.01)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(s.frame(c))[:2] == (fx + 80, fy + 40)), 'moved by the title bar: %r -> %r' %
          ((fx, fy), s.geom(s.frame(c))[:2]))
    time.sleep(0.1)
    ev = [e for e in s.events() if e.type == X.ConfigureNotify and e.send_event]
    check(ev, 'told by a synthetic ConfigureNotify')
    check((ev[-1].x, ev[-1].y) == s.geom(c)[:2], 'where it is on the screen: %r vs %r' % ((ev[-1].x, ev[-1].y), s.geom(c)[:2]))
    fx, fy = s.geom(s.frame(c))[:2]
    xdo('mousemove', fx + 150, fy + 12)
    xdo('mousedown', 1)
    for i in range(1, 9):
        xdo('mousemove', fx + 150, max(10, fy + 12 - i * 40))     # (not the very top: that zooms)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(s.frame(c))[1] == 24), 'never under the menu bar: %r' % (s.geom(s.frame(c)),))
    check('_NET_WM_STATE_MAXIMIZED_VERT' not in s.states(c), 'over the menu bar, short of the top: not zoomed')
    fx, fy = s.geom(s.frame(c))[:2]
    xdo('mousemove', fx + 100, fy + 100)
    xdo('keydown', 'alt')
    xdo('mousedown', 1)
    for i in range(1, 6):
        xdo('mousemove', fx + 100 + i * 10, fy + 100 + i * 10)
    xdo('mouseup', 1)
    xdo('keyup', 'alt')
    check(wait_for(lambda: s.geom(s.frame(c))[:2] == (fx + 50, fy + 50)), 'Option-drag moves: %r -> %r' %
          ((fx, fy), s.geom(s.frame(c))[:2]))
    # Snapping to the left of the work area.
    fx, fy = s.geom(s.frame(c))[:2]
    xdo('mousemove', fx + 150, fy + 12)
    xdo('mousedown', 1)
    for i in range(1, 6):
        xdo('mousemove', fx + 150 - (fx - 6) * i // 5, fy + 12)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(s.frame(c))[0] == 0), 'snaps to the edge: %r' % (s.geom(s.frame(c)),))


def t_keys(s):
    """Command-Tab and Command-Shift-Tab go round the programs (the switcher: its own
    tests); Command-` the program's own windows; Command-Control-F zooms; Command-H hides
    the program."""
    a = s.make('Key A', 300, 200, cls='Alpha')
    b = s.make('Key B', 300, 200, cls='Beta')
    c = s.make('Key C', 300, 200, cls='Alpha')
    check(wait_for(lambda: s.active() == c), 'C in front')
    xdo('key', 'super+Tab')
    check(wait_for(lambda: s.active() == b), 'Command-Tab: the program before (Beta)')
    xdo('key', 'super+Tab')
    check(wait_for(lambda: s.active() == c), 'again: back to Alpha, its window last used (C)')
    xdo('key', 'super+shift+Tab')
    check(wait_for(lambda: s.active() == b), 'Command-Shift-Tab: Beta')
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == a), 'A')
    xdo('key', 'super+grave')
    check(wait_for(lambda: s.active() == c), "Command-`: the program's other window (C)")
    xdo('key', 'super+grave')
    check(wait_for(lambda: s.active() == a), "and back (A)")
    xdo('key', 'super+ctrl+f')
    check(wait_for(lambda: '_NET_WM_STATE_MAXIMIZED_VERT' in s.states(a)), 'Command-Control-F: zoomed')
    xdo('key', 'super+ctrl+f')
    check(wait_for(lambda: '_NET_WM_STATE_MAXIMIZED_VERT' not in s.states(a)), 'and back')
    xdo('key', 'super+h')
    check(wait_for(lambda: s.wm_state(a) == 3 and s.wm_state(c) == 3), 'Command-H: both Alpha windows hidden')
    check(s.wm_state(b) == 1, 'Beta not')
    check(wait_for(lambda: s.active() == b), 'Beta in front')


def t_shaped(s):
    """A shaped program (xeyes): its frame takes its shape, below the title bar."""
    s.spawn(['xeyes', '-geometry', '200x150'], 'xeyes')
    c = s.find('xeyes')
    f = s.frame(c)
    check(wait_for(lambda: s.win(f).shape_query_extents().bounding_shaped), 'the frame is shaped')
    rects = s.win(f).shape_get_rectangles(shape.SK.Bounding).rectangles
    check(len(rects) > 20, 'by the eyes: %d rectangles' % len(rects))
    fw = s.geom(f)[2]
    row = sorted((r.x, r.x + r.width) for r in rects if r.y <= 20 < r.y + r.height)
    check(row and row[0][0] == 0 and row[-1][1] == fw and all(row[i][1] >= row[i + 1][0] for i in range(len(row) - 1)),
          'the title bar whole: %r' % row)
    time.sleep(0.2)
    fx, fy, fw, fh = s.geom(f)
    s.shot('frame-shaped', (fx - 10, fy - 10, fw + 20, fh + 20))


def t_frame_extents(s):
    """_NET_REQUEST_FRAME_EXTENTS before mapping: what the frame will add."""
    w = s.make('Asking', 200, 100, mapit=False)
    s.message(w, '_NET_REQUEST_FRAME_EXTENTS')
    check(wait_for(lambda: s.prop(s.win(w), '_NET_FRAME_EXTENTS') == EXT), 'a plain window: %r' %
          s.prop(s.win(w), '_NET_FRAME_EXTENTS'))
    w2 = s.make('No Frame', 200, 100, motif=0, mapit=False)
    s.message(w2, '_NET_REQUEST_FRAME_EXTENTS')
    check(wait_for(lambda: s.prop(s.win(w2), '_NET_FRAME_EXTENTS') == [0, 0, 0, 0]), 'no decorations wanted: none')
    s.win(w2).map()
    s.d.flush()
    check(wait_for(lambda: w2 in s.clients()), 'managed')
    check(s.prop(s.win(s.frame(w2)), '_G4_FRAME') == [0, 0, 0, 0], 'Motif no decorations: unframed')
    # Changing its mind once mapped: framed, the window where it was.
    g = s.geom(w2)
    s.win(w2).change_property(s.atom('_MOTIF_WM_HINTS'), s.atom('_MOTIF_WM_HINTS'), 32, [2, 0, 1, 0, 0])
    s.d.flush()
    check(wait_for(lambda: s.prop(s.win(s.frame(w2)), '_G4_FRAME') == FRAME), 'decorations asked: framed')
    check(s.geom(w2) == g, 'the window stayed put: %r -> %r' % (g, s.geom(w2)))


def t_argb(s):
    """A window with an alpha channel (32-bit visual): its frame has one too."""
    c = s.make('Alpha Window', 300, 200, depth=32)
    f = s.frame(c)
    check(s.win(f).get_geometry().depth == 32, 'the frame is 32-bit')
    time.sleep(0.2)
    fx, fy, fw, fh = s.geom(f)
    s.shot('frame-argb', (fx - 10, fy - 10, fw + 20, fh + 20))


def t_zenity(s):
    """zenity (GTK 4, libadwaita: always draws its own frame): unframed, managed, focused."""
    s.spawn(['zenity', '--info', '--text=Hello from zenity', '--title=Zenity Info'], 'zenity')
    c = s.find('Zenity Info', 15)
    f = s.frame(c)
    check(f, 'managed')
    check(wait_for(lambda: s.prop(s.win(f), '_G4_FRAME') == [0, 0, 0, 0]), 'draws its own frame: none from us')
    check(wait_for(lambda: s.active() == c), 'focused')
    time.sleep(0.8)
    s.shot('zenity')


def t_adopt(s):
    """Windows open before g4-wm starts are taken in where they are."""
    s.wm.terminate()
    s.wm.wait(5)
    s.spawn(['xterm', '-geometry', '60x10+40+60', '-title', 'Before WM'], 'xpre')
    time.sleep(1)
    w = [k.id for k in s.root.query_tree().children if s.prop(k, 'WM_NAME') == 'Before WM']
    check(w, 'the xterm is there')
    c = w[0]
    g = s.win(c).get_geometry()
    s.start_wm()
    check(wait_for(lambda: c in s.clients() and s.frame(c)), 'taken in')
    check(s.geom(s.frame(c))[:2] == (g.x, g.y), 'its frame where the window was (NorthWest gravity): %r %r' %
          ((g.x, g.y), s.geom(s.frame(c))))


def t_looks(s):
    """Screenshots: in front, behind, the lights under the pointer and held down, a dialog."""
    dock(s, 'Menu Bar', 0, 24, top=24)
    s.spawn([GTK, 'normal', 'Behind'], 'gl1')
    b = s.find('Behind')
    s.spawn(['xterm', '-geometry', '70x16+300+330', '-title', 'In Front'], 'gl2')
    a = s.find('In Front')
    s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.2)
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.6)
    xdo('mousemove', 1000, 740)
    time.sleep(0.2)
    s.shot('frames-focused-unfocused')
    fx, fy, fw, fh = s.geom(s.frame(a))
    bx, by, bw, bh = s.geom(s.frame(b))
    check(by + 40 < fy, 'laid out apart: %r %r' % ((bx, by), (fx, fy)))
    title = lambda x, y, w: (x - 8, y - 8, w + 16, 44)
    s.shot('title-focused', title(fx, fy, fw))
    s.shot('title-unfocused', title(bx, by, bw))
    xdo('mousemove', bx + 35, by + 13)
    time.sleep(0.3)
    s.shot('title-unfocused-hover', title(bx, by, bw))
    xdo('mousemove', fx + 55, fy + 13)
    time.sleep(0.3)
    s.shot('title-focused-hover', title(fx, fy, fw))
    xdo('mousedown', 1)
    time.sleep(0.3)
    s.shot('title-focused-pressed', title(fx, fy, fw))
    xdo('mousemove', fx + 300, fy + 200)
    time.sleep(0.1)
    xdo('mouseup', 1)
    time.sleep(0.2)
    check(s.wm.poll() is None, 'still running')
    check(s.wm_state(a) == 1 and '_NET_WM_STATE_MAXIMIZED_VERT' not in s.states(a),
          'let go away from the light: nothing done')
    # The lights, larger: in front, under the pointer, held, behind, behind under the pointer.
    parts = []
    for n in ('title-focused', 'title-focused-hover', 'title-focused-pressed', 'title-unfocused',
              'title-unfocused-hover'):
        z = os.path.join(T, 'z-%s.png' % n)
        subprocess.run(['convert', os.path.join(OUT, n + '.png'), '-crop', '90x40+0+0', '+repage', '-filter',
                        'point', '-resize', '400%', z])
        parts.append(z)
    subprocess.run(['convert'] + parts + ['-append', os.path.join(OUT, 'lights-zoomed.png')])


def t_click_focus(s):
    """A click on a window behind brings it forward and goes on to it; a click on the Dock
    leaves the window in front as it is (and reaches the Dock)."""
    us = dict(flags=Xutil.USPosition, x=100, y=100)
    b = s.make('Behind Click', 400, 300, x=100, y=100, hints=us, events=X.ButtonPressMask, cls='Bee')
    a = s.make('Front Click', 400, 300, x=300, y=250, hints=dict(flags=Xutil.USPosition, x=300, y=250), cls='Ay')
    dk = dock(s, 'Dock', SH - 70, 70, bottom=70, events=X.ButtonPressMask)
    check(wait_for(lambda: s.active() == a), 'the newer one in front')
    s.events()
    bx, by = s.geom(b)[:2]
    xdo('mousemove', bx + 40, by + 60)
    xdo('click', 1)
    check(wait_for(lambda: s.active() == b), 'clicked: in front')
    check(wait_for(lambda: s.stacking().index(b) > s.stacking().index(a)), 'and above')
    time.sleep(0.1)
    ev = [e for e in s.events() if e.type == X.ButtonPress]
    check(any(e.window.id == b for e in ev), 'the click went on to it')
    xdo('mousemove', 500, SH - 30)
    xdo('click', 1)
    time.sleep(0.3)
    ev = [e for e in s.events() if e.type == X.ButtonPress]
    check(any(e.window.id == dk for e in ev), 'the Dock got its click')
    check(s.active() == b, 'and the window in front is still in front')


def t_close_focus(s):
    """When the window in front goes: its dialog's window gets the keyboard, else its
    program's next window, else the window in front."""
    a = s.make('X One', 300, 200, cls='Xprog')
    b = s.make('Y One', 300, 200, cls='Yprog')
    c = s.make('X Two', 300, 200, cls='Xprog')
    check(wait_for(lambda: s.active() == c), 'X Two in front')
    s.win(c).destroy()
    s.d.flush()
    check(wait_for(lambda: s.active() == a), "its program's other window next, not the one above it")
    s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == b), 'Y in front')
    d = s.make('Y Dialog', 200, 100, transient=b, cls='Yprog')
    check(wait_for(lambda: s.active() == d), 'its dialog')
    s.win(d).unmap()
    s.d.flush()
    check(wait_for(lambda: s.active() == b), 'the dialog gone: its window')
    check(wait_for(lambda: d not in s.clients()), 'let go of')
    check(s.wm_state(d) in (None, 0), 'WM_STATE Withdrawn')
    check(s.prop(s.win(d), '_NET_WM_DESKTOP') is None, '_NET_WM_DESKTOP taken away')
    s.win(b).destroy()
    s.win(a).destroy()
    s.d.flush()
    check(wait_for(lambda: s.active() == 0), 'none left: nothing in front')


def t_layers(s):
    """_NET_WM_STATE_ABOVE and _BELOW: kept above and below whatever comes forward."""
    top = s.make('On Top', 300, 200)
    s.set_state(top, 1, '_NET_WM_STATE_ABOVE')
    low = s.make('Below', 300, 200)
    s.set_state(low, 1, '_NET_WM_STATE_BELOW')
    n = s.make('Normal', 300, 200)
    st = s.stacking()
    check(wait_for(lambda: s.stacking().index(low) < s.stacking().index(n) < s.stacking().index(top)),
          'below, normal, above: %r' % s.stacking())
    s.message(low, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == low), 'the one below in front (the keyboard)')
    check(s.stacking().index(low) < s.stacking().index(n), 'but still below')
    s.set_state(top, 0, '_NET_WM_STATE_ABOVE')
    s.message(n, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.stacking().index(n) > s.stacking().index(top)), 'no longer kept above')
    check('_NET_WM_STATE_ABOVE' not in s.states(top), 'and says so')


def t_take_focus(s):
    """WM_TAKE_FOCUS (a program that sets the focus itself, as Java and Tk do) is told,
    with a real time; a window that takes no input at all is in front, but the keyboard
    goes nowhere."""
    g = s.make('Globally Active', 300, 200, protocols=['WM_TAKE_FOCUS', 'WM_DELETE_WINDOW'],
               wmhints=dict(flags=Xutil.InputHint, input=0))
    check(wait_for(lambda: s.active() == g), 'in front')
    time.sleep(0.2)
    tf = [e for e in s.events() if e.type == X.ClientMessage and e.data[1][0] == s.atom('WM_TAKE_FOCUS')]
    check(tf, 'told WM_TAKE_FOCUS')
    check(tf[-1].data[1][1] != 0, 'with a real time, not CurrentTime')
    n = s.make('No Input', 300, 200, protocols=['WM_DELETE_WINDOW'], wmhints=dict(flags=Xutil.InputHint, input=0))
    check(wait_for(lambda: s.stacking()[-1] == n), 'a window that takes no input comes in front')
    check(s.active() == g, 'but the keyboard stays where it was')
    check('_NET_WM_STATE_DEMANDS_ATTENTION' not in s.states(n), 'not asking for attention')
    f = s.d.get_input_focus().focus
    check(getattr(f, 'id', f) not in (n, s.frame(n)), 'the keyboard not given to it')


def t_screen_resize(s):
    """The screen changing size (xrandr, a projector; in a nested Xephyr, which can): the
    work area follows; zoomed and full-screen windows refit; no title bar left off screen."""
    n = nested(s, ['-screen', '%dx%d' % (SW, SH), '-resizeable'])
    try:
        xr = lambda *a: subprocess.run(['xrandr'] + list(a), env=n.env, stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL)
        dock(n, 'Menu Bar', 0, 24, top=24)
        z = n.make('Zoomed', 300, 200)
        n.set_state(z, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
        f = n.make('Full', 300, 200)
        n.set_state(f, 1, '_NET_WM_STATE_FULLSCREEN')
        far = n.make('Far Right', 200, 150, x=850, y=550, hints=dict(flags=Xutil.USPosition, x=850, y=550))
        check(wait_for(lambda: n.geom(f) == (0, 0, SW, SH)), 'full screen')
        xr('-s', '800x600')
        check(wait_for(lambda: n.prop(n.root, '_NET_DESKTOP_GEOMETRY') == [800, 600], 5), 'the new size known: %r' %
              n.prop(n.root, '_NET_DESKTOP_GEOMETRY'))
        check(wait_for(lambda: n.prop(n.root, '_NET_WORKAREA')[:4] == [0, 24, 800, 576]), 'the work area: %r' %
              n.prop(n.root, '_NET_WORKAREA')[:4])
        check(wait_for(lambda: n.geom(f) == (0, 0, 800, 600)), 'full screen refitted: %r' % (n.geom(f),))
        check(wait_for(lambda: n.geom(n.frame(z))[2] == 800), 'zoomed refitted: %r' % (n.geom(n.frame(z)),))
        fx, fy = n.geom(n.frame(far))[:2]
        check(fx <= 800 - 60 and fy <= 600 - 26, 'the far window reachable: %r' % ((fx, fy),))
        xr('-s', '1600x1200')
        check(wait_for(lambda: n.geom(f) == (0, 0, 1600, 1200)), 'larger: full screen refitted: %r' % (n.geom(f),))
        check(wait_for(lambda: n.geom(n.frame(z))[2] == 1600), 'zoomed refitted')
        check(n.wm.poll() is None, 'g4-wm still running')
    finally:
        n.stop_wm_only()


def t_screen_restore(s, parked=False):
    """The screen smaller for a while (a game's 800x600) and back: windows fitted to it, every
    Space's (shrunk if too wide, wholly on it if they fit), tiles and zoomed ones following it;
    back at 1024x768, each where it was, but for one moved meanwhile."""
    n = nested(s, ['-screen', '%dx%d' % (SW, SH), '-resizeable'])
    try:
        if parked:
            owner = n.root.create_window(-10, -10, 1, 1, 0, n.d.screen().root_depth)
            owner.set_selection_owner(n.atom('_NET_WM_CM_S0'), X.CurrentTime)
            n.d.sync()
        is_parked = lambda w: n.viewable(w) and n.win(n.frame(w)).shape_get_rectangles(shape.SK.Input).rectangles == []
        env = n.env
        xr = lambda *a: subprocess.run(['xrandr'] + list(a), env=env, stdout=subprocess.DEVNULL,
                                       stderr=subprocess.DEVNULL)
        key = lambda k: subprocess.run(['xdotool', 'key', k], env=env)
        dock(n, 'Menu Bar', 0, 24, top=24)
        dock(n, 'Dock', SH - 70, 70, bottom=70)
        at = lambda name, w, h, x, y: n.make(name, w, h, x=x, y=y, hints=dict(flags=Xutil.USPosition, x=x, y=y))
        placed = at('Placed', 300, 200, 600, 400)
        wide = at('Wide', 900, 500, 50, 60)
        moved = at('Moved', 300, 200, 100, 300)
        away = at('Away', 300, 200, 650, 450)
        n.message(away, '_NET_WM_DESKTOP', 1, 2)
        check(wait_for(lambda: n.prop(n.win(away), '_NET_WM_DESKTOP') == [1]), 'one on the second Space')
        if parked:
            check(wait_for(lambda: is_parked(away)), 'with a compositor: parked')
        zoomed = at('Zoomed', 300, 200, 200, 150)
        n.set_state(zoomed, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
        check(wait_for(lambda: n.geom(n.frame(zoomed))[2] == SW), 'zoomed')
        tile = at('Tile', 300, 200, 300, 200)
        check(wait_for(lambda: n.active() == tile), 'the tile in front')
        key('super+alt+Left')
        check(wait_for(lambda: n.geom(n.frame(tile))[:3] == (0, 24, SW // 2)), 'snapped to the left half: %r' %
              (n.geom(n.frame(tile)),))
        before = {w: n.geom(n.frame(w)) for w in (placed, wide, moved, away)}

        xr('-s', '800x600')
        check(wait_for(lambda: n.prop(n.root, '_NET_DESKTOP_GEOMETRY') == [800, 600], 5), 'smaller: %r' %
              n.prop(n.root, '_NET_DESKTOP_GEOMETRY'))
        wa = (0, 24, 800, 600 - 24 - 70)
        inside = lambda g: g[0] >= wa[0] and g[1] >= wa[1] and g[0] + g[2] <= wa[0] + wa[2] and g[1] + g[3] <= wa[1] + wa[3]
        for w, what in [(placed, 'the window at 600,400'), (away, "the second Space's"), (moved, 'the one at 100,300')]:
            check(wait_for(lambda: inside(n.geom(n.frame(w)))), '%s wholly on the smaller screen: %r' %
                  (what, n.geom(n.frame(w))))
        check(wait_for(lambda: n.geom(n.frame(wide))[2] <= 800 and inside(n.geom(n.frame(wide)))),
              'the 900-wide one shrunk to fit: %r' % (n.geom(n.frame(wide)),))
        if parked:
            check(is_parked(away), "the second Space's still parked")
        check(wait_for(lambda: n.geom(n.frame(zoomed))[2] == 800), 'zoomed: the smaller screen: %r' %
              (n.geom(n.frame(zoomed)),))
        check(wait_for(lambda: n.geom(n.frame(tile))[:3] == (0, 24, 400)), 'the tile: the left half of it: %r' %
              (n.geom(n.frame(tile)),))
        # Meanwhile the program moves one itself.
        n.d.create_resource_object('window', moved).configure(x=420, y=330)
        n.d.flush()
        check(wait_for(lambda: n.geom(n.frame(moved))[:2] != before[moved][:2] and
                       abs(n.geom(n.frame(moved))[0] - 420) < 30), 'one moved meanwhile: %r' % (n.geom(n.frame(moved)),))
        moved_at = n.geom(n.frame(moved))

        xr('-s', '%dx%d' % (SW, SH))
        check(wait_for(lambda: n.prop(n.root, '_NET_DESKTOP_GEOMETRY') == [SW, SH], 5), 'back to %dx%d' % (SW, SH))
        for w, what in [(placed, 'the window at 600,400'), (wide, 'the 900-wide one'), (away, "the second Space's")]:
            check(wait_for(lambda: n.geom(n.frame(w)) == before[w]), '%s back where it was: %r, was %r' %
                  (what, n.geom(n.frame(w)), before[w]))
        check(n.geom(n.frame(moved)) == moved_at, 'the one moved meanwhile left where it was moved to: %r' %
              (n.geom(n.frame(moved)),))
        check(wait_for(lambda: n.geom(n.frame(zoomed))[2] == SW), 'zoomed: the whole width again')
        check(wait_for(lambda: n.geom(n.frame(tile))[:3] == (0, 24, SW // 2)), 'the tile: the left half again: %r' %
              (n.geom(n.frame(tile)),))
        check(n.prop(n.win(away), '_NET_WM_DESKTOP') == [1], 'still on the second Space')
        if parked:
            check(is_parked(away), 'and still parked')
            n.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
            check(wait_for(lambda: n.active() == away and not is_parked(away) and
                           n.geom(n.frame(away)) == before[away]), 'its Space: in front, where it was')
        check(n.wm.poll() is None, 'g4-wm still running')
    finally:
        n.stop_wm_only()


def t_screen_restore_parked(s):
    """The same with a compositor: the second Space's window, parked, fitted and given back
    the same, and parked all the while."""
    t_screen_restore(s, parked=True)


def t_mpv(s):
    """mpv: full screen by itself (--fs) and out again with its f key, framed again."""
    s.spawn(['mpv', '--fs', '--vo=x11', '--no-audio', '--loop=inf', '--title=mpv test', '--no-config',
             '--input-default-bindings=yes', 'av://lavfi:testsrc=size=320x240:rate=10'], 'mpv')
    c = s.find('mpv test', 20)
    check(wait_for(lambda: s.geom(c) == (0, 0, SW, SH), 8), 'full screen: %r' % (s.geom(c),))
    check('_NET_WM_STATE_FULLSCREEN' in s.states(c), 'says so')
    check(s.prop(s.win(s.frame(c)), '_G4_FRAME') == [0, 0, 0, 0], 'no frame')
    time.sleep(1)
    s.shot('mpv-fullscreen')
    check(wait_for(lambda: s.active() == c), 'has the keyboard')
    xdo('key', 'f')
    check(wait_for(lambda: s.geom(c)[2] < SW, 5), 'f: out of full screen: %r' % (s.geom(c),))
    check(wait_for(lambda: s.prop(s.win(s.frame(c)), '_G4_FRAME') == FRAME), 'framed again')
    time.sleep(0.5)
    s.shot('mpv-window')


def t_wmaker(s):
    """From Window Maker to g4-wm (--replace: Window Maker 0.96 has no WM_S0, so its
    connection is ended) and back (g4-wm leaves; Window Maker takes the windows): no window
    lost on the way."""
    s.wm.terminate()
    s.wm.wait(5)
    s.wm = None
    os.makedirs(T + '/home/GNUstep', exist_ok=True)
    wmk = own_procs.start(['wmaker', '--no-autolaunch'], stdout=open(T + '/wmaker.out', 'w'), stderr=subprocess.STDOUT)
    s.procs.append(wmk)
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK'), 10), 'Window Maker running')
    s.spawn(['xterm', '-title', 'Under WMaker'], 'xwmk')
    a = s.find('Under WMaker', 10)
    b = s.make('Py Under WMaker', 300, 200)
    time.sleep(1)
    s.start_wm('--replace')
    check(wait_for(lambda: all((f := s.frame(w)) and s.prop(s.win(f), '_G4_FRAME') == FRAME for w in (a, b)), 8),
          'g4-wm took over and framed its windows')
    check(s.viewable(a) and s.viewable(b), 'both showing')
    stop_groups([wmk])     # (wmaker and the WindowMaker it starts: its group)
    s.wm.terminate()
    check(s.wm.wait(5) == 0, 'g4-wm left cleanly')
    s.wm = None
    wmk2 = own_procs.start(['wmaker', '--no-autolaunch'], stdout=open(T + '/wmaker2.out', 'w'), stderr=subprocess.STDOUT)
    s.procs.append(wmk2)
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK'), 10), 'Window Maker back')
    time.sleep(1.5)
    for w in (a, b):
        check(s.viewable(w), 'window %x still there, mapped' % w)
    stop_groups([wmk2])

def t_moveresize(s):
    """_NET_WM_MOVERESIZE: no drag without a button held (else it would never end); a move
    and a resize by the keyboard (arrows, Return; Escape puts it back); Option and the
    right button resize."""
    c = s.make('Handles', 300, 200, x=200, y=200, hints=dict(flags=Xutil.USPosition, x=200, y=200))
    f0 = s.geom(s.frame(c))
    xdo('mousemove', 400, 400)
    s.message(c, '_NET_WM_MOVERESIZE', 400, 400, 8, 1, 1)
    time.sleep(0.3)
    xdo('mousemove', 500, 450)
    time.sleep(0.3)
    check(s.geom(s.frame(c)) == f0, 'no button held: no drag: %r -> %r' % (f0, s.geom(s.frame(c))))
    s.message(c, '_NET_WM_MOVERESIZE', 0, 0, 10, 0, 1)      # move by the keyboard
    time.sleep(0.2)
    for k in ('Right', 'Right', 'Down'):
        xdo('key', k)
    xdo('key', 'Return')
    check(wait_for(lambda: s.geom(s.frame(c))[:2] == (f0[0] + 20, f0[1] + 10)), 'moved by the keyboard: %r -> %r' %
          (f0[:2], s.geom(s.frame(c))[:2]))
    f1 = s.geom(s.frame(c))
    s.message(c, '_NET_WM_MOVERESIZE', 0, 0, 9, 0, 1)       # resize by the keyboard
    time.sleep(0.2)
    xdo('key', 'Right')
    xdo('key', 'Down')
    xdo('key', 'Return')
    check(wait_for(lambda: s.geom(c)[2:] == (310, 210)), 'resized by the keyboard: %r' % (s.geom(c),))
    s.message(c, '_NET_WM_MOVERESIZE', 0, 0, 10, 0, 1)
    time.sleep(0.2)
    xdo('key', 'Left')
    xdo('key', 'Left')
    xdo('key', 'Escape')
    time.sleep(0.3)
    check(s.geom(s.frame(c))[:2] == f1[:2], 'Escape: back where it was')
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + fw - 20, fy + fh - 20)
    xdo('keydown', 'alt')
    xdo('mousedown', 3)
    for i in range(1, 6):
        xdo('mousemove', fx + fw - 20 + i * 10, fy + fh - 20 + i * 6)
    xdo('mouseup', 3)
    xdo('keyup', 'alt')
    check(wait_for(lambda: s.geom(c)[2:] == (360, 240)), 'Option-right-drag resizes: %r' % (s.geom(c),))
    check(s.geom(s.frame(c))[:2] == (fx, fy), 'from the corner nearest the pointer (the top left stays)')


def t_sync(s):
    """Resizing in step with the program (_NET_WM_SYNC_REQUEST): a GTK window follows the
    corner to the end; a program that says it will answer but never does (its counter is
    not one: X says so) is resized all the same."""
    s.spawn([GTK, 'normal', 'Sync GTK'], 'gsync')
    c = s.find('Sync GTK')
    time.sleep(0.5)
    check('_NET_WM_SYNC_REQUEST' in [s.name(a) for a in s.prop(s.win(c), 'WM_PROTOCOLS')], 'GTK offers it')
    w0, h0 = s.geom(c)[2:]
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + fw + 2, fy + fh + 2)
    xdo('mousedown', 1)
    for i in range(1, 21):
        xdo('mousemove', fx + fw + 2 + i * 5, fy + fh + 2 + i * 3)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(c)[2:] == (w0 + 100, h0 + 60)), 'followed to the end: %r' % (s.geom(c)[2:],))
    check('resizing in step' in open(T + '/wm.log').read(), 'the sync protocol was used')
    # Offering it with a counter that will never move (an id that isn't one).
    b = s.make('Never Answers', 300, 200, protocols=['WM_DELETE_WINDOW', '_NET_WM_SYNC_REQUEST'],
               props={'_NET_WM_SYNC_REQUEST_COUNTER': (Xatom.CARDINAL, 32, [0x7ffffff0])})
    fx, fy, fw, fh = s.geom(s.frame(b))
    t0 = time.monotonic()
    xdo('mousemove', fx + fw + 2, fy + fh + 2)
    xdo('mousedown', 1)
    for i in range(1, 11):
        xdo('mousemove', fx + fw + 2 + i * 6, fy + fh + 2 + i * 4)
    xdo('mouseup', 1)
    check(wait_for(lambda: s.geom(b)[2:] == (360, 240)), 'resized to the end all the same: %r' % (s.geom(b)[2:],))
    check(s.wm.poll() is None, 'g4-wm still running')


def t_titles(s):
    """Titles: a program changing its title thousands of times (the last one shown, g4-wm
    unbothered); a title 200 KB long (cut short); WM_NAME in Latin-1 (made UTF-8).
    _NET_WM_VISIBLE_NAME only when the title shown differs from the program's own."""
    c = s.make('Busy Title', 300, 200)
    w = s.win(c)
    t0 = time.monotonic()
    for i in range(3000):
        w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, ('Progress %d%%' % (i % 101)).encode())
    # (The last with a tab in it, which g4-wm shows as a space: shown otherwise than the
    # program has it, so _NET_WM_VISIBLE_NAME says what it shows.)
    w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, 'Done\t\u2014 all of it'.encode())
    s.d.sync()
    check(wait_for(lambda: s.prop(w, '_NET_WM_VISIBLE_NAME') == 'Done \u2014 all of it', 5),
          'the last title shown: %r' % s.prop(w, '_NET_WM_VISIBLE_NAME'))
    w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, 'Shown as given'.encode())
    s.d.sync()
    check(wait_for(lambda: s.prop(w, '_NET_WM_VISIBLE_NAME') is None, 5),
          'a title shown as the program has it: no _NET_WM_VISIBLE_NAME (EWMH; each write would wake g4-wm)')
    t1 = time.monotonic()
    b = s.make('Quick', 200, 100)
    check(time.monotonic() - t1 < 1, 'still quick')
    print('      (3000 titles in %.2fs)' % (t1 - t0))
    w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, b'x' * 200000)
    s.d.sync()
    check(wait_for(lambda: len(s.prop(w, '_NET_WM_VISIBLE_NAME') or '') == 2048, 5), 'a 200 KB title: cut short')
    l = s.make('Latin', 200, 100)
    s.win(l).delete_property(s.atom('_NET_WM_NAME'))
    s.win(l).change_property(Xatom.WM_NAME, Xatom.STRING, 8, 'Caf\xe9 cr\xe8me'.encode('latin-1'))
    s.d.sync()
    check(wait_for(lambda: s.prop(s.win(l), '_NET_WM_VISIBLE_NAME') == 'Caf\xe9 cr\xe8me'),
          'Latin-1 WM_NAME in UTF-8: %r' % s.prop(s.win(l), '_NET_WM_VISIBLE_NAME'))
    check(s.wm.poll() is None, 'g4-wm still running')


def wakes_of(pid):
    """How many times a process has slept and been woken: its voluntary context switches
    (its main thread), as the performance pass counts wake-ups. (schedstat's count of time
    slices takes in being pre-empted too.)"""
    for line in open('/proc/%d/status' % pid):
        if line.startswith('voluntary_ctxt_switches:'):
            return int(line.split()[1])
    return 0


def t_rest(s):
    """At rest g4-wm sleeps: no wake-ups of its own (no timers), with windows open, one
    parked on another desktop and a compositor; a title change costs two (its event and
    the title read; no _NET_WM_VISIBLE_NAME written back to wake it a third time), a
    click's _NET_WM_USER_TIME one (read only when a decision wants it). Its census
    (SIGUSR1, then again) writes to the log what woke it."""
    owner = s.root.create_window(-10, -10, 1, 1, 0, s.d.screen().root_depth)
    owner.set_selection_owner(s.atom('_NET_WM_CM_S0'), X.CurrentTime)
    s.d.sync()
    bars(s)
    a = s.make('Rest One', 300, 200)
    b = s.make('Rest Two', 300, 200)
    s.message(b, '_NET_WM_DESKTOP', 1, 2)
    check(wait_for(lambda: s.prop(s.win(b), '_NET_WM_DESKTOP') == [1]), 'one on desktop 2 (parked)')
    w = s.win(a)
    time.sleep(1.5)
    pid = s.wm.pid
    if not os.environ.get('G4WM_SLOW'):        # (under qemu, the emulator's own wake-ups count)
        w0 = wakes_of(pid)
        time.sleep(4)
        check(wakes_of(pid) - w0 == 0, 'nothing happening: no wake-ups in 4 s (%d)' % (wakes_of(pid) - w0))
        w0 = wakes_of(pid)
        for i in range(10):
            w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, ('Rest One %d' % i).encode())
            s.d.flush()
            time.sleep(0.2)
        time.sleep(0.3)
        n = wakes_of(pid) - w0
        check(n <= 21, 'ten title changes: %d wake-ups (two each: its event, the title read)' % n)
        check(s.prop(w, '_NET_WM_VISIBLE_NAME') is None, 'no _NET_WM_VISIBLE_NAME for a title shown as given')
        w0 = wakes_of(pid)
        for i in range(10):
            w.change_property(s.atom('_NET_WM_USER_TIME'), Xatom.CARDINAL, 32, [5000 + i])
            s.d.flush()
            time.sleep(0.2)
        time.sleep(0.3)
        n = wakes_of(pid) - w0
        check(n <= 11, 'ten clicks (_NET_WM_USER_TIME): %d wake-ups (one each)' % n)
    # The census.
    cache = os.environ.get('G4WM_CACHE', os.path.join(T, 'home', '.cache'))
    log = os.path.join(cache, 'g4-wm.log')
    os.kill(pid, signal.SIGUSR1)
    check(wait_for(lambda: 'census: counting' in open(log, errors='replace').read()), 'SIGUSR1: counting')
    for i in range(3):
        w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, ('Counted %d' % i).encode())
        s.d.flush()
        time.sleep(0.1)
    for i in range(2):
        s.root.change_property(s.atom('_G4_TEST_POKE'), Xatom.CARDINAL, 32, [i])
        s.d.flush()
        time.sleep(0.1)
    time.sleep(0.3)
    os.kill(pid, signal.SIGUSR1)
    def counted():
        t = open(log, errors='replace').read()
        return 'census: ' in t and re.search(r'census: +3  PropertyNotify _NET_WM_NAME on 0x[0-9a-f]+ \(\w+, "Counted', t) \
            and re.search(r'census: +2  PropertyNotify _G4_TEST_POKE on the root', t)
    check(wait_for(counted), 'again: what woke it, counted: %r' %
          [l for l in open(log, errors='replace').read().splitlines() if 'census' in l][-6:])
    check(s.wm.poll() is None, 'g4-wm still running')
    owner.destroy()


def t_log(s):
    """The log: ~/.cache/g4-wm.log, started afresh (the old one kept as .1) past 256 KB."""
    s.wm.terminate()
    s.wm.wait(5)
    cache = os.environ.get('G4WM_CACHE', os.path.join(T, 'home', '.cache'))   # (the G4 build's is in its chroot)
    os.makedirs(cache, exist_ok=True)
    log = os.path.join(cache, 'g4-wm.log')
    for old in (log, log + '.1'):
        # (Removed, not overwritten: the G4 build runs as root in its chroot, and its log,
        # started afresh by this test last time, is root's.)
        if os.path.exists(old):
            os.remove(old)
    with open(log, 'w') as f:
        f.write('old line\n' * 40000)          # 360 KB
    s.start_wm()
    time.sleep(0.5)
    check(os.path.exists(log + '.1') and os.path.getsize(log + '.1') >= 300000, 'the old log kept as g4-wm.log.1')
    check(os.path.getsize(log) < 20000, 'a new one started: %d bytes' % os.path.getsize(log))
    check('starting' in open(log).read(), 'saying it started')


def nested(s, args):
    """A nested X server (Xephyr) on :89, with g4-wm on it; the outer one's g4-wm stopped
    (or it would frame Xephyr's own windows)."""
    if s.wm:
        s.wm.terminate()
        s.wm.wait(5)
        s.wm = None
    listen = ['-listen', 'tcp'] if os.environ.get('G4WM_XTCP') else ['-nolisten', 'tcp']
    free_display(89, T + '/xephyr.pid')
    eph = own_procs.start(['Xephyr', ':89'] + args + listen, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    with open(T + '/xephyr.pid', 'w') as f:
        f.write('%d\n' % eph.pid)
    s.xservers.append(eph)
    n = Session(':89')
    for _ in range(100):
        try:
            n.d = display.Display(':89')
            break
        except Exception:
            time.sleep(0.05)
    n.root = n.d.screen().root
    n.start_wm(log='wm.log')
    return n


def t_monitors(s):
    """Two screens side by side (Xinerama): new windows on the screen with the pointer;
    zoom and full screen fill the window's own screen; moving snaps to its edges."""
    n = nested(s, ['+xinerama', '-screen', '800x600', '-screen', '800x600'])
    try:
        check(n.prop(n.root, '_NET_DESKTOP_GEOMETRY') == [1600, 600], 'one screen 1600 wide: %r' %
              n.prop(n.root, '_NET_DESKTOP_GEOMETRY'))
        subprocess.run(['xdotool', 'mousemove', '1200', '300'], env=n.env)
        a = n.make('On The Right', 300, 200)
        ax, ay, aw, ah = n.geom(n.frame(a))
        check(800 <= ax and ax + aw <= 1600, 'placed on the screen with the pointer: %r' % ((ax, ay, aw, ah),))
        check(near(ax + aw // 2, 1200, 2), 'in its middle')
        n.set_state(a, 1, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
        check(wait_for(lambda: n.geom(n.frame(a)) == (800, 0, 800, 600)), 'zoomed: its own screen: %r' %
              (n.geom(n.frame(a)),))
        n.set_state(a, 0, '_NET_WM_STATE_MAXIMIZED_VERT', '_NET_WM_STATE_MAXIMIZED_HORZ')
        n.set_state(a, 1, '_NET_WM_STATE_FULLSCREEN')
        check(wait_for(lambda: n.geom(a) == (800, 0, 800, 600)), 'full screen: its own screen: %r' % (n.geom(a),))
        n.set_state(a, 0, '_NET_WM_STATE_FULLSCREEN')
        subprocess.run(['xdotool', 'mousemove', '200', '300'], env=n.env)
        b = n.make('On The Left', 300, 200)
        bx = n.geom(n.frame(b))[0]
        check(bx + 300 <= 800, 'the left one on the left: %r' % (n.geom(n.frame(b)),))
        check(n.wm.poll() is None, 'g4-wm still running')
    finally:
        n.stop_wm_only()


# ---------------------------------------------------------------- snapping (snap.c)

WA = (0, 24, SW, SH - 24 - 70)          # the work area between bars(s)'s menu bar and Dock


def bars(s):
    """A menu bar (24 high) and a Dock (70) as g4-shell has them: the work area WA."""
    dock(s, 'Menu Bar', 0, 24, top=24)
    dock(s, 'Dock', SH - 70, 70, bottom=70)
    check(wait_for(lambda: s.prop(s.root, '_NET_WORKAREA')[:4] == list(WA)), 'the work area')


def frac(x0, y0, x1, y1, wa=WA):
    """A region of the work area, as g4-wm works it out (each edge rounded the same way)."""
    at = lambda b, l, f: b + int(math.floor(f * l + 0.5))
    l, r, t, b = at(wa[0], wa[2], x0), at(wa[0], wa[2], x1), at(wa[1], wa[3], y0), at(wa[1], wa[3], y1)
    return (l, t, r - l, b - t)


HALF_L, HALF_R, FILL = frac(0, 0, .5, 1), frac(.5, 0, 1, 1), frac(0, 0, 1, 1)
TL, TR, BL, BR = frac(0, 0, .5, .5), frac(.5, 0, 1, .5), frac(0, .5, .5, 1), frac(.5, .5, 1, 1)


def fr(s, c):
    return s.geom(s.frame(c))


def preview(s):
    """The snap preview: (its geometry, its depth), if it's showing."""
    for k in s.root.query_tree().children:
        try:
            if s.prop(k, 'WM_NAME') == 'g4-wm snap preview' and k.get_attributes().map_state == X.IsViewable:
                g = k.get_geometry()
                return (g.x, g.y, g.width, g.height), g.depth
        except error.BadWindow:
            pass
    return None


def title_drag(s, c, to, release=True, grab=None):
    """Drag a window by its title bar (grab: where on it, from its frame's left) to a point."""
    fx, fy, fw, fh = fr(s, c)
    gx = fx + (grab if grab is not None else fw // 2)
    xdo('mousemove', gx, fy + 12)
    xdo('mousedown', 1)
    steps = 8
    for i in range(1, steps + 1):
        xdo('mousemove', gx + (to[0] - gx) * i // steps, fy + 12 + (to[1] - fy - 12) * i // steps)
        time.sleep(0.01)
    if release:
        xdo('mouseup', 1)


def effects_file(wobbly):
    """The compositor's effects settings, as g4-wm reads them at a drag's start (its HOME's
    .config/g4linux/effects; the G4 build's HOME is in its chroot). None: no file."""
    cache = os.environ.get('G4WM_CACHE')
    home = os.path.dirname(cache) if cache else os.environ.get('HOME', os.path.join(T, 'home'))
    d = os.path.join(home, '.config', 'g4linux')
    os.makedirs(d, exist_ok=True)
    f = os.path.join(d, 'effects')
    if wobbly is None:
        if os.path.exists(f):
            os.remove(f)
    else:
        open(f, 'w').write('fade=1\ngenie=1\ncube=1\nwobbly=%d\n' % (1 if wobbly else 0))


def t_drag_said(s):
    """With a compositor and its jelly on (wobbly=1), a window dragged by its title bar: where
    it's going said on its frame at each pointer move (_G4_MOVE_TO x y, for the compositor
    to draw it there), the real window moved at most 15 times a second, and caught up when
    the pointer stops; its dialog goes along the same way. Let go: the last real move, then
    the property gone. Without the jelly, or without a compositor, every move is real."""
    owner = s.root.create_window(-10, -10, 1, 1, 0, s.d.screen().root_depth)
    owner.set_selection_owner(s.atom('_NET_WM_CM_S0'), X.CurrentTime)
    s.d.sync()
    bars(s)
    effects_file(True)
    c = s.make('Jelly', 300, 200, x=200, y=200, hints=dict(flags=Xutil.USPosition, x=200, y=200))
    dlg = s.make('Jelly Sheet', 200, 100, transient=c)
    s.set_state(dlg, 1, '_NET_WM_STATE_MODAL')
    check(wait_for(lambda: '_NET_WM_STATE_MODAL' in s.states(dlg)), 'a sheet of its own')
    d2 = display.Display(DPY)
    for w in (c, dlg):
        d2.create_resource_object('window', w).change_attributes(event_mask=X.StructureNotifyMask)
    d2.sync()

    def told():                       # (ICCCM move notices: synthetic ConfigureNotify, by window)
        n = {c: 0, dlg: 0}
        while d2.pending_events():
            e = d2.next_event()
            if e.type == X.ConfigureNotify and e.send_event and e.window.id in n:
                n[e.window.id] += 1
        return n

    def drag(steps, release=True, every=0.033):
        fx, fy, fw, fh = fr(s, c)
        gx, gy = fx + fw // 2, fy + 12
        xdo('mousemove', gx, gy)
        xdo('mousedown', 1)
        time.sleep(0.2)
        told()
        t0 = time.monotonic()
        for i in range(1, steps + 1):
            xdo('mousemove', gx + 5 * i, gy + 3 * i)
            time.sleep(max(0, t0 + every * i - time.monotonic()))     # (about 30 a second)
        took = time.monotonic() - t0
        return (fx + 5 * steps, fy + 3 * steps), took

    f0, d0 = fr(s, c), fr(s, dlg)
    to, took = drag(30)
    said = s.prop(s.win(s.frame(c)), '_G4_MOVE_TO')
    check(said == [to[0], to[1]], 'said where the pointer has taken it: %r (to %r)' % (said, to))
    check(s.prop(s.win(s.frame(dlg)), '_G4_MOVE_TO') == [d0[0] + 150, d0[1] + 90], 'its sheet said to go along: %r' %
          (s.prop(s.win(s.frame(dlg)), '_G4_MOVE_TO'),))
    n = told()
    print('      (jelly on: %d real moves for 30 pointer moves in %.2fs; its sheet %d)' % (n[c], took, n[dlg]))
    check(0.5 * 15 * took <= n[c] <= 15 * took + 3,
          'really moved at most 15 times a second, and kept up: %d in %.2fs (30 pointer moves)' % (n[c], took))
    check(wait_for(lambda: fr(s, c)[:2] == tuple(to), 2), 'the pointer stopped: really there: %r' % (fr(s, c),))
    xdo('mouseup', 1)
    check(wait_for(lambda: s.prop(s.win(s.frame(c)), '_G4_MOVE_TO') is None and
                   s.prop(s.win(s.frame(dlg)), '_G4_MOVE_TO') is None), 'let go: the property gone')
    check(fr(s, c)[:2] == tuple(to) and fr(s, dlg)[:2] == (d0[0] + 150, d0[1] + 90), 'where they were said to be: %r %r' %
          (fr(s, c), fr(s, dlg)))
    # Without the jelly: every move real, nothing said.
    effects_file(False)
    to, took = drag(20)
    n = told()
    print('      (jelly off: %d real moves for 20 pointer moves in %.2fs)' % (n[c], took))
    check(s.prop(s.win(s.frame(c)), '_G4_MOVE_TO') is None, 'wobbly off: nothing said')
    check(n[c] >= 15, 'every move real: %d for 20 pointer moves' % n[c])
    xdo('mouseup', 1)
    check(wait_for(lambda: fr(s, c)[:2] == tuple(to)), 'where it was let go')
    # Without a compositor: the same.
    effects_file(True)
    owner.destroy()
    s.d.sync()
    time.sleep(0.2)
    to, took = drag(10)
    check(s.prop(s.win(s.frame(c)), '_G4_MOVE_TO') is None, 'no compositor: nothing said')
    xdo('mouseup', 1)
    effects_file(None)
    d2.close()

def t_snap_drag(s):
    """Dragged by the title bar to a screen's edge: the left or right half of the work area,
    all of it at the top, a quarter in a corner; a preview shows where while near the edge
    (an outline without a compositor, see-through blue with one), and letting go commits."""
    bars(s)
    c = s.make('Snapper', 400, 300, x=300, y=200, hints=dict(flags=Xutil.USPosition, x=300, y=200))
    targets = [('left', (2, 400), HALF_L), ('right', (SW - 3, 400), HALF_R), ('top', (500, 2), FILL),
               ('top left', (2, 30), TL), ('top right', (SW - 3, 30), TR), ('bottom left', (2, SH - 20), BL),
               ('bottom right', (SW - 3, SH - 20), BR)]
    for name, point, want in targets:
        title_drag(s, c, point, release=False)
        check(wait_for(lambda: preview(s) and preview(s)[0] == want), '%s: the preview where it will go: %r, %r' %
              (name, preview(s), want))
        if name == 'left':
            s.shot('snap-preview-outline')
        xdo('mouseup', 1)
        check(wait_for(lambda: fr(s, c) == want), '%s: snapped there: %r, %r' % (name, fr(s, c), want))
        check(wait_for(lambda: preview(s) is None), '%s: the preview gone' % name)
        zoomed = '_NET_WM_STATE_MAXIMIZED_VERT' in s.states(c)
        check(zoomed == (name == 'top'), '%s: zoomed only at the top' % name)
        # Tiles have square corners (as Split View's do); zoomed, round as ever.
        want_frame = FRAME if name == 'top' else [0, 1, 26, 1]
        check(s.prop(s.win(s.frame(c)), '_G4_FRAME') == want_frame, '%s: _G4_FRAME %r' %
              (name, s.prop(s.win(s.frame(c)), '_G4_FRAME')))
        first = s.win(s.frame(c)).shape_get_rectangles(shape.SK.Bounding).rectangles[0]
        check((first.x == 0) == (name != 'top'), '%s: corners %s' % (name, 'square' if name != 'top' else 'round'))
    # A drag that comes back from the edge before letting go: no snap.
    s.message(c, '_NET_WM_STATE', 0, s.atom('_NET_WM_STATE_MAXIMIZED_VERT'), s.atom('_NET_WM_STATE_MAXIMIZED_HORZ'))
    fx, fy, fw, fh = fr(s, c)
    xdo('mousemove', fx + fw // 2, fy + 12)
    xdo('mousedown', 1)
    for x in (300, 100, 3, 3, 200, 400):
        xdo('mousemove', x, 300)
        time.sleep(0.03)
    check(wait_for(lambda: preview(s) is None), 'away from the edge again: the preview gone')
    xdo('mouseup', 1)
    time.sleep(0.2)
    check(fr(s, c)[2:] == (402, 327), 'not snapped: %r' % (fr(s, c),))
    # With a compositor: see-through, with an alpha channel.
    owner = s.root.create_window(-10, -10, 1, 1, 0, s.d.screen().root_depth)
    owner.set_selection_owner(s.atom('_NET_WM_CM_S0'), X.CurrentTime)
    s.d.sync()
    title_drag(s, c, (SW - 3, 400), release=False)
    check(wait_for(lambda: preview(s) and preview(s)[1] == 32), 'with a compositor: an alpha channel: %r' % (preview(s),))
    xdo('mouseup', 1)
    check(wait_for(lambda: fr(s, c) == HALF_R), 'snapped right')
    check(wait_for(lambda: preview(s) is None, 2), 'faded and gone')
    owner.destroy()
    s.d.sync()


def t_snap_unsnap(s):
    """Dragged away, a snapped or zoomed window has its size back, the pointer at the same
    place across its title bar; a double click on the title bar still minimises."""
    bars(s)
    c = s.make('Unsnap', 400, 300, x=300, y=200, hints=dict(flags=Xutil.USPosition, x=300, y=200))
    check(wait_for(lambda: s.active() == c), 'in front')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: fr(s, c) == HALF_L), 'snapped left')
    fx, fy, fw, fh = fr(s, c)
    title_drag(s, c, (600, 300), grab=100)
    check(wait_for(lambda: s.geom(c)[2:] == (400, 300)), 'its size back: %r' % (s.geom(c),))
    check(s.prop(s.win(s.frame(c)), '_G4_FRAME') == FRAME, 'unsnapped: round corners again')
    nx, ny, nw, nh = fr(s, c)
    want_x = 600 - round(100 / fw * nw)
    check(abs(nx - want_x) <= 2 and ny == 300 - 12, 'the pointer where it was on the title bar: %r (x %d)' %
          ((nx, ny), want_x))
    xdo('key', 'super+alt+Up')
    check(wait_for(lambda: fr(s, c) == FILL), 'zoomed')
    title_drag(s, c, (500, 400), grab=512)
    check(wait_for(lambda: s.geom(c)[2:] == (400, 300)), 'zoomed, dragged away: its size back: %r' % (s.geom(c),))
    check('_NET_WM_STATE_MAXIMIZED_VERT' not in s.states(c), 'not zoomed')
    xdo('key', 'super+alt+Right')
    check(wait_for(lambda: fr(s, c) == HALF_R), 'snapped right')
    # Taken hold of, then Escape: back as it was, snapped.
    title_drag(s, c, (400, 400), release=False)
    check(wait_for(lambda: s.geom(c)[2:] == (400, 300)), 'taken hold of: its size from before')
    xdo('key', 'Escape')
    xdo('mouseup', 1)
    check(wait_for(lambda: fr(s, c) == HALF_R), 'Escape: back where it was, snapped: %r' % (fr(s, c),))
    fx, fy, fw, fh = fr(s, c)
    time.sleep(0.5)
    xdo('mousemove', fx + fw // 2, fy + 12)
    xdo('click', '--repeat', 2, '--delay', 80, 1)
    check(wait_for(lambda: s.wm_state(c) == 3), 'a double click on the title bar: minimised')
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.wm_state(c) == 1 and fr(s, c) == HALF_R), 'back, still snapped right')


def t_snap_keys(s):
    """Command-Option and Left or Right (again: a third, two thirds, a half), Up (all of it),
    Down (the size before), U I J K (the quarters), C (in the middle); _G4_SNAP for the
    compositor's glide; a full-screen window left as it is."""
    bars(s)
    c = s.make('Keys', 400, 300, x=300, y=200, hints=dict(flags=Xutil.USPosition, x=300, y=200))
    check(wait_for(lambda: s.active() == c), 'in front')
    before = fr(s, c)
    for key, want, what in [
            ('Left', HALF_L, 'left half'), ('Left', frac(0, 0, 1 / 3, 1), 'left third'),
            ('Left', frac(0, 0, 2 / 3, 1), 'left two thirds'), ('Left', HALF_L, 'left half again'),
            ('Right', HALF_R, 'right half'), ('Right', frac(2 / 3, 0, 1, 1), 'right third'),
            ('Right', frac(1 / 3, 0, 1, 1), 'right two thirds'), ('Right', HALF_R, 'right half again'),
            ('u', TL, 'top left quarter'), ('i', TR, 'top right quarter'), ('j', BL, 'bottom left quarter'),
            ('k', BR, 'bottom right quarter'), ('Up', FILL, 'all of the work area')]:
        old = fr(s, c)
        xdo('key', 'super+alt+' + key)
        check(wait_for(lambda: fr(s, c) == want), '%s: %r, %r' % (what, fr(s, c), want))
        g = s.prop(s.win(s.frame(c)), '_G4_SNAP')
        check(g == list(old) + list(want), '%s: _G4_SNAP from and to: %r' % (what, g))
    check('_NET_WM_STATE_MAXIMIZED_HORZ' in s.states(c), 'Up: zoomed')
    xdo('key', 'super+alt+Down')
    check(wait_for(lambda: fr(s, c) == before), 'Down: the size and place before: %r, %r' % (fr(s, c), before))
    xdo('key', 'super+alt+k')
    check(wait_for(lambda: fr(s, c) == BR), 'a quarter')
    xdo('key', 'super+alt+c')
    cx = WA[0] + (WA[2] - BR[2]) // 2
    cy = WA[1] + (WA[3] - BR[3]) // 2
    check(wait_for(lambda: fr(s, c) == (cx, cy, BR[2], BR[3])), 'C: in the middle, its size kept: %r' % (fr(s, c),))
    xdo('key', 'super+alt+Down')
    time.sleep(0.3)
    check(fr(s, c) == (cx, cy, BR[2], BR[3]), 'centred, not snapped: Down leaves it')
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'add,fullscreen'])
    check(wait_for(lambda: s.geom(c) == (0, 0, SW, SH)), 'full screen')
    xdo('key', 'super+alt+Left')
    time.sleep(0.3)
    check(s.geom(c) == (0, 0, SW, SH), 'full screen: not snapped')
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'remove,fullscreen'])
    check(wait_for(lambda: s.geom(c)[2] < SW), 'out of full screen')
    # Control-Option-Shift-arrows: still the workspace, not a snap.
    xdo('key', 'ctrl+alt+shift+Right')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1]), 'Control-Option-Shift-Right: workspace 2')
    check(s.prop(s.win(c), '_NET_WM_DESKTOP') == [1], 'and the window along')


def grip_drag(s, start, to):
    xdo('mousemove', *start)
    xdo('mousedown', 1)
    for i in range(1, 7):
        xdo('mousemove', start[0] + (to[0] - start[0]) * i // 6, start[1] + (to[1] - start[1]) * i // 6)
        time.sleep(0.01)
    xdo('mouseup', 1)


def t_snap_split(s):
    """Two windows snapped side by side share the edge between them: dragging it resizes
    both (neither smaller than it can be); four quarters share both lines; a window moved
    by hand leaves the record, and its old neighbour's edge is its own again."""
    bars(s)
    a = s.make('Split A', 400, 300, cls='Aa')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: fr(s, a) == HALF_L), 'A left')
    b = s.make('Split B', 400, 300, cls='Bb')
    check(wait_for(lambda: s.active() == b), 'B in front')
    xdo('key', 'super+alt+Right')
    check(wait_for(lambda: fr(s, b) == HALF_R), 'B right')
    edge = HALF_R[0]
    grip_drag(s, (edge - 3, 400), (edge + 97, 400))   # (B's grip, just over A's edge: B is in front)
    check(wait_for(lambda: fr(s, a)[2] == edge + 100), 'A wider by 100: %r' % (fr(s, a),))
    check(wait_for(lambda: fr(s, b)[0] == edge + 100), 'B narrower by 100: %r' % (fr(s, b),))
    fa, fb = fr(s, a), fr(s, b)
    check(fa[0] + fa[2] == fb[0] and fa[2] + fb[2] == WA[2] and fa[1] == fb[1] == WA[1] and fa[3] == fb[3] == WA[3],
          'the edge still shared, the two filling the work area: %r %r' % (fa, fb))
    s.shot('snap-split')
    grip_drag(s, (fb[0] - 3, 400), (20, 400))
    check(wait_for(lambda: fr(s, a)[2] == 100), "A no narrower than it can be (100): %r" % (fr(s, a),))
    check(fr(s, b)[0] == 100 and fr(s, b)[2] == WA[2] - 100, 'B the rest: %r' % (fr(s, b),))
    grip_drag(s, (97, 400), (edge - 3, 400))
    check(wait_for(lambda: fr(s, a) == HALF_L and fr(s, b) == HALF_R), 'and back to halves')
    # B moved by hand: out of the record. A's right edge is then its own (and A leaves too).
    title_drag(s, b, (700, 300))
    check(wait_for(lambda: s.geom(b)[2:] == (400, 300)), 'B moved away: its own size back')
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == a), 'A in front')
    fa = fr(s, a)
    grip_drag(s, (fa[0] + fa[2] + 3, 300), (fa[0] + fa[2] - 97, 300))
    check(wait_for(lambda: fr(s, a)[2] == fa[2] - 100), 'A resized alone: %r' % (fr(s, a),))
    check(s.geom(b)[2:] == (400, 300), 'B untouched')
    # Four quarters: the lines they share.
    s.win(b).destroy()
    s.d.sync()
    q = {}
    for key, name in (('u', 'TL'), ('i', 'TR'), ('j', 'BL'), ('k', 'BR')):
        w = q[name] = s.make('Quarter ' + name, 300, 200, cls='Q' + name)
        check(wait_for(lambda: s.active() == w), '%s in front (active %x, it %x, clients %s)' %
              (name, s.active(), w, [hex(x) for x in s.clients()]))
        xdo('key', 'super+alt+' + key)
    s.win(a).destroy()
    s.d.sync()
    want = {'TL': TL, 'TR': TR, 'BL': BL, 'BR': BR}
    check(wait_for(lambda: all(fr(s, q[n]) == want[n] for n in q)), 'four quarters')
    # The vertical line, from the top right's grip (it's in front of the top left).
    s.message(q['TR'], '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.2)
    grip_drag(s, (TR[0] - 3, 150), (TR[0] + 47, 150))
    x = TR[0] + 50
    check(wait_for(lambda: fr(s, q['TL'])[2] == x and fr(s, q['BL'])[2] == x and fr(s, q['TR'])[0] == x and
                   fr(s, q['BR'])[0] == x), 'the vertical line moved for all four: %r' % ({n: fr(s, q[n]) for n in q},))
    # The horizontal line, from the bottom left's grip.
    s.message(q['BL'], '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.2)
    grip_drag(s, (100, BL[1] - 3), (100, BL[1] + 37))
    y = BL[1] + 40
    check(wait_for(lambda: fr(s, q['TL'])[3] == y - WA[1] and fr(s, q['TR'])[3] == y - WA[1] and
                   fr(s, q['BL'])[1] == y and fr(s, q['BR'])[1] == y),
          'the horizontal line moved for all four: %r' % ({n: fr(s, q[n]) for n in q},))
    for n in q:
        f = fr(s, q[n])
        check(WA[0] <= f[0] and f[0] + f[2] <= WA[0] + WA[2] and WA[1] <= f[1] and f[1] + f[3] <= WA[1] + WA[3],
              '%s within the work area' % n)
    s.shot('snap-split-quarters')
    # Their seams: a column the work area's height, a row its width.
    want_seams = sorted([(x - 5, WA[1], 10, WA[3]), (WA[0], y - 5, WA[2], 10)])
    check(wait_for(lambda: sorted(g for w, g in seams(s)) == want_seams), 'two seams, crossing: %r' % seams(s))
    seam_drag(s, 800, y, 800, y + 60)
    y += 60
    check(wait_for(lambda: fr(s, q['TL'])[3] == y - WA[1] and fr(s, q['TR'])[3] == y - WA[1] and
                   fr(s, q['BL'])[1] == y and fr(s, q['BR'])[1] == y), 'the row seam dragged: all four: %r' %
          ({n: fr(s, q[n]) for n in q},))
    # A half beside two quarters: the column seam the whole height, the row only the right side.
    for n in ('TL', 'BL'):
        s.win(q[n]).destroy()
    s.d.sync()
    h = s.make('Half Beside', 300, 200, cls='Hb')
    check(wait_for(lambda: s.active() == h), 'in front')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: fr(s, h) == (WA[0], WA[1], x - WA[0], WA[3])), 'the half fills what is left: %r' % (fr(s, h),))
    want_seams = sorted([(x - 5, WA[1], 10, WA[3]), (x, y - 5, WA[0] + WA[2] - x, 10)])
    check(wait_for(lambda: sorted(g for w, g in seams(s)) == want_seams), 'a column and half a row: %r' % seams(s))
    seam_drag(s, x, 600, x - 80, 600)
    x -= 80
    check(wait_for(lambda: fr(s, h)[2] == x - WA[0] and fr(s, q['TR'])[0] == x and fr(s, q['BR'])[0] == x),
          'the column seam: the half and both quarters: %r %r %r' % (fr(s, h), fr(s, q['TR']), fr(s, q['BR'])))
    seam_drag(s, 900, y, 900, y - 100)
    y -= 100
    check(wait_for(lambda: fr(s, q['TR'])[3] == y - WA[1] and fr(s, q['BR'])[1] == y and fr(s, h)[3] == WA[3]),
          'the row seam: the quarters, not the half: %r %r %r' % (fr(s, h), fr(s, q['TR']), fr(s, q['BR'])))
    s.shot('snap-half-quarters')


def t_snap_hints(s):
    """Snapping and size hints: a terminal fills its tile exactly, its steps ignored (as in
    Split View, it pads what's over a whole character); a fixed-size dialog keeps its size,
    against the edge, in the middle of the height; a window whose minimum is more than a
    quarter gets its minimum."""
    bars(s)
    s.spawn(['xterm', '-geometry', '80x24', '-title', 'Snap Term'], 'xsnap')
    t = s.find('Snap Term')
    check(wait_for(lambda: s.active() == t), 'in front')
    for key, region in (('Left', HALF_L), ('Right', HALF_R), ('Up', FILL)):
        xdo('key', 'super+alt+' + key)
        check(wait_for(lambda: fr(s, t) == region), '%s: exactly its tile: %r, %r' % (key, fr(s, t), region))
    xdo('key', 'super+alt+Down')
    fixed = s.make('Fixed Dialog', 250, 120, kind='DIALOG', hints=dict(flags=Xutil.PMinSize | Xutil.PMaxSize,
                   min_width=250, min_height=120, max_width=250, max_height=120))
    check(wait_for(lambda: s.active() == fixed), 'the dialog in front')
    xdo('key', 'super+alt+Left')
    fw, fh = 252, 147
    check(wait_for(lambda: fr(s, fixed) == (WA[0], WA[1] + (WA[3] - fh) // 2, fw, fh)),
          'fixed: its size, against the left, in the middle of the height: %r' % (fr(s, fixed),))
    xdo('key', 'super+alt+k')
    check(wait_for(lambda: fr(s, fixed) == (WA[0] + WA[2] - fw, WA[1] + WA[3] - fh, fw, fh)),
          'fixed: in the bottom right corner: %r' % (fr(s, fixed),))
    big = s.make('Big Minimum', 700, 500, hints=dict(flags=Xutil.PMinSize, min_width=700, min_height=500))
    check(wait_for(lambda: s.active() == big), 'in front')
    xdo('key', 'super+alt+u')
    check(wait_for(lambda: fr(s, big) == (WA[0], WA[1], 702, 527)), 'its minimum, in the corner: %r' % (fr(s, big),))
    xdo('key', 'super+alt+k')
    check(wait_for(lambda: fr(s, big) == (WA[0] + WA[2] - 702, WA[1] + WA[3] - 527, 702, 527)),
          'its minimum, against the bottom right: %r' % (fr(s, big),))


def t_snap_restart(s):
    """Snapped windows started afresh with (SIGHUP, a new build): still snapped, still
    sharing their edge, and a zoomed one's size from before still there."""
    bars(s)
    a = s.make('Keep A', 400, 300, cls='Ka')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: fr(s, a) == HALF_L), 'A left')
    b = s.make('Keep B', 400, 300, cls='Kb')
    check(wait_for(lambda: s.active() == b), 'B in front')
    xdo('key', 'super+alt+Right')
    check(wait_for(lambda: fr(s, b) == HALF_R), 'B right')
    z = s.make('Keep Zoom', 300, 200, x=100, y=100, cls='Kz', hints=dict(flags=Xutil.USPosition, x=100, y=100))
    check(wait_for(lambda: s.active() == z), 'Z in front')
    zb = fr(s, z)
    xdo('key', 'super+alt+Up')
    check(wait_for(lambda: fr(s, z) == FILL), 'Z zoomed')
    os.kill(s.wm.pid, signal.SIGHUP)
    time.sleep(0.5)
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') and all(s.frame(w) for w in (a, b, z)), 5),
          'started afresh, every window taken back')
    time.sleep(0.3)
    check(fr(s, a) == HALF_L and fr(s, b) == HALF_R and fr(s, z) == FILL, 'all where they were')
    s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
    time.sleep(0.3)
    edge = HALF_R[0]
    grip_drag(s, (edge - 3, 400), (edge + 57, 400))
    check(wait_for(lambda: fr(s, a)[2] == edge + 60 and fr(s, b)[0] == edge + 60),
          'their edge still shared: %r %r' % (fr(s, a), fr(s, b)))
    s.message(z, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == z), 'Z in front')
    xdo('key', 'super+alt+Down')
    check(wait_for(lambda: fr(s, z) == zb), 'Z: its size from before the zoom: %r, %r' % (fr(s, z), zb))


def t_fullscreen_game(s):
    """A game full screen (as Chromium B.S.U.): it hides the pointer, so the top edge brings no
    menu bar over it; a game that shows its pointer does, but a button held down since before
    (firing) doesn't keep the bar up; and the menu bar and Dock back over it when it loses the
    keyboard, or leaves full screen."""
    bar = dock(s, 'Menu Bar', 0, 24, top=24)
    dk = dock(s, 'Dock', SH - 70, 70, bottom=70)
    g = s.make('Game', 400, 300, cls='Game')
    check(wait_for(lambda: s.active() == g), 'in front')
    xdo('mousemove', 500, 400)
    subprocess.run(['wmctrl', '-i', '-r', hex(g), '-b', 'add,fullscreen'])
    check(wait_for(lambda: s.geom(g) == (0, 0, SW, SH)), 'full screen')
    above = lambda w: s.stacking().index(w) > s.stacking().index(g)
    check(wait_for(lambda: not above(bar) and not above(dk)), 'the menu bar and Dock under it')
    # It hides the pointer, as SDL games do (a cursor with nothing in it).
    pm = s.root.create_pixmap(1, 1, 1)
    blank = pm.create_cursor(pm, (0, 0, 0), (0, 0, 0), 0, 0)
    s.win(g).change_attributes(cursor=blank)
    s.d.sync()
    xdo('mousemove', 520, 420)
    time.sleep(0.4)
    xdo('mousemove', 520, 0)
    time.sleep(0.6)
    check(not above(bar), 'the pointer hidden: the top edge brings no menu bar over the game')
    xdo('mousemove', 520, SH - 1)
    time.sleep(0.6)
    check(not above(dk), '...nor the bottom edge the Dock')
    # Its pointer shown again (its menus, say): the edges work.
    s.win(g).change_attributes(cursor=X.NONE)
    s.d.sync()
    xdo('mousemove', 500, 400)
    time.sleep(0.4)
    xdo('mousemove', 500, 0)
    check(wait_for(lambda: above(bar), 3), 'the pointer shown: the top edge brings the menu bar')
    xdo('mousemove', 500, 400)
    check(wait_for(lambda: not above(bar), 2), 'and it goes again')
    # Firing: the button held down in the game, the pointer through the top edge and back.
    xdo('mousedown', 1)
    xdo('mousemove', 500, 0)
    check(wait_for(lambda: above(bar), 3), 'the button held: the menu bar comes up at the edge')
    xdo('mousemove', 500, 400)
    check(wait_for(lambda: not above(bar), 2), '...and goes once the pointer has left, the button still held')
    xdo('mouseup', 1)
    # Another window takes the keyboard: the menu bar and Dock over the game again.
    other = s.make('Other', 300, 200)
    s.message(other, '_NET_ACTIVE_WINDOW', 2, 0, 0)
    check(wait_for(lambda: s.active() == other), 'another window in front')
    check(wait_for(lambda: above(bar) and above(dk)), 'the game behind: the menu bar and Dock over it')
    s.message(g, '_NET_ACTIVE_WINDOW', 2, 0, 0)
    check(wait_for(lambda: s.active() == g and not above(bar) and not above(dk)), 'the game in front: over them')
    subprocess.run(['wmctrl', '-i', '-r', hex(g), '-b', 'remove,fullscreen'])
    check(wait_for(lambda: s.geom(g)[2] < SW), 'out of full screen')
    check(wait_for(lambda: above(bar) and above(dk)), 'out of full screen: the menu bar and Dock over it')


def t_fullscreen_reveal(s):
    """Full screen, as the Mac has it: the pointer at the top edge brings the menu bar over
    the full-screen window (a click on its very top row reaches it), at the bottom edge the
    Dock; they go again once the pointer has left, not while a menu of theirs is open."""
    bar = dock(s, 'Menu Bar', 0, 24, top=24, events=X.ButtonPressMask)
    dk = dock(s, 'Dock', SH - 70, 70, bottom=70)
    c = s.make('Movie', 400, 300, cls='Player')
    check(wait_for(lambda: s.active() == c), 'in front')
    xdo('mousemove', 500, 400)
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'add,fullscreen'])
    check(wait_for(lambda: s.geom(c) == (0, 0, SW, SH)), 'full screen')
    above = lambda w: s.stacking().index(w) > s.stacking().index(c)
    check(wait_for(lambda: not above(bar) and not above(dk)), 'the menu bar and Dock under it')
    xdo('mousemove', 500, 0)
    check(wait_for(lambda: above(bar)), 'the pointer at the top: the menu bar over it')
    check(not above(dk), 'the Dock still under it')
    s.events()
    xdo('click', 1)
    time.sleep(0.2)
    check(any(e.type == X.ButtonPress and e.window.id == bar for e in s.events()),
          'a click on its very top row reaches the menu bar')
    check(s.active() == c, 'and the full-screen window keeps the keyboard')
    xdo('mousemove', 500, 400)
    check(wait_for(lambda: not above(bar), 2), 'the pointer gone from it: back under')
    xdo('mousemove', 500, SH - 1)
    check(wait_for(lambda: above(dk)), 'the pointer at the bottom: the Dock over it')
    xdo('mousemove', 500, 300)
    check(wait_for(lambda: not above(dk), 2), 'and back under')
    # A menu of the menu bar's open (a window of its own just below it): the bar stays.
    xdo('mousemove', 500, 0)
    check(wait_for(lambda: above(bar)), 'the menu bar over it again')
    menu = s.root.create_window(480, 24, 200, 260, 0, s.d.screen().root_depth, X.InputOutput, X.CopyFromParent,
                                override_redirect=True, background_pixel=s.d.screen().white_pixel)
    menu.map()
    s.d.sync()
    xdo('mousemove', 560, 200)
    time.sleep(0.6)
    check(above(bar), 'a menu open below it: it stays')
    menu.destroy()
    s.d.sync()
    xdo('mousemove', 560, 400)
    check(wait_for(lambda: not above(bar), 2), 'the menu closed: back under')
    subprocess.run(['wmctrl', '-i', '-r', hex(c), '-b', 'remove,fullscreen'])
    check(wait_for(lambda: s.geom(c)[2] < SW), 'out of full screen')
    xdo('mousemove', 500, 0)
    time.sleep(0.3)
    check(above(bar), 'not full screen: the menu bar above it as always')


def t_reused_ids(s):
    """A program destroying a window and at once making another that gets the same id (X
    lets ids be used again): the new window is managed, never taken for the old one (an
    event about the old one, or a request g4-wm made about it, mistaken for the new)."""
    base = set(s.clients())
    w = s.make('Reuse 0', 200, 100)
    reused = 0
    for i in range(1, 40):
        old = w
        # (g4-wm paused for some of them, as a slow G4 would be: the old window's going
        # and the new one's coming are both waiting when it next looks.)
        pause = i % 3 == 0
        if pause:
            check(wait_for(lambda: old in s.clients() and s.frame(old)), 'window %d managed' % (i - 1))
            os.kill(s.wm.pid, signal.SIGSTOP)
        s.win(w).destroy()
        w = s.make('Reuse %d' % i, 200, 100, wait=False)
        reused += w == old
        s.d.sync()
        if pause:
            os.kill(s.wm.pid, signal.SIGCONT)
    s.d.sync()
    print('      (%d of 39 new windows had the old one\'s id)' % reused)
    check(reused > 0, 'ids were used again (or the test proves nothing)')
    check(wait_for(lambda: set(s.clients()) == base | {w}, 5), 'only the last one managed: %r' %
          [hex(x) for x in set(s.clients()) - base])
    check(wait_for(lambda: s.frame(w) and s.viewable(w)), 'framed and showing')
    check(wait_for(lambda: s.active() == w), 'in front')
    time.sleep(0.5)
    check(w in s.clients() and s.frame(w), 'and still managed a moment later')


# ---------------------------------------------------------------- tiles, with real programs

APPS = T + '/apps'
APP_CMD = {'Files': [APPS + '/files/g4-files', T + '/home'], 'Terminal': [APPS + '/terminal/g4-terminal'],
           'Text': [APPS + '/text/g4-text']}


def open_app(s, cls):
    """One of G4 Linux's own programs (built for the VM by build-vm.sh), a new window of it."""
    before = set(s.clients())
    s.spawn(APP_CMD[cls], 'app-%s-%d' % (cls, len(before)))
    found = []

    def look():
        for c in s.clients():
            if c not in before:
                k = s.win(c).get_wm_class()
                if k and k[1] == cls:
                    found.append(c)
                    return True
        return False
    check(wait_for(look, 15), '%s opened' % cls)
    time.sleep(0.5)
    return found[0]


def snap(s, c, key):
    s.message(c, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == c), 'in front, to snap')
    xdo('key', 'super+alt+' + key)


def tiled(s, a, b):
    """Do a (left) and b (right) fill the work area side by side, to the pixel: no overlap,
    no gap, each exactly its tile (the program's window all of its frame's inside)?"""
    fa, fb = fr(s, a), fr(s, b)
    ok = (fa[0] == WA[0] and fa[0] + fa[2] == fb[0] and fb[0] + fb[2] == WA[0] + WA[2] and
          fa[1] == fb[1] == WA[1] and fa[3] == fb[3] == WA[3])
    return ok and s.geom(a)[2:] == (fa[2] - 2, fa[3] - 27) and s.geom(b)[2:] == (fb[2] - 2, fb[3] - 27)


def min_frame_w(s, c):
    h = s.win(c).get_wm_normal_hints()
    return max((h.min_width if h.flags & Xutil.PMinSize else 1) + 2, 100)


def seams(s):
    out = []
    for k in s.root.query_tree().children:
        try:
            if s.prop(k, 'WM_NAME') == 'g4-wm seam' and k.get_attributes().map_state == X.IsViewable:
                g = k.get_geometry()
                out.append((k.id, (g.x, g.y, g.width, g.height)))
        except error.BadWindow:
            pass
    return out


def t_tile_real(s):
    """G4 Linux's own programs snapped in pairs (Files and Terminal, both ways round; Files
    and Files; Terminal and Text): side by side to the pixel, no overlap and no gap, each
    filling its tile exactly (the terminal's steps ignored)."""
    bars(s)
    for left, right, order in (('Files', 'Terminal', 'lr'), ('Files', 'Terminal', 'rl'), ('Files', 'Files', 'lr'),
                               ('Terminal', 'Text', 'lr')):
        a = open_app(s, left)
        b = open_app(s, right)
        for c, key in ((a, 'Left'), (b, 'Right')) if order == 'lr' else ((b, 'Right'), (a, 'Left')):
            snap(s, c, key)
            time.sleep(0.3)
        check(wait_for(lambda: tiled(s, a, b)), '%s + %s (%s): tiled: %r %r (inside %r %r)' %
              (left, right, order, fr(s, a), fr(s, b), s.geom(a)[2:], s.geom(b)[2:]))
        want_left = max(HALF_L[2], min_frame_w(s, a))
        check(fr(s, a)[2] == min(want_left, WA[2] - min_frame_w(s, b)) or fr(s, a)[2] == HALF_L[2],
              '%s + %s: the line at half, or where the minimum puts it: %r' % (left, right, fr(s, a)))
        if left == 'Files' and right == 'Terminal' and order == 'lr':
            time.sleep(0.5)
            s.shot('tile-files-terminal')
        for c in (a, b):
            s.win(c).destroy()
        s.d.sync()
        check(wait_for(lambda: a not in s.clients() and b not in s.clients()), 'closed')


def t_tile_minimums(s):
    """Minimums at the shared line: one bigger than half takes more and its neighbour the
    rest; two that can't both fit: the newest gets its minimum, the other is squeezed, and
    still no overlap and no gap."""
    bars(s)
    big = s.make('Big', 700, 400, cls='Big', hints=dict(flags=Xutil.PMinSize, min_width=700, min_height=200))
    snap(s, big, 'Left')
    t = open_app(s, 'Terminal')
    snap(s, t, 'Right')
    check(wait_for(lambda: tiled(s, big, t) and fr(s, big)[2] == 702), 'a minimum of 700: the line at 702: %r %r' %
          (fr(s, big), fr(s, t)))
    other = s.make('Other Big', 600, 400, cls='Other', hints=dict(flags=Xutil.PMinSize, min_width=600, min_height=200))
    snap(s, other, 'Right')         # the newest, over the Terminal's place: its minimum, Big squeezed
    check(wait_for(lambda: tiled(s, big, other) and fr(s, other)[2] == 602),
          'two minimums that do not fit: the newest gets its own (602), no overlap: %r %r' % (fr(s, big), fr(s, other)))
    snap(s, big, 'Left')            # Big the newest now: its minimum back
    check(wait_for(lambda: tiled(s, big, other) and fr(s, big)[2] == 702),
          'snapped again, Big the newest: 702: %r %r' % (fr(s, big), fr(s, other)))


def seam_drag(s, x, y, to_x, to_y):
    xdo('mousemove', x, y)
    xdo('mousedown', 1)
    for i in range(1, 9):
        xdo('mousemove', x + (to_x - x) * i // 8, y + (to_y - y) * i // 8)
        time.sleep(0.01)
    xdo('mouseup', 1)


def t_tile_seam(s):
    """The seam between two tiles: a strip ten pixels wide straddling it, above both, the
    column-resize pointer; dragging it to 70/30 and to 30/70 resizes both live (whichever
    is in front), each no smaller than its minimum; a fixed-size dialog holds the line at
    its width; a resize by the edge in the ordinary way (_NET_WM_MOVERESIZE) moves the
    neighbour too."""
    bars(s)
    a = open_app(s, 'Terminal')
    b = open_app(s, 'Text')
    snap(s, a, 'Left')
    snap(s, b, 'Right')
    check(wait_for(lambda: tiled(s, a, b)), 'tiled')
    x = fr(s, b)[0]
    check(wait_for(lambda: [g for w, g in seams(s)] == [(x - 5, WA[1], 10, WA[3])]), 'one seam, straddling the line: %r' %
          seams(s))
    sid = seams(s)[0][0]
    kids = [k.id for k in s.root.query_tree().children]
    check(kids.index(sid) > kids.index(s.frame(a)) and kids.index(sid) > kids.index(s.frame(b)), 'above both tiles')
    for front, to, want in ((a, 717, 717), (b, 307, 307), (a, 20, min_frame_w(s, a)),
                            (b, WA[2] - 5, WA[2] - min_frame_w(s, b)), (b, 512, 512)):
        s.message(front, '_NET_ACTIVE_WINDOW', 2, 0)
        time.sleep(0.2)
        x = fr(s, b)[0]
        seam_drag(s, x, 300, to, 300)
        check(wait_for(lambda: tiled(s, a, b) and fr(s, a)[2] == want),
              'the seam to %d (%s in front): the left %d wide: %r %r' % (to, 'left' if front == a else 'right', want,
                                                                       fr(s, a), fr(s, b)))
        if to == 717:
            s.shot('tile-70-30')
        x = fr(s, b)[0]
        check(wait_for(lambda: [g for w, g in seams(s)] == [(x - 5, WA[1], 10, WA[3])]), 'the seam followed')
    # One of them full screen: out of the tiling (no seam over it, its neighbour re-snapped
    # leaves it alone); back, it's in its tile again.
    s.message(a, '_NET_WM_STATE', 1, s.atom('_NET_WM_STATE_FULLSCREEN'), 0, 1)
    check(wait_for(lambda: fr(s, a) == (0, 0, 1024, 768)), 'full screen: %r' % (fr(s, a),))
    check(wait_for(lambda: seams(s) == []), 'no seam over it: %r' % seams(s))
    snap(s, b, 'Right')                      # (brings b in front: a stays full screen)
    check(wait_for(lambda: fr(s, b) == HALF_R), 'the neighbour a half')
    xdo('key', 'super+alt+Right')            # and again: a third
    check(wait_for(lambda: fr(s, b) == frac(2 / 3, 0, 1, 1)), 'the neighbour a third: %r' % (fr(s, b),))
    check(fr(s, a) == (0, 0, 1024, 768), 'its neighbour re-snapped: still full screen: %r' % (fr(s, a),))
    s.message(a, '_NET_WM_STATE', 0, s.atom('_NET_WM_STATE_FULLSCREEN'), 0, 1)
    check(wait_for(lambda: tiled(s, a, b)), 'back: filling what is left, two thirds: %r %r' % (fr(s, a), fr(s, b)))
    check(wait_for(lambda: len(seams(s)) == 1), 'and the seam back')
    # The same from the Dock: minimised, its neighbour two thirds meanwhile, back in a third.
    s.message(a, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: s.wm_state(a) == 3), 'minimised')
    snap(s, b, 'Right')                      # (a third already: now two thirds)
    check(wait_for(lambda: fr(s, b) == frac(1 / 3, 0, 1, 1)), 'two thirds: %r' % (fr(s, b),))
    s.message(a, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.viewable(a) and tiled(s, a, b)), 'back from the Dock: a third: %r %r' % (fr(s, a), fr(s, b)))
    # The ordinary way: the left window's right edge (as a program asks, or the keyboard).
    p, q = s.make('Edge A', 300, 200, cls='Ea'), s.make('Edge B', 300, 200, cls='Eb')
    for w in (a, b):
        s.win(w).destroy()
    s.d.sync()
    snap(s, p, 'Left')
    snap(s, q, 'Right')
    check(wait_for(lambda: tiled(s, p, q)), 'two more, tiled')
    xdo('mousemove', 200, 400)
    xdo('mousedown', 1)
    time.sleep(0.1)
    s.message(p, '_NET_WM_MOVERESIZE', 200, 400, 3, 1, 1)       # 3: its right edge
    time.sleep(0.2)
    for i in range(1, 6):
        xdo('mousemove', 200 + i * 20, 400)
    xdo('mouseup', 1)
    check(wait_for(lambda: tiled(s, p, q) and fr(s, p)[2] == HALF_L[2] + 100),
          'its right edge dragged: the neighbour too: %r %r' % (fr(s, p), fr(s, q)))
    # A fixed-size dialog and a terminal: the line at the dialog's width.
    d = s.make('Fixed', 250, 120, kind='DIALOG', hints=dict(flags=Xutil.PMinSize | Xutil.PMaxSize, min_width=250,
               min_height=120, max_width=250, max_height=120))
    t = open_app(s, 'Terminal')
    for w in (p, q):
        s.win(w).destroy()
    s.d.sync()
    snap(s, d, 'Left')
    snap(s, t, 'Right')
    check(wait_for(lambda: fr(s, t)[0] == fr(s, d)[0] + fr(s, d)[2] == 252 and fr(s, t)[0] + fr(s, t)[2] == WA[2]),
          'the terminal from the dialog to the edge: %r %r' % (fr(s, d), fr(s, t)))
    check(fr(s, d)[2:] == (252, 147), 'the dialog its own size')


def t_terminal_padding(s):
    """A terminal tile that isn't a whole number of characters: what's over is padded in its
    background, clean (G4 Linux's Terminal, and xterm)."""
    bars(s)
    for name, opener in (('g4-terminal', lambda: open_app(s, 'Terminal')),
                         ('xterm', lambda: (s.spawn(['xterm', '-title', 'Pad XTerm'], 'xpad'), s.find('Pad XTerm'))[1])):
        c = opener()
        snap(s, c, 'Right')
        check(wait_for(lambda: fr(s, c) == HALF_R), '%s: exactly its tile' % name)
        hints = s.win(c).get_wm_normal_hints()
        x, y, w, h = s.geom(c)
        check((w - hints.base_width) % max(1, hints.width_inc) or (h - hints.base_height) % max(1, hints.height_inc),
              '%s: not a whole number of characters (%dx%d), or the test proves nothing' % (name, w, h))
        time.sleep(1)
        img = s.root.get_image(x, y, w, h, X.ZPixmap, 0xffffffff).data
        px = lambda i, j: img[(j * w + i) * 4:(j * w + i) * 4 + 3]
        bg = px(w // 2, h - 3)
        s.shot('tile-pad-' + name, fr(s, c))
        # The lower half of the (empty) terminal, the leftover strips at its right and
        # bottom included, all its background, up to the last 12 columns (a scroll bar's
        # slider, if it has one): anything left undrawn would show as something else.
        odd = [(i, j) for j in range(h // 2, h) for i in range(0, w - 12) if px(i, j) != bg]
        check(not odd, '%s: the padding all its background: %d pixels differ, first %r' % (name, len(odd), odd[:3]))
        s.win(c).destroy()
        s.d.sync()


def assist(s):
    """Snap Assist's window and its cards ({window: (x, y, w, h)}), if it's showing."""
    for k in s.root.query_tree().children:
        try:
            if s.prop(k, 'WM_NAME') == 'g4-wm snap assist' and k.get_attributes().map_state == X.IsViewable:
                g = k.get_geometry()
                v = s.prop(k, '_G4_ASSIST') or []
                return (g.x, g.y, g.width, g.height), {v[i]: tuple(v[i + 1:i + 5]) for i in range(0, len(v), 5)}
        except error.BadWindow:
            pass
    return None


def t_snap_assist(s):
    """Snap Assist: a window snapped to a half, the other half shows the workspace's other
    windows (G4 Linux's own here); a click on one snaps it there, tiled exactly; Escape or
    a click elsewhere puts them away, as does the screen locking; another Command-Option-
    Left goes through (a third);
    no cards when the other half is taken or there's nothing to offer."""
    bars(s)
    a = open_app(s, 'Terminal')
    b = open_app(s, 'Text')
    c = open_app(s, 'Files')
    snap(s, a, 'Left')
    check(wait_for(lambda: assist(s) is not None), 'the cards, in the other half')
    area, cards = assist(s)
    check(area == (HALF_R[0], WA[1], WA[2] - HALF_R[0], WA[3]), 'over the empty half: %r' % (area,))
    check(set(cards) == {b, c}, 'the other two windows offered: %r' % [hex(w) for w in cards])
    time.sleep(0.3)
    s.shot('snap-assist')
    x, y, w, h = cards[b]
    xdo('mousemove', x + w // 2, y + h // 2)
    xdo('click', 1)
    check(wait_for(lambda: assist(s) is None), 'put away')
    check(wait_for(lambda: tiled(s, a, b)), 'Text snapped into the other half, tiled exactly: %r %r' % (fr(s, a), fr(s, b)))
    check(wait_for(lambda: s.active() == b), 'and in front')
    def fresh_left():
        # (Restored first: Command-Option-Left again on a left half would make it a third.)
        snap(s, a, 'Down')
        check(wait_for(lambda: fr(s, a) != HALF_L), 'restored')
        time.sleep(0.4)
        snap(s, a, 'Left')
    # The other half taken: no cards.
    fresh_left()
    check(wait_for(lambda: fr(s, a) == HALF_L), 'a half again: %r' % (fr(s, a),))
    time.sleep(0.4)
    check(assist(s) is None, 'the other half taken: no cards')
    # Escape, and a click elsewhere.
    s.win(b).destroy()
    s.d.sync()
    check(wait_for(lambda: b not in s.clients()), 'Text closed')
    for how in ('Escape', 'click'):
        fresh_left()
        check(wait_for(lambda: assist(s) is not None), 'the cards again')
        if how == 'Escape':
            xdo('key', 'Escape')
        else:
            xdo('mousemove', 100, 300)
            xdo('click', 1)
        check(wait_for(lambda: assist(s) is None), '%s: put away' % how)
        check(fr(s, c) != HALF_R, '%s: nothing snapped' % how)
    # The screen locking (g4-lock sets _G4_LOCK_STATE, then wants the keyboard): away.
    fresh_left()
    check(wait_for(lambda: assist(s) is not None), 'the cards again')
    s.root.change_property(s.atom('_G4_LOCK_STATE'), Xatom.STRING, 8, b'locking')
    s.d.sync()
    check(wait_for(lambda: assist(s) is None), 'locking: put away')
    g = s.root.grab_keyboard(False, X.GrabModeAsync, X.GrabModeAsync, X.CurrentTime)
    check(g == X.GrabSuccess, 'and the keyboard free for the locker: %r' % g)
    s.d.ungrab_keyboard(X.CurrentTime)
    s.root.change_property(s.atom('_G4_LOCK_STATE'), Xatom.STRING, 8, b'unlocked')
    s.d.sync()
    # The keyboard: Return takes the lit one; another key goes through.
    fresh_left()
    check(wait_for(lambda: assist(s) is not None), 'the cards again')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: fr(s, a)[2] == frac(0, 0, 1 / 3, 1)[2]), 'Command-Option-Left again: a third: %r' % (fr(s, a),))
    check(wait_for(lambda: assist(s) is not None), 'and the cards for what is left')
    area, cards = assist(s)
    check(area[0] == fr(s, a)[2], 'over the two thirds left: %r' % (area,))
    xdo('key', 'Return')
    check(wait_for(lambda: tiled(s, a, c)), 'Return: Files into the two thirds, tiled: %r %r' % (fr(s, a), fr(s, c)))
    # Nothing else open: no cards.
    s.win(c).destroy()
    s.d.sync()
    check(wait_for(lambda: c not in s.clients()), 'Files closed')
    snap(s, a, 'Right')
    time.sleep(0.4)
    check(assist(s) is None, 'nothing to offer: no cards')


# ---------------------------------------------------------------- the switcher and Force Quit

def switcher(s):
    """The switcher, if it's up: its panel, how many programs, the one chosen, how long it
    took to show (us), and each program's window and icon's place."""
    for k in s.root.query_tree().children:
        try:
            if s.prop(k, 'WM_NAME') == 'g4-wm switcher' and k.get_attributes().map_state == X.IsViewable:
                g = k.get_geometry()
                v = s.prop(k, '_G4_SWITCHER') or []
                if len(v) < 3:
                    return None
                return dict(rect=(g.x, g.y, g.width, g.height), n=v[0], sel=v[1], us=v[2],
                            apps=[tuple(v[3 + i * 5:8 + i * 5]) for i in range(v[0])])
        except error.BadWindow:
            pass
    return None


def t_switcher(s):
    """Command-Tab: the switcher, in the middle of the screen, an icon for each program as
    the Dock has them (G4 Linux's Files, Terminal and Text; Claude, a terminal with the
    role "claude", apart from Terminal), the one in front first, the one before chosen;
    shown in under 100 ms. Tab, Shift-Tab, the arrows and the pointer choose; letting go
    of Command brings the chosen program forward; Escape changes nothing; a quick
    Command-Tab goes to the one before; Command-H hides the chosen one (chosen again,
    it's back); Command-Q quits it; a program only on another workspace: round to it."""
    bars(s)
    f = open_app(s, 'Files')
    t = open_app(s, 'Terminal')
    x = open_app(s, 'Text')
    cl = s.make('g4-terminal', 500, 300, cls='Terminal', props={'WM_WINDOW_ROLE': (Xatom.STRING, 8, b'claude')})
    check(wait_for(lambda: s.active() == cl), 'Claude in front')
    time.sleep(0.5)
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['us'] > 0), 'the switcher shows')
    sw = switcher(s)
    check([a[0] for a in sw['apps']] == [cl, x, t, f], 'Claude, Text, Terminal, Files: %r' %
          [hex(a[0]) for a in sw['apps']])
    check(sw['sel'] == 1, 'the one before chosen: %d' % sw['sel'])
    px, py, pw, ph = sw['rect']
    check(abs(px + pw // 2 - SW // 2) <= 1 and abs(py + ph // 2 - SH // 2) <= 1, 'in the middle: %r' % (sw['rect'],))
    check(sw['us'] < 100000 * SLOW, 'shown in %.1f ms' % (sw['us'] / 1000))
    time.sleep(0.3)
    s.shot('switcher', (px - 20, py - 20, pw + 40, ph + 40))
    for key, want in (('Tab', 2), ('shift+Tab', 1), ('Right', 2), ('Left', 1), ('Left', 0), ('Left', 3)):
        xdo('key', key)
        check(wait_for(lambda: switcher(s)['sel'] == want), '%s: %d chosen (%d)' % (key, want, switcher(s)['sel']))
    # The pointer over the third (Terminal).
    a = switcher(s)['apps'][2]
    xdo('mousemove', a[1] + a[3] // 2, a[2] + a[4] // 2)
    check(wait_for(lambda: switcher(s)['sel'] == 2), 'the pointer: Terminal chosen')
    xdo('keyup', 'super')
    check(wait_for(lambda: switcher(s) is None), 'Command let go: gone')
    check(wait_for(lambda: s.active() == t), 'Terminal in front')
    # A quick Command-Tab: the one before (Claude), no panel.
    xdo('key', 'super+Tab')
    check(wait_for(lambda: s.active() == cl), 'a quick Command-Tab: back to Claude')
    check(switcher(s) is None, 'and no panel left')
    # Escape: nothing changes.
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None), 'up again')
    xdo('key', 'Escape')
    check(wait_for(lambda: switcher(s) is None), 'Escape: gone')
    xdo('keyup', 'super')
    time.sleep(0.3)
    check(s.active() == cl, 'and Claude still in front')
    # Command-H on the chosen (Terminal): hidden; chosen later, back.
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['apps'][1][0] == t), 'Terminal the one before')
    xdo('key', 'h')
    check(wait_for(lambda: s.wm_state(t) == 3), 'Command-H: Terminal hidden')
    check(switcher(s) is not None and switcher(s)['n'] == 4, 'the switcher still up, Terminal in it')
    xdo('keyup', 'super')
    check(wait_for(lambda: s.wm_state(t) == 1 and s.active() == t), 'let go on it: Terminal back, in front')
    # Command-Q on the chosen: quit.
    q = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Quitter', '--class', 'Quitter'], 'quitter')
    qw = s.find('Quitter')
    s.message(t, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == t), 'Terminal in front')
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['apps'][1][0] == qw), 'Quitter the one before')
    xdo('key', 'q')
    check(wait_for(lambda: q.poll() is not None and 'delete' in open(T + '/quitter.out').read()),
          'Command-Q: asked to close, and it did')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['n'] == 4), 'gone from the switcher')
    xdo('key', 'Escape')
    xdo('keyup', 'super')
    # A program only on another workspace: round to it.
    away = s.make('Away', 300, 200, cls='Away')
    check(wait_for(lambda: s.active() == away), 'Away in front')
    s.message(away, '_NET_WM_DESKTOP', 2, 2)
    check(wait_for(lambda: s.prop(s.win(away), '_NET_WM_DESKTOP') == [2]), 'on workspace 3')
    s.message(f, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == f), 'Files in front')
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None), 'up')
    i = [a[0] for a in switcher(s)['apps']].index(away)
    for _ in range((i - switcher(s)['sel']) % switcher(s)['n']):
        xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s)['sel'] == i), 'Away chosen')
    xdo('keyup', 'super')
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [2] and s.active() == away),
          'round to workspace 3, Away in front')
    s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)


def t_switcher_windows(s):
    """The chosen program's windows all come forward, the one last used in front; the
    others' stay behind. Command-` goes round the program's own windows (Claude's, not
    Terminal's, though they share a WM_CLASS)."""
    a1 = s.make('Alpha One', 300, 200, cls='Alpha')
    b = s.make('Beta', 300, 200, cls='Beta')
    a2 = s.make('Alpha Two', 300, 200, cls='Alpha')
    g = s.make('Gamma', 300, 200, cls='Gamma')
    check(wait_for(lambda: s.active() == g), 'Gamma in front')
    s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == b), 'Beta in front')
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['apps'][switcher(s)['sel']][0] == a2),
          'Alpha chosen: %r' % (switcher(s),))
    xdo('keyup', 'super')
    check(wait_for(lambda: s.active() == a2), 'Alpha Two in front (Alpha last used)')
    st = s.stacking()
    check(st.index(a1) > st.index(b) and st.index(a1) > st.index(g) and st.index(a2) > st.index(a1),
          'both Alpha windows above Beta and Gamma, Two on top: %r' % [hex(w) for w in st])
    xdo('key', 'super+grave')
    check(wait_for(lambda: s.active() == a1), "Command-`: Alpha's other window")
    # Claude (a terminal with the role "claude") and Terminal share a WM_CLASS, but they're
    # two programs, as in the Dock: Command-` in Claude stays in Claude.
    tm = s.make('g4-terminal', 300, 200, cls='Terminal')
    cl = s.make('g4-terminal', 300, 200, cls='Terminal', props={'WM_WINDOW_ROLE': (Xatom.STRING, 8, b'claude')})
    check(wait_for(lambda: s.active() == cl), 'Claude in front')
    xdo('key', 'super+grave')
    time.sleep(0.5)
    check(s.active() == cl, "Command-` in Claude: not into Terminal's window (%x)" % s.active())


def fq_window(s):
    for c in s.clients():
        try:
            if s.prop(s.win(c), '_NET_WM_NAME') == 'Force Quit Applications':
                return c
        except error.BadWindow:
            pass
    return None


def fq_state(s, c):
    v = s.prop(s.win(c), '_G4_FORCE_QUIT') or []
    if len(v) < 2:
        return None
    return dict(sheet=v[0], sel=v[1], rows=[(v[2 + 2 * i], v[3 + 2 * i]) for i in range((len(v) - 2) // 2)])


def t_force_quit_menu(s):
    """The menu bar's Force Quit… (the G4 menu sends _G4_FORCE_QUIT to the root, as g4-shell
    does): the same window as Command-Option-Escape, in front; asked again while it's open,
    that one comes forward, not a second."""
    bars(s)
    calm = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Calm', '--pid', '--class', 'Calm'], 'calm')
    cw = s.find('Calm')
    check(wait_for(lambda: s.active() == cw), 'Calm in front')
    s.message(None, '_G4_FORCE_QUIT', 0)          # (CurrentTime, as the shell sends it)
    check(wait_for(lambda: fq_window(s) is not None), 'Force Quit Applications opened')
    fq = fq_window(s)
    check(wait_for(lambda: s.active() == fq and fq_state(s, fq) is not None), 'in front')
    check(cw in [r[0] for r in fq_state(s, fq)['rows']], 'Calm listed')
    s.message(cw, '_NET_ACTIVE_WINDOW', 2, 0, 0)
    check(wait_for(lambda: s.active() == cw), 'Calm in front again')
    s.message(None, '_G4_FORCE_QUIT', 0)
    check(wait_for(lambda: s.active() == fq), 'asked again: the same window forward')
    n = sum(1 for w in s.clients() if s.prop(s.win(w), '_NET_WM_NAME') == 'Force Quit Applications')
    check(n == 1, 'one Force Quit window: %d' % n)
    xdo('key', 'Escape')
    check(wait_for(lambda: fq_window(s) is None), 'Escape closes it')

def t_force_quit(s):
    """Command-Option-Escape: Force Quit Applications, a window of the programs open (never
    the desktop's own, nor itself); one that has stopped shown "(not responding)" within
    a ping and a round (3 to 6 s); Force Quit asks first (a sheet; Escape: no), then
    SIGTERM, and SIGKILL 2 s later if that didn't do it; a program that answers SIGTERM
    goes at once; Escape closes it."""
    bars(s)
    calm = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Calm', '--pid', '--class', 'Calm'], 'calm')
    cw = s.find('Calm')
    stuck = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Stuck', '--pid', '--class', 'Stuck'], 'stuck')
    sw_ = s.find('Stuck')
    shell = s.make('g4-shell', 300, 100, cls='G4-shell')
    time.sleep(0.3)
    xdo('key', 'super+alt+Escape')
    check(wait_for(lambda: fq_window(s) is not None), 'Force Quit Applications opened')
    fq = fq_window(s)
    check(wait_for(lambda: s.active() == fq and fq_state(s, fq) is not None), 'in front')
    st = fq_state(s, fq)
    wins = [r[0] for r in st['rows']]
    check(cw in wins and sw_ in wins, 'Calm and Stuck listed: %r' % [hex(w) for w in wins])
    check(shell not in wins and fq not in wins, 'not the menu bar, not itself')
    check(fq_state(s, fq)['rows'][wins.index(sw_)][1] == 0, 'Stuck answering, so far')
    os.kill(stuck.pid, signal.SIGSTOP)
    check(wait_for(lambda: dict(fq_state(s, fq)['rows']).get(sw_) == 1, 8), 'stopped: not responding')
    check(dict(fq_state(s, fq)['rows']).get(cw) == 0, 'Calm still answering')
    fx, fy, fw, fh = s.geom(s.frame(fq))
    s.shot('force-quit', (fx - 20, fy - 20, fw + 40, fh + 40))
    # Stuck chosen (by the pointer), asked, Escape: nothing.
    row = [r[0] for r in fq_state(s, fq)['rows']].index(sw_)
    xdo('mousemove', fx + 1 + 60, fy + 26 + 58 + 1 + row * 22 + 11)
    xdo('click', 1)
    check(wait_for(lambda: fq_state(s, fq)['sel'] == row), 'Stuck chosen by a click')
    xdo('mousemove', fx + 1 + 224 + 48, fy + 26 + 232 + 12)
    xdo('click', 1)
    check(wait_for(lambda: fq_state(s, fq)['sheet'] == 1), 'Force Quit: asked first')
    s.shot('force-quit-sheet', (fx - 20, fy - 20, fw + 40, fh + 40))
    xdo('key', 'Escape')
    check(wait_for(lambda: fq_state(s, fq)['sheet'] == 0), 'Escape: not')
    time.sleep(0.3)
    check(stuck.poll() is None, 'Stuck left alone')
    # Asked again, and yes: SIGTERM (it's stopped: it can't), then SIGKILL.
    xdo('key', 'Return')
    check(wait_for(lambda: fq_state(s, fq)['sheet'] == 1), 'Return: asked')
    t0 = time.monotonic()
    xdo('key', 'Return')
    time.sleep(1.0)
    check(stuck.poll() is None, 'a second after SIGTERM: still there (stopped, it can\'t act on it)')
    check(wait_for(lambda: stuck.poll() is not None, 5), 'SIGKILL two seconds after: ended')
    check(1.5 <= time.monotonic() - t0 <= 5, 'after about 2 s: %.1f' % (time.monotonic() - t0))
    check(wait_for(lambda: sw_ not in s.clients()), 'its window gone')
    check(wait_for(lambda: sw_ not in [r[0] for r in fq_state(s, fq)['rows']]), 'and from the list')
    # Calm: SIGTERM, and it goes at once.
    row = [r[0] for r in fq_state(s, fq)['rows']].index(cw)
    while fq_state(s, fq)['sel'] > row:
        xdo('key', 'Up')
        time.sleep(0.1)
    while fq_state(s, fq)['sel'] < row:
        xdo('key', 'Down')
        time.sleep(0.1)
    xdo('key', 'Return')
    check(wait_for(lambda: fq_state(s, fq)['sheet'] == 1), 'asked')
    t0 = time.monotonic()
    xdo('key', 'Return')
    check(wait_for(lambda: calm.poll() is not None, 3), 'Calm ended')
    check(time.monotonic() - t0 < 1.5, 'by SIGTERM, at once: %.1f s' % (time.monotonic() - t0))
    xdo('key', 'Escape')
    check(wait_for(lambda: fq_window(s) is None), 'Escape: closed')
    check(shell in s.clients(), 'the menu bar never touched')


def t_close_offer(s):
    """A window whose close button was clicked, still open five seconds later and not
    answering: Force Quit offered, for it (a sheet saying it isn't responding); yes ends
    it. One that answers but doesn't close (a "Save changes?"): nothing offered."""
    bars(s)
    p = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Frozen', '--pid', '--class', 'Frozen'], 'frozen')
    c = s.find('Frozen')
    time.sleep(0.3)
    os.kill(p.pid, signal.SIGSTOP)
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + 15, fy + 13)
    xdo('click', 1)
    time.sleep(4)
    check(fq_window(s) is None, 'not offered before five seconds')
    check(wait_for(lambda: fq_window(s) is not None, 4), 'offered after five')
    fq = fq_window(s)
    st = fq_state(s, fq)
    check(st['sheet'] == 2 and st['rows'][st['sel']][0] == c, 'for Frozen, saying it isn\'t responding: %r' % (st,))
    check(wait_for(lambda: s.active() == fq), 'in front')
    gx, gy, gw, gh = s.geom(s.frame(fq))
    s.shot('force-quit-offer', (gx - 20, gy - 20, gw + 40, gh + 40))
    xdo('key', 'Return')
    check(wait_for(lambda: p.poll() is not None, 5), 'Force Quit: ended')
    check(wait_for(lambda: c not in s.clients()), 'its window gone')
    xdo('key', 'Escape')
    check(wait_for(lambda: fq_window(s) is None), 'closed')
    k = s.spawn([sys.executable, HERE + '/xclient.py', 'window', 'Keeper', '--pid', '--keep', '--class', 'Keeper'],
                'keeper')
    c = s.find('Keeper')
    fx, fy, fw, fh = s.geom(s.frame(c))
    xdo('mousemove', fx + 15, fy + 13)
    xdo('click', 1)
    check(wait_for(lambda: 'delete' in open(T + '/keeper.out').read()), 'asked to close')
    time.sleep(6.5)
    check(fq_window(s) is None and k.poll() is None, 'answering, not closing: nothing offered')
    k.kill()


# ---------------------------------------------------------------- Light and Dark

def look_px(s, x, y):
    d = s.root.get_image(x, y, 1, 1, X.ZPixmap, 0xffffffff).data
    return (d[2], d[1], d[0])


def hexrgb(v):
    return ((v >> 16) & 0xff, (v >> 8) & 0xff, v & 0xff)


def look_near(a, b, tol=6):
    return all(abs(x - y) <= tol for x, y in zip(a, b))


def appearance(s, value):
    s.root.change_property(s.atom('_G4_APPEARANCE'), s.atom('UTF8_STRING'), 8, value.encode())
    s.d.sync()


def bar_pixel(s, c):
    """A pixel of a window's title bar, clear of its title and lights."""
    fx, fy, fw, fh = s.geom(s.frame(c))
    return look_px(s, fx + fw - 24, fy + 13)


def t_undrawn_background(s):
    """A GTK window before its program draws (its background None, as GTK leaves it; GTK's two
    sync counters): the window's colour inside the frame, Light or Dark, not the wallpaper
    or the screen as it was. Other programs' windows (one counter, or none) keep their own;
    a see-through (32-bit) one stays see-through."""
    s.root.delete_property(s.atom('_G4_APPEARANCE'))
    s.d.sync()
    bars(s)
    root_px = look_px(s, 900, 700)

    def undrawn(name, counters, x, y):
        sc = s.d.screen()
        w = s.root.create_window(x, y, 220, 160, 0, sc.root_depth, X.InputOutput, X.CopyFromParent,
                                 background_pixmap=X.NONE, event_mask=X.StructureNotifyMask)
        w.set_wm_name(name)
        w.change_property(s.atom('_NET_WM_NAME'), s.atom('UTF8_STRING'), 8, name.encode())
        w.set_wm_class(name.lower(), 'Undrawn')
        w.set_wm_normal_hints(flags=Xutil.USPosition, x=x, y=y)
        if counters:
            w.change_property(s.atom('_NET_WM_SYNC_REQUEST_COUNTER'), Xatom.CARDINAL, 32, [0x100 + i for i in range(counters)])
        w.map()
        s.d.flush()
        check(wait_for(lambda: w.id in s.clients()), '%s managed' % name)
        return w.id

    gtk = undrawn('GTK Undrawn', 2, 60, 120)
    other = undrawn('Other Undrawn', 1, 420, 120)
    time.sleep(0.6)
    gx, gy, gw, gh = s.geom(gtk)
    ox, oy, ow, oh = s.geom(other)
    check(wait_for(lambda: look_px(s, gx + gw // 2, gy + gh // 2) == (0xec, 0xec, 0xec), 3),
          "GTK's, undrawn: the window's colour (Light), not the wallpaper: %r (wallpaper %r)" %
          (look_px(s, gx + gw // 2, gy + gh // 2), root_px))
    check(look_px(s, ox + ow // 2, oy + oh // 2) != (0xec, 0xec, 0xec),
          "another program's (one counter): its own background, left alone: %r" % (look_px(s, ox + ow // 2, oy + oh // 2),))
    # Dark: the next time it's shown undrawn, the Dark window colour.
    appearance(s, 'dark accent=#007aff mode=dark')
    time.sleep(0.4)
    s.message(gtk, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: s.wm_state(gtk) == 3), 'minimised')
    s.message(gtk, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.viewable(gtk)), 'and back')
    check(wait_for(lambda: look_px(s, gx + gw // 2, gy + gh // 2) == (0x32, 0x32, 0x34), 3),
          'in Dark: the Dark window colour: %r' % (look_px(s, gx + gw // 2, gy + gh // 2),))
    appearance(s, 'light accent=#007aff mode=light')


def t_look(s):
    """Light and Dark, and the accent (_G4_APPEARANCE on the root, as g4-settingsd sets it
    when the look changes): every frame drawn again at once, in front and behind;
    Force Quit, the switcher, Snap Assist's cards and the snap preview in the new
    colours, the accent where G4 blue was; and back to Light."""
    bars(s)
    s.root.delete_property(s.atom('_G4_APPEARANCE'))
    s.d.sync()
    back = open_app(s, 'Terminal')
    front = open_app(s, 'Terminal')
    check(wait_for(lambda: s.active() == front), 'in front')
    s.message(back, '_NET_MOVERESIZE_WINDOW', (1 << 8) | (1 << 9) | 10, 11, 66, 0, 0)
    s.message(front, '_NET_MOVERESIZE_WINDOW', (1 << 8) | (1 << 9) | 10, 191, 216, 0, 0)
    time.sleep(0.6)
    check(all(v > 0xd8 for v in bar_pixel(s, front)) and all(v > 0xd8 for v in bar_pixel(s, back)),
          'no property: Light title bars %r %r' % (bar_pixel(s, front), bar_pixel(s, back)))
    s.shot('look-light')
    orange = 0xff9f0a
    appearance(s, 'dark accent=#ff9f0a mode=dark')
    check(wait_for(lambda: look_near(bar_pixel(s, back), hexrgb(0x2b2b2d))), 'Dark: the one behind %r' % (bar_pixel(s, back),))
    check(all(v < 0x50 for v in bar_pixel(s, front)), 'Dark: the one in front %r' % (bar_pixel(s, front),))
    fx, fy, fw, fh = s.geom(s.frame(front))
    check(look_near(look_px(s, fx, fy + 100), hexrgb(0x0e0e10), 2), 'its edge dark %r' % (look_px(s, fx, fy + 100),))
    time.sleep(0.3)
    s.shot('look-dark')
    # Force Quit: its window dark, the chosen row the accent.
    xdo('key', 'super+alt+Escape')
    check(wait_for(lambda: fq_window(s) is not None and fq_state(s, fq_window(s)) is not None), 'Force Quit')
    fq = fq_window(s)
    time.sleep(0.4)
    gx, gy, gw, gh = s.geom(s.frame(fq))
    cx, cy = gx + 1, gy + 26
    check(look_near(look_px(s, cx + 6, cy + 6), hexrgb(0x323234), 2), 'Force Quit dark %r' % (look_px(s, cx + 6, cy + 6),))
    check(look_near(look_px(s, cx + 20 + 300 - 10, cy + 58 + 1 + 11), hexrgb(orange), 2),
          'the chosen row the accent %r' % (look_px(s, cx + 310, cy + 70),))
    s.shot('force-quit-dark', (gx - 20, gy - 20, gw + 40, gh + 40))
    xdo('key', 'Escape')
    check(wait_for(lambda: fq_window(s) is None), 'closed')
    # The switcher: the chosen one behind the accent.
    xdo('keydown', 'super')
    xdo('key', 'Tab')
    check(wait_for(lambda: switcher(s) is not None and switcher(s)['us'] > 0), 'the switcher')
    time.sleep(0.3)
    sw = switcher(s)
    x, y, w, h = sw['apps'][sw['sel']][1:]
    p = look_px(s, x + 6, y + h // 2)
    check(p[0] > 110 and p[0] > p[1] > p[2], 'the chosen one: the accent over the dark panel %r' % (p,))
    px_, py_, pw_, ph_ = sw['rect']
    check(look_near(look_px(s, px_ + pw_ // 2, py_ + ph_ - 4), hexrgb(0x2c2c2e), 3), 'the panel dark %r' %
          (look_px(s, px_ + pw_ // 2, py_ + ph_ - 4),))
    s.shot('switcher-dark', (px_ - 20, py_ - 20, pw_ + 40, ph_ + 40))
    xdo('keyup', 'super')
    check(wait_for(lambda: switcher(s) is None), 'gone')
    # Snap Assist: the chosen card's edge the accent.
    s.message(front, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == front), 'in front')
    xdo('key', 'super+alt+Left')
    check(wait_for(lambda: assist(s) is not None), 'the cards')
    time.sleep(0.3)
    area, cards = assist(s)
    x, y, w, h = cards[back]
    check(look_near(look_px(s, x + 1, y + h // 2), hexrgb(orange), 3), "the chosen card's edge the accent %r" %
          (look_px(s, x + 1, y + h // 2),))
    s.shot('snap-assist-dark')
    xdo('key', 'Escape')
    check(wait_for(lambda: assist(s) is None), 'away')
    # The snap preview (an outline, with no compositor): the accent.
    s.message(back, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == back), 'in front')
    bx, by, bw, bh = s.geom(s.frame(back))
    xdo('mousemove', bx + bw // 2, by + 12)
    xdo('mousedown', 1)
    for i in range(1, 9):
        xdo('mousemove', bx + bw // 2 + (SW - 2 - bx - bw // 2) * i // 8, by + 12 + (300 - by - 12) * i // 8)
        time.sleep(0.02)
    preview = []

    def find_preview():
        for k in s.root.query_tree().children:
            try:
                if s.prop(k, 'WM_NAME') == 'g4-wm snap preview' and k.get_attributes().map_state == X.IsViewable:
                    g = k.get_geometry()
                    preview[:] = [(g.x, g.y, g.width, g.height)]
                    return True
            except error.BadWindow:
                pass
        return False
    check(wait_for(find_preview), 'the preview shows')
    time.sleep(0.3)
    gx, gy, gw, gh = preview[0]
    check(look_near(look_px(s, gx + 1, gy + gh // 2), hexrgb(orange), 2), 'the preview the accent %r' % (look_px(s, gx + 1, gy + gh // 2),))
    s.shot('snap-preview-dark')
    xdo('key', 'Escape')
    xdo('mouseup', 1)
    time.sleep(0.4)
    # Back to Light, the accent blue.
    appearance(s, 'light accent=#007aff mode=light')
    check(wait_for(lambda: all(v > 0xd8 for v in bar_pixel(s, front))), 'Light again %r' % (bar_pixel(s, front),))
    check(all(v > 0xd8 for v in bar_pixel(s, back)), 'both')
    # Nonsense said: Light, and Blue.
    appearance(s, 'dark accent=#zzz')
    check(wait_for(lambda: all(v < 0x50 for v in bar_pixel(s, front))), 'dark with a bad accent: still Dark')
    s.root.delete_property(s.atom('_G4_APPEARANCE'))
    s.d.sync()
    check(wait_for(lambda: all(v > 0xd8 for v in bar_pixel(s, front))), 'the property gone: Light')


def toplevel_order(s):
    """The root's children, bottom to top."""
    return [k.id for k in s.root.query_tree().children]


def input_rects(s, f):
    return s.win(f).shape_get_rectangles(shape.SK.Input).rectangles


def t_desktops_parked(s):
    """With a compositor, another workspace's windows are parked, not unmapped: still mapped
    (their pictures kept: nothing for their programs to draw again when they come round,
    mid-cube), WM_STATE Normal, no _NET_WM_STATE_HIDDEN; below everything, the desktop too;
    the pointer passes them by (an empty input shape); the keyboard never goes to them, nor
    Command-Tab. Back again: in their places, the pointer reaching them, never having been
    unmapped. Minimised and full-screen windows are unmapped as ever; the compositor gone,
    the parked ones are unmapped; come again, parked again."""
    owner = s.root.create_window(-10, -10, 1, 1, 0, s.d.screen().root_depth)
    owner.set_selection_owner(s.atom('_NET_WM_CM_S0'), X.CurrentTime)
    s.d.sync()
    pos = lambda x, y: dict(flags=Xutil.USPosition, x=x, y=y)
    a = s.make('Parked A', 300, 200, x=40, y=120, cls='Parked', hints=pos(40, 120))
    b = s.make('Two B', 300, 200, x=560, y=380, cls='TwoB', hints=pos(560, 380))
    b2 = s.make('Two B2', 300, 200, x=600, y=420, cls='TwoBee', hints=pos(600, 420))
    a_at = fr(s, a)
    # A second connection, counting the programs' windows' maps and unmaps.
    d2 = display.Display(DPY)
    for w in (a, b, b2):
        d2.create_resource_object('window', w).change_attributes(event_mask=X.StructureNotifyMask)
    d2.sync()
    maps = {a: 0, b: 0, b2: 0}

    def count():
        while d2.pending_events():
            e = d2.next_event()
            if e.type in (X.MapNotify, X.UnmapNotify) and e.window.id in maps:
                maps[e.window.id] += 1
    for w in (b, b2):
        s.message(w, '_NET_WM_DESKTOP', 1, 2)
    check(wait_for(lambda: s.prop(s.win(b2), '_NET_WM_DESKTOP') == [1]), 'two sent to desktop 2')
    check(wait_for(lambda: input_rects(s, s.frame(b)) == []), 'parked: the pointer passes it by')
    check(s.viewable(b) and s.wm_state(b) == 1 and '_NET_WM_STATE_HIDDEN' not in s.states(b),
          'still mapped, WM_STATE Normal, not HIDDEN: %r' % (s.states(b),))
    s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1]), 'desktop 2')
    check(wait_for(lambda: input_rects(s, s.frame(a)) == [] and input_rects(s, s.frame(b)) != []),
          'A parked, B in reach again')
    check(s.viewable(a) and s.wm_state(a) == 1 and s.prop(s.win(a), '_NET_WM_DESKTOP') == [0] and
          '_NET_WM_STATE_HIDDEN' not in s.states(a), "A mapped, Normal, desktop 1's, not HIDDEN")
    check(a in s.clients() and a in s.stacking(), 'still in the client lists (for pagers)')
    order = toplevel_order(s)
    check(order.index(s.frame(a)) < order.index(s.frame(b)), 'A below the windows shown')
    check(wait_for(lambda: s.active() in (b, b2)), "desktop 2's window in front")
    # The pointer: a click where A is reaches the root, not A.
    xdo('mousemove', a_at[0] + a_at[2] // 2, a_at[1] + a_at[3] // 2)
    xdo('click', 1)
    time.sleep(0.3)
    check(s.active() != a and s.prop(s.root, '_NET_CURRENT_DESKTOP') == [1], 'a click where A is: nothing of A')
    # The keyboard: A taking it itself is given it back.
    s.message(b, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == b), 'B in front')
    s.win(a).set_input_focus(X.RevertToParent, X.CurrentTime)
    s.d.flush()
    check(wait_for(lambda: s.d.get_input_focus().focus.id != a and s.active() == b),
          'A took the keyboard itself: given back to B')
    # Command-Tab: between B and B2, never A.
    s.message(b2, '_NET_ACTIVE_WINDOW', 2, 0)
    check(wait_for(lambda: s.active() == b2), 'B2 in front')
    xdo('key', 'super+Tab')
    check(wait_for(lambda: s.active() == b), 'Command-Tab: B')
    xdo('key', 'super+Tab')
    check(wait_for(lambda: s.active() == b2), 'again: B2, not A')
    # The desktop's window: parked windows below it too.
    desk = s.make('Desk', SW, SH, kind='DESKTOP')
    dt = s.frame(desk) or desk
    check(wait_for(lambda: toplevel_order(s).index(s.frame(a)) < toplevel_order(s).index(dt)),
          'A below the desktop')
    # Back: A in its place, in reach, and never unmapped all along.
    s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
    check(wait_for(lambda: s.prop(s.root, '_NET_CURRENT_DESKTOP') == [0] and input_rects(s, s.frame(a)) != []),
          'desktop 1: A in reach again')
    check(wait_for(lambda: s.active() == a), 'A in front again')
    order = toplevel_order(s)
    check(order.index(dt) < order.index(s.frame(a)), 'above the desktop again')
    check(order.index(s.frame(b)) < order.index(dt), "desktop 2's below it now")
    count()
    check(maps == {a: 0, b: 0, b2: 0}, 'no window unmapped or mapped on the way: %r' % (maps,))
    check(fr(s, a) == a_at, 'A where it was: %r %r' % (fr(s, a), a_at))
    # Minimised (by a pager, there): unmapped, IconicState, as ever.
    s.message(b, 'WM_CHANGE_STATE', 3)
    check(wait_for(lambda: not s.viewable(b) and s.wm_state(b) == 3), 'B minimised on desktop 2: unmapped, Iconic')
    # Full screen, sent elsewhere: unmapped (the compositor would take it for a game).
    f = s.make('Full C', 300, 200, cls='FullC')
    s.set_state(f, 1, '_NET_WM_STATE_FULLSCREEN')
    check(wait_for(lambda: '_NET_WM_STATE_FULLSCREEN' in s.states(f)), 'C full screen')
    s.message(f, '_NET_WM_DESKTOP', 1, 2)
    check(wait_for(lambda: not s.viewable(f) and s.wm_state(f) == 1), 'sent to desktop 2: unmapped, Normal')
    # The compositor gone: the parked unmapped; come again: parked again (not the minimised
    # one, nor the full-screen one).
    check(s.viewable(b2) and input_rects(s, s.frame(b2)) == [], 'B2 parked on desktop 2')
    owner.destroy()
    s.d.sync()
    check(wait_for(lambda: not s.viewable(b2)), 'the compositor gone: B2 unmapped')
    check(s.wm_state(b2) == 1 and s.viewable(a), 'still Normal; A, shown, as it was')
    owner = s.root.create_window(-10, -10, 1, 1, 0, s.d.screen().root_depth)
    owner.set_selection_owner(s.atom('_NET_WM_CM_S0'), X.CurrentTime)
    s.d.sync()
    check(wait_for(lambda: s.viewable(b2) and input_rects(s, s.frame(b2)) == []), 'a compositor again: B2 parked')
    check(not s.viewable(b) and not s.viewable(f), 'not the minimised one, nor the full-screen one')
    check(s.active() == a, 'A still in front')
    s.message(0, '_NET_CURRENT_DESKTOP', 1, 0)
    check(wait_for(lambda: s.viewable(f) and input_rects(s, s.frame(a)) == []), 'desktop 2: C full screen, A parked')
    s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
    check(wait_for(lambda: s.active() == a and input_rects(s, s.frame(a)) != []), 'and back: A in front')
    owner.destroy()
    d2.close()

# ---------------------------------------------------------------- workspaces that come and go

def desk_props(s):
    names = s.prop(s.root, '_NET_DESKTOP_NAMES')
    return dict(n=(s.prop(s.root, '_NET_NUMBER_OF_DESKTOPS') or [0])[0],
                names=[x for x in (names or '').split('\0')] if isinstance(names, str) else names,
                vp=len(s.prop(s.root, '_NET_DESKTOP_VIEWPORT') or []), wa=len(s.prop(s.root, '_NET_WORKAREA') or []),
                cur=(s.prop(s.root, '_NET_CURRENT_DESKTOP') or [0])[0])


def set_count(s, n):
    s.message(0, '_NET_NUMBER_OF_DESKTOPS', n)


def names_raw(s):
    r = s.root.get_full_property(s.atom('_NET_DESKTOP_NAMES'), s.atom('UTF8_STRING'))
    return [x.decode() for x in bytes(r.value).split(b'\0') if x] if r else []


def t_desktops_dynamic(s):
    """Workspaces that come and go (Mission Control's Spaces bar asks with
    _NET_NUMBER_OF_DESKTOPS): one more at the end, named; the names a pager gave kept;
    one fewer: the last goes (its name kept for when there are more again, as the EWMH
    has it), its windows to the one before (shown, if it was), each
    keeping its tile if there's room for it there; never fewer than 1 nor more than 16;
    the count and names kept across a restart. A pager moving a window
    (_NET_WM_DESKTOP) keeps its tile only if it fits."""
    bars(s)
    d = desk_props(s)
    check(d['n'] == 4 and d['vp'] == 8 and d['wa'] == 16 and names_raw(s) == ['Desktop %d' % i for i in (1, 2, 3, 4)],
          'four at first: %r %r' % (d, names_raw(s)))
    set_count(s, 5)
    check(wait_for(lambda: desk_props(s)['n'] == 5), 'one more: five')
    d = desk_props(s)
    check(d['vp'] == 10 and d['wa'] == 20 and names_raw(s)[-1] == 'Desktop 5', 'its lists: %r %r' % (d, names_raw(s)))
    # A pager names them; one more keeps those names.
    s.root.change_property(s.atom('_NET_DESKTOP_NAMES'), s.atom('UTF8_STRING'), 8, b'Work\0Play\0Mail\0Music\0Five\0')
    s.d.sync()
    set_count(s, 6)
    check(wait_for(lambda: names_raw(s) == ['Work', 'Play', 'Mail', 'Music', 'Five', 'Desktop 6']),
          'names kept, the new one named: %r' % names_raw(s))
    # Windows on workspace 6 (index 5): one snapped left, one right, one floating; on
    # workspace 5 (index 4) one snapped left.
    s.message(0, '_NET_CURRENT_DESKTOP', 4, 0)
    check(wait_for(lambda: desk_props(s)['cur'] == 4), 'on workspace 5')
    c = s.make('Five Left', 300, 200, cls='FiveLeft')
    snap(s, c, 'Left')
    check(wait_for(lambda: fr(s, c) == HALF_L), 'snapped left there')
    s.message(0, '_NET_CURRENT_DESKTOP', 5, 0)
    check(wait_for(lambda: desk_props(s)['cur'] == 5), 'on workspace 6')
    a = s.make('Six Left', 300, 200, cls='SixLeft')
    snap(s, a, 'Left')
    b = s.make('Six Right', 300, 200, cls='SixRight')
    snap(s, b, 'Right')
    check(wait_for(lambda: fr(s, a) == HALF_L and fr(s, b) == HALF_R), 'two halves there')
    f = s.make('Six Float', 250, 150, cls='SixFloat')
    check(wait_for(lambda: s.active() == f), 'the floating one in front')
    s.shot('desktops-before-removal')
    set_count(s, 5)
    check(wait_for(lambda: desk_props(s)['n'] == 5 and desk_props(s)['cur'] == 4), 'one fewer: on workspace 5 now')
    for w in (a, b, f):
        check(wait_for(lambda: s.prop(s.win(w), '_NET_WM_DESKTOP') == [4] and s.viewable(w)),
              '%x to workspace 5, shown' % w)
    check(wait_for(lambda: s.active() == f), 'the one in front still in front')
    check(wait_for(lambda: tiled(s, c, b)), 'the right half fits beside the left: tiled %r %r' % (fr(s, c), fr(s, b)))
    check(wait_for(lambda: fr(s, a) != HALF_L), "the left half doesn't fit (it's taken): unsnapped %r" % (fr(s, a),))
    check(fr(s, a)[2:] == (302, 227), 'its size before: %r' % (fr(s, a),))
    d = desk_props(s)
    check(d['vp'] == 10 and d['wa'] == 20 and names_raw(s)[:5] == ['Work', 'Play', 'Mail', 'Music', 'Five'],
          'the lists follow (the names past the count kept, as the EWMH has it): %r %r' % (d, names_raw(s)))
    s.shot('desktops-after-removal')
    # A pager moves a snapped window to a workspace where it fits, and to one where it
    # doesn't.
    s.message(0, '_NET_CURRENT_DESKTOP', 0, 0)
    check(wait_for(lambda: desk_props(s)['cur'] == 0), 'on workspace 1')
    g = s.make('One Right', 300, 200, cls='OneRight')
    snap(s, g, 'Right')
    check(wait_for(lambda: fr(s, g) == HALF_R), 'right half on workspace 1')
    s.message(c, '_NET_WM_DESKTOP', 0, 2)          # (the left half from workspace 5)
    check(wait_for(lambda: s.viewable(c) and tiled(s, c, g)), 'moved by a pager: it fits, tiled %r %r' %
          (fr(s, c), fr(s, g)))
    h = s.make('One Left Too', 300, 200, cls='OneLeftToo')
    snap(s, h, 'Left')                             # (over c's place, for the test: two in one tile)
    s.message(h, '_NET_WM_DESKTOP', 1, 2)
    check(wait_for(lambda: s.prop(s.win(h), '_NET_WM_DESKTOP') == [1]), 'moved away')
    s.message(h, '_NET_WM_DESKTOP', 0, 2)
    check(wait_for(lambda: s.viewable(h)), 'and back')
    check(wait_for(lambda: fr(s, h) != HALF_L and fr(s, h)[2:] == (302, 227)),
          "back where both halves are taken: unsnapped, its size %r" % (fr(s, h),))
    check(tiled(s, c, g), 'the others as they were')
    # Never fewer than one, nor more than sixteen.
    set_count(s, 40)
    check(wait_for(lambda: desk_props(s)['n'] == 16 and len(names_raw(s)) == 16), 'at most 16')
    set_count(s, 0)
    check(wait_for(lambda: desk_props(s)['n'] == 1), 'at least 1')
    check(all(s.prop(s.win(w), '_NET_WM_DESKTOP') == [0] for w in (a, b, c, f, g, h)), 'every window on the one left')
    xdo('key', 'ctrl+Right')
    time.sleep(0.3)
    check(desk_props(s)['cur'] == 0, 'Control-Right: nowhere else to go')
    # Kept across a restart.
    set_count(s, 3)
    check(wait_for(lambda: desk_props(s)['n'] == 3), 'three')
    os.kill(s.wm.pid, signal.SIGHUP)
    time.sleep(0.5)
    check(wait_for(lambda: s.prop(s.root, '_NET_SUPPORTING_WM_CHECK') and all(s.frame(w) for w in (a, b, c)), 5 * SLOW),
          'started afresh')
    check(desk_props(s)['n'] == 3 and names_raw(s)[:3] == ['Work', 'Play', 'Mail'], 'still three, their names: %r %r' %
          (desk_props(s), names_raw(s)))


TESTS = [t_startup, t_xterm, t_gtk, t_chooser, t_csd, t_tk, t_transient, t_modal, t_override, t_selfresize,
         t_hints, t_fullscreen, t_minimise, t_show_desktop, t_desktops, t_struts, t_workarea_quiet, t_crash, t_stress, t_close, t_focus_stealing,
         t_restart, t_replace, t_exit, t_move, t_keys, t_shaped, t_frame_extents, t_argb, t_zenity, t_adopt,
         t_moveresize, t_sync, t_click_focus, t_close_focus, t_layers, t_take_focus, t_screen_resize, t_screen_restore, t_screen_restore_parked, t_fullscreen_game, t_monitors, t_mpv, t_wmaker, t_titles, t_rest, t_log, t_snap_drag, t_drag_said, t_snap_unsnap, t_snap_keys, t_snap_split,
         t_snap_hints, t_snap_restart, t_fullscreen_reveal, t_reused_ids, t_tile_real, t_tile_minimums,
         t_tile_seam, t_terminal_padding, t_snap_assist,
         t_switcher, t_switcher_windows, t_force_quit, t_force_quit_menu, t_close_offer, t_undrawn_background, t_look, t_desktops_dynamic, t_desktops_parked, t_looks]


def sanitizer_reports():
    return [f for f in os.listdir(T) if f.startswith('asan') or f.startswith('ubsan')]


def main():
    want = sys.argv[1:]
    for f in sanitizer_reports():
        os.unlink(os.path.join(T, f))
    open(os.path.join(T, 'wm.log'), 'w').close()
    results = []
    for t in TESTS:
        name = t.__name__[2:]
        if want and not any(w in name for w in want):
            continue
        s = Session()
        t0 = time.monotonic()
        try:
            s.start_x()
            with open(os.path.join(T, 'wm.log'), 'a') as f:
                f.write('\n===== %s =====\n' % name)
            s.start_wm()
            t(s)
            if s.wm and s.wm.poll() is not None and t not in (t_exit,):
                raise Fail('g4-wm exited (%s)' % s.wm.returncode)
            ok, why = True, ''
        except Fail as e:
            ok, why = False, str(e)
        except Exception:
            ok, why = False, traceback.format_exc().strip().splitlines()[-1]
            traceback.print_exc()
        finally:
            try:
                s.stop()
            except Exception:
                pass
        reps = sanitizer_reports()
        if reps:
            ok = False
            why += ' sanitizer: ' + ', '.join(reps)
            for f in reps:
                print(open(os.path.join(T, f)).read()[:3000])
                os.rename(os.path.join(T, f), os.path.join(T, name + '-' + f))
        results.append((name, ok, why, time.monotonic() - t0))
        print('%-16s %s %5.1fs  %s' % (name, 'PASS' if ok else 'FAIL', time.monotonic() - t0, t.__doc__.split('\n')[0]
                                       if ok else why), flush=True)
    passed = sum(1 for r in results if r[1])
    print('\n%d of %d passed' % (passed, len(results)))
    return 0 if passed == len(results) else 1


if __name__ == '__main__':
    sys.exit(main())
