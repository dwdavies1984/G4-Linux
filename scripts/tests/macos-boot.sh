#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Mac OS X and Mac OS 9 beside G4 Linux (g4-macos-boot, 42_macos), on pretend volumes:
# what's found and what isn't, Open Firmware's boot script, GRUB's entries.
#   scripts/tests/macos-boot.sh
set -u
cd "$(dirname "$0")/../.."
pass=0; fail=0
ok() { echo "ok   $*"; pass=$((pass + 1)); }
no() { echo "FAIL $*"; fail=$((fail + 1)); }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
B=branding/system/g4-macos-boot

# Volumes as they look mounted. sda2: G4 Linux's bootstrap (GRUB's BootX and grub.elf).
# sda3: Mac OS X 10.5.8. sda4: a data volume. sda5: Mac OS 9. sda6: another Linux's
# bootstrap (yaboot). sda7: Mac OS X without its version file (not counted).
vol() { mkdir -p "$T/$1$2"; }
vol sda2 /System/Library/CoreServices; touch "$T/sda2/System/Library/CoreServices/BootX" "$T/sda2/System/Library/CoreServices/grub.elf"
vol sda3 /System/Library/CoreServices; touch "$T/sda3/System/Library/CoreServices/BootX" "$T/sda3/mach_kernel"
cat > "$T/sda3/System/Library/CoreServices/SystemVersion.plist" <<'P'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0">
<dict>
	<key>ProductBuildVersion</key>
	<string>9L31a</string>
	<key>ProductName</key>
	<string>Mac OS X</string>
	<key>ProductVersion</key>
	<string>10.5.8</string>
</dict>
</plist>
P
vol sda4 /Documents
vol sda5 "/System Folder"; touch "$T/sda5/System Folder/Mac OS ROM" "$T/sda5/System Folder/System"
vol sda6 ""; touch "$T/sda6/yaboot" "$T/sda6/ofboot.b"
vol sda7 /System/Library/CoreServices; touch "$T/sda7/System/Library/CoreServices/BootX"
export G4_MACOS_ROOTS="/dev/sda2=$T/sda2 /dev/sda3=$T/sda3 /dev/sda4=$T/sda4 /dev/sda5=$T/sda5 /dev/sda6=$T/sda6 /dev/sda7=$T/sda7"

echo "1. what's found"
d=$(G4_MODEL=PowerBook6,2 sh $B --detect /dev/sda)
[ "$d" = "macosx /dev/sda3 3 Mac OS X 10.5.8 (Leopard)" ] && ok "12-inch (PowerBook6,2): Mac OS X 10.5.8 on partition 3, and nothing else" || no "12-inch: $d"
d=$(G4_MODEL=PowerBook3,5 sh $B --detect /dev/sda)
echo "$d" | grep -q "^macos9 /dev/sda5 5 Mac OS 9$" && ok "Titanium (PowerBook3,5): Mac OS 9 too" || no "Titanium: $d"
d=$(G4_MODEL=PowerBook5,8 sh $B --detect /dev/sdb)
[ -z "$d" ] && ok "another disk: nothing" || no "another disk: $d"

echo "2. Open Firmware's boot script"
s=$(G4_MODEL=PowerBook3,5 sh $B --script 2 /dev/sda)
echo "$s" | head -1 | grep -q "^<CHRP-BOOT>$" && echo "$s" | tail -1 | grep -q "^</CHRP-BOOT>$" && ok "a <CHRP-BOOT> script" || no "not a CHRP script"
echo "$s" | grep -qF 'ascii X of " Starting Mac OS X 10.5.8 (Leopard)..." type cr " hd:3,\\:tbxi" $boot endof' && ok "X: Mac OS X's blessed startup file on hd:3" || no "X: $(echo "$s" | grep 'ascii X')"
echo "$s" | grep -qF 'ascii 9 of " Starting Mac OS 9..." type cr " hd:5,\\:tbxi" $boot endof' && ok "9: Mac OS 9 on hd:5" || no "9: $(echo "$s" | grep 'ascii 9')"
[ "$(echo "$s" | grep -cF '" hd:2,\System\Library\CoreServices\grub.elf" $boot')" = 2 ] && ok "Return, and after 3 s: GRUB, as the installer points the firmware at it" || no "GRUB's path"
# Forth's structures balanced, and only ASCII (the firmware's font).
c() { echo "$s" | grep -cw -- "$1"; }
[ "$(c begin)" = "$(c until)" ] && [ "$(c case)" = "$(c endcase)" ] && [ "$(c of)" = "$(c endof)" ] && [ "$(echo "$s" | grep -cw if)" = "$(echo "$s" | grep -cw then)" ] &&
	ok "begin/until, case/endcase, of/endof, if/then balanced" || no "unbalanced: begin $(c begin) until $(c until) case $(c case) endcase $(c endcase)"
