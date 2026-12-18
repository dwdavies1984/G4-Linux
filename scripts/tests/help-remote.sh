#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# A remote help session end to end, with nothing on the internet: the help service
# (site/api/help, served by help-server.mjs with stand-ins for Redis and Blob), the
# Mac's agent (installer/g4-help-agent, run as root in the PowerPC build root) and
# the team's side (scripts/g4-remote.mjs), with a test key and token.
#
#   scripts/tests/help-remote.sh
set -uo pipefail
cd "$(dirname "$0")/../.."
export PATH="$HOME/.nvm/versions/node/v24.21.0/bin:$PATH"
T=$(mktemp -d /tmp/g4-help-test.XXXX)
PORT=8097
pass=0; fail=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }
check() { if eval "$2"; then ok "$1"; else bad "$1"; fi; }

mkdir -p "$T/keys" "$T/files" "$T/agent"
node -e '
const c = require("node:crypto"), fs = require("node:fs"), d = process.argv[1];
const { privateKey, publicKey } = c.generateKeyPairSync("ed25519");
fs.writeFileSync(d + "/help-key.pem", privateKey.export({ type: "pkcs8", format: "pem" }), { mode: 0o600 });
fs.writeFileSync(d + "/help.pub", publicKey.export({ type: "spki", format: "pem" }));
fs.writeFileSync(d + "/maintainer-token", "test-" + c.randomBytes(12).toString("hex"), { mode: 0o600 });
const other = c.generateKeyPairSync("ed25519").privateKey;
fs.writeFileSync(d + "/other-key.pem", other.export({ type: "pkcs8", format: "pem" }), { mode: 0o600 });' "$T/keys"
G4_HELP_MAINTAINER_TOKEN=$(cat "$T/keys/maintainer-token") node scripts/tests/help-server.mjs $PORT "$T/files" > "$T/server.log" 2>&1 &
server=$!
trap 'kill $server 2>/dev/null; bin/forge br "kill \$(cat /tmp/g4-help-test/var/agent.pid 2>/dev/null) 2>/dev/null; rm -rf /tmp/g4-help-test" >/dev/null 2>&1; rm -rf "$T"' EXIT
sleep 1.5

# The agent, in the build root: its own copy, the test key, and a folder for its state.
cp help/g4-help-agent "$T/keys/help.pub" "$T/agent/"
mkdir -p out/wm/help-test && cp "$T/agent/"* out/wm/help-test/
bin/forge run bash -c 'B=~/work/buildroot-ppc/tmp/g4-help-test; sudo rm -rf $B; sudo mkdir -p $B/var; sudo cp out/wm/help-test/* $B/' >/dev/null 2>&1
rm -rf out/wm/help-test
ENV="G4_HELP_BASE=http://host.lima.internal:$PORT/api/help G4_HELP_KEY=/tmp/g4-help-test/help.pub G4_HELP_DIR=/tmp/g4-help-test/var"
agent() { bin/forge br "$ENV python3 /tmp/g4-help-test/g4-help-agent $*" 2>&1 | grep -v '^==> '; }
# The command's own exit status, whatever the filter makes of its output.
mac() { bin/forge br "$*" 2>&1 | { grep -v '^==> ' || true; }; return "${PIPESTATUS[0]}"; }
# Wait up to $1 seconds for a command to succeed.
within() { local n=$1; shift; for ((i = 0; i < n; i += 2)); do eval "$*" && return 0; sleep 2; done; return 1; }
export G4_HELP_DIR="$T/keys" G4_HELP_BASE="http://127.0.0.1:$PORT/api/help"
remote() { node scripts/g4-remote.mjs "$@"; }

# 1. The owner starts a session: the Mac prints its code, the team sees it.
code=$(agent start | tail -1)
check "the Mac starts a session ($code)" '[[ "$code" =~ ^G4-[2-9A-Z]{4}-[2-9A-Z]{4}$ ]]'
check "the team sees it" 'remote sessions | grep -q "$code"'
remote use "$code"

# 2. A command, as root, with its output back.
out=$(remote run 'echo "arch $(uname -m) uid $(id -u)"; echo to-stderr >&2; exit 3' 2>"$T/err"); code_run=$?
check "a command runs as root on the Mac" '[ "$out" = "arch ppc uid 0" ]'
check "its errors and exit status come back" 'grep -q to-stderr "$T/err" && [ $code_run = 3 ]'

