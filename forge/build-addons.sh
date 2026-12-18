#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the App Store's add-on apps in the build root, one at a time, unattended.
# A package Gentoo hasn't marked tested on PowerPC is accepted (~ppc, then **) in
# G4 Linux's profile, so installed Macs accept it too. Each result goes to
# out/logs/addons/SUMMARY:  built | failed | not found.
#   bin/forge run forge/build-addons.sh [ATOM...]
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
KW="$ROOT/overlay/profiles/g4linux/powerbook-g4/package.accept_keywords"
USEF="$ROOT/overlay/profiles/g4linux/powerbook-g4/package.use"
L="$ROOT/out/logs/addons"; mkdir -p "$L"
ATOMS=("$@")
[ ${#ATOMS[@]} -gt 0 ] || ATOMS=(
	app-office/abiword app-office/gnumeric mail-client/claws-mail app-editors/lite-xl
	media-sound/audacity media-gfx/gimp net-irc/hexchat net-p2p/transmission
	games-engines/scummvm games-emulation/dosbox-staging games-emulation/dosbox
	games-board/aisleriot games-board/gnome-mines games-puzzle/gnome-sudoku
	app-emulation/sheepshaver app-emulation/basiliskii app-emulation/basilisk2 app-emulation/minivmac
	games-fps/sauerbraten games-fps/chocolate-doom games-fps/freedoom games-arcade/supertux games-sports/neverball games-simulation/openttd
	games-strategy/wesnoth games-strategy/freeciv games-simulation/lincity-ng games-strategy/lgeneral
	games-action/chromium-bsu games-arcade/opentyrian games-puzzle/frozen-bubble games-puzzle/pingus
	games-roguelike/nethack games-board/gnuchess games-board/xboard games-emulation/fceux games-emulation/mgba media-gfx/tuxpaint
	app-office/homebank app-editors/geany app-cdr/xfburn x11-misc/grsync
)
pretend() { in_chroot "$BR" "emerge --pretend --usepkg=n --color=n --nospinner $1" > "$L/$2.pretend" 2>&1; }
for a in "${ATOMS[@]}"; do
	n=${a//\//_}
	grep -q "^$a " "$L/SUMMARY" 2>/dev/null && continue
	pretend "$a" "$n"
	if grep -qE "there are no ebuilds|nothing similar" "$L/$n.pretend"; then echo "$a not found" >> "$L/SUMMARY"; continue; fi
	for k in "~ppc" "**" "**" "**"; do
		# Masked by keyword: accept it, and whatever it needs that is masked the same way.
		# (Exact lines: as a pattern, "**" matched the "~ppc" line and was never added.)
		if grep -qE "masked by: .*keyword" "$L/$n.pretend"; then
			{ grep -oE "^- [^ ]+::gentoo \(masked by: [^)]*keyword" "$L/$n.pretend" | awk '{print $2}' | sed 's/::gentoo//; s/-[0-9].*//'; echo "$a"; } | sort -u |
				while read -r p; do grep -qxF "<$p-9999 $k" "$KW" 2>/dev/null || echo "<$p-9999 $k" >> "$KW"; done
		# USE flags it needs set on something: as Portage proposes them, in the profile too
		# (so a Mac installing it has them as well).
		elif grep -q "The following USE changes are necessary" "$L/$n.pretend"; then
			sed -n '/The following USE changes are necessary/,/^$/p' "$L/$n.pretend" | grep -E '^[<>=~]*[a-z0-9-]+/' |
				while read -r atom flags; do
					cp=$(echo "$atom" | sed -E 's/^[<>=~]+//; s/-[0-9][^:]*//; s/:.*//')
					line="$cp $flags"
					grep -qxF "$line" "$USEF" 2>/dev/null || { echo "# for $a"; echo "$line"; } >> "$USEF"
				done
		else
			break
		fi
		pretend "$a" "$n"
	done
	if grep -qE "masked by: package.mask" "$L/$n.pretend"; then echo "$a masked by Gentoo (see $n.pretend)" >> "$L/SUMMARY"; continue; fi
	if in_chroot "$BR" "emerge --oneshot --usepkg=n --buildpkg=y --quiet-build=y --color=n --nospinner --keep-going $a" > "$L/$n.log" 2>&1; then
		echo "$a built" >> "$L/SUMMARY"
	else
		echo "$a failed (out/logs/addons/$n.log)" >> "$L/SUMMARY"
	fi
done
echo "== done $(date +%T)" >> "$L/SUMMARY"
# Store notes (for store.conf, from cubeengine.com/wiki/Performance_Guide, for a G4's 64 MB
# GeForce FX / Radeon): sauerbraten's open= is
#   sauerbraten -w800 -h600 -b16 -a0 -f0 "-xmaxtexsize 128; texcompress 128; shaderdetail 0; dynshadow 0; grass 0; waterreflect 0; waterrefract 0; vsync 0"
