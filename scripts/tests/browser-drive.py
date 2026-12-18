#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Use G4 Linux's browser as a person would, with real key presses and clicks: addresses,
links, forms, tabs, find, zoom, downloads, pop-ups, and a few sites on the web. The pages
(scripts/tests/browser/drive.html) tell the test server what happened to them.
Run in the VM, from the source tree, with the preview mounted. Exit 0 when nothing fails.
usage: browser-drive.py [--plain] [TEST...]   (--plain: pages without form controls)"""
import os, subprocess, sys, time
sys.dont_write_bytecode = True
from browser_test import PREVIEW, SITE, browser, reports, serve, tidy

tests = []
plain = "--plain" in sys.argv
also = "&plain=1" if plain else ""


class Failed(Exception):
    pass


def test(name, controls=False):
    return lambda run: None if controls and plain else tests.append((name, run))


def x(*args):
    return subprocess.run(["xdotool", *map(str, args)], env={**os.environ, "DISPLAY": ":5"}, capture_output=True, text=True).stdout


def keys(*names):
    """Press keys in the window in front (there is no window manager on the test's screen)."""
    for window in reversed(x("search", "--onlyvisible", "--name", ".").split()):
        about = subprocess.run(["xwininfo", "-display", ":5", "-id", window], capture_output=True, text=True).stdout
        if "Override Redirect State: no" in about:      # not a tooltip or a menu
            x("windowfocus", window)
            break
    time.sleep(.4)
    for name in names:
        x("key", name)
        time.sleep(.4)


def write(text):
    x("type", "--delay", "60", text)
    time.sleep(.6)


def title():
    return browser("title")


def until(found, why, seconds=45):
    end = time.time() + seconds
    while time.time() < end:
        if got := found():
            return got
        time.sleep(.5)
    raise Failed(why)


def heard(event, mark, **want):
    """What a page reported since reports[mark:], if it has."""
    return next((r for r in reports[mark:] if r.get("event") == event and all(r.get(k) == v for k, v in want.items())), None)


def go(page, address=None):
    """Type an address; what the page that came up reported."""
    mark = len(reports)
    keys("ctrl+l")
    write((address or f"{SITE}drive.html?p={page}") + also)
    keys("Return")
    return until(lambda: heard("shown", mark, page=page), f"page {page} did not open")


def click(shown, name, button=1, times=1):
    """Click something on a page: it ends at the bottom of the window, 700 pixels down."""
    across, down = shown["spots"][name]
    x("mousemove", across, 700 - shown["inner"][1] + down)
    time.sleep(.4)
    x("click", "--repeat", times, "--delay", 120, button)
    time.sleep(.6)


@test("an address on the command line")
def _():
    browser(f"start_browser '{SITE}drive.html?p=first{also}'")
    until(lambda: heard("shown", 0, page="first"), "it did not open", 90)


@test("typing an address")
def _():
    go("typed")


@test("typing an address with a port")
def _():
    go("port", "localhost:8099/drive.html?p=port")


@test("back and forward")
def _():
    go("A"); go("B")
    keys("alt+Left"); until(lambda: title() == "Page A", "back did nothing")
    keys("alt+Right"); until(lambda: title() == "Page B", "forward did nothing")


@test("reload")
def _():
    go("again"); mark = len(reports)
    keys("F5"); until(lambda: heard("shown", mark, page="again"), "it did not reload")


@test("a link")
def _():
    shown, mark = go("L"), len(reports)
    click(shown, "link"); until(lambda: heard("shown", mark, page="linked"), "it did not open")


@test("a form", controls=True)
def _():
    shown, mark = go("F"), len(reports)
    click(shown, "box"); write("kia ora"); keys("Return")
    until(lambda: heard("shown", mark, page="form", q="kia ora"), "it was not sent")


@test("copy and paste", controls=True)
def _():
    shown, mark = go("C"), len(reports)
    click(shown, "text", times=3); keys("ctrl+c")
    click(shown, "box"); keys("ctrl+v")
    until(lambda: any("copythisword" in r.get("text", "") for r in reports[mark:]), "nothing was pasted")


@test("the scroll wheel")
def _():
    mark = (go("S"), len(reports))[1]
    x("mousemove", 600, 400); x("click", "--repeat", 5, "--delay", 100, 5)
    until(lambda: any(r.get("y", 0) > 50 for r in reports[mark:]), "the page did not move")


@test("find in page")
def _():
    mark = (go("N"), len(reports))[1]
    keys("ctrl+f"); write("needle")
    try:
        until(lambda: any(r.get("y", 0) > 2500 for r in reports[mark:]), "it did not go to the word")
    finally:
        keys("Escape")


@test("zoom")
def _():
    wide, mark = go("Z")["inner"][0], len(reports)
    keys("ctrl+equal"); until(lambda: any(r.get("width", wide) < wide for r in reports[mark:]), "Ctrl = did nothing")
    mark = len(reports)
    keys("ctrl+plus"); until(lambda: heard("resized", mark), "Ctrl + did nothing")
    mark = len(reports)
    keys("ctrl+0"); until(lambda: heard("resized", mark, width=wide), "Ctrl 0 did not put it back")


@test("tabs")
def _():
    go("one"); keys("ctrl+t"); time.sleep(5); go("two")
    keys("ctrl+Tab"); until(lambda: title() == "Page one", "Ctrl Tab did not change tab")
    keys("ctrl+Tab"); until(lambda: title() == "Page two", "Ctrl Tab did not come back")
    keys("ctrl+w"); until(lambda: title() == "Page one", "Ctrl W did not close the tab")


@test("a link to a new tab")
def _():
    shown, mark = go("T"), len(reports)
    click(shown, "tablink")
    until(lambda: heard("shown", mark, page="tabbed") and title() == "Page tabbed", "no new tab")
    keys("ctrl+w"); until(lambda: title() == "Page T", "closing it did not come back")


@test("a middle click")
def _():
    shown, mark = go("M"), len(reports)
    click(shown, "link", button=2)
    until(lambda: heard("shown", mark, page="linked"), "the link did not open")
    if title() != "Page M":
        raise Failed("it left the page it was on")
    keys("ctrl+Tab", "ctrl+w")


@test("pop-up messages", controls=True)
def _():
    shown, mark = go("D"), len(reports)
    click(shown, "alert"); time.sleep(3); keys("Return"); until(lambda: heard("alert", mark), "the message would not close")
    click(shown, "confirm"); time.sleep(3); keys("Return"); until(lambda: heard("confirm", mark, answer=True), "no answer to the question")
    click(shown, "prompt"); time.sleep(3); write("Kia ora"); keys("Return"); until(lambda: heard("prompt", mark, answer="Kia ora"), "what was typed did not arrive")


@test("a download")
def _():
    names = [PREVIEW / "home/g4/Downloads" / n for n in ("g4-download-test.bin", "g4-download-test 2.bin")]
    size = lambda name: subprocess.run(["sudo", "stat", "-c", "%s", name], capture_output=True, text=True).stdout.strip()
    subprocess.run(["sudo", "rm", "-f", *names])
    try:
        for name in names:          # the same file twice: the second takes a name of its own
            click(go("W"), "download")
            until(lambda: size(name) == "16384", f"no {name.name} in Downloads")
    finally:
        subprocess.run(["sudo", "rm", "-f", *names])


@test("choosing a file", controls=True)
def _():
    subprocess.run(["sudo", "tee", PREVIEW / "tmp/g4-upload.txt"], input=b"kia ora", stdout=subprocess.DEVNULL)
    shown, mark = go("U"), len(reports)
    click(shown, "file"); time.sleep(8)
    keys(); write("/tmp/g4-upload.txt"); time.sleep(2); keys("Return")
    until(lambda: heard("chose", mark, name="g4-upload.txt", text="kia ora"), "the page did not get it")


@test("JavaScript off and on")
def _():
    def switch():
        # The JavaScript switch is the menu's last item but one: "Clear history" is last.
        x("mousemove", 938, 16); x("click", 1); time.sleep(2)
        x("key", "Up"); time.sleep(.5); x("key", "Up"); time.sleep(.5); x("key", "Return"); time.sleep(1)
    go("J"); switch(); mark = len(reports)
    keys("F5"); time.sleep(12)
    still = heard("shown", mark, page="J")
    switch(); mark = len(reports)
    keys("F5"); until(lambda: heard("shown", mark, page="J"), "scripts did not come back")
    if still:
        raise Failed("scripts still ran")


@test("a second address, in the same window")
def _():
    mark = len(reports)
    browser(f'''for p in $(ours); do tr '\\0' ' ' < /proc/$p/cmdline | grep -q "bin/g4-browser" && break; done
        bus=$(sudo cat /proc/$p/environ | tr '\\0' '\\n' | grep '^DBUS_SESSION_BUS_ADDRESS=')
        scripts/preview.sh user "DISPLAY=:$SCREEN $bus XDG_DATA_HOME=$T/data XDG_CACHE_HOME=$T/cache XDG_CONFIG_HOME=$T/config g4-browser '{SITE}drive.html?p=handed{also}'"''')
    until(lambda: heard("shown", mark, page="handed"), "it did not open")
    keys("ctrl+w")


@test("a page that crashes")
def _():
    go("X")
    browser('''for p in $(ours); do tr '\\0' ' ' < /proc/$p/cmdline | grep -q "libexec/webkit2gtk-4.1/WebKitWebProcess" && sudo kill -ABRT $p; done''')
    until(lambda: title() == "This page stopped working", "it said nothing")
    mark = len(reports)
    keys("F5"); until(lambda: heard("shown", mark, page="X"), "it would not load again")


@test("cookies kept after closing")
def _():
    go("K"); time.sleep(3); mark = len(reports)
    browser(f"start_browser '{SITE}drive.html?p=K2{also}'")
    if "drive=yes" not in until(lambda: heard("shown", mark, page="K2"), "it did not open again", 90)["cookie"]:
        raise Failed("the cookie was gone")


@test("suggestions from history")
def _():
    go("historic"); go("elsewhere"); mark = len(reports)
    keys("ctrl+l"); write("Page histor"); time.sleep(4)
    keys("Down", "Return")
    until(lambda: heard("shown", mark, page="historic"), "choosing the suggestion did not open the page")


@test("bookmarks")
def _():
    saved = PREVIEW / "tmp/g4-browser-test/data/g4-browser/bookmarks.tsv"
    marked = lambda: "p=marked" in subprocess.run(["sudo", "cat", saved], capture_output=True, text=True).stdout
    go("marked"); keys("ctrl+d"); until(marked, "Ctrl D made no bookmark", 15)
    go("away"); mark = len(reports)
    # The menu: New tab, Zoom in, Zoom out, Actual size, Downloads folder, Bookmark this page, then the bookmark.
    x("mousemove", 938, 16); x("click", 1); time.sleep(2)
    for _ in range(7):
        x("key", "Down"); time.sleep(.3)
    x("key", "Return")
    until(lambda: heard("shown", mark, page="marked"), "the bookmark in the menu did not open the page")
    keys("ctrl+d"); until(lambda: not marked(), "Ctrl D did not take the bookmark away", 15)


@test("ads and trackers blocked")
def _():
    mark = len(reports)
    go("ads", f"{SITE}drive.html?p=ads&ads=1")
    got = until(lambda: heard("ads", mark), "no answer", 90)
    if got["ad"] or not got["site"]:
        raise Failed(f"reached the ad server: {got['ad']}; reached example.com: {got['site']}")


@test("searching from the address box")
def _():
    keys("ctrl+l"); write("kia ora koutou"); keys("Return")
    until(lambda: "kia ora koutou" in title().lower(), "no results", 120)


@test("sites with bad certificates")
def _():
    for kind in ("expired", "wrong.host", "self-signed", "untrusted-root"):
        go("safe")
        keys("ctrl+l"); write(f"https://{kind}.badssl.com/"); keys("Return")
        try:
            until(lambda: title() in ("Not a safe connection", "This page didn't open"), "", 60)
        except Failed:
            raise Failed(f'the {kind} one was not stopped: the window says "{title()}"')


@test("a site that isn't there")
def _():
    keys("ctrl+l"); write("http://no-such-site.invalid/"); keys("Return")
    until(lambda: title() == "This page didn't open", "it said nothing", 60)


only = [a for a in sys.argv[1:] if a != "--plain"]
failed = 0
serve()
try:
    for name, run in tests:
        if only and name not in only and name != tests[0][0]:
            continue
        before = int(browser("crashes") or 0)
        try:
            run()
            print(f"ok    {name}", flush=True)
        except Failed as e:
            failed += 1
            crashed = int(browser("crashes") or 0) > before
            print(f"FAIL  {name}: {e}{' (the page crashed)' if crashed else ''}", flush=True)
            browser(f"shot drive/{name.replace(' ', '-').replace(',', '')}")
            keys("Escape")
            if not title():
                browser(f"start_browser '{SITE}drive.html?p=first{also}'")
                time.sleep(20)
finally:
    tidy()
print(f"{len(tests) if not only else len(only)} tests, {failed} failed")
sys.exit(bool(failed))