# 3. Notes for the owner, and the log of what ran.
remote note found "Brightness keys did nothing: no backlight control"
remote note fixed "Brightness keys now work"
sleep 5
notes=$(mac cat /tmp/g4-help-test/var/notes)
check "the owner sees what was found and fixed" 'printf "%s" "$notes" | grep -q "^found	Brightness keys did nothing" && printf "%s" "$notes" | grep -q "^fixed	Brightness keys now work"'
check "the owner sees every command run" 'mac cat /tmp/g4-help-test/var/log | grep -q "^ran	echo \"arch"'
check "and the session's state says the team is there" 'mac cat /tmp/g4-help-test/var/state | grep -Eq "^status=working" && mac cat /tmp/g4-help-test/var/state | grep -Eq "^team_ago=[0-9]"'

# 4. Files both ways, checked: one big enough to need several parts.
head -c 7340033 /dev/urandom > "$T/big"
remote put "$T/big" /tmp/g4-help-test/big.bin 600 > /dev/null
want=$(shasum -a 256 "$T/big" | cut -d' ' -f1)
got=$(remote run 'sha256sum /tmp/g4-help-test/big.bin; stat -c %a /tmp/g4-help-test/big.bin')
check "a file goes to the Mac, in parts, intact" '[ "$(echo "$got" | head -1 | cut -d" " -f1)" = "$want" ] && [ "$(echo "$got" | tail -1)" = 600 ]'
remote get /tmp/g4-help-test/big.bin "$T/back" > /dev/null
check "and comes back intact" '[ "$(shasum -a 256 "$T/back" | cut -d" " -f1)" = "$want" ]'

# 5. A message signed with any other key is refused, and nothing runs.
F="$T/forged"; mkdir -p "$F"; cp "$T/keys/maintainer-token" "$F/"; cp "$T/keys/other-key.pem" "$F/help-key.pem"
G4_HELP_DIR="$F" node scripts/g4-remote.mjs run "$code" 'touch /tmp/g4-help-test/forged' >/dev/null 2>&1 &
forger=$!; sleep 12; kill $forger 2>/dev/null; wait $forger 2>/dev/null
check "a message not signed by the team is refused" '! mac test -e /tmp/g4-help-test/forged && mac cat /tmp/g4-help-test/var/log | grep -q "^refused"'

# 6. The Mac restarts (the agent is told to stop by the system): the session carries
# on afterwards, without running anything again.
remote run 'echo x >> /tmp/g4-help-test/count' > /dev/null
mac 'kill -TERM $(cat /tmp/g4-help-test/var/agent.pid)'; sleep 3
check "a restart pauses the session, and keeps it" 'mac cat /tmp/g4-help-test/var/state | grep -q "^status=paused" && mac test -e /tmp/g4-help-test/var/session'
agent resume > /dev/null
out=$(remote run 'wc -l < /tmp/g4-help-test/count')
check "after it, the session carries on, and nothing ran twice" '[ "$out" = 1 ]'

# 7. The owner presses Stop: the session ends, on the Mac and on the website.
agent stop > /dev/null
check "Stop ends the session on the Mac" 'mac cat /tmp/g4-help-test/var/state | grep -q "^status=ended" && ! mac test -e /tmp/g4-help-test/var/session'
check "and on the website" '! remote sessions | grep -q "$code"'
check "and its files are gone from the website" '[ -z "$(find "$T/files/files" -type f 2>/dev/null)" ]'

# 8. The team can end one too.
code2=$(agent start | tail -1)
remote end "$code2"
check "the team can end a session" 'within 30 "mac cat /tmp/g4-help-test/var/state | grep -q ^status=ended"'

# 9. Reports arrive, without the sender's address.
printf 'sound=yes\nbrightness=no\n' > "$T/answers"
node -e '
const fs = require("node:fs");
fetch(process.argv[1] + "/report", { method: "POST", headers: { "Content-Type": "application/json" },
  body: JSON.stringify({ model: "PowerBook6,2", name: "PowerBook G4, 12-inch", version: "2026.12.1", edition: "public",
    answers: { sound: "yes", brightness: "no" }, report: "dmesg..." }) }).then((r) => r.json()).then((j) => console.log(j.id));' "$G4_HELP_BASE" > "$T/rid"
check "a report arrives ($(cat "$T/rid"))" 'remote reports | grep -q "$(cat "$T/rid")"'

echo "$pass passed, $fail failed"
[ $fail = 0 ]
