#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Assemble the G4 Linux system from the build root and compress it for the
# live CD. Runs inside the forge VM:
#
#   bin/forge image      -> $WORK/image-root (the system), $WORK/live/root.sfs
#
# The build root is a complete Gentoo system with every G4 Linux package
# installed, so the image starts as a copy of it. Then:
#   1. the tools only the build root needs are removed (emerge --depclean),
#   2. the machine's settings are applied (g4-setup, from g4linux/branding),
#   3. the kernel and its modules go in,
#   4. and the tree is squashed with xz and its PowerPC branch filter.
#
# Two editions: "personal" adds what is not G4 Linux's to publish (Apple's
# wallpapers, icons and fonts, Broadcom's Wi-Fi firmware: g4linux/personal,
# made from personal/); "public" is what a release carries, and is checked for
# it. The default is personal where personal/ exists:
#   bin/forge image [--public|--personal]
#
# G4_PARTIAL=1 makes a test image from whatever is built so far. G4_SKIP_OWN=1 skips
# rebuilding G4 Linux's own packages (after a run that stopped later did it).
# G4_SETS="g4linux/system g4linux/desktop" makes a smaller edition that
# fits a CD; the rest then comes from the iMac with g4-get. From macOS:
#   bin/forge run env G4_SETS="g4linux/system g4linux/desktop" forge/image.sh
# Read whole before it runs, so that editing it during a long build is safe.
{
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
IMG="$WORK/image-root"
KOUT="$ROOT/out/kernel/current"
KOUT_SMP="$ROOT/out/kernel/current-smp"   # the dual-processor Power Macs' kernel
OUT="$WORK/live"   # on the VM's own disk: the CD is made from here
SETS="${G4_SETS:-g4linux/system g4linux/desktop g4linux/apps g4linux/web}"   # (g4linux/media, VLC, went in G4 Linux 27: Videos)

EDITION="${G4_EDITION:-}"
for a in "$@"; do case "$a" in --public) EDITION=public ;; --personal) EDITION=personal ;; esac; done
[ -n "$EDITION" ] || { [ -d "$ROOT/personal" ] && EDITION=personal || EDITION=public; }
# G4 Linux's own sources as they are now, packed for Portage.
"$ROOT/forge/overlay.sh" >/dev/null
if [ "$EDITION" = personal ]; then
  [ -d "$ROOT/personal" ] || { echo "a personal edition needs the personal/ folder" >&2; exit 1; }
  # Built fresh from personal/ each time, and never kept as a ready-built package.
  # The build root accepts its licences too (Apple's, Broadcom's), for this.
  sudo mkdir -p "$BR/etc/portage/package.license"
  printf '%s\n' "g4linux/personal all-rights-reserved" "sys-firmware/b43-firmware Broadcom" |
    sudo tee "$BR/etc/portage/package.license/g4linux-personal" >/dev/null
  log "Personal edition: building g4linux/personal"
  in_chroot "$BR" "emerge --oneshot --usepkg=n --buildpkg=n --quiet-build=y --color=n g4linux/personal" \
    > "$ROOT/out/logs/personal.log" 2>&1 || { echo "g4linux/personal failed: see out/logs/personal.log" >&2; exit 1; }
  SETS="$SETS g4linux/personal"
fi
PERSONAL_LICENSES="g4linux/personal all-rights-reserved
sys-firmware/b43-firmware Broadcom"
log "Edition: $EDITION"

# G4 Linux's own programs and the kernel (a package, so Software Update can
# replace it), rebuilt from the sources and the kernel build as they are now:
# a newer source tarball under the same version would not make Portage do it.
own="sys-kernel/g4linux-kernel"
# Both kernels go in the image: the live CD starts the single-processor one, and the
# installer copies the one the Mac needs (g4-install, g4-kernel-flavour).
if [ -f "$KOUT_SMP/release" ]; then
  own="$own sys-kernel/g4linux-kernel-smp"
elif [ "${G4_PARTIAL:-0}" != 1 ]; then
  echo "no dual-processor kernel: run bin/forge kernel --flavour smp (or G4_PARTIAL=1 for a test image)" >&2; exit 1
