# SPDX-License-Identifier: GPL-2.0-or-later
# Shared helpers for the scripts that run inside the forge VM.
# Source this file; don't run it.

WORK="${G4_WORK:-$HOME/work}"
DL="$WORK/downloads"
GENTOO_MIRROR="https://distfiles.gentoo.org/releases"
# QEMU emulates a G3 by default; our packages use the G4's AltiVec unit, so
# the emulator must be a G4 (the PowerBook's 7447A) or they die with SIGILL.
export QEMU_CPU=7447a
# Gentoo Linux Release Engineering (Automated Weekly Release Key)
RELENG_FPR="13EBBDBEDE7A12775DFDB1BABB572E0E2D182910"

log() { printf '\n==> %s\n' "$*"; }

# verify_releng FILE: FILE.asc must be a good signature by Gentoo's release key.
verify_releng() {
  export GNUPGHOME="$WORK/gnupg"; mkdir -p -m 700 "$GNUPGHOME"
  gpg --list-keys "$RELENG_FPR" >/dev/null 2>&1 || \
    gpg -q --auto-key-locate=clear,nodefault,wkd --locate-keys releng@gentoo.org >/dev/null
  # VALIDSIG names the signing subkey first and the primary key last: pin the primary.
  if gpg --status-fd 1 --verify "$1.asc" "$1" 2>/dev/null |
     awk -v fpr="$RELENG_FPR" '$2 == "VALIDSIG" && $NF == fpr { ok = 1 } END { exit !ok }'; then
    echo "   signature: good (Gentoo release engineering key $RELENG_FPR)"
  else
    echo "   signature check FAILED for $1" >&2; return 1
  fi
}

# fetch_stage3 ARCH FLAVOUR: download the newest Gentoo stage3 of that flavour
# (e.g. ppc stage3-ppc-t64-openrc) unless it is already here, verify it, and
# set STAGE3 to its path.
fetch_stage3() {
  local arch="$1" flavour="$2" base rel
  base="$GENTOO_MIRROR/$arch/autobuilds"
  mkdir -p "$DL"
  rel="$(curl -fsSL "$base/latest-$flavour.txt" | awk '/\.tar\.xz /{print $1; exit}')"
  [ -n "$rel" ] || { echo "could not find the latest $flavour" >&2; return 1; }
  STAGE3="$DL/$(basename "$rel")"
  log "Stage3: $(basename "$rel")"
  if [ ! -s "$STAGE3" ]; then
    curl -fL --retry 3 -sS -o "$STAGE3.part" "$base/$rel"
    mv "$STAGE3.part" "$STAGE3"
  fi
  curl -fsSL -o "$STAGE3.asc" "$base/$rel.asc"
  verify_releng "$STAGE3"
}

# chroot_mount DIR: the kernel filesystems a Gentoo chroot needs. Safe to repeat.
chroot_mount() {
  local d="$1" m
  mountpoint -q "$d/proc" || sudo mount -t proc proc "$d/proc"
  for m in sys dev; do
    mountpoint -q "$d/$m" || { sudo mount --rbind "/$m" "$d/$m"; sudo mount --make-rslave "$d/$m"; }
  done
  sudo cp -L /etc/resolv.conf "$d/etc/resolv.conf"
}

# bind_into DIR SRC DEST: bind-mount host directory SRC at DIR/DEST. Safe to repeat.
bind_into() {
  local d="$1" src="$2" dest="$1$3"
  mkdir -p "$src"; sudo mkdir -p "$dest"
  mountpoint -q "$dest" || sudo mount --bind "$src" "$dest"
}

# chroot_umount DIR: undo chroot_mount and bind_into (everything under DIR).
chroot_umount() {
  local d="$1"
  findmnt -rn -o TARGET | awk -v d="$d/" 'index($0, d) == 1' | sort -r |
    while read -r m; do sudo umount -l "$m"; done
}

# in_chroot DIR CMD...: run CMD inside the chroot with a clean login environment.
in_chroot() {
  local d="$1"; shift
  sudo chroot "$d" /usr/bin/env -i HOME=/root QEMU_CPU="$QEMU_CPU" TERM="${TERM:-xterm}" \
    PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
    /bin/bash -lc "$*"
}

# Where the two Gentoo roots live, and the target they build for.
BR="$WORK/buildroot-ppc"
XR="$WORK/crossroot-amd64"
TARGET="powerpc-unknown-linux-gnut64"
DISTCC_PORT=3632

# patched_installed ROOT CATEGORY FOLDER: each installed package (its PF) that a folder of
# forge/portage/patches applies to, as Portage's eapply_user picks it: the folder is named
# PN, PN-PV or PN-PV-PR, each optionally with :SLOT (x11-libs/gtk+:3 is GTK 3's, not GTK 2's).
patched_installed() {
  local v pf p pn slot
  for v in "$1/var/db/pkg/$2"/*/; do
    [ -d "$v" ] || continue
    pf=$(basename "$v"); p=${pf%-r[0-9]*}
    pn=$(printf '%s\n' "$p" | sed -E 's/-[0-9][^-]*$//')
    slot=$(cut -d/ -f1 "$v/SLOT" 2>/dev/null)
    case "$3" in "$pf"|"$p"|"$pn"|"$pf:$slot"|"$p:$slot"|"$pn:$slot") echo "$pf" ;; esac
  done
}

# installed_pvr ROOT CATEGORY/NAME: version-revision of an installed package.
installed_pvr() {
  local d
  d="$(ls -d "$1/var/db/pkg/$2"-[0-9]* 2>/dev/null | head -n 1)"
  [ -n "$d" ] || return 1
  basename "$d" | sed "s|^${2#*/}-||"
}

# distccd_up: start the cross-compiling helper's distccd if it exists and is
# not already listening. Returns 1 if there is no helper yet.
distccd_up() {
  # (The compiler's link is absolute, so test it from inside the helper.)
  [ -x "$XR/usr/bin/distccd" ] && sudo chroot "$XR" test -x "/usr/bin/$TARGET-gcc" || return 1
  ss -ltn | grep -q "127.0.0.1:$DISTCC_PORT " && return 0
  chroot_mount "$XR"
  # distccd drops to its own user before it opens the log.
  sudo chroot "$XR" /bin/sh -c 'touch /var/log/distccd.log && chown distcc:distcc /var/log/distccd.log'
  sudo chroot "$XR" /usr/bin/distccd --daemon --user distcc \
    --allow 127.0.0.1 --listen 127.0.0.1 --port "$DISTCC_PORT" \
    --jobs "$(nproc)" --nice 5 --log-file /var/log/distccd.log --log-level notice
  sleep 1
  ss -ltn | grep -q "127.0.0.1:$DISTCC_PORT "
}
