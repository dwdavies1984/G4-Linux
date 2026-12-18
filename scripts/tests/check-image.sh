#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Check the assembled system image (forge/image.sh's output) before it goes on
# a CD: every program the dock and menus start, every icon they name, every
# service in a runlevel, the kernel and its modules, G4 Linux's own programs
# and look, and that a public edition holds nothing it may not. Runs inside the forge VM:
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
# their programs start through g4-run, which offers to fetch them).
has_set() { compgen -G "$IMG/var/db/pkg/g4linux/$1-[0-9]*" >/dev/null; }
missing_sets=""
for s in apps media web; do has_set "$s" || missing_sets="$missing_sets $s"; done
[ -z "$missing_sets" ] || note "this image is without:$missing_sets (their programs are not checked)"

# A command's program, found the way a shell in the image would find it.
have_program() {
  local p="$1" f="" t d i
  case "$p" in
    /*) f="$IMG$p" ;;
    *)  for d in /usr/local/bin /usr/bin /bin /usr/sbin /sbin; do
          if [ -e "$IMG$d/$p" ] || [ -L "$IMG$d/$p" ]; then f="$IMG$d/$p"; break; fi
        done ;;
  esac
  [ -n "$f" ] || return 1
  # Follow links as the image would: an absolute target is inside the image.
  for i in 1 2 3 4 5 6 7 8; do
    [ -L "$f" ] || break
    t=$(readlink "$f")
    case "$t" in /*) f="$IMG$t" ;; *) f="$(dirname "$f")/$t" ;; esac
  done
  [ -x "$f" ]
}

# Every program in a command line that something will start: the first word,
# and the program after "-e" for terminals and after "sudo". "g4-run SET
# COMMAND" is checked as COMMAND when the image has SET.
check_command() {
  local where="$1" cmd="$2" words w next=first
  read -r -a words <<< "$cmd"
  if [ "${words[0]}" = g4-run ]; then
    have_program g4-run || bad "$where runs g4-run, which the image doesn't have"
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

DATA="$IMG/usr/share/g4linux"
EDITION="$(cat "$IMG/etc/g4linux-edition" 2>/dev/null || echo personal)"

# The Dock (the system's and the live CD's), the Programs menu and the
# Applications folder: every command they start, and every icon they name.
for dock in "$DATA/shell/dock.conf" "$DATA/live/dock.conf"; do
  [ -f "$dock" ] || { bad "missing ${dock#$IMG}"; continue; }
  while IFS= read -r cmd; do check_command "the Dock (${dock#$IMG})" "$cmd"; done < <(sed -n 's/^Exec=//p' "$dock")
  while IFS= read -r icon; do
    # (as the shell finds them, shell/g4-shell.c: a path; G4 Linux's Mac, Dock and own
    # pictures, with or without "g4-"; an icon theme's; Launchpad's it draws itself)
    s="${icon#g4-}"
    case "$icon" in /*) [ -f "$IMG$icon" ] ;;
      launchpad) true ;;
      *) for d in mac dock apps; do [ -f "$DATA/icons/$d/$icon.png" ] || [ -f "$DATA/icons/$d/$s.png" ] && break; done ||
         [ -n "$(find "$IMG/usr/share/icons" \( -name "$icon.png" -o -name "$icon.svg" \) -print -quit 2>/dev/null)" ] ;;
    esac || bad "the Dock's icon $icon has no picture"
  done < <(sed -n 's/^Icon=//p' "$dock")
done
[ -f "$DATA/shell/menu.conf" ] || bad "missing /usr/share/g4linux/shell/menu.conf"
while IFS= read -r cmd; do check_command "the Programs menu" "$cmd"; done < <(grep -E '^[^#[].*=' "$DATA/shell/menu.conf" | cut -d= -f2-)
ls "$IMG"/Applications/*.desktop >/dev/null 2>&1 || bad "the Applications folder is empty"
for f in "$IMG"/Applications/*.desktop "$IMG"/Applications/Utilities/*.desktop; do
  [ -f "$f" ] || continue
  [ -x "$f" ] || bad "${f#$IMG} is not executable (the file browser would not run it)"
  check_command "${f#$IMG}" "$(sed -n 's/^Exec=//p' "$f" | sed 's/ %[UFuf]//')"
done


# Services in runlevels point at real init scripts.
for link in "$IMG"/etc/runlevels/*/*; do
  [ -e "$link" ] || [ -L "$link" ] || continue
  t="$(readlink "$link")"
  [ -x "$IMG$t" ] || bad "runlevel $(basename "$(dirname "$link")") has $(basename "$link"), but $t is missing"
done
for svc in g4-splash g4-live display-manager iwd dhcpcd nftables zram-init dbus elogind; do
  ls "$IMG"/etc/runlevels/*/"$svc" >/dev/null 2>&1 || bad "service $svc is in no runlevel"
done

# The login screen and session: g4-dm, its PAM services, the login window's account.
sudo grep -q 'DISPLAYMANAGER="g4-dm"' "$IMG/etc/conf.d/display-manager" 2>/dev/null || bad "display-manager isn't set to g4-dm"
for f in /etc/pam.d/g4-dm /etc/pam.d/g4-dm-autologin /etc/g4linux/login.conf; do
  [ -e "$IMG$f" ] || bad "missing $f"
done
grep -q '^g4-greeter:' "$IMG/etc/passwd" 2>/dev/null || bad "there's no g4-greeter account for the login window"
sudo grep -qE '^autologin=[^[:space:]]' "$IMG/etc/g4linux/login.conf" 2>/dev/null && bad "the image logs someone in by itself (autologin= in login.conf)"
[ -e "$IMG/usr/bin/wdm" ] && bad "WDM is still on the image"
ls "$IMG"/var/db/pkg/x11-wm/windowmaker-* >/dev/null 2>&1 && bad "Window Maker (WINGs) is still on the image"

# The look, Software Update's key, the browser's post-quantum TLS.
for f in /usr/share/g4linux/icons/menu-g4.png /usr/share/g4linux/welcome-g4.png /usr/share/g4linux/sounds/welcome.wav \
         /usr/share/themes/G4/gtk-3.0/gtk.css /usr/share/icons/G4/index.theme \
         /usr/share/icons/G4-Own/index.theme /usr/share/icons/macOS/index.theme /usr/share/icons/default/index.theme \
         /etc/fonts/conf.d/11-g4-rendering.conf /etc/gnutls/config /usr/share/g4linux/keys/g4linux-release.gpg \
         /lib/firmware/radeon/R300_cp.bin /lib/firmware/rt2870.bin /usr/share/g4linux/models.txt; do
  [ -e "$IMG$f" ] || bad "missing $f"
done
ls "$IMG"/usr/share/g4linux/wallpapers/*.jpg >/dev/null 2>&1 || bad "there are no wallpapers"
sudo test -r "$IMG/etc/portage/g4linux-gnupg/pubring.kbx" || bad "Software Update has no keyring for G4 Linux's signed packages"
ls "$IMG"/etc/portage/g4linux-gnupg/S.* >/dev/null 2>&1 && bad "a gpg-agent's sockets were left in Software Update's keyring"
# The AirPort Extreme's firmware, active on both editions (b963fde: Wi-Fi never came up on
# the public discs while it was switched off).
[ -e "$IMG/lib/firmware/b43/ucode5.fw" ] || bad "no AirPort Extreme firmware in /lib/firmware/b43"
if [ "$EDITION" != personal ]; then
  ls "$IMG"/var/cache/distfiles/g4-personal-* >/dev/null 2>&1 && bad "the public edition holds the personal extras' sources"
  ls "$IMG"/usr/share/fonts/apple-sf >/dev/null 2>&1 && bad "the public edition holds Apple's fonts"
  # Nothing of the personal build's (the build root is one: g4linux/personal brings Apple's
  # wallpapers, icons and fonts; the Mac Look, Apple's fonts and pictures fetched on a Mac).
  for p in g4linux/personal g4linux/mac-look; do
    installed_pvr "$IMG" "$p" >/dev/null && bad "the public edition holds $p"
  done
  for d in usr/share/icons/G4-Mac usr/share/g4linux/icons/mac usr/share/g4linux/icons/models \
           usr/share/fonts/g4-mac-look etc/fonts/conf.d/90-g4-mac-fonts.conf; do
    sudo test -e "$IMG/$d" && bad "the public edition holds /$d (the personal build's)"
  done
  # Every wallpaper is a package's own: none left from the personal build's, which put
  # Apple's in the same folder as G4 Linux's.
  owned="$(sudo cat "$IMG"/var/db/pkg/*/*/CONTENTS 2>/dev/null | awk '$1 == "obj" { print $2 }' | grep '^/usr/share/g4linux/wallpapers/' | sort -u)"
  stray="$( (cd "$IMG" && sudo find usr/share/g4linux/wallpapers -type f 2>/dev/null) | sed 's|^|/|' | sort |
            comm -23 - <(printf '%s\n' "$owned"))"
  [ -z "$stray" ] || bad "the public edition holds wallpapers no package owns (the personal build's?): $(echo $stray | head -c 300)"