fi
# The last three are lists of programs: rebuilt so that a change to a list is one to the image.
for p in g4linux/branding g4linux/shell g4linux/installer g4linux/splash g4linux/claude-g4 g4linux/browser \
         g4linux/desktop g4linux/apps g4linux/system; do
  installed_pvr "$BR" "$p" >/dev/null && own="$own $p"
done
# Gentoo packages we patch (forge/portage/patches): rebuilt when a patch is
# newer than the installed build, so a fix reaches the image without a hand rebuild.
sudo rsync -r --delete "$ROOT/forge/portage/patches/" "$BR/etc/portage/patches/"
# (Each installed package the folder applies to: with gtk+ 2 and 3 both installed, "gtk+"
# once meant the first of them, GTK 2, rebuilt with GTK 3's patches.)
for d in "$ROOT"/forge/portage/patches/*/*/; do
  cat="$(basename "$(dirname "$d")")"
  newest="$(find "$d" -type f -printf '%T@\n' | sort -n | tail -n 1)"
  [ -n "$newest" ] || continue
  for pf in $(patched_installed "$BR" "$cat" "$(basename "$d")"); do
    built="$(cat "$BR/var/db/pkg/$cat/$pf/BUILD_TIME" 2>/dev/null || echo 0)"
    if [ "${newest%.*}" -gt "$built" ]; then own="$own =$cat/$pf"; fi
  done
done
if [ "${G4_SKIP_OWN:-0}" = 1 ]; then
  # (G4_SKIP_OWN=1: they were rebuilt from these same sources by a run that stopped
  # later, so not again: an hour under emulation)
  log "Not rebuilding (G4_SKIP_OWN=1):$(printf ' %s' $own | sed 's|g4linux/||g; s|sys-kernel/||')"
else
log "Rebuilding from the current sources:$(printf ' %s' $own | sed 's|g4linux/||g; s|sys-kernel/||')"
in_chroot "$BR" "emerge --oneshot --usepkg=n --quiet-build=y --color=n $own" \
  > "$ROOT/out/logs/own-packages.log" 2>&1 || { echo "rebuilding them failed: see out/logs/own-packages.log" >&2; exit 1; }
fi

[ -f "$KOUT/release" ] || { echo "no kernel: run bin/forge kernel" >&2; exit 1; }
release="$(cat "$KOUT/release")"
release_smp=""
if [ -f "$KOUT_SMP/release" ]; then
  release_smp="$(cat "$KOUT_SMP/release")"
  # The two flavours of the same kernel: 7.3.9-g4linux-r1 and 7.3.9-g4linux-smp-r1.
  [ "${release_smp/-g4linux-smp/-g4linux}" = "$release" ] ||
    { echo "the kernels differ: $release and $release_smp (build both from the same kernel/)" >&2; exit 1; }
fi

world=""; missing=""
for p in $SETS; do
  if installed_pvr "$BR" "$p" >/dev/null; then world="$world $p"; else missing="$missing $p"; fi
done
if [ -n "$missing" ]; then
  [ "${G4_PARTIAL:-0}" = 1 ] ||
    { echo "not built yet:$missing (bin/forge build, or G4_PARTIAL=1 for a test image)" >&2; exit 1; }
  echo "   test image without:$missing"
fi
[ -n "$world" ] || { echo "nothing is built yet" >&2; exit 1; }

# Nothing may still be mounted in the image from an earlier, interrupted run.
chroot_umount "$IMG"

# ---- 1. Copy the build root ----
log "Copying the build root into $IMG"
sudo mkdir -p "$IMG"
# Bind mounts from the same disk look like ordinary directories to rsync, so
# every mount in the build root is excluded by name. (Also distcc's client state,
# /root/.distcc, which changes under any compile: a file vanishing mid-copy
# stopped an image.)
sudo rsync -aHAX --numeric-ids --one-file-system --delete --delete-excluded \
  --exclude='/proc/*' --exclude='/sys/*' --exclude='/dev/*' --exclude='/run/*' \
  --exclude='/tmp/*' --exclude='/var/tmp/*' \
  --exclude='/var/cache/binpkgs/*' --exclude='/var/cache/distfiles/*' \
  --exclude='/var/cache/edb/*' --exclude='/var/db/repos/g4linux/*' \
  --exclude='/var/log/portage/*' --exclude='/var/log/emerge.log' \
  --exclude='/var/log/emerge-fetch.log' --exclude='/var/log/distccd.log' \
  --exclude='/root/.bash_history' --exclude='/root/.cache' --exclude='/root/.lesshst' \
  --exclude='/root/.distcc' \
  --exclude='/etc/resolv.conf' --exclude='/usr/src/*' \
  "$BR/" "$IMG/"

