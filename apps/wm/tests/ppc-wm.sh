#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Run the G4's own build of g4-wm (overlay/.shchk/wm/g4-wm, made by build.sh there) in
# the PowerPC build root, through qemu-user, on the tests' X server (over TCP: the chroot
# has no /tmp/.X11-unix, so :88 becomes 127.0.0.1:88). The tests use it as G4WM_BIN:
# run.sh ppc.
BR=/home/dylandavies.linux/work/buildroot-ppc
d=${DISPLAY:-:88}
case "$d" in :*) d=127.0.0.1$d ;; esac
# (As the person running the tests, as g4-wm runs on the G4: not as root. Its log is
# theirs, and Force Quit ends their programs, as it would there.)
exec sudo QEMU_CPU=7447a chroot --userspec=$(id -u):$(id -g) $BR /usr/bin/env -i QEMU_CPU=7447a HOME=/tmp/g4wm-ppc DISPLAY=$d LANG=C.UTF-8 \
	XCURSOR_THEME=macOS PATH=/usr/bin:/bin /var/db/repos/g4linux/.shchk/wm/g4-wm "$@"
