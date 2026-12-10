#!/usr/bin/env bash
# Check the assembled system image (forge/image.sh's output) before it goes on
# a CD: every program the dock and menus start, every icon they name, every
# service in a runlevel, the kernel and its modules, and G4 Linux's own
# programs. Runs inside the forge VM:
#
#   scripts/tests/check-image.sh [IMAGE_ROOT]     default: $WORK/image-root
#
# Prints one line per problem and exits 1 if there were any.
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
. "$ROOT/forge/lib.sh"
IMG="${1:-$WORK/image-root}"
[ -d "$IMG/usr" ] || { echo "no image at $IMG: run bin/forge image" >&2; exit 2; }

problems=0
bad() { echo "PROBLEM: $*"; problems=$((problems + 1)); }
note() { echo "note: $*"; }

# Which of G4 Linux's larger sets this image has (the CD edition lacks some;
# their programs start through velocity-run, which offers to fetch them).
has_set() { compgen -G "$IMG/var/db/pkg/velocity/$1-[0-9]*" >/dev/null; }
missing_sets=""
for s in apps media web; do has_set "$s" || missing_sets="$missing_sets $s"; done
[ -z "$missing_sets" ] || note "this image is without:$missing_sets (their programs are not checked)"

# A command's program, found the way a shell in the image would find it.
have_program() {
  local p="$1"
  case "$p" in
    /*) [ -x "$IMG$p" ] && return 0 ;;
    *)  for d in /usr/local/bin /usr/bin /bin /usr/sbin /sbin; do
          [ -x "$IMG$d/$p" ] && return 0
        done ;;
  esac
  return 1
}

# Every program in a command line that something will start: the first word,
# and the program after "-e" for terminals and after "sudo". "velocity-run SET
# COMMAND" is checked as COMMAND when the image has SET.
check_command() {
  local where="$1" cmd="$2" words w next=first
  read -r -a words <<< "$cmd"
  if [ "${words[0]}" = velocity-run ]; then
    have_program velocity-run || bad "$where runs velocity-run, which the image doesn't have"
    has_set "${words[1]}" || return 0
    words=("${words[@]:2}")
  fi
  for w in "${words[@]}"; do
    if [ "$next" = first ] || [ "$next" = run ]; then
      have_program "$w" || bad "$where runs '$w', which the image doesn't have ($cmd)"
      next=""
      [ "$w" = sudo ] && next=run
      continue
    fi
    [ "$w" = "-e" ] && next=run
  done
}

WM="$IMG/etc/X11/WindowMaker"
for f in WindowMaker WMState WMRootMenu WMWindowAttributes; do
  [ -f "$WM/$f" ] || bad "missing $WM/$f"
done
LIVE="$IMG/usr/share/velocity/live/WMState"

# Dock tiles.
for state in "$WM/WMState" "$LIVE"; do
  [ -f "$state" ] || continue
  while IFS= read -r cmd; do
    [ "$cmd" = "-" ] && continue   # Window Maker's own tile: no command
    check_command "dock ($(basename "$(dirname "$state")")/WMState)" "$cmd"
  done < <(sed -n 's/^ *Command = "\(.*\)";$/\1/p' "$state")
done

# Menu entries: ("Label", EXEC, "command").
while IFS= read -r cmd; do
  check_command "menu" "$cmd"
done < <(sed -n 's/.*EXEC, "\([^"]*\)".*/\1/p' "$WM/WMRootMenu")

# Icons named anywhere in Window Maker's settings, and the desktop picture.
# (Without a set, its programs' icons are missing too: Window Maker then
# shows its default icon.)
icon_set() { case "$(basename "$1")" in audacious.png|weechat.png) echo apps ;; vlc.png) echo media ;; esac; }
while IFS= read -r icon; do
  [ -f "$IMG$icon" ] && continue
  s="$(icon_set "$icon")"
  if [ -n "$s" ] && ! has_set "$s"; then note "icon $icon is missing (no $s set)"; else bad "icon $icon is missing"; fi
done < <(grep -ohE '"?/usr/share/[^";)]+\.(png|xpm|tiff|jpg)' "$WM"/* "$LIVE" 2>/dev/null | tr -d '"' | sort -u)

# Services in runlevels point at real init scripts.
for link in "$IMG"/etc/runlevels/*/*; do
  [ -e "$link" ] || [ -L "$link" ] || continue
  t="$(readlink "$link")"
  [ -x "$IMG$t" ] || bad "runlevel $(basename "$(dirname "$link")") has $(basename "$link"), but $t is missing"
done
for svc in velocity-splash velocity-live display-manager iwd dhcpcd nftables zram-init dbus elogind; do
  ls "$IMG"/etc/runlevels/*/"$svc" >/dev/null 2>&1 || bad "service $svc is in no runlevel"
done

# The login screen and session.
grep -q 'velocity-session' "$IMG/etc/X11/wdm/Xclients" 2>/dev/null || bad "WDM's Xclients doesn't start velocity-session"
grep -q 'DISPLAYMANAGER="wdm"' "$IMG/etc/conf.d/display-manager" 2>/dev/null || bad "display-manager isn't set to wdm"
for f in /usr/share/velocity/wallpaper.png /usr/share/velocity/login-logo.png; do
  [ -f "$IMG$f" ] || bad "missing $f"
done

# The kernel, its modules, and the programs that make G4 Linux what it is.
release="$(cat "$ROOT/out/kernel/current/release" 2>/dev/null)"
[ -f "$IMG/boot/vmlinux-$release" ] || bad "no kernel /boot/vmlinux-$release"
[ -d "$IMG/lib/modules/$release" ] || [ -d "$IMG/usr/lib/modules/$release" ] || bad "no modules for $release"
programs="velocity-session velocity-install velocity-splash velocity-get velocity-run claude-g4 fastfetch
          wmaker wdm startx xterm xfce4-terminal thunar iwctl dhcpcd nft sudo grub-install grub-mkconfig
          parted hformat rsync dialog ntfs-3g udisksctl gcc openssl"
files="/lib/firmware/b43/ucode5.fw /etc/skel/.config/audacious/plugin-registry"
if has_set apps; then
  programs="$programs audacious mpv cmus weechat mupdf netsurf-gtk3 chocolate-doom qjs"
  files="$files /usr/share/doom/freedoom1.wad /usr/share/doom/freedoom2.wad"
fi
has_set media && programs="$programs vlc"
if has_set web; then
  programs="$programs velocity-browser"
  files="$files /usr/share/velocity-browser/start.html /usr/share/velocity-browser/blocklist.json"
fi
for p in $programs; do
  have_program "$p" || bad "program $p is missing"
done
for f in $files; do
  [ -e "$IMG$f" ] || bad "missing $f"
done

size=$(sudo du -sm "$IMG" | cut -f1)
echo "image: ${size} MB uncompressed, kernel $release, $problems problem(s)"
[ "$problems" -eq 0 ]
