#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# (Test fixture for scripts/tests/major-update-e2e.sh: the fake "28" moves a setting.)
# Software Update's own settings move to /etc/g4linux/software-update.conf: "Automatically
# keep my Mac up to date" (AUTO_UPDATE= in update.conf) becomes [Updates] Automatic=.
# The old line stays, so 27, if the Mac is put back, still reads it.
. /usr/libexec/g4linux/migrate-lib.sh
move_setting /etc/g4linux/update.conf "" AUTO_UPDATE /etc/g4linux/software-update.conf Updates Automatic
