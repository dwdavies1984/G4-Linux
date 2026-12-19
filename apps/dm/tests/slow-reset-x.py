#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# A stand-in X server for g4-dm's tests: Xvfb underneath, passed its arguments, but its reset
# (the SIGHUP g4-dm sends at a login) first takes 45 s of work, as xkbcomp alone took on the
# emulated G4. Xvfb's "ready" (SIGUSR1, to its parent: this) is passed on to g4-dm.
import os, signal, subprocess, sys, time

parent = os.getppid()
x = None

def ready(sig, frame):
    os.kill(parent, signal.SIGUSR1)

def reset(sig, frame):
    end = time.time() + 45
    while time.time() < end:
        pass                                   # busy: g4-dm sees the CPU time
    x.send_signal(signal.SIGHUP)

def stop(sig, frame):
    x.terminate()
    x.wait()
    sys.exit(0)

signal.signal(signal.SIGUSR1, ready)
signal.signal(signal.SIGHUP, reset)
signal.signal(signal.SIGTERM, stop)
signal.signal(signal.SIGINT, stop)
# (SIGUSR1 ignored in Xvfb, so that it says when it's ready)
x = subprocess.Popen(["/usr/bin/Xvfb"] + sys.argv[1:],
                     preexec_fn=lambda: signal.signal(signal.SIGUSR1, signal.SIG_IGN))
sys.exit(x.wait())
