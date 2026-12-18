#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Fake mail providers for Mail's tests (apps/mail), on 127.0.0.1 only, over TLS with a
test authority (made by scripts/tests/mail-app-password.sh; Mail trusts it through
SSL_CERT_FILE, nothing else does).

Logging in answers as the real providers do, word for word where we have their words:

  Gmail   IMAPS 12993, SMTPS 12465. The greeting, capabilities and every refusal are
          Gmail's own: "[ALERT] Application-specific password required: ...",
          "[AUTHENTICATIONFAILED] Invalid credentials (Failure)", "[ALERT] Please log in
          via your web browser", and SMTP's 534 5.7.9 and 535 5.7.8.
  Yahoo   IMAPS 12994, SMTPS 12466: Yahoo's capabilities, "LOGIN Invalid credentials",
          and SMTP's 535 5.7.0.
  Outlook IMAPS 12995, SMTP+STARTTLS 12587: Exchange Online's greeting and capabilities
          (AUTH=XOAUTH2 only for tokens), "NO AUTHENTICATE failed.", SMTP's 535 5.7.3 and,
          for a password, 535 5.7.139 basic authentication is disabled.
  Bearer  IMAPS 12996, SMTPS 12467: Gmail's, offering OAUTHBEARER and not XOAUTH2.

Signing in with a token (OAuth 2.0), https://localhost:12443:
  /google/authorize, /google/token, /microsoft/authorize, /microsoft/token
          as the providers': the client ID, the loopback redirect, PKCE (S256 only), the
          scope, and Google's access_type=offline are all checked. Whoever login_hint
          names "signs in" and consents at once. Refresh tokens; Microsoft's rotate.
  /admin/mode?m=consent|deny|hang|slow    what /authorize does next
  /admin/expire?user=U   U's access tokens stop working (Mail must refresh)
  /admin/revoke?user=U   U's refresh tokens too (Mail must ask to sign in again)
  /admin/stats           counts, as JSON, for the tests
XOAUTH2 and OAUTHBEARER are refused as Gmail and Outlook refuse them: Gmail with a "+"
challenge (base64 JSON, status 401) and then the NO; Outlook with the NO at once.

