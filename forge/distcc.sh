#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The cross-compiling helper. Compiling under qemu-user is slow, so the build
# root hands its compile jobs over distcc to a native x86-64 cross-compiler of
# the very same GCC, binutils and glibc versions, which Gentoo's crossdev
# builds in a small amd64 Gentoo root. Configure scripts and linking still
# run emulated in the build root. Runs inside the forge VM:
#
#   bin/forge distcc     build the helper (first time, ~40 min) and start it
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"

[ -d "$BR/var/db/repos/gentoo/profiles" ] || { echo "no build root yet: run bin/forge buildroot" >&2; exit 1; }

if [ ! -x "$XR/bin/bash" ]; then
  fetch_stage3 amd64 stage3-amd64-openrc
  log "Unpacking the helper root into $XR"
  sudo mkdir -p "$XR"
  sudo tar -xpf "$STAGE3" -C "$XR" --xattrs-include='*.*' --numeric-owner
fi

log "Configuring the helper root"
sudo tee "$XR/etc/portage/make.conf" >/dev/null <<EOF
# The forge's amd64 helper: it only builds the cross-compiler and runs distccd.
COMMON_FLAGS="-O2 -pipe"
CFLAGS="\${COMMON_FLAGS}"
CXXFLAGS="\${COMMON_FLAGS}"
MAKEOPTS="-j$(nproc) -l$(nproc)"
FEATURES="-pid-sandbox -network-sandbox -ipc-sandbox -mount-sandbox"
DISTDIR="/var/cache/distfiles"
ACCEPT_LICENSE="-* @FREE @BINARY-REDISTRIBUTABLE"
LC_MESSAGES=C.UTF-8
EOF
# crossdev writes its cross-* packages into a local repository.
sudo mkdir -p "$XR/var/db/repos/crossdev/profiles" "$XR/var/db/repos/crossdev/metadata" "$XR/etc/portage/repos.conf"
echo crossdev | sudo tee "$XR/var/db/repos/crossdev/profiles/repo_name" >/dev/null
printf 'masters = gentoo\nthin-manifests = true\n' | sudo tee "$XR/var/db/repos/crossdev/metadata/layout.conf" >/dev/null
sudo tee "$XR/etc/portage/repos.conf/crossdev.conf" >/dev/null <<'EOF'
[crossdev]
location = /var/db/repos/crossdev
priority = 10
masters = gentoo
auto-sync = no
EOF

chroot_mount "$XR"
bind_into "$XR" "$WORK/distfiles" /var/cache/distfiles
# The same package tree as the build root, so the same versions exist.
bind_into "$XR" "$BR/var/db/repos/gentoo" /var/db/repos/gentoo
in_chroot "$XR" 'chown -R portage:portage /var/db/repos/crossdev'

log "Installing crossdev and distcc"
in_chroot "$XR" 'emerge --noreplace --quiet-build sys-devel/crossdev sys-devel/distcc'

gcc_v="$(installed_pvr "$BR" sys-devel/gcc)"
bu_v="$(installed_pvr "$BR" sys-devel/binutils)"
libc_v="$(installed_pvr "$BR" sys-libs/glibc)"
kh_v="$(installed_pvr "$BR" sys-kernel/linux-headers)"
have="$(installed_pvr "$XR" "cross-$TARGET/gcc" || true)"
if [ "$have" != "$gcc_v" ]; then
  log "Building the $TARGET cross-compiler: gcc $gcc_v, binutils $bu_v, glibc $libc_v, headers $kh_v"
  in_chroot "$XR" "crossdev --target $TARGET --gcc $gcc_v --binutils $bu_v --libc $libc_v --kernel $kh_v"
fi

log "Allowing distccd to run the cross-compiler"
in_chroot "$XR" "
  set -e
  # distccd runs only compilers named in its masquerade directory.
  for dir in /usr/lib/distcc /usr/lib/distcc/bin; do
    [ -d \$dir ] || continue
    for f in /usr/bin/$TARGET-gcc* /usr/bin/$TARGET-g++*; do
      [ -x \"\$f\" ] && ln -sfn /usr/bin/distcc \"\$dir/\$(basename \"\$f\")\"
    done
    echo \"   \$dir: \$(ls \$dir | grep '^$TARGET' | tr '\n' ' ')\"
  done"

log "Starting distccd on 127.0.0.1:$DISTCC_PORT"
if distccd_up; then
  echo "   helper ready: $(in_chroot "$XR" "$TARGET-gcc --version | head -n 1")"
else
  echo "   distccd did not start; see $XR/var/log/distccd.log" >&2; exit 1
fi
