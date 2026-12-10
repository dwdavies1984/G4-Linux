#!/bin/bash
# velocity-get, end to end. In a throwaway copy of the image (an overlay on
# $WORK/image-root, best made as the CD edition) and with the forge's packages
# served the way bin/forge serve does, velocity-get finds and installs the
# sets the image lacks. Run as root in the VM:
#
#   bin/forge run sudo scripts/tests/velocity-get-e2e.sh "$PWD"            check only (--pretend)
#   bin/forge run sudo scripts/tests/velocity-get-e2e.sh "$PWD" --install  install too (emulated: slow)
set -uo pipefail
ROOT="$1"; mode="${2:-}"
. "$ROOT/forge/lib.sh"
IMG="$WORK/image-root"
[ -x "$IMG/usr/bin/velocity-get" ] || { echo "no velocity-get in $IMG: make the image first" >&2; exit 2; }

T=$(mktemp -d /var/tmp/vget-e2e.XXXX)
mkdir -p "$T/upper" "$T/work" "$T/root" "$T/srv"
cleanup() {
  [ -n "${spid:-}" ] && kill "$spid" 2>/dev/null
  chroot_umount "$T/root"; umount -l "$T/root" 2>/dev/null
  rm -rf "$T"
}
trap cleanup EXIT

# What bin/forge serve shares: the packages and the marker file.
for f in "$WORK/binpkgs"/*; do ln -s "$f" "$T/srv/"; done
printf 'velocity package server\n' > "$T/srv/velocity-server"
python3 -m http.server 8080 --bind 127.0.0.1 --directory "$T/srv" >/dev/null 2>&1 & spid=$!
sleep 1

mount -t overlay overlay -o "lowerdir=$IMG,upperdir=$T/upper,workdir=$T/work" "$T/root" || exit 1
chroot_mount "$T/root"
echo "== sets in the image: $(ls "$T/root/var/db/pkg/velocity/" | tr '\n' ' ')"

echo "== velocity-get --pretend"
in_chroot "$T/root" "velocity-get --from 127.0.0.1 --pretend" 2>&1 | tee "$T/pretend.log" |
  grep -E "missing|have|Using|^\[binary|Total:|^!!!|emerge:|masked|conflict" | cut -c1-140
grep -qE "^Total: [0-9]+ package" "$T/pretend.log" || { echo "FAIL: nothing resolved"; exit 1; }
grep -q "^\[ebuild" "$T/pretend.log" && { echo "FAIL: something would be compiled"; exit 1; }

echo "== velocity-get --update --pretend (expect nothing, or only what changed on the iMac)"
in_chroot "$T/root" "velocity-get --from 127.0.0.1 --update --pretend" 2>&1 |
  grep -E "^\[binary|^\[ebuild|Total:|^!!!" | cut -c1-140

if [ "$mode" = --install ]; then
  echo "== velocity-get (installing: emulated, so this takes a while)"
  start=$(date +%s)
  in_chroot "$T/root" "velocity-get --from 127.0.0.1" > "$ROOT/out/logs/velocity-get-e2e.log" 2>&1
  rc=$?
  echo "   exit $rc after $(( ($(date +%s) - start) / 60 )) min (log: out/logs/velocity-get-e2e.log)"
  for p in vlc velocity-browser audacious mupdf weechat qjs netsurf-gtk3 chocolate-doom; do
    if [ -e "$T/root/usr/bin/$p" ]; then echo "   ok      /usr/bin/$p"; else echo "   MISSING /usr/bin/$p"; fi
  done
  echo "   the sets: $(ls "$T/root/var/db/pkg/velocity/" | tr '\n' ' ')"
  echo "   added to the system: $(du -sh "$T/upper" | cut -f1)"
  [ $rc -eq 0 ] || exit 1
fi
echo "PASS"