After logging in there is a small mailbox (Gmail's folder names, the Inbox empty), enough
for Mail to sync and idle; it isn't Gmail's whole IMAP.

The people are fictional; their passwords are in USERS below (test values only).

  mail-fake-provider.py DIR      (DIR: ca.pem, server.pem, server.key; logs and mail sent
                                  go there too)
"""
import base64
import hashlib
import json
import os
import secrets
import urllib.parse
import socket
import ssl
import sys
import threading
import time

DIR = sys.argv[1] if len(sys.argv) > 1 else "/tmp/g4fake"

# 2sv: 2-Step Verification on, so the normal password gets "Application-specific password
# required"; web: a sign-in Google wants confirmed in the browser.
USERS = {
    "aroha.test@gmail.com": {"password": "kauri-normal-pass", "app": "wxyzabcdefghjkmn", "2sv": True},
    "tane.test@gmail.com": {"password": "rimu-normal-pass", "app": None, "2sv": False},
    "web.test@gmail.com": {"password": "totara-normal-pass", "app": None, "2sv": False, "web": True},
    "mere.test@yahoo.com": {"password": "pohutukawa-normal", "app": "qrstuvwxyzabcdef", "2sv": True},
}

LOG_LOCK = threading.Lock()

# ---- OAuth: the state shared by the token server and the mail servers ----

CLIENTS = {   # the test oauth.conf's (made by mail-app-password.sh); nothing real
    "google": {"id": "g4-test-client.apps.googleusercontent.com", "secret": "g4-test-secret",
               "scope": "https://mail.google.com/"},
    "microsoft": {"id": "00000000-0000-4000-8000-00000000a4a4", "secret": None,
                  "scope": "https://outlook.office.com/IMAP.AccessAsUser.All https://outlook.office.com/SMTP.Send offline_access"},
}
OAUTH = {"mode": "consent", "codes": {}, "access": {}, "refresh": {},
         "stats": {"authorize": 0, "code": 0, "refresh": 0, "refused_refresh": 0, "xoauth2": 0, "oauthbearer": 0,
                   "bearer_refused": 0, "sent": 0, "bad_state_or_pkce": 0}}
OLOCK = threading.Lock()


def stat(k):
    with OLOCK:
        OAUTH["stats"][k] += 1


def token_ok(user, token, svc):
    with OLOCK:
        t = OAUTH["access"].get(token)
        return bool(t and t["user"].lower() == user.lower() and t["svc"] == svc and t["until"] > time.time())


def new_tokens(user, svc, refresh=None):
    access = "ya29.fake-" + secrets.token_urlsafe(24) if svc == "google" else "EwBfake-" + secrets.token_urlsafe(40)
    OAUTH["access"][access] = {"user": user, "svc": svc, "until": time.time() + 3599}
    out = {"access_token": access, "expires_in": 3599, "token_type": "Bearer", "scope": CLIENTS[svc]["scope"]}
    if refresh is None or svc == "microsoft":
        r = ("1//0fake-" if svc == "google" else "M.C5fake-") + secrets.token_urlsafe(32)
        OAUTH["refresh"][r] = {"user": user, "svc": svc, "revoked": False}
        if refresh:
            OAUTH["refresh"][refresh]["revoked"] = True   # (a rotated one is used up)
        out["refresh_token"] = r
    return out


def log(*a):
    with LOG_LOCK:
        with open(os.path.join(DIR, "fake.log"), "a") as f:
            f.write(time.strftime("%H:%M:%S ") + " ".join(str(x) for x in a) + "\n")


class Line:
    """CRLF lines and literals over a TLS socket."""

    def __init__(self, conn):
        self.c = conn
        self.buf = b""

    def readline(self):
        while b"\r\n" not in self.buf:
            d = self.c.recv(65536)
            if not d:
                return None
            self.buf += d
        line, self.buf = self.buf.split(b"\r\n", 1)
        return line.decode("utf-8", "replace")

    def read(self, n):
        while len(self.buf) < n:
            d = self.c.recv(65536)
            if not d:
                return None
            self.buf += d
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def send(self, s):
        self.c.sendall(s.encode() + b"\r\n")


# ---- IMAP ----

PROFILES = {
    "gmail": {
        "greeting": "* OK Gimap ready for requests from 127.0.0.1 g4test0001mb12345678xyz",
        "caps": "IMAP4rev1 UNSELECT IDLE NAMESPACE QUOTA ID XLIST CHILDREN X-GM-EXT-1 XYZZY SASL-IR "
                "AUTH=XOAUTH2 AUTH=PLAIN AUTH=PLAIN-CLIENTTOKEN AUTH=OAUTHBEARER AUTH=XOAUTH",
        # (fewer than Gmail's after logging in: what the small mailbox below can answer)
        "caps_after": "IMAP4rev1 UNSELECT IDLE NAMESPACE QUOTA ID XLIST CHILDREN X-GM-EXT-1 UIDPLUS ENABLE MOVE SPECIAL-USE",
        "ok": "{user} authenticated (Success)",
        "app_required": "NO [ALERT] Application-specific password required: "
                        "https://support.google.com/accounts/answer/185833 (Failure)",
        "web": "NO [ALERT] Please log in via your web browser: https://support.google.com/mail/accounts/answer/78754 (Failure)",
        "bad": "NO [AUTHENTICATIONFAILED] Invalid credentials (Failure)",
        "folders": [("(\\HasNoChildren)", "INBOX"), ("(\\HasChildren \\Noselect)", "[Gmail]"),
                    ("(\\All \\HasNoChildren)", "[Gmail]/All Mail"), ("(\\Drafts \\HasNoChildren)", "[Gmail]/Drafts"),
                    ("(\\HasNoChildren \\Sent)", "[Gmail]/Sent Mail"), ("(\\HasNoChildren \\Junk)", "[Gmail]/Spam"),
                    ("(\\HasNoChildren \\Trash)", "[Gmail]/Bin")],
    },
    "outlook": {
        "greeting": "* OK The Microsoft Exchange IMAP4 service is ready. [TQBXADQAUABSADAAMwBDAEEAMAAxADIAMwAuAG4AYQBtAHAAcgBkADAAMwAuAHAAcgBvAGQALgBvAHUAdABsAG8AbwBrAC4AYwBvAG0A]",
        "caps": "IMAP4 IMAP4rev1 AUTH=PLAIN AUTH=XOAUTH2 SASL-IR UIDPLUS ID UNSELECT CHILDREN IDLE NAMESPACE LITERAL+",
        "caps_after": "IMAP4 IMAP4rev1 AUTH=PLAIN AUTH=XOAUTH2 SASL-IR UIDPLUS MOVE ID UNSELECT CHILDREN IDLE NAMESPACE LITERAL+",
        "ok": "AUTHENTICATE completed.",
        "app_required": "NO LOGIN failed.",
        "web": "NO LOGIN failed.",
        "bad": "NO LOGIN failed.",
        "folders": [("(\\HasNoChildren)", "INBOX"), ("(\\HasNoChildren \\Drafts)", "Drafts"),
                    ("(\\HasNoChildren \\Sent)", "Sent"), ("(\\HasNoChildren \\Trash)", "Deleted"),
                    ("(\\HasNoChildren \\Junk)", "Junk"), ("(\\HasNoChildren \\Archive)", "Archive")],
    },
    "yahoo": {
        "greeting": "* OK [CAPABILITY IMAP4rev1 ID MOVE NAMESPACE XYMHIGHESTMODSEQ UIDPLUS LITERAL+ CHILDREN X-MSG-EXT "
                    "UNSELECT OBJECTID] IMAP4rev1 imapgate-1.8.1_01.20166 imap1009.mail.ne1.yahoo.com",
        "caps": "IMAP4rev1 ID MOVE NAMESPACE XYMHIGHESTMODSEQ UIDPLUS LITERAL+ CHILDREN X-MSG-EXT UNSELECT OBJECTID "
                "AUTH=PLAIN AUTH=LOGIN AUTH=XOAUTH2 AUTH=XYMCOOKIE AUTH=XYMECOOKIE AUTH=XYMCOOKIEB64 AUTH=XYMPKI SASL-IR",
        "caps_after": "IMAP4rev1 ID MOVE NAMESPACE UIDPLUS LITERAL+ CHILDREN UNSELECT IDLE",
        "ok": "LOGIN completed",
        "app_required": "NO [AUTHENTICATIONFAILED] LOGIN Invalid credentials",
        "web": "NO [AUTHENTICATIONFAILED] LOGIN Invalid credentials",
        "bad": "NO [AUTHENTICATIONFAILED] LOGIN Invalid credentials",
        "folders": [("(\\HasNoChildren)", "INBOX"), ("(\\HasNoChildren \\Sent)", "Sent"),
                    ("(\\HasNoChildren \\Drafts)", "Draft"), ("(\\HasNoChildren \\Trash)", "Trash"),
                    ("(\\HasNoChildren \\Junk)", "Bulk"), ("(\\HasNoChildren \\Archive)", "Archive")],
    },
}


PROFILES["bearer"] = dict(PROFILES["gmail"])
PROFILES["bearer"]["caps"] = "IMAP4rev1 UNSELECT IDLE NAMESPACE ID CHILDREN SASL-IR AUTH=OAUTHBEARER"


def sasl_bearer(mech, resp):
    """(user, token) from an XOAUTH2 or OAUTHBEARER initial response, or None."""
    try:
        raw = base64.b64decode(resp).decode("utf-8")
    except Exception:
        return None
    if mech == "XOAUTH2":
        f = dict(x.split("=", 1) for x in raw.split("\x01") if "=" in x)
        user, auth = f.get("user"), f.get("auth", "")
    else:   # OAUTHBEARER: gs2 header "n,a=user," then key=value pairs
        head, _, rest = raw.partition("\x01")
        user = next((x[2:] for x in head.split(",") if x.startswith("a=")), None)
        f = dict(x.split("=", 1) for x in rest.split("\x01") if "=" in x)
        auth = f.get("auth", "")
        if not f.get("host") or not f.get("port"):
            return None
    if not user or not auth.startswith("Bearer "):
        return None
    return user, auth[7:]


def svc_of(profile):
    return "microsoft" if profile == "outlook" else "google"


def imap_bearer(profile):
    def hook(ln, tag, mech, ir, p):
        if mech not in ("XOAUTH2", "OAUTHBEARER") or ("AUTH=" + mech) not in p["caps"].split():
            ln.send(tag + " NO [AUTHENTICATIONFAILED] Invalid credentials (Failure)")
            return None
        if ir is None:
            ln.send("+ ")
            ir = ln.readline()
        stat(mech.lower())
        got = sasl_bearer(mech, ir or "")
        if got and token_ok(got[0], got[1], svc_of(profile)):
            ln.send("* CAPABILITY " + p["caps_after"])
            ln.send(tag + " OK " + p["ok"].format(user=got[0]))
            return got[0]
        stat("bearer_refused")
        if profile == "outlook":
            ln.send(tag + " NO AUTHENTICATE failed.")
            return None
        err = {"status": "401", "schemes": "bearer", "scope": "https://mail.google.com/"} if mech == "XOAUTH2" else \
            {"status": "invalid_token", "scope": "https://mail.google.com/", "openid-configuration":
             "https://accounts.google.com/.well-known/openid-configuration"}
        ln.send("+ " + base64.b64encode(json.dumps(err, separators=(",", ":")).encode()).decode())
        ln.readline()   # (the client's empty answer, or ^A)
        ln.send(tag + " NO [AUTHENTICATIONFAILED] Invalid credentials (Failure)")
        return None
    return hook


def check_password(user, password):
    """'ok', 'app_required', 'web' or 'bad', as the provider decides."""
    u = USERS.get(user.lower())
    if not u:
        return "bad"
    if u["app"] and password == u["app"]:
        return "ok"
    if password == u["password"]:
        if u["2sv"]:
            return "app_required"
        if u.get("web"):
            return "web"
    return "bad"


def imap_command(ln):
    """A command line with its literals joined in (as text): (tag, rest) or None."""
    line = ln.readline()
    if line is None:
        return None
    parts = []
    while line.endswith("}") and "{" in line:
        head, n = line.rsplit("{", 1)
        n = n[:-1]
        plus = n.endswith("+")
        n = int(n.rstrip("+"))
        if not plus:
            ln.send("+ go ahead")
        data = ln.read(n)
        if data is None:
            return None
        parts.append(head + '"' + data.decode("utf-8", "replace").replace("\\", "\\\\").replace('"', '\\"') + '"')
        line = ln.readline()
        if line is None:
            return None
    line = "".join(parts) + line
    tag, _, rest = line.partition(" ")
    return tag, rest


def atoms(s):
    """IMAP strings and atoms, unquoted."""
    out, i = [], 0
    while i < len(s):
        if s[i] == " ":
            i += 1
        elif s[i] == '"':
            j, v = i + 1, ""
            while j < len(s) and s[j] != '"':
                if s[j] == "\\" and j + 1 < len(s):
                    j += 1
                v += s[j]
                j += 1
            out.append(v)
            i = j + 1
        else:
            j = i
            while j < len(s) and s[j] != " ":
                j += 1
            out.append(s[i:j])
            i = j
    return out


def imap_session(conn, profile, auth_hook=None):
    p = PROFILES[profile]
    ln = Line(conn)
    ln.send(p["greeting"])
    user = None
    selected = None
    while True:
        cmd = imap_command(ln)
        if cmd is None:
            return
        tag, rest = cmd
        verb, _, args = rest.partition(" ")
        verb = verb.upper()
        if verb == "UID":
            verb2, _, args = args.partition(" ")
            verb = "UID " + verb2.upper()
        log("imap", profile, tag, verb if verb not in ("LOGIN", "AUTHENTICATE") else verb + " ***")
        if verb == "CAPABILITY":
            ln.send("* CAPABILITY " + (p["caps_after"] if user else p["caps"]))
            ln.send(tag + " OK Success")
        elif verb == "NOOP":
            ln.send(tag + " OK Success")
        elif verb == "LOGOUT":
            ln.send("* BYE LOGOUT Requested")
            ln.send(tag + " OK 73 good day (Success)")
            return
        elif verb in ("LOGIN", "AUTHENTICATE") and user:
            ln.send(tag + " BAD Already authenticated")
        elif verb == "LOGIN":
            a = atoms(args)
            if len(a) != 2:
                ln.send(tag + " BAD Invalid arguments")
                continue
            r = check_password(a[0], a[1])
            if r == "ok":
                user = a[0]
                ln.send("* CAPABILITY " + p["caps_after"])
                ln.send(tag + " OK " + p["ok"].format(user=user))
            else:
                ln.send(tag + " " + p[r])
        elif verb == "AUTHENTICATE":
            a = args.split(" ")
            mech = a[0].upper()
            if mech == "PLAIN":
                if len(a) > 1:
                    resp = a[1]
                else:
                    ln.send("+ ")
                    resp = ln.readline()
                    if resp is None:
                        return
                try:
                    _, u, pw = base64.b64decode(resp).decode("utf-8").split("\0")
                except Exception:
                    ln.send(tag + " BAD Invalid SASL argument. (Failure)")
                    continue
                r = check_password(u, pw)
                if r == "ok":
                    user = u
                    ln.send("* CAPABILITY " + p["caps_after"])
                    ln.send(tag + " OK " + p["ok"].format(user=user))
                else:
                    ln.send(tag + " " + p[r])
            elif auth_hook:
                u = auth_hook(ln, tag, mech, a[1] if len(a) > 1 else None, p)
                if u:
                    user = u
            else:
                ln.send(tag + " NO [AUTHENTICATIONFAILED] Invalid credentials (Failure)")
        elif not user:
            ln.send(tag + " BAD Command not allowed before logging in")
        elif verb == "ID":
            ln.send('* ID ("name" "GImap" "vendor" "Google, Inc." "support-url" "https://support.google.com/mail")')
            ln.send(tag + " OK Success")
        elif verb == "NAMESPACE":
            ln.send('* NAMESPACE (("" "/")) NIL NIL')
            ln.send(tag + " OK Success")
        elif verb == "ENABLE":
            ln.send("* ENABLED")
            ln.send(tag + " OK Success")
        elif verb in ("LIST", "XLIST", "LSUB"):
            for flags, name in p["folders"]:
                ln.send('* %s %s "/" "%s"' % (verb if verb != "XLIST" else "XLIST", flags, name))
            ln.send(tag + " OK Success")
        elif verb == "STATUS":
            a = atoms(args.split("(")[0])
            name = a[0] if a else "INBOX"
            ln.send('* STATUS "%s" (MESSAGES 0 UNSEEN 0 UIDNEXT 1 UIDVALIDITY 1 RECENT 0)' % name)
            ln.send(tag + " OK Success")
        elif verb in ("SELECT", "EXAMINE"):
            selected = atoms(args)[0] if args else "INBOX"
            ln.send("* FLAGS (\\Answered \\Flagged \\Draft \\Deleted \\Seen $Forwarded $Junk $NotJunk $NotPhishing $Phishing)")
            ln.send("* OK [PERMANENTFLAGS (\\Answered \\Flagged \\Draft \\Deleted \\Seen $Forwarded \\*)] Flags permitted.")
            ln.send("* OK [UIDVALIDITY 1] UIDs valid.")
            ln.send("* 0 EXISTS")
            ln.send("* 0 RECENT")
            ln.send("* OK [UIDNEXT 1] Predicted next UID.")
            ln.send(tag + " OK [%s] %s (Success)" % ("READ-ONLY" if verb == "EXAMINE" else "READ-WRITE", selected))
        elif verb in ("UID SEARCH", "SEARCH"):
            ln.send("* SEARCH")
            ln.send(tag + " OK SEARCH completed (Success)")
        elif verb == "IDLE":
            ln.send("+ idling")
            while True:
                l2 = ln.readline()
                if l2 is None:
                    return
                if l2.strip().upper() == "DONE":
                    break
            ln.send(tag + " OK IDLE terminated (Success)")
        elif verb == "APPEND":
            ln.send(tag + " OK [APPENDUID 1 1] (Success)")
        elif verb in ("UNSELECT", "CLOSE", "CHECK", "EXPUNGE", "UID FETCH", "FETCH", "UID STORE", "STORE",
                      "UID MOVE", "UID COPY", "UID EXPUNGE", "COPY", "MOVE"):
            if verb in ("UNSELECT", "CLOSE"):
                selected = None
            ln.send(tag + " OK Success")
        else:
            ln.send(tag + " BAD Unknown command")


# ---- SMTP ----

SMTP_PROFILES = {
    "gmail": {
        "greeting": "220 smtp.gmail.com ESMTP g4test0001 - gsmtp",
        "ehlo": ["smtp.gmail.com at your service, [127.0.0.1]", "SIZE 35882577", "8BITMIME",
                 "AUTH LOGIN PLAIN XOAUTH2 PLAIN-CLIENTTOKEN OAUTHBEARER XOAUTH", "ENHANCEDSTATUSCODES",
                 "PIPELINING", "CHUNKING", "SMTPUTF8"],
        "ok": "235 2.7.0 Accepted",
        "app_required": "534-5.7.9 Application-specific password required. For more information, go to\r\n"
                        "534 5.7.9  https://support.google.com/mail/?p=InvalidSecondFactor g4test0001 - gsmtp",
        "bad": "535-5.7.8 Username and Password not accepted. For more information, go to\r\n"
               "535 5.7.8  https://support.google.com/mail/?p=BadCredentials g4test0001 - gsmtp",
        "need_auth": "530-5.7.0 Authentication Required. For more information, go to\r\n"
                     "530 5.7.0  https://support.google.com/mail/?p=WantAuthError g4test0001 - gsmtp",
        "sent": "250 2.0.0 OK  1734567890 g4test0001 - gsmtp",
    },
    "outlook": {
        "greeting": "220 MW4PR03CA0123.outlook.office365.com Microsoft ESMTP MAIL Service ready at Fri, 18 Dec 2026 07:00:00 +0000",
        "ehlo": ["MW4PR03CA0123.outlook.office365.com Hello [127.0.0.1]", "SIZE 157286400", "PIPELINING", "DSN",
                 "ENHANCEDSTATUSCODES", "AUTH LOGIN XOAUTH2", "8BITMIME", "BINARYMIME", "CHUNKING", "SMTPUTF8"],
        "ok": "235 2.7.0 Authentication successful",
        "app_required": "535 5.7.139 Authentication unsuccessful, basic authentication is disabled. [MW4PR03CA0123.namprd03.prod.outlook.com 2026-12-18T07:00:00.000Z 08DD1234567890AB]",
        "bad": "535 5.7.139 Authentication unsuccessful, basic authentication is disabled. [MW4PR03CA0123.namprd03.prod.outlook.com 2026-12-18T07:00:00.000Z 08DD1234567890AB]",
        "bearer_bad": "535 5.7.3 Authentication unsuccessful [MW4PR03CA0123.namprd03.prod.outlook.com 2026-12-18T07:00:00.000Z 08DD1234567890AB]",
        "need_auth": "530 5.7.57 Client not authenticated to send mail. [MW4PR03CA0123.namprd03.prod.outlook.com]",
        "sent": "250 2.0.0 OK <fake@outlook.com> [Hostname=MW4PR03MB1234.namprd03.prod.outlook.com]",
    },
    "yahoo": {
        "greeting": "220 smtp.mail.yahoo.com ESMTP ready",
        "ehlo": ["hermes--production-ne1-7b767b77cc-abcde Hello [127.0.0.1] [127.0.0.1])", "PIPELINING",
                 "ENHANCEDSTATUSCODES", "8BITMIME", "SIZE 41697280", "AUTH PLAIN LOGIN XOAUTH2 OAUTHBEARER"],
        "ok": "235 2.0.0 OK",
        "app_required": "535 5.7.0 (#AUTH005) Too many bad auth attempts.",
        "bad": "535 5.7.0 (#AUTH005) Too many bad auth attempts.",
        "need_auth": "530 5.7.1 Authentication required",
        "sent": "250 OK , completed",
    },
}


SMTP_PROFILES["bearer"] = dict(SMTP_PROFILES["gmail"])
SMTP_PROFILES["bearer"]["ehlo"] = [x if not x.startswith("AUTH") else "AUTH PLAIN OAUTHBEARER" for x in SMTP_PROFILES["gmail"]["ehlo"]]


def smtp_bearer(profile):
    def hook(ln, mech, ir, p):
        auth_line = next(x for x in p["ehlo"] if x.startswith("AUTH"))
        if mech not in auth_line.split()[1:]:
            ln.send("504 5.7.4 Unrecognized authentication type")
            return None
        if ir is None:
            ln.send("334 ")
            ir = ln.readline()
        stat(mech.lower())
        got = sasl_bearer(mech, ir or "")
        if got and token_ok(got[0], got[1], svc_of(profile)):
            ln.send(p["ok"])
            return got[0]
        stat("bearer_refused")
        if profile == "outlook":
            ln.send(p["bearer_bad"])
            return None
        err = {"status": "401", "schemes": "bearer", "scope": "https://mail.google.com/"}
        ln.send("334 " + base64.b64encode(json.dumps(err, separators=(",", ":")).encode()).decode())
        ln.readline()
        ln.send(p["bad"])
        return None
    return hook


def smtp_session(conn, profile, auth_hook=None, starttls_ctx=None):
    p = SMTP_PROFILES[profile]
    ln = Line(conn)
    ln.send(p["greeting"])
    user = None
    rcpts = []
    sender = None
    tls = starttls_ctx is None

    def ehlo():
        lines = [x for x in p["ehlo"] if tls or not x.startswith("AUTH")]
        if not tls:
            lines.insert(1, "STARTTLS")
        for i, x in enumerate(lines):
            ln.send(("250 " if i == len(lines) - 1 else "250-") + x)

    while True:
        line = ln.readline()
        if line is None:
            return
        verb = line.split(" ")[0].upper()
        log("smtp", profile, verb if verb != "AUTH" else "AUTH " + (line.split(" ") + [""])[1] + " ***")
        if verb in ("EHLO", "HELO"):
            ehlo()
        elif verb == "STARTTLS" and not tls:
            ln.send("220 2.0.0 Ready to start TLS")
            conn = starttls_ctx.wrap_socket(conn, server_side=True)
            ln = Line(conn)
            tls = True
        elif verb == "AUTH" and tls:
            a = line.split(" ")
            mech = a[1].upper() if len(a) > 1 else ""
            if mech == "PLAIN":
                resp = a[2] if len(a) > 2 else None
                if resp is None:
                    ln.send("334 ")
                    resp = ln.readline()
                try:
                    _, u, pw = base64.b64decode(resp).decode("utf-8").split("\0")
                except Exception:
                    ln.send("501 5.5.2 Cannot Decode response")
                    continue
            elif mech == "LOGIN":
                ln.send("334 VXNlcm5hbWU6")
                u = base64.b64decode(ln.readline() or "").decode("utf-8", "replace")
                ln.send("334 UGFzc3dvcmQ6")
                pw = base64.b64decode(ln.readline() or "").decode("utf-8", "replace")
            elif auth_hook:
                u = auth_hook(ln, mech, a[2] if len(a) > 2 else None, p)
                if u:
                    user = u
                continue
            else:
                ln.send("504 5.7.4 Unrecognized authentication type")
                continue
            r = check_password(u, pw)
            if r == "ok":
                user = u
                ln.send(p["ok"])
            else:
                ln.send(p[r] if r in p else p["bad"])
        elif verb == "MAIL":
            if not user:
                ln.send(p["need_auth"])
                continue
            sender = line[10:]
            rcpts = []
            ln.send("250 2.1.0 OK g4test0001 - gsmtp")
        elif verb == "RCPT":
            rcpts.append(line[8:])
            ln.send("250 2.1.5 OK g4test0001 - gsmtp")
        elif verb == "DATA":
            ln.send("354  Go ahead g4test0001 - gsmtp")
            body = []
            while True:
                l2 = ln.readline()
                if l2 is None:
                    return
                if l2 == ".":
                    break
                body.append(l2[1:] if l2.startswith("..") else l2)
            os.makedirs(os.path.join(DIR, "sent"), exist_ok=True)
            stat("sent")
            with open(os.path.join(DIR, "sent", "%d.eml" % int(time.time() * 1000)), "w") as f:
                f.write("X-Fake-From: %s\nX-Fake-To: %s\nX-Fake-User: %s\n" % (sender, " ".join(rcpts), user))
                f.write("\n".join(body) + "\n")
            ln.send(p["sent"])
        elif verb == "RSET":
            ln.send("250 2.1.5 Flushed g4test0001 - gsmtp")
        elif verb == "NOOP":
            ln.send("250 2.0.0 OK g4test0001 - gsmtp")
        elif verb == "QUIT":
            ln.send("221 2.0.0 closing connection g4test0001 - gsmtp")
            return
        else:
            ln.send("502 5.5.1 Unrecognized command. g4test0001 - gsmtp")


# ---- Listening ----

def server_ctx():
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    c.load_cert_chain(os.path.join(DIR, "server.pem"), os.path.join(DIR, "server.key"))
    return c


def listen(port, handler, tls_from_start=True):
    ctx = server_ctx()
    s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", port))
    s.listen(16)

    def one(c):
        try:
            c.settimeout(120)
            if tls_from_start:
                c = ctx.wrap_socket(c, server_side=True)
                handler(c)
            else:
                handler(c, ctx)
        except Exception as e:  # a client going away mid-way is normal here
            log("connection ended:", type(e).__name__, e)
        finally:
            try:
                c.close()
            except Exception:
                pass

    def loop():
        while True:
            c, _ = s.accept()
            threading.Thread(target=one, args=(c,), daemon=True).start()

    threading.Thread(target=loop, daemon=True).start()


# ---- The token server ----

def http_session(c):
    ln = Line(c)
    req = ln.readline()
    if not req:
        return
    headers = {}
    while True:
        h = ln.readline()
        if h is None:
            return
        if not h:
            break
        k, _, v = h.partition(":")
        headers[k.strip().lower()] = v.strip()
    body = ln.read(int(headers.get("content-length", "0"))) or b""
    method, target, _ = req.split(" ", 2)
    url = urllib.parse.urlsplit(target)
    q = dict(urllib.parse.parse_qsl(url.query))
    form = dict(urllib.parse.parse_qsl(body.decode())) if method == "POST" else {}

    def answer(status, obj=None, location=None, text=None):
        data = json.dumps(obj).encode() if obj is not None else (text or "").encode()
        head = "HTTP/1.1 %d %s\r\n" % (status, {200: "OK", 302: "Found", 400: "Bad Request", 401: "Unauthorized",
                                                   404: "Not Found"}.get(status, "?"))
        if location:
            head += "Location: %s\r\n" % location
        head += "Content-Type: %s\r\nContent-Length: %d\r\nConnection: close\r\n\r\n" % (
            "application/json" if obj is not None else "text/html", len(data))
        c.sendall(head.encode() + data)

    parts = url.path.strip("/").split("/")
    log("http", method, url.path)
    if parts[0] == "admin":
        with OLOCK:
            if parts[1] == "mode":
                OAUTH["mode"] = q.get("m", "consent")
            elif parts[1] in ("expire", "revoke"):
                for t in OAUTH["access"].values():
                    if t["user"].lower() == q.get("user", "").lower():
                        t["until"] = 0
                if parts[1] == "revoke":
                    for t in OAUTH["refresh"].values():
                        if t["user"].lower() == q.get("user", "").lower():
                            t["revoked"] = True
            answer(200, dict(OAUTH["stats"], mode=OAUTH["mode"]))
        return
    if len(parts) != 2 or parts[0] not in CLIENTS:
        answer(404, {"error": "not_found"})
        return
    svc, what = parts
    cl = CLIENTS[svc]
    if what == "authorize" and method == "GET":
        stat("authorize")
        ru = q.get("redirect_uri", "")
        problems = []
        if q.get("client_id") != cl["id"]:
            problems.append("client_id")
        if not (ru.startswith("http://127.0.0.1:") if svc == "google" else ru.startswith("http://localhost:")):
            problems.append("redirect_uri")
        if q.get("response_type") != "code":
            problems.append("response_type")
        if q.get("code_challenge_method") != "S256" or len(q.get("code_challenge", "")) != 43:
            problems.append("pkce")
        if q.get("scope") != cl["scope"]:
            problems.append("scope")
        if not q.get("state"):
            problems.append("state")
        if svc == "google" and q.get("access_type") != "offline":
            problems.append("access_type")
        if problems:
            log("authorize refused:", problems)
            answer(400, text="<p>Error 400: invalid_request (%s)</p>" % " ".join(problems))
            return
        mode = OAUTH["mode"]
        if mode == "hang":
            answer(200, text="<p>Sign in (this test page waits for ever)</p>")
            return
        if mode == "slow":
            time.sleep(6)
        sep = "&" if "?" in ru else "?"
        if mode == "deny":
            answer(302, location=ru + sep + urllib.parse.urlencode({"error": "access_denied", "state": q["state"]}))
            return
        code = "4/0fake-" + secrets.token_urlsafe(16)
        with OLOCK:
            OAUTH["codes"][code] = {"user": q.get("login_hint", "nobody@example.com"), "svc": svc,
                                    "challenge": q["code_challenge"], "redirect": ru, "used": False}
        answer(302, location=ru + sep + urllib.parse.urlencode({"state": q["state"], "code": code, "scope": cl["scope"]}))
        return
    if what == "token" and method == "POST":
        if form.get("client_id") != cl["id"] or (cl["secret"] and form.get("client_secret") != cl["secret"]) or \
                (not cl["secret"] and "client_secret" in form):
            answer(401, {"error": "invalid_client", "error_description": "The OAuth client was not found."})
            return
        g = form.get("grant_type")
        with OLOCK:
            if g == "authorization_code":
                cd = OAUTH["codes"].get(form.get("code", ""))
                v = form.get("code_verifier", "")
                ch = base64.urlsafe_b64encode(hashlib.sha256(v.encode()).digest()).decode().rstrip("=")
                if not cd or cd["used"] or cd["svc"] != svc or cd["redirect"] != form.get("redirect_uri") or \
                        ch != cd["challenge"] or not 43 <= len(v) <= 128:
                    OAUTH["stats"]["bad_state_or_pkce"] += 1
                    answer(400, {"error": "invalid_grant", "error_description": "Bad Request"})
                    return
                cd["used"] = True
                OAUTH["stats"]["code"] += 1
                answer(200, new_tokens(cd["user"], svc))
                return
            if g == "refresh_token":
                r = OAUTH["refresh"].get(form.get("refresh_token", ""))
                if not r or r["revoked"] or r["svc"] != svc:
                    OAUTH["stats"]["refused_refresh"] += 1
                    d = "Token has been expired or revoked." if svc == "google" else \
                        "AADSTS70000: The provided value for the 'refresh_token' is not valid.\r\nTrace ID: 0f00 " \
                        "Correlation ID: 0f00 Timestamp: 2026-12-18 07:00:00Z"
                    obj = {"error": "invalid_grant", "error_description": d}
                    if svc == "microsoft":
                        obj.update({"error_codes": [70000], "timestamp": "2026-12-18 07:00:00Z", "trace_id": "0f00",
                                    "correlation_id": "0f00", "error_uri": "https://login.microsoftonline.com/error?code=70000"})
                    answer(400, obj)
                    return
                OAUTH["stats"]["refresh"] += 1
                answer(200, new_tokens(r["user"], svc, refresh=form["refresh_token"]))
                return
        answer(400, {"error": "unsupported_grant_type"})
        return
    answer(404, {"error": "not_found"})


def main():
    listen(12993, lambda c: imap_session(c, "gmail", imap_bearer("gmail")))
    listen(12465, lambda c: smtp_session(c, "gmail", smtp_bearer("gmail")))
    listen(12994, lambda c: imap_session(c, "yahoo"))
    listen(12466, lambda c: smtp_session(c, "yahoo"))
    listen(12995, lambda c: imap_session(c, "outlook", imap_bearer("outlook")))
    listen(12587, lambda c, ctx: smtp_session(c, "outlook", smtp_bearer("outlook"), starttls_ctx=ctx), tls_from_start=False)
    listen(12996, lambda c: imap_session(c, "bearer", imap_bearer("bearer")))
    listen(12467, lambda c: smtp_session(c, "bearer", smtp_bearer("bearer")))
    listen(12443, http_session)
    log("listening")
    print("fake providers listening", flush=True)
    while True:
        time.sleep(3600)


if __name__ == "__main__":
    main()
