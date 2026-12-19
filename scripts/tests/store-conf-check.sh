#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The App Store's list (shell/store.conf) against what can actually be installed. For each
# app's package= it checks that:
#   - the package exists, in Gentoo's repository in the build root or in G4 Linux's (overlay/);
#   - it can be installed: a binary package of it is where build-addons.sh leaves them
#     ($WORK/binpkgs, the build root's /var/cache/binpkgs), or it is built in (on the disc:
#     in the image's installed-package database), or the entry is only for older releases
#     (before=, which take it from their own repository);
#   - no two apps name the same package, unless the second says so (shares=FIRST: one package
#     with two programs, as Neverball's has Neverputt).
# Exit status 1, with each problem said, if any fails.
#   bin/forge run scripts/tests/store-conf-check.sh [STORE.CONF]
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
CONF=${1:-$ROOT/shell/store.conf}
PKGS=$WORK/binpkgs
IMGDB=${G4_IMAGE_VDB:-$WORK/image-root/var/db/pkg}
GENTOO=$BR/var/db/repos/gentoo
OURS=$ROOT/overlay

[ -d "$GENTOO" ] || { echo "store-conf-check: no Gentoo repository at $GENTOO" >&2; exit 2; }
[ -d "$IMGDB" ] || echo "store-conf-check: no disc image at $IMGDB: built-in apps can't be told apart (they'll need a binary package)" >&2

bad=0 n=0 built=0 binary=0 older=0
problem() { echo "FAIL  [$1] $2"; bad=$((bad + 1)); }
have() { compgen -G "$1" > /dev/null; }     # have PATTERN: anything matches it
declare -A first=()
# Each app: its name, package and whether it is for older releases only.
while IFS=$'\037' read -r name pkg before shares; do
	n=$((n + 1))
	if [ -z "$pkg" ]; then problem "$name" "no package="; continue; fi
	if [[ ! $pkg =~ ^[a-z0-9][a-z0-9+_.-]*/[A-Za-z0-9+_][A-Za-z0-9+_.-]*$ ]]; then
		problem "$name" "package=$pkg is not CATEGORY/NAME"; continue
	fi
	if [ -n "${first[$pkg]:-}" ] && [ "$shares" != "${first[$pkg]}" ]; then
		problem "$name" "package=$pkg is also [${first[$pkg]}]'s (if both are meant, say shares=${first[$pkg]})"
	elif [ -n "${first[$pkg]:-}" ]; then
		:
	else
		first[$pkg]=$name
	fi
	have "$GENTOO/$pkg/*.ebuild" || have "$OURS/$pkg/*.ebuild" ||
		{ problem "$name" "package=$pkg: no such package in Gentoo's repository or G4 Linux's"; continue; }
	if [ -n "$before" ]; then
		older=$((older + 1))
	elif have "$PKGS/$pkg/*.gpkg.tar" || have "$PKGS/$pkg-[0-9]*.tbz2"; then
		binary=$((binary + 1))
	elif have "$IMGDB/$pkg-[0-9]*"; then
		built=$((built + 1))
	else
		problem "$name" "package=$pkg: no binary package in $PKGS, and not on the disc"
	fi
done < <(awk '
	function flush() { if (name != "" && name != "Store") printf "%s\037%s\037%s\037%s\n", name, pkg, before, shares }
	/^\[.*\]$/ { flush(); name = substr($0, 2, length($0) - 2); pkg = ""; before = ""; shares = ""; next }
	/^[ \t]*package[ \t]*=/ { sub(/^[ \t]*package[ \t]*=[ \t]*/, ""); sub(/[ \t]+$/, ""); pkg = $0 }
	/^[ \t]*before[ \t]*=/ { sub(/^[ \t]*before[ \t]*=[ \t]*/, ""); before = $0 }
	/^[ \t]*shares[ \t]*=/ { sub(/^[ \t]*shares[ \t]*=[ \t]*/, ""); sub(/[ \t]+$/, ""); shares = $0 }
	END { flush() }' "$CONF")

echo "store.conf: $n apps: $binary with a binary package, $built built in, $older for older releases only; $bad problems"
[ "$bad" -eq 0 ]