# G4 Linux's own package repository, as plain files rather than a bind mount,
# and the sources of its local packages so they can be rebuilt on the machine.
# (Not the forge's scratch folders in it, overlay/.shchk and the like.)
sudo rsync -a --delete --delete-excluded --exclude='/.*' "$ROOT/overlay/" "$IMG/var/db/repos/g4linux/"
# (Never the personal extras' sources: they are Apple's and Broadcom's.)
for f in "$WORK"/distfiles/claude-g4-*.tar.gz "$WORK"/distfiles/g4-*.tar.gz; do
  case "$(basename "$f")" in g4-personal-*) continue ;; esac
  [ -f "$f" ] && sudo cp "$f" "$IMG/var/cache/distfiles/"
done

# ---- 2. Portage settings for the PowerBook itself ----
log "Writing the PowerBook's own Portage settings"
sudo tee "$IMG/etc/portage/make.conf" >/dev/null <<'EOF'
# Portage settings for this PowerBook G4. Every package is built for its CPU,
# a PowerPC 7447A (G4) with AltiVec, as G4 Linux's own packages were.
COMMON_FLAGS="-O2 -pipe -mcpu=7450 -maltivec -mabi=altivec"
CFLAGS="${COMMON_FLAGS}"
CXXFLAGS="${COMMON_FLAGS}"
FCFLAGS="${COMMON_FLAGS}"
FFLAGS="${COMMON_FLAGS}"
CPU_FLAGS_PPC="altivec"

# One core and 1.25 GB of memory: two compile jobs, one package at a time.
MAKEOPTS="-j2"
EMERGE_DEFAULT_OPTS="--jobs=1 --binpkg-respect-user-patches=n"
# (The second: G4 Linux's own signed packages, some built with its patches to
# Gentoo's, which Portage would otherwise skip as made with patches this Mac lacks.)

BINPKG_FORMAT="gpkg"
ACCEPT_LICENSE="-* @FREE @BINARY-REDISTRIBUTABLE"
LC_MESSAGES=C.UTF-8
EOF
# A personal edition's extras are not free software: this machine accepts their
# licences (before depclean, which would otherwise call them masked).
sudo mkdir -p "$IMG/etc/portage/package.license"
# The AirPort Extreme's firmware rides along in both editions, switched off until the
# Mac's owner says yes (g4linux/wifi-firmware).
echo "g4linux/wifi-firmware Broadcom" | sudo tee "$IMG/etc/portage/package.license/g4linux-wifi" >/dev/null
if [ "$EDITION" = personal ]; then
  echo "$PERSONAL_LICENSES" | sudo tee "$IMG/etc/portage/package.license/g4linux-personal" >/dev/null
else
  sudo rm -f "$IMG/etc/portage/package.license/g4linux-personal"
fi
# The kernels by name, since the sets don't ask for them (each Mac's world names its
# own flavour: g4-install removes the other's).
world="$world sys-kernel/g4linux-kernel${release_smp:+ sys-kernel/g4linux-kernel-smp}"
printf '%s\n' $world | sudo tee "$IMG/var/lib/portage/world" >/dev/null
sudo truncate -s 0 "$IMG/var/lib/portage/world_sets" 2>/dev/null || true

