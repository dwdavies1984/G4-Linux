#!/bin/sh
# rot-watch.sh: what G4 Linux installs that is rotting in Gentoo (masked for removal, no ppc
# keyword, or no maintainer and open bugs), worked out in the build root: a short Markdown
# report with a suggested action for each, to stdout. Run it with each release, after the
# build, from the Mac or in the forge VM:
#   scripts/rot-watch.sh > docs/park/rot-watch.md
#   scripts/rot-watch.sh --sets g4linux/system,g4linux/desktop --no-bugs
# The work is scripts/rot-watch.py (it needs Portage, so it runs in the build root).
ROOT=$(cd "$(dirname "$0")/.." && pwd)
if [ "$(uname)" = Darwin ]; then
	exec "$ROOT/bin/forge" br "python3 - $*" < "$ROOT/scripts/rot-watch.py"
fi
exec "$ROOT/forge/buildroot.sh" --run "python3 - $*" < "$ROOT/scripts/rot-watch.py"
