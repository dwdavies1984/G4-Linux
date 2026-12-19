#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Package G4 Linux's own sources for its overlay (overlay/). Each local
# package's ebuild names a tarball; this makes those tarballs from the source
# tree, puts them where Portage keeps downloads, and writes the Manifests.
# Runs inside the forge VM: bin/forge overlay
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/forge/lib.sh"
mkdir -p "$WORK/distfiles"

# pack CATEGORY/PACKAGE TARBALL-PATTERN SOURCE-PARENT SOURCE-DIR [MORE-DIRS...]
# The tarball pattern may use @PV@, the version from the newest ebuild (without its revision). More folders
# under the same parent go in the tarball too (code shared by two packages: Calendar
# and Contacts each carry apps/dav).
pack() {
  local pkg="$1" pattern="$2" parent="$3" dir="$4" ebuild pv name out
  shift 4
  ebuild="$(ls "$ROOT/overlay/$pkg"/*.ebuild | sort -V | tail -n 1)"
  pv="$(basename "$ebuild" .ebuild)"; pv="${pv#"${pkg#*/}"-}"
  pv="${pv%-r[0-9]*}"   # (the version, not the revision: the ebuilds name g4-${P}.tar.gz)
  name="${pattern//@PV@/$pv}"
  out="$WORK/distfiles/$name"
  # Reproducible: the same sources always give the same tarball and Manifest.
  tar -C "$parent" --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
      --exclude='*.o' --exclude='*.ppm' --exclude='__pycache__' \
      --exclude="$dir/claude-g4" --exclude="$dir/g4-splash" --exclude="$dir/test-render" \
      --exclude="$dir/g4-browser" --exclude="$dir/tools" \
      --exclude="$dir/compile-blocklists" --exclude="$dir/filters" --exclude="$dir/filters.tmp" \
      -cf - "$dir" "$@" | gzip -9n > "$out.part"
  mv "$out.part" "$out"
  python3 - "$out" "$ROOT/overlay/$pkg/Manifest" <<'PY'
import hashlib, os, sys
path, manifest = sys.argv[1:]
data = open(path, "rb").read()
name = os.path.basename(path)
line = "DIST {} {} BLAKE2B {} SHA512 {}\n".format(
    name, len(data), hashlib.blake2b(data).hexdigest(), hashlib.sha512(data).hexdigest())
# Other files' entries stay (an older version's tarball may still be needed).
keep = []
if os.path.exists(manifest):
    keep = [l for l in open(manifest) if l.split()[:2] != ["DIST", name]]
open(manifest, "w").write("".join(keep) + line)
PY
  log "Packed $name ($(du -h "$out" | cut -f1))"
}

# remote CATEGORY/PACKAGE URL [NAME]: a download (saved as NAME, if given),
# checked into the Manifest once.
remote() {
  local pkg="$1" url="$2" name="${3:-${2##*/}}" out
  out="$WORK/distfiles/$name"
  [ -s "$out" ] || { log "Downloading $name"; curl -fsSL --retry 3 -o "$out.part" "$url"; mv "$out.part" "$out"; }
  python3 - "$out" "$ROOT/overlay/$pkg/Manifest" <<'PY2'
import hashlib, os, sys
path, manifest = sys.argv[1:]
data = open(path, "rb").read()
name = os.path.basename(path)
keep = []
if os.path.exists(manifest):
    keep = [l for l in open(manifest) if l.split()[:2] != ["DIST", name]]
open(manifest, "w").write("".join(keep) + "DIST {} {} BLAKE2B {} SHA512 {}\n".format(
    name, len(data), hashlib.blake2b(data).hexdigest(), hashlib.sha512(data).hexdigest()))
PY2
}

pack g4linux/claude-g4 "claude-g4-@PV@.tar.gz" "$ROOT/apps" claude-g4
pack g4linux/branding "g4-branding-@PV@.tar.gz" "$ROOT" branding
pack g4linux/installer "g4-installer-@PV@.tar.gz" "$ROOT" installer
pack g4linux/splash "g4-splash-@PV@.tar.gz" "$ROOT" splash
pack g4linux/browser "g4-browser-@PV@.tar.gz" "$ROOT" browser
pack g4linux/shell "g4-shell-@PV@.tar.gz" "$ROOT" shell
pack g4linux/help "g4-help-@PV@.tar.gz" "$ROOT" help
pack g4linux/mac-look "g4-mac-look-@PV@.tar.gz" "$ROOT" mac-look
pack g4linux/radio "g4-radio-@PV@.tar.gz" "$ROOT" radio
pack g4linux/play "g4-play-@PV@.tar.gz" "$ROOT/apps" play
pack g4linux/files "g4-files-@PV@.tar.gz" "$ROOT/apps" files
pack g4linux/terminal "g4-terminal-@PV@.tar.gz" "$ROOT/apps" terminal
pack g4linux/diskutil "g4-diskutil-@PV@.tar.gz" "$ROOT/apps" diskutil
pack g4linux/music "g4-music-@PV@.tar.gz" "$ROOT/apps" music
pack g4linux/text "g4-text-@PV@.tar.gz" "$ROOT/apps" text
pack g4linux/notes "g4-notes-@PV@.tar.gz" "$ROOT/apps" notes
pack g4linux/reminders "g4-reminders-@PV@.tar.gz" "$ROOT/apps" reminders
pack g4linux/calendar "g4-calendar-@PV@.tar.gz" "$ROOT/apps" calendar dav keychain
pack g4linux/contacts "g4-contacts-@PV@.tar.gz" "$ROOT/apps" contacts dav keychain
pack g4linux/today "g4-today-@PV@.tar.gz" "$ROOT/apps" today
pack g4linux/photos "g4-photos-@PV@.tar.gz" "$ROOT/apps" photos
pack g4linux/videos "g4-videos-@PV@.tar.gz" "$ROOT/apps" videos
pack g4linux/stickies "g4-stickies-@PV@.tar.gz" "$ROOT/apps" stickies
pack g4linux/voicememos "g4-voicememos-@PV@.tar.gz" "$ROOT/apps" voicememos
pack g4linux/pictures "g4-pictures-@PV@.tar.gz" "$ROOT/apps" pictures
pack g4linux/books "g4-books-@PV@.tar.gz" "$ROOT/apps" books
pack g4linux/dictionary "g4-dictionary-@PV@.tar.gz" "$ROOT/apps" dictionary
pack g4linux/fontbook "g4-fontbook-@PV@.tar.gz" "$ROOT/apps" fontbook
pack g4linux/console "g4-console-@PV@.tar.gz" "$ROOT/apps" console
pack g4linux/calculator "g4-calculator-@PV@.tar.gz" "$ROOT/apps" calculator
pack g4linux/lock "g4-lock-@PV@.tar.gz" "$ROOT/apps" lock
pack g4linux/savers "g4-savers-@PV@.tar.gz" "$ROOT/apps" savers
pack g4linux/polkit-agent "g4-polkit-agent-@PV@.tar.gz" "$ROOT/apps" polkit
pack g4linux/wm "g4-wm-@PV@.tar.gz" "$ROOT/apps" wm
pack g4linux/dm "g4-dm-@PV@.tar.gz" "$ROOT/apps" dm
pack g4linux/mail "g4-mail-@PV@.tar.gz" "$ROOT/apps" mail keychain
pack g4linux/settings "g4-settings-@PV@.tar.gz" "$ROOT/apps" settings keychain
# The login keychain and Passwords (Mail, Calendar, Contacts and Settings carry its client too).
pack g4linux/keychain "g4-keychain-@PV@.tar.gz" "$ROOT/apps" keychain passwords
pack g4linux/setup "g4-setup-@PV@.tar.gz" "$ROOT/apps" setup
pack g4linux/activity "g4-activity-@PV@.tar.gz" "$ROOT/apps" activity
pack g4linux/archive "g4-archive-@PV@.tar.gz" "$ROOT/apps" archive
# The AirPort Extreme's firmware: cut from Broadcom's driver, as Gentoo does.
remote g4linux/wifi-firmware https://sources.openwrt.org/broadcom-wl-5.100.138.tar.bz2
# Dictionary's words: WordNet 3.1, and CMU's pronunciations (at a commit, so it stays the same).
remote g4linux/dictionary-data https://wordnetcode.princeton.edu/wn3.1.dict.tar.gz
remote g4linux/dictionary-data https://raw.githubusercontent.com/cmusphinx/cmudict/74790861f652b15e4ac49015a90074ad62a27690/cmudict.dict cmudict-74790861.dict
# The kernels, as packages, from the last kernel builds: a tarball of each, and an
# ebuild for its version (copied from the newest one) if there is none yet. Two
# flavours: out/kernel/current is sys-kernel/g4linux-kernel (one processor),
# out/kernel/current-smp sys-kernel/g4linux-kernel-smp (the dual Power Macs).
# Its name gives the package's version: 7.3.8-g4linux-r7 is g4linux-kernel-7.3.8-r7,
# 7.3.9-g4linux-smp-r1 is g4linux-kernel-smp-7.3.9-r1.
for kflav in "" -smp; do
  kcur="$ROOT/out/kernel/current$kflav"
  [ -f "$kcur/release" ] || continue
  kv="$(cat "$kcur/release")"; kpv="${kv%%-*}"
  case "$kv" in *-g4linux-r[0-9]*|*-g4linux-smp-r[0-9]*) kpv="$kpv-${kv##*-}" ;; esac
  kpn="g4linux-kernel$kflav"
  kdir="$ROOT/overlay/sys-kernel/$kpn"
  # (Both flavours' ebuilds are the same file, which reads the flavour from its name:
  # a new one is a copy of the newest single-processor one, made just before.)
  mkdir -p "$kdir"
  [ -f "$kdir/$kpn-$kpv.ebuild" ] ||
    cp "$(ls "$ROOT"/overlay/sys-kernel/g4linux-kernel/*.ebuild | sort -V | tail -n 1)" "$kdir/$kpn-$kpv.ebuild"
  [ -f "$kdir/metadata.xml" ] || cp "$ROOT/overlay/sys-kernel/g4linux-kernel/metadata.xml" "$kdir/"
  kout="$WORK/distfiles/$kpn-$kpv.tar.xz"
  if [ ! -s "$kout" ] || [ "$kcur/vmlinux" -nt "$kout" ]; then
    # The modules from modules.tar, unpacked on the VM's own disk (kernel/build.sh: a
    # modules/ folder on the Mac's disk loses xt_RATEEST.ko or xt_rateest.ko); a
    # modules/ folder only from kernels built before.
    kmod="$kcur"
    if [ -f "$kcur/modules.tar" ]; then
      kmod="$(mktemp -d)"; mkdir "$kmod/modules"; tar -xf "$kcur/modules.tar" -C "$kmod/modules"
    fi
    tar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
        -C "$kcur" -cf - vmlinux System.map config release -C "$kmod" modules | xz -T0 -6 > "$kout.part"
    [ "$kmod" = "$kcur" ] || rm -rf "$kmod"
    mv "$kout.part" "$kout"
  fi
  python3 - "$kout" "$kdir/Manifest" <<'PY3'
