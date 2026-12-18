#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Archive Utility's classic Mac formats (apps/archive/macarc.c, macdecomp.c): StuffIt
# 1.5-4 and 5 with every method it reads, Compact Pro (RLE and LZH), BinHex,
# MacBinary, AppleSingle and HFS disk images (raw, DiskCopy 4.2, partitioned).
# Every test file is made here, from scratch (archive-mac/macfiles.py); none is
# downloaded. Runs in the forge VM:
#
#   bin/forge run bash scripts/tests/archive-mac.sh [ROUNDS]
#
#   1. make the files (the disk images in the PowerPC build root, with hfsutils)
#   2. unar, if installed, reads each the same: the files are right
#   3. macarc-cli (AddressSanitizer, UBSan) reads each, strictly: ours is right
#   4. damaged copies, ROUNDS of each (default 40): no sanitizer report, no hang
#   5. the same check built for the G4 (big-endian) in the build root
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
ROUNDS="${1:-40}"
SRC="${MACARC_SRC:-$ROOT/apps/archive}"       # MACARC_SRC: another copy of apps/archive
STAGE="$ROOT/overlay/.shchk/archive-mac"       # seen by the build root too
BRSTAGE=/var/db/repos/g4linux/.shchk/archive-mac
fails=0

rm -rf "$STAGE"
mkdir -p "$STAGE"
cp "$SRC"/macarc.[ch] "$SRC"/macdecomp.[ch] \
   "$ROOT"/scripts/tests/archive-mac/macarc-cli.c "$ROOT"/scripts/tests/archive-mac/macfiles.py \
   "$ROOT"/scripts/tests/archive-mac/fuzz.py "$STAGE"/
cd "$STAGE"
export MACDECOMP_C="$STAGE/macdecomp.c"

echo "== 1. Making the test files"
python3 macfiles.py make files || exit 1
cat > disks.sh <<EOF
#!/bin/bash
export QEMU_CPU=7447a
cd $BRSTAGE && MACDECOMP_C=$BRSTAGE/macdecomp.c python3 macfiles.py disks files
EOF
chmod +x disks.sh
if [ -x "$ROOT/forge/buildroot.sh" ] && "$ROOT/forge/buildroot.sh" --run "$BRSTAGE/disks.sh" >/dev/null 2>&1; then
	sudo -n chown -R "$(id -u)" files 2>/dev/null
	echo "   with HFS disk images (hfsutils in the build root)"
else
	echo "   (no build root: no HFS disk images)"
fi
cases=$(ls files | grep -v manifest.json)
echo "   $(echo "$cases" | wc -l) cases"

echo "== 2. unar, as a reference (where it reads the format)"
if command -v unar >/dev/null; then
	for c in $cases; do
		case $c in volume.*|*.sea.bin) continue ;; esac  # HFS: unar can't; .sea: unar keeps the app
		rm -rf u; mkdir u
		unar -q -o u -D -k hidden -f "files/$c" >/dev/null 2>&1
		r=$(python3 macfiles.py check files "$c" u --unar)
		[ "$r" = ok ] || { echo "   FAIL unar $c: $r"; fails=$((fails + 1)); }
	done
	echo "   done"
else
	echo "   (unar isn't installed: skipped)"
fi

echo "== 3. macarc-cli, strictly (AddressSanitizer and UBSan)"
gcc -std=gnu11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
    -o macarc-cli macarc-cli.c macarc.c macdecomp.c $(pkg-config --cflags --libs glib-2.0) || exit 1
pass=0
for c in $cases; do
	rm -rf o; mkdir o
	out=$(./macarc-cli "files/$c" o 2>&1)
	r=$(python3 macfiles.py check files "$c" o)
	if [ "$r" = ok ] && ! grep -q -e Sanitizer -e 'runtime error' <<<"$out"; then
		pass=$((pass + 1))
	else
		echo "   FAIL $c: $r ($(head -c 300 <<<"$out"))"
		fails=$((fails + 1))
	fi
done
echo "   $pass of $(echo "$cases" | wc -l)"

echo "== 4. Damaged copies ($ROUNDS of each)"
python3 fuzz.py ./macarc-cli files "$ROUNDS" | tail -1 | sed 's/^/   /'
[ "${PIPESTATUS[0]}" = 0 ] || fails=$((fails + 1))

echo "== 5. Built for the G4, big-endian (build root)"
cat > ppc.sh <<EOF
#!/bin/bash
export QEMU_CPU=7447a
cd $BRSTAGE || exit 1
gcc -std=gnu11 -O2 -mcpu=7450 -maltivec -Wall -Wextra -Werror -o macarc-cli-ppc macarc-cli.c macarc.c macdecomp.c \$(pkg-config --cflags --libs glib-2.0) || exit 1
pass=0; total=0
for f in files/*; do
	c=\$(basename "\$f"); [ "\$c" = manifest.json ] && continue
	rm -rf p; mkdir p
	./macarc-cli-ppc "\$f" p >/dev/null 2>&1
	r=\$(python3 macfiles.py check files "\$c" p)
	total=\$((total + 1)); [ "\$r" = ok ] && pass=\$((pass + 1)) || echo "   FAIL \$c: \$r"
done
echo "   \$pass of \$total"
[ \$pass = \$total ]
EOF
chmod +x ppc.sh
if [ -x "$ROOT/forge/buildroot.sh" ]; then
	"$ROOT/forge/buildroot.sh" --run "$BRSTAGE/ppc.sh" 2>&1 | grep '^   ' || true
	[ "${PIPESTATUS[0]}" = 0 ] || fails=$((fails + 1))
else
	echo "   (no build root: skipped)"
fi

echo "== $([ $fails = 0 ] && echo PASS || echo "FAIL ($fails)")"
[ $fails = 0 ]
