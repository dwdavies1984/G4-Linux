#!/usr/bin/env bash
# Update the G4 Linux website and put it online.
#
#   site/update.sh               read the package versions from the build root,
#                                check GitHub for a release, rebuild site/public
#                                and deploy it to Vercel (production)
#   site/update.sh --no-deploy   all but the deploy; to look at the result:
#                                python3 -m http.server -d site/public 8000
#   site/update.sh --no-scan     leave the forge VM alone (keep data/packages.json)
#   site/update.sh --images      also remake the screenshots from out/screens/
#                                (the list is data/gallery.json)
#   site/update.sh --render      also re-render the PowerBook in the hero with the
#                                current desktop (a few minutes of the VM, niced)
#
# Needs python3, the forge VM running for the scan (bin/forge up), the GitHub
# CLI (gh) for the release check, and the Vercel CLI, logged in (vercel login)
# or with VERCEL_TOKEN set. VERCEL_PROJECT picks another project (g4-linux).
# Written for the bash 3.2 that ships with macOS.
set -euo pipefail

SITE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SITE/.." && pwd)"
PROJECT="${VERCEL_PROJECT:-g4-linux}"
scan=1 deploy=1 images=0 render=0
for arg in "$@"; do
  case "$arg" in
    --no-deploy) deploy=0 ;;
    --no-scan)   scan=0 ;;
    --images)    images=1 ;;
    --render)    render=1 ;;
    -h|--help)   sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "update: unknown option '$arg' (try --help)" >&2; exit 2 ;;
  esac
done
say() { printf '\n==> %s\n' "$*"; }
cd "$ROOT"

if [ "$render" = 1 ]; then
  say "Rendering the PowerBook with the current desktop (niced, a few minutes)"
  bin/forge run nice -n 10 branding/art/wallpapers/make-studio.sh out/screens/art/desktop.png 160 1600 powerbook
fi

if [ "$images" = 1 ] || [ "$render" = 1 ]; then
  say "Making the pictures"
  if [ "$render" = 1 ]; then python3 site/tools/images.py --hero; else python3 site/tools/images.py; fi
fi

if [ "$scan" = 1 ]; then
  say "Reading package versions from the build root"
  tmp="$(mktemp)"
  if bin/forge run python3 site/tools/scan.py > "$tmp" &&
     python3 -c 'import json, sys; json.load(open(sys.argv[1]))' "$tmp"; then
    mv "$tmp" site/data/packages.json
    chmod 644 site/data/packages.json
  else
    rm -f "$tmp"
    echo "update: couldn't read the build root (is the VM up? bin/forge up); keeping the old package data" >&2
  fi
fi

say "Checking GitHub for a release"
python3 site/tools/release.py || echo "update: release check failed; keeping release.json" >&2

say "Building site/public"
python3 site/build.py

if [ "$deploy" = 1 ]; then
  say "Deploying to Vercel (production)"
  VERCEL="$(command -v vercel || true)"
  if [ -z "$VERCEL" ]; then
    VERCEL="$(ls -1 "$HOME"/.nvm/versions/node/*/bin/vercel 2>/dev/null | tail -n 1 || true)"
  fi
  [ -n "$VERCEL" ] || { echo "update: no Vercel CLI (npm install -g vercel)" >&2; exit 1; }
  # Its own Node, in case the one first on PATH is older.
  PATH="$(dirname "$VERCEL"):$PATH"
  auth=()
  if [ -n "${VERCEL_TOKEN:-}" ]; then auth=(--token "$VERCEL_TOKEN"); fi
  cd "$SITE"
  if [ ! -f .vercel/project.json ]; then
    # First time on this machine: make the project (if it isn't there yet) and
    # link this folder to it. The link lives in site/.vercel (not in git).
    "$VERCEL" project add "$PROJECT" ${auth[@]+"${auth[@]}"} >/dev/null 2>&1 || true
    "$VERCEL" link --yes --project "$PROJECT" ${auth[@]+"${auth[@]}"}
  fi
  out="$("$VERCEL" deploy --prod --yes ${auth[@]+"${auth[@]}"})"
  # A terminal gets the deployment's URL; an automated run gets JSON.
  printf '%s\n' "$out" | python3 -c '
import json, sys
text = sys.stdin.read().strip()
try:
    d = json.loads(text)
    print("update: " + str(d.get("message") or d.get("url") or "deployed"))
except ValueError:
    print("update: deployed " + (text.splitlines()[-1] if text else ""))'
  # The CLI leaves a short-lived project token in .env.local; a static site
  # needs none, so don't keep it lying around (it is git-ignored regardless).
  if [ -f .env.local ] && head -n 1 .env.local | grep -q 'Created by Vercel CLI'; then rm -f .env.local; fi
  echo "update: the site is $(python3 -c 'import json; print(json.load(open("data/site.json"))["url"])')"
fi
