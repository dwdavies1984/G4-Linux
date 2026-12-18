# SPDX-License-Identifier: GPL-2.0-or-later
# Helpers for G4 Linux's migration scripts (g4-migrate), sourced:
#   . /usr/libexec/g4linux/migrate-lib.sh
#
# Settings files are KEY=VALUE lines, optionally under [Group] headers (GLib's key files,
# as G4 Linux's programs keep them). Every helper is safe to run again.

# kf_get FILE GROUP KEY: the value (empty, and status 1, if it isn't set).
kf_get() {
	[ -f "$1" ] || return 1
	awk -v g="$2" -v k="$3" '
		/^\[.*\]$/ { cur = substr($0, 2, length($0) - 2); next }
		(g == "" || cur == g) && index($0, k "=") == 1 { print substr($0, length(k) + 2); found = 1; exit }
		END { exit !found }' "$1"
}

# kf_set FILE GROUP KEY VALUE: set it (the group made if missing), the rest left as it is.
kf_set() {
	local f="$1" g="$2" k="$3" v="$4" tmp
	mkdir -p "$(dirname "$f")"; [ -f "$f" ] || : > "$f"
	tmp="$f.migrate.$$"
	awk -v g="$g" -v k="$k" -v v="$v" '
		BEGIN { cur = ""; done = 0; seen = (g == "") }
		/^\[.*\]$/ {
			if (cur == g && !done) { print k "=" v; done = 1 }
			cur = substr($0, 2, length($0) - 2); if (cur == g) seen = 1
			print; next }
		(g == "" || cur == g) && index($0, k "=") == 1 { if (!done) print k "=" v; done = 1; next }
		{ print }
		END {
			if (!done) {
				if (!seen) print "[" g "]"
				print k "=" v
			}
		}' "$f" > "$tmp" && mv -f "$tmp" "$f"
}

# new_default FILE GROUP KEY OLD NEW: a new release's new default, without overriding a
# choice. The setting becomes NEW only where it is OLD, the default before (so not a
# choice the person made); where it is unset, the program's own default (now NEW) applies
# already. Anything else is the person's choice, and stays.
new_default() {
	local cur
	cur=$(kf_get "$1" "$2" "$3") || return 0
	[ "$cur" = "$4" ] && kf_set "$1" "$2" "$3" "$5"
	return 0
}

# move_setting FROM_FILE FROM_GROUP FROM_KEY TO_FILE TO_GROUP TO_KEY: the setting copied
# to where the new release keeps it, unless already there. The old one stays where it was,
# so the previous release, if the Mac is put back, still finds it.
move_setting() {
	local v
	v=$(kf_get "$1" "$2" "$3") || return 0
	kf_get "$4" "$5" "$6" >/dev/null && return 0
	kf_set "$4" "$5" "$6" "$v"
}

# for_each_home CMD...: run CMD once per person's home (UID 1000 and up), as that person,
# with HOME set (for system migrations that must touch settings in homes; prefer a
# migrate.d/user script, which runs at each person's own login).
for_each_home() {
	local name uid home
	while IFS=: read -r name _ uid _ _ home _; do
		[ "$uid" -ge 1000 ] 2>/dev/null && [ "$uid" -lt 60000 ] && [ -d "$home" ] || continue
		su -s /bin/bash "$name" -c 'HOME="$1"; export HOME; shift; exec "$@"' migrate "$home" "$@"
	done < /etc/passwd
}
