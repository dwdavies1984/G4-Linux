#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Does g4-get find a package server on the local network? Serves the
# marker file on port 8080 in the VM, then runs g4-get's own discovery.
set -uo pipefail
d=$(mktemp -d); printf 'g4linux package server\n' > "$d/g4-server"
python3 -m http.server 8080 --bind 0.0.0.0 --directory "$d" >/dev/null 2>&1 & spid=$!
trap 'kill $spid; rm -rf "$d"' EXIT
sleep 1
PORT=8080
eval "$(sed -n '/^server_at() /p; /^find_server() {/,/^}/p' "$1/installer/g4-get")"
start=$(date +%s.%N)
found=$(find_server)
echo "found: ${found:-nothing} in $(echo "$(date +%s.%N) - $start" | bc | cut -c1-4) s; this VM: $(ip -4 -o addr show scope global | awk '{print $4}' | head -1)"
server_at "$found:8080" && echo "server_at agrees"
