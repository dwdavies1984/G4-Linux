# SPDX-License-Identifier: GPL-2.0-or-later
"""The processes a dual-display test starts, each in a process group of its own, stopped only
through what was saved as it started (never by name or pattern: the forge VM is shared). The
Python form of scripts/tests/own-procs.sh."""
import os, signal, subprocess, time


def start(args, **kw):
    """subprocess.Popen, its own process group's leader (so whatever it starts goes with it)."""
    return subprocess.Popen(args, start_new_session=True, **kw)


def stop_all(procs, sig=signal.SIGTERM):
    """Each group stopped, the last started first: SIG (TERM unless said), up to 5 s, then KILL."""
    for p in reversed(procs):
        try:
            os.killpg(p.pid, sig)
        except ProcessLookupError:
            continue
        for _ in range(25):
            if p.poll() is not None:
                break
            time.sleep(0.2)
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        p.wait()
