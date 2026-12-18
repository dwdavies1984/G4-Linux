#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# (Test fixture for scripts/tests/major-update-e2e.sh: the fake "28" moves a setting and
# brings a new default.) The Dock's size moves from ~/.config/g4linux/dock-size to
# ~/.config/g4linux/dock ([Dock] IconSize=); its magnification comes too, and the new
# default magnification is 80 where it was the old default, 75 (a choice stays).
. /usr/libexec/g4linux/migrate-lib.sh
c="${XDG_CONFIG_HOME:-$HOME/.config}/g4linux"
move_setting "$c/dock-size" Dock Size "$c/dock" Dock IconSize
move_setting "$c/dock-size" Dock Magnify "$c/dock" Dock Magnify
new_default "$c/dock" Dock Magnify 75 80
