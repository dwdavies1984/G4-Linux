#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Ask Portage what it would build in the PowerPC build root, without building
# anything. Portage runs natively in the cross-compiling helper (fast) and
# reads the build root's installed packages, with the settings from this
# source tree. Runs inside the forge VM:
#
#   bin/forge plan g4linux/apps          what installing g4linux/apps needs
#   bin/forge plan -uDN @world            any emerge options and targets
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
[ -x "$XR/usr/bin/emerge" ] || { echo "no helper yet: run bin/forge distcc" >&2; exit 1; }

# The settings the build root would have: its own /etc/portage with this
# tree's files laid over it.
cfg="$XR/tmp/g4-plan"
sudo rm -rf "$cfg"; sudo mkdir -p "$cfg/etc"
sudo cp -a "$BR/etc/portage" "$cfg/etc/portage"
sudo install -m 0644 "$ROOT/forge/portage/make.conf" "$cfg/etc/portage/make.conf"
for d in "$ROOT"/forge/portage/package.*; do
  [ -d "$d" ] || continue
  sudo mkdir -p "$cfg/etc/portage/$(basename "$d")"
  sudo install -m 0644 "$d"/* "$cfg/etc/portage/$(basename "$d")/"
done
sudo mkdir -p "$cfg/etc/portage/repos.conf"
printf '[g4linux]\nlocation = /var/db/repos/g4linux\nauto-sync = no\npriority = 100\n' |
  sudo tee "$cfg/etc/portage/repos.conf/g4linux.conf" >/dev/null
sudo ln -sfn /var/db/repos/g4linux/profiles/g4linux/powerbook-g4 "$cfg/etc/portage/make.profile"

chroot_mount "$XR"
bind_into "$XR" "$ROOT/overlay" /var/db/repos/g4linux
bind_into "$XR" "$BR" /mnt/ppc
# In a private mount namespace, the build root's settings and installed
# packages stand in for the helper's own, so Portage plans exactly as it
# would inside the build root, at native speed. Nothing is written.
sudo unshare --mount --propagation private chroot "$XR" /usr/bin/env -i HOME=/root TERM="${TERM:-dumb}" \
  PATH=/usr/sbin:/usr/bin:/sbin:/bin /bin/bash -c '
    mount --bind /tmp/g4-plan/etc/portage /etc/portage
    mount --bind /mnt/ppc/var/db/pkg /var/db/pkg
    mount --bind /mnt/ppc/var/lib/portage /var/lib/portage
    exec emerge --pretend --verbose --color=n --with-bdeps=y "$@"' plan "$@"
