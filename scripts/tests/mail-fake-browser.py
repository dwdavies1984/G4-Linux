#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A stand-in for the browser in Mail's sign-in tests: set as the default handler for
https (a .desktop file and mimeapps.list in the test's own home), it does what a person
in Browser would: opens the provider's page (scripts/tests/mail-fake-provider.py, which
"signs in" whoever login_hint names), follows the redirect back to Mail's loopback port,
and notes what Mail's page said. The test authority is trusted through SSL_CERT_FILE.

  mail-fake-browser.py URL        (log: $G4FAKE_DIR/browser.log, default /tmp/g4fake)
"""
import http.client
import os
import ssl
import sys
import time
import urllib.parse

D = os.environ.get("G4FAKE_DIR", "/tmp/g4fake")


def log(*a):
    with open(os.path.join(D, "browser.log"), "a") as f:
        f.write(time.strftime("%H:%M:%S ") + " ".join(str(x) for x in a) + "\n")


def get(url, ctx):
    u = urllib.parse.urlsplit(url)
    path = u.path or "/"
    if u.query:
        path += "?" + u.query
    if u.scheme == "https":
        c = http.client.HTTPSConnection(u.hostname, u.port or 443, context=ctx, timeout=30)
    else:
        c = http.client.HTTPConnection(u.hostname, u.port or 80, timeout=30)
    c.request("GET", path, headers={"User-Agent": "FakeBrowser/1"})
    r = c.getresponse()
    return r.status, r.getheader("Location"), r.read().decode("utf-8", "replace")


def main():
    url = sys.argv[1]
    ctx = ssl.create_default_context(cafile=os.environ.get("SSL_CERT_FILE") or os.path.join(D, "ca.pem"))
    u = urllib.parse.urlsplit(url)
    if u.hostname not in ("localhost", "127.0.0.1"):
        # (a test must never reach a real provider)
        log("refused to open", u.scheme + "://" + (u.hostname or "?"))
        return
    log("open", u.path)
    status, loc, body = get(url, ctx)
    log("provider:", status, "redirect" if loc else body[:80])
    if status != 302 or not loc:
        return
    r = urllib.parse.urlsplit(loc)
    log("back to", r.scheme + "://" + r.netloc, "with", ",".join(sorted(urllib.parse.parse_qs(r.query))))
    status, _, body = get(loc, ctx)
    title = body.split("<h1>")[1].split("</h1>")[0] if "<h1>" in body else body[:60]
    log("mail's page:", status, title)


if __name__ == "__main__":
    try:
        main()
    except Exception as e:
        log("failed:", type(e).__name__, e)