# ---- 3. Remove what only the build root needs ----
mkdir -p "$ROOT/out/logs"
chroot_mount "$IMG"
trap 'chroot_umount "$IMG"' EXIT
# Each package removed runs its caches again (the icon theme's, the .desktop files',
# MIME's, GSettings', the GIO and pixbuf modules'), under emulation, a minute or more
# each: 484 removals took hours, most of it caches rebuilt to be rebuilt again. During
# the removals they do nothing; after, the real ones run once.
CACHE_TOOLS="gtk-update-icon-cache gtk4-update-icon-cache update-desktop-database update-mime-database glib-compile-schemas gio-querymodules gdk-pixbuf-query-loaders"
caches_off() {
  for t in $CACHE_TOOLS; do
    [ -e "$IMG/usr/bin/$t" ] && [ ! -e "$IMG/usr/bin/.$t.real" ] || continue
    sudo mv "$IMG/usr/bin/$t" "$IMG/usr/bin/.$t.real"
    printf '#!/bin/sh\n# (image.sh: no caches while packages are removed; see caches_on)\nexit 0\n' | sudo tee "$IMG/usr/bin/$t" >/dev/null
    sudo chmod 755 "$IMG/usr/bin/$t"
  done
}
caches_on() {
  for t in $CACHE_TOOLS; do
    [ -e "$IMG/usr/bin/.$t.real" ] && sudo mv -f "$IMG/usr/bin/.$t.real" "$IMG/usr/bin/$t"
  done
  log "Bringing the caches up to date, once"
  in_chroot "$IMG" 'for d in /usr/share/icons/*/; do [ -f "$d/index.theme" ] && gtk-update-icon-cache -qf "$d"; done
    command -v update-desktop-database >/dev/null && update-desktop-database -q /usr/share/applications
    command -v update-mime-database >/dev/null && update-mime-database /usr/share/mime
    command -v glib-compile-schemas >/dev/null && glib-compile-schemas /usr/share/glib-2.0/schemas
    for m in /usr/lib*/gio/modules; do [ -d "$m" ] && gio-querymodules "$m"; done
    command -v gdk-pixbuf-query-loaders >/dev/null && gdk-pixbuf-query-loaders --update-cache
    true' > "$ROOT/out/logs/image-caches.log" 2>&1 || { echo "the caches failed: see out/logs/image-caches.log" >&2; exit 1; }
}
caches_off
# The depclean itself runs natively: Portage in the amd64 cross root (forge/distcc.sh's)
# works on the image as ROOT, with its settings (PORTAGE_CONFIGROOT) and its repositories.
# Emulated, each of ~480 removals took a minute (Portage and each package's pkg_prerm and
# pkg_postrm under qemu): 8 hours. Natively, minutes. Portage wants the packages' install-
# time dependencies (IDEPEND: eselect modules and the like) on the machine it runs on, so
# they're installed in the cross root first.
log "Removing build-only packages (emerge --depclean, natively in the cross root)"
XM="$XR/mnt/g4img"
chroot_mount "$XR"
sudo mkdir -p "$XM" "$IMG/var/db/repos/g4linux"
mountpoint -q "$XM" || sudo mount --bind "$IMG" "$XM"
mountpoint -q "$XM/var/db/repos/g4linux" || sudo mount --bind "$ROOT/overlay" "$XM/var/db/repos/g4linux"
idep="$(sudo sh -c "cat '$IMG'/var/db/pkg/*/*/IDEPEND 2>/dev/null" | tr ' ' '\n' | grep -E '^[a-z0-9-]+/' | sed 's/:.*//' | sort -u | tr '\n' ' ')"
[ -z "$idep" ] || in_chroot "$XR" "emerge --oneshot --noreplace --quiet --color=n $idep" > "$ROOT/out/logs/image-depclean-idepend.log" 2>&1 ||
  { sudo umount "$XM/var/db/repos/g4linux" "$XM"; echo "the cross root could not take the image's install-time dependencies: see out/logs/image-depclean-idepend.log" >&2; exit 1; }
XREPOS='[DEFAULT]
main-repo = gentoo
[gentoo]
location = /mnt/g4img/var/db/repos/gentoo
[g4linux]
location = /mnt/g4img/var/db/repos/g4linux'
rc=0
in_chroot "$XR" "export PORTAGE_REPOSITORIES='$XREPOS'; ROOT=/mnt/g4img PORTAGE_CONFIGROOT=/mnt/g4img emerge --depclean --with-bdeps=n --color=n" \
  > "$ROOT/out/logs/image-depclean.log" 2>&1 || rc=$?
