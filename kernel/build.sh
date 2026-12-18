#!/usr/bin/env bash
# Build G4 Linux's kernel. Runs inside the forge VM: `bin/forge kernel`.
#
#   kernel/build.sh                  the single-processor kernel, for every G4
#                                    with one processor -> out/kernel/<version>/
#   kernel/build.sh --flavour smp    the dual-processor Power Macs' kernel
#                                    -> out/kernel/<version>-smp/
#
#   1. fetch and verify the kernel source and kernel.org's cross-compiler
#   2. configure: upstream pmac32_defconfig + kernel/config/*.config
#      (+ kernel/config/smp/*.config for the smp flavour; a later setting wins)
#   3. check that every setting we asked for actually landed
#   4. build vmlinux and modules (ccache makes rebuilds fast), and the APFS
#      module from linux-apfs-rw, patched (kernel/patches/apfs)
#   5. copy the results to out/kernel/<version>[-smp]/
#
# Set G4_ALLOW_DRIFT=1 to build even if step 3 finds dropped settings,
# G4_WORK to build in another work folder (a test build beside the release's),
# G4_JOBS to use fewer processors.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
. "$ROOT/kernel/kernel.env"

FLAVOUR=up
while [ $# -gt 0 ]; do
  case "$1" in
    --flavour) FLAVOUR="${2:-}"; shift ;;
    --flavour=*) FLAVOUR="${1#*=}" ;;
    *) echo "usage: kernel/build.sh [--flavour up|smp]" >&2; exit 2 ;;
  esac
  shift
