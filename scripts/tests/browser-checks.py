#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check what G4 Linux's browser can do: opens scripts/tests/browser/checks.html in it, in the
preview (PowerPC code under emulation), and prints what the checks reported. One that crashes
the page is recorded, and the page reopened to carry on after it.
Run in the VM, from the source tree, with the preview mounted. Exit 0 when nothing is wrong.
usage: browser-checks.py [CHECK...]"""
import sys, time
from urllib.parse import quote
sys.dont_write_bytecode = True
from browser_test import SITE, browser, reports, serve, tidy

serve()
done, false_starts = {}, 0
try:
    while True:
        reports.clear()
        browser(f"start_browser '{SITE}checks.html?only={quote('|'.join(sys.argv[1:]), safe='')}&skip={quote('|'.join(done), safe='')}'")
        seen, changed, ending = 0, time.time(), ""
        while not ending:
            time.sleep(3)
            if len(reports) != seen:
                seen, changed = len(reports), time.time()
            if any(r["state"] == "finished" for r in reports):
                ending = "finished"
            elif int(browser("crashes") or 0):
                ending = "CRASHED"
            elif time.time() - changed > 180:
                ending = "STUCK"
        running = None
        for r in reports:
            if r["state"] == "start":
                running = r["name"]
            elif r["state"] != "finished":
                done[r["name"]], running = r, None
        if ending == "finished":
            break
        if running:
            done[running] = {"name": running, "state": ending, "detail": ""}
            print(f"{ending}: {running}", flush=True)
        else:
            false_starts += 1
            print(f"{ending} between checks", flush=True)
            if false_starts == 3:
                break
    browser("shot tests/browser-checks")
finally:
    tidy()

states = [r["state"] for r in done.values()]
print("\n== result")
for r in done.values():
    if r["state"] != "right" or r.get("detail"):
        print(f'{r["state"]:8} {r["name"]}{": " + r["detail"] if r.get("detail") else ""}')
print(f'{len(done)} checks: {states.count("right")} right, {states.count("wrong")} wrong, {states.count("CRASHED")} crashed, {states.count("STUCK")} stuck, {states.count("skipped")} skipped')
sys.exit(any(s in ("wrong", "CRASHED", "STUCK") for s in states) or false_starts == 3)