sudo umount "$XM/var/db/repos/g4linux" "$XM"
[ "$rc" = 0 ] || { caches_on; echo "depclean failed: see out/logs/image-depclean.log" >&2; exit 1; }
# (The library search cache and environment, as the image's own tools write them: big-
# endian, which a native ldconfig wouldn't.)
in_chroot "$IMG" "env-update >/dev/null 2>&1; ldconfig" >/dev/null 2>&1 || true
# (The Applications folder, kept in step by a Portage hook after each removal (/etc/portage/
# bashrc: g4-applications-sync), which runs only on the machine itself, not for a ROOT: once.)
in_chroot "$IMG" "[ -x /usr/libexec/g4linux/g4-applications-sync ] && /usr/libexec/g4linux/g4-applications-sync" >/dev/null 2>&1 || true
grep -E '^Number removed' "$ROOT/out/logs/image-depclean.log" | sed 's/^/   /' || true
# This release's kernels only (both flavours). The build root keeps the kernels before
# it, side by side, for its own updates (each 20 MB on the disc: 2026.12.5 carried three).
for d in "$IMG"/var/db/pkg/sys-kernel/g4linux-kernel-*; do
  [ -d "$d" ] || continue
  grep -qE " /boot/vmlinux-($release${release_smp:+|$release_smp}) " "$d/CONTENTS" 2>/dev/null && continue
  in_chroot "$IMG" "emerge --unmerge --quiet --color=n =sys-kernel/${d##*/}" > /dev/null 2>&1 ||
    { echo "could not remove ${d##*/} from the image" >&2; exit 1; }
  echo "   removed ${d##*/} (not this release's kernel)"
done
caches_on
# Games and office programs are App Store downloads, never on the disc. The build
# root holds them (that is where the App Store's packages are made), so depclean
# must have taken them all: one left behind means a list above asks for it.
extra="$(cd "$IMG/var/db/pkg" && ls -d games-*/* app-office/* 2>/dev/null | tr '\n' ' ')" || true
[ -z "$extra" ] || { echo "games or office programs would be on the disc: $extra(App Store add-ons only)" >&2; exit 1; }
# A public image must hold nothing that is not G4 Linux's to give away.
if [ "$EDITION" = public ]; then
  left=""
  for p in g4linux/personal sys-firmware/b43-firmware; do
    installed_pvr "$IMG" "$p" >/dev/null && left="$left $p"
  done
  # (The Wi-Fi firmware rides along switched off, in /usr/share/g4linux/wifi-firmware:
  # only an active copy is refused. The Mac Look's fonts are fetched on the Mac.)
  # An image that was personal before keeps these folders, emptied, when its personal
  # packages go: an empty folder gives nothing away, so it goes too. Anything in one is
  # still refused below.
  for d in usr/share/fonts/apple-sf usr/share/icons/G4-Mac usr/share/g4linux/icons/mac usr/share/fonts/g4-mac-look; do
    # (an icon theme's icon-theme.cache is generated, owned by no package: it stays when
    # the icons go)
    if sudo test -d "$IMG/$d"; then sudo rm -f "$IMG/$d/icon-theme.cache"; sudo find "$IMG/$d" -depth -type d -empty -delete; fi
  done
  for d in usr/share/fonts/apple-sf usr/share/icons/G4-Mac usr/share/g4linux/icons/mac \
           usr/share/fonts/g4-mac-look var/lib/g4linux/mac-look.files; do
    sudo test -e "$IMG/$d" && left="$left /$d"
  done
  for f in "$IMG"/var/cache/distfiles/g4-personal-* "$IMG"/var/cache/distfiles/broadcom-wl-*; do
    [ -e "$f" ] && left="$left ${f#$IMG}"
  done
  # (An "if", not "&&": under set -e and pipefail a last name rightly absent
  # would otherwise end the script without a word.)
  # (Apple's wallpapers by their list, where there still is one; scripts/tests/check-image.sh
  # also refuses any wallpaper no package owns, which catches them without it.)
  : > "$ROOT/out/logs/public-check.txt"
  if [ -f "$ROOT/branding/art/wallpapers/mac-wallpapers.list" ]; then
    grep -v '^#' "$ROOT/branding/art/wallpapers/mac-wallpapers.list" | cut -d'|' -f1 | while read -r w; do
      if sudo test -e "$IMG/usr/share/g4linux/wallpapers/$w.jpg"; then echo "/usr/share/g4linux/wallpapers/$w.jpg"; fi
    done > "$ROOT/out/logs/public-check.txt"
  fi
  [ -s "$ROOT/out/logs/public-check.txt" ] && left="$left (Apple's wallpapers: out/logs/public-check.txt)"
  [ -z "$left" ] || { echo "the public image still holds:$left" >&2; exit 1; }
  log "Public edition: nothing personal in it"