done
FRAGMENTS=("$ROOT"/kernel/config/*.config)
case "$FLAVOUR" in
  up)  FSUF="" ;;
  smp) FSUF="-smp"; FRAGMENTS+=("$ROOT"/kernel/config/smp/*.config) ;;
  *) echo "kernel/build.sh: no flavour '$FLAVOUR' (up or smp)" >&2; exit 2 ;;
esac

WORK="${G4_WORK:-$HOME/work}"   # VM-local disk: much faster than the shared repo mount
DL="$WORK/downloads"
SRC="$WORK/src/linux-$KERNEL_VERSION"
BUILD="$WORK/build/linux-$KERNEL_VERSION$FSUF"
TCDIR="$WORK/toolchains/gcc-$GCC_VERSION-nolibc/powerpc-linux"
OUT="$ROOT/out/kernel/$KERNEL_VERSION$FSUF"
mkdir -p "$DL" "$WORK/src" "$WORK/toolchains" "$BUILD"

log() { printf '\n==> %s\n' "$*"; }

fetch() { # url -> prints the local path under $DL
  local f="$DL/$(basename "$1")"
  [ -s "$f" ] || { curl -fL --retry 3 -sS -o "$f.part" "$1" && mv "$f.part" "$f"; }
  printf '%s\n' "$f"
}

verify() { # checksum-list-url file-in-$DL
  local line
  line="$(curl -fsSL "$1" 2>/dev/null | grep " $2\$" || true)"
  if [ -z "$line" ]; then
    echo "   WARNING: no published checksum for $2; relying on HTTPS alone"
    return 0
  fi
  (cd "$DL" && printf '%s\n' "$line" | sha256sum -c -)
}

# ---- 1. Sources and toolchain ----
if [ ! -f "$SRC/Makefile" ]; then
  log "Fetching Linux $KERNEL_VERSION"
  base="https://cdn.kernel.org/pub/linux/kernel/v${KERNEL_VERSION%%.*}.x"
  fetch "$base/linux-$KERNEL_VERSION.tar.xz" >/dev/null
  verify "$base/sha256sums.asc" "linux-$KERNEL_VERSION.tar.xz"
  tar -xmf "$DL/linux-$KERNEL_VERSION.tar.xz" -C "$WORK/src"
fi

# Our fixes to Linux (kernel/patches/linux): whenever they change, the tree is
# unpacked afresh and they are applied in order (ccache keeps the rebuild quick).
want=$(cat "$ROOT"/kernel/patches/linux/*.patch 2>/dev/null | sha256sum | cut -d' ' -f1)
if [ "$want" != "$(cat "$SRC/.g4-patches" 2>/dev/null)" ]; then
  log "Applying kernel/patches/linux to a fresh tree"
  rm -rf "$SRC"
  tar -xmf "$DL/linux-$KERNEL_VERSION.tar.xz" -C "$WORK/src"
  for p in "$ROOT"/kernel/patches/linux/*.patch; do
    [ -f "$p" ] || continue
    patch -d "$SRC" -p1 -s --no-backup-if-mismatch < "$p" || { echo "$(basename "$p") does not apply" >&2; exit 1; }
    echo "   $(basename "$p")"
  done
  echo "$want" > "$SRC/.g4-patches"
fi

if [ ! -x "$TCDIR/bin/powerpc-linux-gcc" ]; then
  log "Fetching GCC $GCC_VERSION cross-compiler (kernel.org crosstool)"
  tcbase="https://mirrors.edge.kernel.org/pub/tools/crosstool/files/bin/x86_64/$GCC_VERSION"
  tcfile="x86_64-gcc-$GCC_VERSION-nolibc-powerpc-linux.tar.xz"
  fetch "$tcbase/$tcfile" >/dev/null
  verify "$tcbase/sha256sums.asc" "$tcfile"
  tar -xf "$DL/$tcfile" -C "$WORK/toolchains"
fi

export ARCH=powerpc
export CROSS_COMPILE="$TCDIR/bin/powerpc-linux-"
export KBUILD_BUILD_USER=g4linux KBUILD_BUILD_HOST=forge
export CCACHE_DIR="$WORK/ccache"
# The revision, after the config's -g4linux: 7.3.8-g4linux-r7 (kernel.env).
KREV=""; [ "${KERNEL_REVISION:-0}" = 0 ] || KREV="-r$KERNEL_REVISION"
KMAKE=(make -C "$SRC" O="$BUILD" -j"${G4_JOBS:-$(nproc)}" CC="ccache ${CROSS_COMPILE}gcc" LOCALVERSION="$KREV")

# ---- 2 + 3. Configure, then prove the configuration is what we asked for ----
log "Configuring ($FLAVOUR): pmac32_defconfig + ${FRAGMENTS[*]#$ROOT/}"
"${KMAKE[@]}" -s pmac32_defconfig
"$SRC/scripts/kconfig/merge_config.sh" -m -O "$BUILD" "$BUILD/.config" \
  "${FRAGMENTS[@]}" > "$BUILD/merge.log"
"${KMAKE[@]}" -s olddefconfig
if ! "$ROOT/kernel/check-config.sh" "$BUILD/.config" "${FRAGMENTS[@]}"; then
  [ "${G4_ALLOW_DRIFT:-0}" = 1 ] || exit 1
  echo "   continuing anyway (G4_ALLOW_DRIFT=1)"
fi

# ---- 4. Build ----
log "Building vmlinux and modules with $(nproc) jobs"
start=$(date +%s)
"${KMAKE[@]}" vmlinux modules
echo "   built in $(( $(date +%s) - start ))s"

log "Building the APFS module (linux-apfs-rw $APFS_VERSION)"
apfs_tgz="$DL/linux-apfs-rw-$APFS_VERSION.tar.gz"
[ -s "$apfs_tgz" ] || { curl -fL --retry 3 -sS -o "$apfs_tgz.part" \
  "https://github.com/linux-apfs/linux-apfs-rw/archive/refs/tags/v$APFS_VERSION.tar.gz" &&
  mv "$apfs_tgz.part" "$apfs_tgz"; }
echo "$APFS_SHA256  $apfs_tgz" | sha256sum -c --quiet ||
  { echo "linux-apfs-rw $APFS_VERSION: checksum mismatch" >&2; exit 1; }
# (Each flavour builds its own copy: the module is built inside its source.)
APFS_SRC="$WORK/src/linux-apfs-rw-$APFS_VERSION$FSUF"
rm -rf "$APFS_SRC" "$APFS_SRC.unpack"; mkdir -p "$APFS_SRC.unpack"
tar -xf "$apfs_tgz" -C "$APFS_SRC.unpack"
mv "$APFS_SRC.unpack/linux-apfs-rw-$APFS_VERSION" "$APFS_SRC"; rmdir "$APFS_SRC.unpack"
for p in "$ROOT"/kernel/patches/apfs/*.patch; do patch -d "$APFS_SRC" -p1 -s --no-backup-if-mismatch < "$p"; done
(cd "$APFS_SRC" && ./genver.sh)
"${KMAKE[@]}" M="$APFS_SRC" modules

# ---- 5. Collect ----
log "Collecting results into out/kernel/$KERNEL_VERSION$FSUF"
rm -rf "$OUT"; mkdir -p "$OUT"
release="$("${KMAKE[@]}" -s kernelrelease)"
"${CROSS_COMPILE}strip" -o "$OUT/vmlinux" "$BUILD/vmlinux"
cp "$BUILD/System.map" "$OUT/System.map"
cp "$BUILD/.config" "$OUT/config"
# The modules are installed on the VM's own disk and kept in out/ as modules.tar, which
# forge/overlay.sh packs into the kernel's package. out/ is on the Mac's disk, whose
# file system doesn't tell xt_RATEEST.ko from xt_rateest.ko (nor xt_TCPMSS.ko from
# xt_tcpmss.ko): a modules/ folder there kept only one of each.
MSTAGE="$BUILD/modules-out"; rm -rf "$MSTAGE"
"${KMAKE[@]}" -s modules_install INSTALL_MOD_PATH="$MSTAGE" INSTALL_MOD_STRIP=1
"${KMAKE[@]}" -s M="$APFS_SRC" modules_install INSTALL_MOD_PATH="$MSTAGE" INSTALL_MOD_DIR=extra INSTALL_MOD_STRIP=1
tar -C "$MSTAGE" --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner --mode=go-w -cf "$OUT/modules.tar" lib
printf '%s\n' "$release" > "$OUT/release"
# out/kernel/current is the single-processor kernel, current-smp the dual one.
ln -sfn "$KERNEL_VERSION$FSUF" "$ROOT/out/kernel/current$FSUF"
echo "   kernel $release: vmlinux $(du -h "$OUT/vmlinux" | cut -f1), modules $(du -h "$OUT/modules.tar" | cut -f1)"
