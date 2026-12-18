#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-or-later
# End-to-end test of claude-g4 against tests/mock_api.py: two runs, the
# second resuming the first's saved conversation.
set -uo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
bin="$here/../claude-g4"
tmp="$(mktemp -d)"
python3 "$here/mock_api.py" "$tmp/port" "$tmp/report.json" "$tmp/settings.txt" &
mock=$!
trap 'kill $mock 2>/dev/null; rm -rf "$tmp"' EXIT
echo "colour = red" > "$tmp/settings.txt"
for _ in $(seq 50); do [ -s "$tmp/port" ] && break; sleep 0.1; done

export ANTHROPIC_API_KEY=test-key ANTHROPIC_BASE_URL="http://127.0.0.1:$(cat "$tmp/port")" NO_COLOR=1
cd "$tmp"
"$bin" --yes --session "$tmp/session.json" -p "list the root directory" > out1.txt 2>&1
"$bin" --yes --session "$tmp/session.json" --resume -p "fix the colour" > out2.txt 2>&1

fail=0
check() {
	if eval "$2"; then echo "ok   $1"; else echo "FAIL $1"; fail=1; fi
}
check "six requests reached the API" \
	"python3 -c 'import json; exit(json.load(open(\"report.json\"))[\"requests\"] != 6)'"
check "every request was as expected" \
	"python3 -c 'import json; p = json.load(open(\"report.json\"))[\"problems\"]; print(*p, sep=chr(10)); exit(bool(p))'"
check "the reply streamed to the screen" "grep -q 'Let me look.' out1.txt"
check "the command ran and its output showed" "grep -q '^  hello' out1.txt"
check "the web search showed" "grep -q 'searching the web: PowerBook G4 Linux' out1.txt"
check "the fallback was announced" "grep -q 'claude-opus-5-5 declined this; claude-opus-5 carried on' out1.txt"
check "the final answer arrived" "grep -q 'All done.' out1.txt"
check "an overload was retried" "grep -q 'Trying again' out2.txt"
check "the file was edited" "grep -qx 'colour = rainbow' settings.txt"
check "the refusal was reported" "grep -q 'declined this request (cyber)' out2.txt"
check "the saved conversation ends with the tool results" \
	"python3 -c 'import json; m = json.load(open(\"session.json\"))[\"messages\"]; exit(not (len(m) == 8 and m[-1][\"content\"][0][\"type\"] == \"tool_result\"))'"
check "the session file is private" "[ \"\$(stat -c %a session.json)\" = 600 ]"
if [ $fail -ne 0 ]; then
	echo "--- first run ---"; cat out1.txt
	echo "--- second run ---"; cat out2.txt
fi
exit $fail