fi
echo "$EDITION" | sudo tee "$IMG/etc/g4linux-edition" >/dev/null
# The compiler wrappers that sent jobs to the forge's helper.
sudo rm -rf "$IMG/usr/lib/distcc" "$IMG/etc/distcc"
# Documentation (Gentoo keeps it compressed, so it costs its full size on the
# disc) and translations other than English. G4 Linux's own documents stay.
log "Removing documentation and translations other than English"
sudo find "$IMG/usr/share/doc" -mindepth 1 -maxdepth 1 ! -name 'claude-g4-*' -exec rm -rf {} +
sudo rm -rf "$IMG"/usr/share/info/* "$IMG"/usr/share/gtk-doc/*
sudo find "$IMG/usr/share/locale" -mindepth 1 -maxdepth 1 -type d ! -name en ! -name 'en_*' -exec rm -rf {} +

# What nobody using the Mac misses, so that the disc is a CD again (docs/park/disc-size.md).
log "Leaving out what nobody using the Mac needs"
# The cursors the desktop uses (macOS); apple-cursor installs their white twin too.
sudo rm -rf "$IMG/usr/share/icons/macOS-White"
# Static libraries and libtool's archives: nothing on the Mac links against them. (Not
# the compiler's own, nor glibc's *_nonshared.a, which every link needs.)
sudo find "$IMG/usr/lib" -xdev \( -name '*.a' -o -name '*.la' \) -type f \
  ! -path '*/usr/lib/gcc/*' ! -name '*_nonshared.a' -delete
# The English thesaurus (LibreOffice's: nothing on the disc reads it).
sudo rm -rf "$IMG/usr/share/mythes"
# URW's fonts: Books' three reading faces (P052, C059 and Nimbus Roman), as OpenType.
# The 35 base fonts came four times over (OpenType, TrueType, Type 1 and metrics).
if sudo test -d "$IMG/usr/share/fonts/urw-fonts"; then
  sudo find "$IMG/usr/share/fonts/urw-fonts" -type f ! \( -name 'P052-*.otf' -o -name 'C059-*.otf' \
    -o -name 'NimbusRoman-*.otf' \) -delete
  in_chroot "$IMG" "cd /usr/share/fonts/urw-fonts && mkfontscale && mkfontdir && fc-cache -f ." > /dev/null 2>&1 || true
fi
# Printing's tools for those who make printers and drivers, not those who print (4.6 MB of the
# disc's 7.4 MB for printing): CUPS's test documents for ipptool (an IPP Everywhere printer's
# self-test) and its pretend printer, its manual as web pages (the web pages themselves stay,
# at localhost:631), the PPD compiler's tools, QPDF's command-line programs (pdftopdf uses its
# library), and the banner pages in languages other than English.
sudo rm -rf "$IMG/usr/share/cups/ipptool" "$IMG/usr/share/cups/html/help" "$IMG/usr/libexec/cups/command"
sudo rm -f "$IMG"/usr/bin/{ippeveprinter,ppdc,ppdhtml,ppdi,ppdmerge,ppdpo,fix-qdf,zlib-flate,qpdf}
sudo find "$IMG/usr/share/cups/data" -name 'form_*.pdf' ! -name form_english.pdf -delete 2>/dev/null || true

# The AirPort Extreme's firmware active from the start, as on the personal edition
# (Gentoo's b43-firmware puts it in /lib/firmware/b43): the same Broadcom files the
# disc carries in /usr/share/g4linux/wifi-firmware, readable by all. Switched off
# until the installer copied it in, Wi-Fi never came up on the public discs.
if sudo test -d "$IMG/usr/share/g4linux/wifi-firmware/b43"; then
  sudo mkdir -p "$IMG/lib/firmware"
  sudo rm -rf "$IMG/lib/firmware/b43"
  sudo cp -a "$IMG/usr/share/g4linux/wifi-firmware/b43" "$IMG/lib/firmware/b43"
  sudo chmod -R u=rwX,go=rX "$IMG/lib/firmware/b43" "$IMG/usr/share/g4linux/wifi-firmware"
  sudo mkdir -p "$IMG/var/lib/g4linux" && sudo touch "$IMG/var/lib/g4linux/wifi-firmware-yes"
fi

# ---- 4. Kernel and modules ----
# The kernel package (sys-kernel/g4linux-kernel) put them in place; make sure.
log "Checking kernel $release${release_smp:+ and $release_smp}"
moddir="$IMG/lib/modules"; [ -L "$IMG/lib" ] && moddir="$IMG/usr/lib/modules"
for r in $release $release_smp; do
  sudo test -s "$IMG/boot/vmlinux-$r" && sudo test -d "$moddir/$r" ||
    { echo "the image has no kernel $r: see out/logs/own-packages.log" >&2; exit 1; }
  sudo rm -f "$moddir/$r/build" "$moddir/$r/source"
done
# (and no other kernel's modules, owned by no package any more)
for d in "$moddir"/*; do
  case "${d##*/}" in "$release"|"${release_smp:-$release}") ;; *) sudo rm -rf "$d" ;; esac