LC_ALL=C grep -q '[^ -~	]' <<< "$s" && no "not plain ASCII" || ok "plain ASCII"
s=$(G4_MACOS_ROOTS="/dev/sda2=$T/sda2" sh $B --script 2 /dev/sda)
echo "$s" | grep -q "Press X" && no "a menu with no Mac OS" || ok "no Mac OS: no menu lines"

echo "3. GRUB's entries (42_macos)"
LIB=$(ls /usr/share/grub/grub-mkconfig_lib "$HOME"/work/buildroot-ppc/usr/share/grub/grub-mkconfig_lib 2>/dev/null | head -1)
CHECK=$(command -v grub-script-check || command -v grub2-script-check)
if [ -z "$LIB" ] || [ -z "$CHECK" ]; then echo "     (no GRUB tools here: skipped)"; else
	mkdir -p "$T/lib"; cp "$LIB" "$T/lib/"
	sed -e "s|^detect=.*|detect=$T/detect|" branding/system/42_macos > "$T/42_macos"
	printf '#!/bin/sh\nG4_MODEL=PowerBook3,5 exec sh %s/%s --detect /dev/sda\n' "$PWD" "$B" > "$T/detect"; chmod +x "$T/detect"
	out=$(pkgdatadir="$T/lib" sh "$T/42_macos"); echo "$out" > "$T/42.cfg"
	"$CHECK" "$T/42.cfg" && ok "42_macos's output is GRUB script GRUB reads" || { no "42_macos doesn't check"; cat "$T/42.cfg"; }
	[ "$(echo "$out" | grep -c '^menuentry')" = 2 ] && echo "$out" | grep -q "menuentry 'Mac OS X 10.5.8 (Leopard)'" &&
		ok "two entries: Mac OS X 10.5.8 (Leopard) and Mac OS 9" || no "entries: $(echo "$out" | grep '^menuentry')"
	echo "$out" | grep -qF "boot hd:3,\\\\:tbxi" && echo "$out" | grep -q "^	suspend$" && ok "each says what to type, then stops at Open Firmware's prompt" || no "the command or suspend"
fi

echo "4. a volume already mounted read-write (the bootstrap partition while the installer runs grub-mkconfig)"
# mount says "mount warning: ... Can't mount, would change RO state" on stdout then: in 2026.12
# Tasman builds that became two broken menu entries in 42_macos and stopped every install at
# 92%. A stand-in mount says it the same way, for a partition that is a real block device.
blk=$(for d in /dev/loop0 /dev/vda /dev/sda /dev/disk0; do [ -b "$d" ] && { echo "$d"; break; }; done)
if [ -z "$blk" ]; then echo "     (no block device here to stand in for a partition: skipped)"; else
	mkdir -p "$T/bin" "$T/disk"; ln -sf "$blk" "$T/disk/sdz2"
	printf '#!/bin/sh\nprintf "mount warning:\\n        * sdz2: Can'"'"'t mount, would change RO state\\n"\nexit 32\n' > "$T/bin/mount"
	printf '#!/bin/sh\necho hfs\n' > "$T/bin/blkid"; chmod +x "$T/bin/mount" "$T/bin/blkid"
	sed "s|^PATH=|PATH=$T/bin:|" $B > "$T/g4-macos-boot"   # (its own PATH, with the stand-ins first)
	d=$(env -u G4_MACOS_ROOTS G4_MODEL=PowerBook6,2 sh "$T/g4-macos-boot" --detect "$T/disk/sdz")
	[ -z "$d" ] && ok "--detect says nothing of mount's warning" || no "--detect printed: $d"
	if [ -n "$LIB" ] && [ -n "$CHECK" ]; then
		printf '#!/bin/sh\necho "mount warning:"\necho "        * sda2: Can'"'"'t mount, would change RO state"\nG4_MODEL=PowerBook6,2 exec sh %s/%s --detect /dev/sda\n' "$PWD" "$B" > "$T/detect"
		out=$(pkgdatadir="$T/lib" sh "$T/42_macos"); echo "$out" > "$T/42b.cfg"
		"$CHECK" "$T/42b.cfg" && [ "$(echo "$out" | grep -c '^menuentry')" = 1 ] &&
			ok "42_macos keeps only Mac OS lines: one entry, GRUB script GRUB reads" || { no "42_macos with stray lines"; cat "$T/42b.cfg"; }
	fi
fi
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