fi

# The kernel, its modules, and the programs that make G4 Linux what it is.
release="$(cat "$ROOT/out/kernel/current/release" 2>/dev/null)"
[ -f "$IMG/boot/vmlinux-$release" ] || bad "no kernel /boot/vmlinux-$release"
[ -d "$IMG/lib/modules/$release" ] || [ -d "$IMG/usr/lib/modules/$release" ] || bad "no modules for $release"
# G4 Linux's own Files, Terminal, Text and Pictures: nothing of XFCE on the image.
xf=$(ls "$IMG/var/db/pkg/xfce-base" "$IMG/var/db/pkg/x11-terms" 2>/dev/null | grep -E "^(thunar|exo|xfconf|libxfce|tumbler|xfce4-terminal)" | tr "\n" " ")
[ -z "$xf" ] || bad "XFCE on the image: $xf"
programs="g4-session g4-install g4-splash g4-get g4-run g4-update g4-wifi-firmware
          g4-shell g4-login g4-welcome claude-g4 fastfetch g4-wm g4-dm startx xterm g4-terminal g4-files g4-text g4-pictures iwctl dhcpcd
          nft sudo grub-install grub-mkconfig parted hformat rsync dialog ntfs-3g udisksctl gcc openssl gpgv
          b43-fwcutter aplay curl"
