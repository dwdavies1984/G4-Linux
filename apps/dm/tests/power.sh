#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Stands in for /sbin/reboot and /sbin/poweroff in the tests (the forge VM stays up).
echo "power: $0 as $(id -un) at $(date +%s)" >> /tmp/g4dm/out/power.log
