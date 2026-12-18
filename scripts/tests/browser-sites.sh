#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Open real web sites in G4 Linux's browser and report whether each page came up (its
# title) or its renderer crashed; out/screens/sites/ has a picture of each.
# usage: browser-sites.sh [-w SECONDS] URL...   (in the VM, with the preview mounted)
set -u
cd "$(dirname "$0")/../.."
. scripts/tests/browser-lib.sh
wait=180
[ "${1:-}" = -w ] && { wait=$2; shift 2; }
for url in "$@"; do
  name=$(echo "$url" | sed 's|^https*://||; s|[^A-Za-z0-9.]|-|g' | cut -c1-40)
  start_browser "$url"; began=$SECONDS; seen=""; result="NO PAGE"; page=""
  while [ $((SECONDS - began)) -lt "$wait" ]; do
    sleep 5
    [ "$(crashes)" -gt 0 ] && { result=CRASHED; break; }
    page=$(title)
    case "$page" in
      ""|"G4 Linux browser"|"$url"*) ;;
      *) seen=${seen:-$SECONDS}; [ $((SECONDS - seen)) -ge 40 ] && { result=up; break; } ;;
    esac
  done
  shot "sites/$name"
  printf '%-8s %4ss  %s  [%s]\n' "$result" $((SECONDS - began)) "$url" "$page"
done
stop_browser
