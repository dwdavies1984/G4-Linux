#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Stop every emulated PowerPC process in the VM (a running emerge and its
# children), politely first. Run from a file so the pattern can't match the
# calling shell's own command line.
pkill -TERM -f '^/usr/libexec/qemu-binfmt/ppc-binfmt-P /usr/bin/python3' ; sleep 5
pkill -KILL -f '^/usr/libexec/qemu-binfmt/ppc-binfmt-P' ; sleep 2
echo "emulated processes left: $(pgrep -fc '^/usr/libexec/qemu-binfmt/ppc-binfmt-P' || true)"
