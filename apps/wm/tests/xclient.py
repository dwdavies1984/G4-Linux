#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Test programs for g4-wm's tests, each its own X client (so it can crash, hang or
be killed without taking the tests with it).

  xclient.py window NAME [--no-delete] [--hang] [--pid] [--keep] [--class CLASS]
                                                   a window; says what it's told; with
                                                   --hang it answers nothing at all; --pid:
                                                   its _NET_WM_PID and WM_CLIENT_MACHINE
                                                   set; --keep: answers pings, but asked to
                                                   close, doesn't (a "Save changes?")
  xclient.py crash N SEED                          N windows, dying at random moments
  xclient.py stress N                              N windows opened, then all closed, fast
  xclient.py flicker N                             one window mapped and unmapped N times
"""
import os
import random
import socket
import sys
import time

from Xlib import X, Xutil, display, protocol


def say(*a):
    print(*a, flush=True)


def new_window(d, name, w=200, h=120, protocols=True):
    root = d.screen().root
    win = root.create_window(0, 0, w, h, 0, d.screen().root_depth, X.InputOutput, X.CopyFromParent,
                             background_pixel=d.screen().white_pixel,
                             event_mask=X.StructureNotifyMask | X.PropertyChangeMask)
    win.set_wm_name(name)
    win.set_wm_class(name.lower(), 'XClient')
    if protocols:
        win.set_wm_protocols([d.intern_atom('WM_DELETE_WINDOW'), d.intern_atom('_NET_WM_PING')])
    return win


def window(name, args):
    d = display.Display()
    win = new_window(d, name, protocols='--no-delete' not in args)
    if '--class' in args:
        win.set_wm_class(name.lower(), args[args.index('--class') + 1])
    if '--pid' in args:
        win.change_property(d.intern_atom('_NET_WM_PID'), d.intern_atom('CARDINAL'), 32, [os.getpid()])
        win.change_property(d.intern_atom('WM_CLIENT_MACHINE'), d.intern_atom('STRING'), 8,
                            socket.gethostname().encode())
    win.map()
    d.flush()
    say('mapped', hex(win.id))
    hang = '--hang' in args
    wm_protocols = d.intern_atom('WM_PROTOCOLS')
    delete = d.intern_atom('WM_DELETE_WINDOW')
    ping = d.intern_atom('_NET_WM_PING')
    while True:
        if hang:
            time.sleep(1)           # never reads its events: a program that has stopped
            continue
        e = d.next_event()
        if e.type == X.ClientMessage and e.client_type == wm_protocols:
            kind = e.data[1][0]
            if kind == delete:
                say('delete')
                if '--keep' in args:
                    continue
                return
            if kind == ping:
                say('ping')
                root = d.screen().root
                reply = protocol.event.ClientMessage(window=root, client_type=wm_protocols,
                                                     data=(32, list(e.data[1])))
                root.send_event(reply, event_mask=X.SubstructureNotifyMask | X.SubstructureRedirectMask)
                d.flush()


def crash(n, seed):
    random.seed(seed)
    d = display.Display()
    wins = []
    for i in range(n):
        w = new_window(d, 'crash%d' % i, 100 + i, 80)
        w.map()
        if random.random() < 0.3:
            d.flush()
        wins.append(w)
        if random.random() < 0.15:
            d.flush()
            os._exit(1)        # gone mid-way: windows half made, half managed
    d.flush()
    time.sleep(random.random() * 0.2)
    os._exit(1)


def stress(n):
    d = display.Display()
    t0 = time.time()
    wins = []
    for i in range(n):
        w = new_window(d, 'stress%d' % i, 120 + i % 50, 90)
        w.map()
        wins.append(w)
    d.sync()
    t1 = time.time()
    for w in wins:
        w.destroy()
    d.sync()
    say('opened %d in %.2fs, closed in %.2fs' % (n, t1 - t0, time.time() - t1))


def flicker(n):
    d = display.Display()
    w = new_window(d, 'flicker')
    for i in range(n):
        w.map()
        if i % 3 == 0:
            d.flush()
        w.unmap()
        # The ICCCM's withdrawal: a synthetic unmap to the root as well.
        root = d.screen().root
        ev = protocol.event.UnmapNotify(event=root, window=w, from_configure=False)
        root.send_event(ev, event_mask=X.SubstructureNotifyMask | X.SubstructureRedirectMask)
    w.map()
    d.sync()
    say('flickered', hex(w.id))
    time.sleep(3)


if __name__ == '__main__':
    mode = sys.argv[1]
    if mode == 'window':
        window(sys.argv[2], sys.argv[3:])
    elif mode == 'crash':
        crash(int(sys.argv[2]), int(sys.argv[3]))
    elif mode == 'stress':
        stress(int(sys.argv[2]))
    elif mode == 'flicker':
        flicker(int(sys.argv[2]))
