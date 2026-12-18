# SPDX-License-Identifier: GPL-2.0-or-later
# Sourced by the compositor's tests: the processes a test starts, signalled only through what
# it saved as it started them, never by name or pattern (the forge VM is shared: a pattern,
# even one naming the test's own folder, can reach another builder's work).
#
#   COMP=; ... setsid $T/g4-compositor ... & COMP=$!
#                     the compositor and its watchdog, in a process group of their own
#   comp_signal SIG   that group signalled (USR1: the effects read again)
#   comp_stop         that group stopped, and waited for (5 s, then killed)
#   group_stop PID... each group (started with setsid, PID its leader) stopped the same way
#
# (A command started in the background by a script, without job control, isn't a process
# group's leader: setsid then makes it one in place, its PID unchanged, and every program it
# starts is in that group.)
COMP=
group_stop() {
	local g k
	for g in "$@"; do
		[ -n "$g" ] || continue
		kill -- -"$g" 2>/dev/null
		for k in $(seq 1 25); do kill -0 -- -"$g" 2>/dev/null || break; sleep 0.2; done
		kill -9 -- -"$g" 2>/dev/null
	done
	return 0
}
comp_signal() { [ -n "$COMP" ] && kill -s "$1" -- -"$COMP" 2>/dev/null; return 0; }
comp_stop() { group_stop "$COMP"; COMP=; }