import hashlib, os, sys
path, manifest = sys.argv[1:]
data = open(path, "rb").read()
name = os.path.basename(path)
keep = [l for l in open(manifest) if l.split()[:2] != ["DIST", name]] if os.path.exists(manifest) else []
open(manifest, "w").write("".join(keep) + "DIST {} {} BLAKE2B {} SHA512 {}\n".format(
    name, len(data), hashlib.blake2b(data).hexdigest(), hashlib.sha512(data).hexdigest()))
PY3
  log "Packed the kernel $kv ($(du -h "$kout" | cut -f1))"
done

# The personal extras, only where this tree has them (they are never published).
if [ -d "$ROOT/personal" ]; then
  pack g4linux/personal "g4-personal-@PV@.tar.gz" "$ROOT" personal
fi
remote media-fonts/inter https://github.com/rsms/inter/releases/download/v4.1/Inter-4.1.zip
remote x11-themes/apple-cursor https://github.com/ful1e5/apple_cursor/releases/download/v2.0.1/macOS.tar.xz apple-cursor-2.0.1-macOS.tar.xz
for chip in R100 R200 R300; do
  remote sys-firmware/radeon-microcode \
    "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/radeon/${chip}_cp.bin?h=20240909" \
    "radeon-${chip}_cp-20240909.bin"
done
for f in rt2870.bin ath9k_htc/htc_9271-1.4.0.fw ath9k_htc/htc_7010-1.4.0.fw carl9170-1.fw \
         mediatek/mt7601u.bin rtlwifi/rtl8188eufw.bin rtlwifi/rtl8192cufw.bin rtlwifi/rtl8192cufw_TMSC.bin \
         rtlwifi/rtl8192eu_nic.bin rtlwifi/rtl8723bu_nic.bin rtlwifi/rtl8188fufw.bin; do
  remote sys-firmware/usb-wifi-firmware \
    "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/$f?h=20240909" \
    "usb-wifi-${f//\//-}-20240909"
done
remote dev-lang/quickjs-ng https://github.com/quickjs-ng/quickjs/archive/refs/tags/v0.18.0.tar.gz quickjs-ng-0.18.0.tar.gz
