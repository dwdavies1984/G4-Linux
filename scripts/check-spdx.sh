#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# check-spdx.sh: G4 Linux's own source files that lack their SPDX line
# ("SPDX-License-Identifier: GPL-2.0-or-later", in the file's own comment style, after any #!).
#
# Ours: C and headers, Python, shell scripts (by name, or by their #! line, OpenRC's services
# included) and Makefiles under apps/, shell/, help/, installer/, branding/system/, scripts/,
# forge/ and live/. Not: browser/ (to do once its builder is done there), kernel/ (its patches
# are GPL-2.0-only, as the kernel is), forge/portage/patches/ (upstream's licences), overlay/
# (ebuilds carry Gentoo's header), nor anything NOT_OURS names (third-party copies, generated
# files). Lists each file without the line; exit status 1 if there's any.
#   scripts/check-spdx.sh
cd "$(dirname "$0")/.." || exit 2

# Third-party copies and generated files among those folders, by path (none at present:
# scripts/theme/trim-adwaita.py is ours; the trimmed Adwaita CSS it writes isn't code here).
NOT_OURS=()

missing=0
while IFS= read -r f; do
	case "$f" in forge/portage/patches/*) continue ;; esac
	for n in "${NOT_OURS[@]}"; do [ "$f" = "$n" ] && continue 2; done
	[ -f "$f" ] && [ ! -L "$f" ] || continue
	ours=
	case "$f" in
	*.c | *.h | *.py | *.sh | *.bash | *.mk | Makefile | */Makefile | */Makefile.*) ours=1 ;;
	*)
		first=$(head -c 120 "$f" | head -n 1)
		case "$first" in
		'#!'*python* | '#!'*bash* | '#!'*/sh | '#!'*/sh' '* | '#!'*' sh' | '#!/sbin/openrc-run'*) ours=1 ;;
		esac
		;;
	esac
	[ -n "$ours" ] || continue
	head -n 5 "$f" | grep -q 'SPDX-License-Identifier: GPL-2.0-or-later' && continue
	echo "$f"
	missing=$((missing + 1))
done < <(git ls-files apps shell help installer branding/system scripts forge live)

if [ "$missing" = 0 ]; then
	echo "check-spdx: every file of ours has its SPDX line" >&2
else
	echo "check-spdx: $missing without one" >&2
fi
[ "$missing" = 0 ]