done

# ---- 5. The machine's settings ----
log "Applying G4 Linux's settings (g4-setup)"
if [ -x "$IMG/usr/libexec/g4linux/g4-setup" ]; then
  in_chroot "$IMG" "/usr/libexec/g4linux/g4-setup --image"
else
  echo "   (g4linux/branding has no g4-setup yet: skipped)"
fi
chroot_umount "$IMG"; trap - EXIT
# Static nodes for the first moments of boot, before devtmpfs is mounted.
[ -e "$IMG/dev/console" ] || sudo mknod -m 600 "$IMG/dev/console" c 5 1
[ -e "$IMG/dev/null" ]    || sudo mknod -m 666 "$IMG/dev/null" c 1 3
# Where this release's ready-built packages are: g4 and the App Store use them from the
# first start, before Software Update has run (which rewrites this for newer releases).
ver=$(. "$IMG/etc/os-release"; echo "$VERSION_ID")
sudo mkdir -p "$IMG/etc/portage/binrepos.conf"
sudo tee "$IMG/etc/portage/binrepos.conf/g4linux.conf" >/dev/null <<EOF
# G4 Linux $ver's ready-built packages (Software Update rewrites this for newer releases).
[g4linux]
priority = 10
sync-uri = https://github.com/dwdavies1984/G4-Linux/releases/download/packages-$ver
verify-signature = true
EOF
# Never ship the forge's address book or machine identity.
sudo rm -f "$IMG/etc/resolv.conf" "$IMG/etc/machine-id" "$IMG/var/lib/dbus/machine-id"
# Source tarballs: our own packages' (built for the image after the copy) land here.
# Already compressed, they cost the disc every byte (51 MB on 2026.12.5's).
sudo find "$IMG/var/cache/distfiles" -mindepth 1 -delete
sudo find "$IMG/tmp" "$IMG/var/tmp" -mindepth 1 -delete

# ---- 6. Squash ----
log "Squashing the system (xz with the PowerPC filter)"
mkdir -p "$OUT"
sudo du -sh --apparent-size "$IMG" | awk '{print "   system: " $1}'
sudo mksquashfs "$IMG" "$OUT/root.sfs.part" -noappend -no-progress -quiet \
  -comp xz -Xbcj powerpc -b 1M -processors "$(nproc)"
sudo chown "$(id -u):$(id -g)" "$OUT/root.sfs.part"
mv "$OUT/root.sfs.part" "$OUT/root.sfs"
printf '%s\n' "$release" > "$OUT/release"
log "$OUT/root.sfs: $(du -h "$OUT/root.sfs" | cut -f1)"
exit
}
