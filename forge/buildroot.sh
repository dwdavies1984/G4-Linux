#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The Gentoo PowerPC build root, where every package of the distro is compiled
# for the G4. It is Gentoo's ppc stage3 running on the forge VM through
# qemu-user, with our Portage settings. Finished packages land in
# $WORK/binpkgs, which becomes the package server. Runs inside the forge VM:
#
#   bin/forge buildroot        create it, or refresh its settings
#   bin/forge br CMD...        run a command inside it (bin/forge br emerge -av fastfetch)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"


mount_all() {
  chroot_mount "$BR"
  bind_into "$BR" "$WORK/binpkgs"   /var/cache/binpkgs
  bind_into "$BR" "$WORK/distfiles" /var/cache/distfiles
  bind_into "$BR" "$ROOT/overlay"   /var/db/repos/g4linux
  distccd_up || true   # the cross-compiling helper, once bin/forge distcc has built it
}

# Send compile jobs to the cross-compiling helper (forge/distcc.sh). Portage
# calls the compiler by many names; the helper must always be asked for the
# G4 cross-compiler, never its own x86-64 gcc, so the plain names become
# wrappers that call the fully named one.
enable_distcc() {
  [ -x "$BR/usr/bin/distcc" ] && distccd_up || return 0
  log "Compile jobs go to the cross-compiling helper (distcc)"
  sudo tee -a "$BR/etc/portage/make.conf" >/dev/null <<'EOF'

# Added by forge/buildroot.sh: compile on the native cross-compiler over distcc.
FEATURES="${FEATURES} distcc"
EOF
  in_chroot "$BR" "
    set -e
    distcc-config --set-hosts 127.0.0.1/$(nproc)
    dir=/usr/lib/distcc/bin; [ -d \$dir ] || dir=/usr/lib/distcc
    for c in cc gcc c++ g++ \$(cd \$dir && ls | grep -E '^(gcc|g\\+\\+)-[0-9]+\$' || true); do
      case \$c in *++*) full=$TARGET-g++ ;; *) full=$TARGET-gcc ;; esac
      rm -f \$dir/\$c
      printf '#!/bin/sh\\nexec %s/%s \"\$@\"\\n' \$dir \$full > \$dir/\$c
      chmod 755 \$dir/\$c
    done"
}

# Fixes to the Gentoo tree itself, until Gentoo has them. Repeated after
# every sync (a sync puts the original files back).
fix_gentoo_tree() {
  local ec="$BR/var/db/repos/gentoo/eclass/rust-toolchain.eclass"
  # Rust has no 64-bit-time PowerPC target; ours is CHOST ...-gnut64, which
  # rust_abi passes through unchanged, so rust-bin can't find its files and
  # cargo asks for a target that doesn't exist. Rust's own powerpc target
  # calls glibc's 32-bit-time functions, which a 64-bit-time glibc keeps.
  if [ -f "$ec" ] && ! grep -q 'powerpc\*gnut64' "$ec"; then
    log "Fixing Gentoo's Rust target name for 64-bit-time PowerPC"
    sudo sed -i 's|^\(\t\tpowerpc\*gnu)  *echo powerpc-unknown-linux-gnu;;\)$|\t\tpowerpc*gnut64)   echo powerpc-unknown-linux-gnu;;\n\1|' "$ec"
    grep -q 'powerpc\*gnut64' "$ec" || { echo "could not fix $ec" >&2; return 1; }
  fi
}

if [ "${1:-}" = "--run" ]; then
  shift
  [ -x "$BR/bin/bash" ] || { echo "no build root yet: run bin/forge buildroot" >&2; exit 1; }
  # Whatever it builds, with our fixes as they are now.
  sudo rsync -r --delete "$ROOT/forge/portage/patches/" "$BR/etc/portage/patches/"
  mount_all
  in_chroot "$BR" "$@"
  exit
fi

if [ ! -x "$BR/bin/bash" ]; then
  fetch_stage3 ppc stage3-ppc-t64-openrc
  log "Unpacking the build root into $BR"
  sudo mkdir -p "$BR"
  sudo tar -xpf "$STAGE3" -C "$BR" --xattrs-include='*.*' --numeric-owner
fi

log "Installing our Portage settings"
sudo install -m 0644 "$ROOT/forge/portage/make.conf" "$BR/etc/portage/make.conf"
for d in "$ROOT"/forge/portage/package.*; do
  [ -d "$d" ] || continue
  sudo mkdir -p "$BR/etc/portage/$(basename "$d")"
  sudo install -m 0644 "$d"/* "$BR/etc/portage/$(basename "$d")/"
done
# Per-package build settings (package.env names them).
sudo rsync -r --delete "$ROOT/forge/portage/env/" "$BR/etc/portage/env/"
# Our fixes to Gentoo's packages, applied as each one is built.
sudo rsync -r --delete "$ROOT/forge/portage/patches/" "$BR/etc/portage/patches/"
sudo mkdir -p "$BR/etc/portage/repos.conf" "$BR/var/db/repos/g4linux"
sudo tee "$BR/etc/portage/repos.conf/g4linux.conf" >/dev/null <<'EOF'
# G4 Linux's own packages and profile (overlay/ in the source tree).
[g4linux]
location = /var/db/repos/g4linux
auto-sync = no
priority = 100
EOF
mount_all

enable_distcc

if [ ! -d "$BR/var/db/repos/gentoo/profiles" ]; then
  log "Fetching the Gentoo package tree (signed snapshot; runs emulated, takes a while)"
  in_chroot "$BR" emerge-webrsync
fi

fix_gentoo_tree

# G4 Linux's profile: Gentoo's 64-bit-time desktop profile plus our settings.
profile="g4linux:g4linux/powerbook-g4"
if [ "$(readlink "$BR/etc/portage/make.profile")" != "../../var/db/repos/g4linux/profiles/g4linux/powerbook-g4" ]; then
  log "Switching to the $profile profile"
  sudo ln -sfn ../../var/db/repos/g4linux/profiles/g4linux/powerbook-g4 "$BR/etc/portage/make.profile"
fi

log "Build root ready"
in_chroot "$BR" 'emerge --info | grep -E "^(Portage|CHOST|CFLAGS|MAKEOPTS|FEATURES)="; gcc --version | head -n 1'