files="/etc/skel/.config/gtk-3.0/bookmarks"
# Software Update's year's releases in place (docs/park/major-updates.md).
files="$files /usr/libexec/g4linux/g4-major /usr/libexec/g4linux/g4-update-pick /usr/libexec/g4linux/g4-migrate
       /usr/libexec/g4linux/migrate-lib.sh /etc/init.d/g4-update-boot /etc/runlevels/boot/g4-update-boot
       /etc/grub.d/45_g4linux_update"
if has_set apps; then
  programs="$programs g4-music mpv mupdf qjs"
fi
has_set media && programs="$programs vlc"
if has_set web; then
  programs="$programs g4-browser"
  files="$files /usr/share/g4-browser/start.html /usr/share/g4-browser/filters/lists /usr/share/g4-browser/filters/ContentRuleList-g4-ads"
fi
for p in $programs; do
  have_program "$p" || bad "program $p is missing"
done
for f in $files; do
  # (A link is followed inside the image: /etc/runlevels/boot/g4-update-boot points at
  # /etc/init.d/g4-update-boot, the image's, not this machine's.)
  if [ -L "$IMG$f" ]; then
    t="$(readlink "$IMG$f")"; case "$t" in /*) t="$IMG$t" ;; *) t="$(dirname "$IMG$f")/$t" ;; esac
    [ -e "$t" ] || bad "missing $f (what its link points at)"
  else
    [ -e "$IMG$f" ] || bad "missing $f"
  fi
done

size=$(sudo du -sm "$IMG" | cut -f1)
echo "image: ${size} MB uncompressed, kernel $release, $problems problem(s)"
[ "$problems" -eq 0 ]
