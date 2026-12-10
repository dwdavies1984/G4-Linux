# G4 Linux: show the PowerBook's details when a terminal window opens, with the
# narrow logo if the window hasn't room for the wide one.
if [[ $- == *i* ]] && [ -n "${DISPLAY:-}" ] && [ -z "${VELOCITY_FETCHED:-}" ] && command -v fastfetch >/dev/null; then
	export VELOCITY_FETCHED=1
	read -r _ g4_columns < <(stty size 2>/dev/null)
	if [ "${g4_columns:-80}" -ge 94 ]; then
		fastfetch
	else
		fastfetch --logo /usr/share/velocity/g4-logo-narrow.txt
	fi
	unset g4_columns
fi
