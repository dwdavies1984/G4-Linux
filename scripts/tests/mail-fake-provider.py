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

After logging in there is a small mailbox (Gmail's folder names, the Inbox empty), enough
for Mail to sync and idle; it isn't Gmail's whole IMAP.

The people are fictional; their passwords are in USERS below (test values only).

  mail-fake-provider.py DIR      (DIR: ca.pem, server.pem, server.key; logs and mail sent
                                  go there too)
"""
import base64
import os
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


EXTRA = []   # (more listeners: mail-fake-provider's OAuth part adds itself here)


def main():
    listen(12993, lambda c: imap_session(c, "gmail"))
    listen(12465, lambda c: smtp_session(c, "gmail"))
    listen(12994, lambda c: imap_session(c, "yahoo"))
    listen(12466, lambda c: smtp_session(c, "yahoo"))
    for f in EXTRA:
        f()
    log("listening")
    print("fake providers listening", flush=True)
    while True:
        time.sleep(3600)


if __name__ == "__main__":
    main()
