#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A submission server for Mail's tests (see mail-server.sh): SMTPS on 10465 and
SMTP with STARTTLS required on 10587, AUTH PLAIN/LOGIN against the test accounts,
delivery to the local Dovecot by LMTP, and a copy of each message as received in
SRV/received/ so tests can look at exactly what Mail sent."""
import asyncio, os, smtplib, ssl, sys, time
from aiosmtpd.controller import Controller
from aiosmtpd.smtp import AuthResult, LoginPassword

S = sys.argv[1]
USERS = {}
for line in open(os.path.join(S, "users"), encoding="utf-8"):
    user, pw = line.split(":")[0], line.split(":")[1]
    USERS[user] = pw.replace("{PLAIN}", "")


def auth(server, session, envelope, mechanism, data):
    if isinstance(data, LoginPassword):
        u, p = data.login.decode(), data.password.decode()
        if USERS.get(u) == p:
            return AuthResult(success=True)
    return AuthResult(success=False, handled=False)


class Handler:
    async def handle_RCPT(self, server, session, envelope, address, rcpt_options):
        envelope.rcpt_tos.append(address)
        return "250 OK"

    async def handle_DATA(self, server, session, envelope):
        n = len(os.listdir(os.path.join(S, "received")))
        with open(os.path.join(S, "received", "%04d.eml" % n), "wb") as f:
            f.write(b"X-Test-Envelope-From: %s\r\nX-Test-Envelope-To: %s\r\n" % (
                envelope.mail_from.encode(), ",".join(envelope.rcpt_tos).encode()))
            f.write(envelope.original_content)
        local = [r for r in envelope.rcpt_tos if r in USERS]
        if local:
            with smtplib.LMTP(os.path.join(S, "run", "lmtp")) as l:
                l.sendmail(envelope.mail_from, local, envelope.original_content)
        print(time.strftime("%H:%M:%S"), "message from", envelope.mail_from, "to", envelope.rcpt_tos, flush=True)
        return "250 Message accepted"


ctx = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH)
ctx.load_cert_chain(os.path.join(S, "server.pem"), os.path.join(S, "server.key"))
common = dict(authenticator=auth, auth_required=True, hostname="127.0.0.1")
smtps = Controller(Handler(), port=10465, ssl_context=ctx, auth_require_tls=False, **common)
starttls = Controller(Handler(), port=10587, tls_context=ctx, require_starttls=True, auth_require_tls=True, **common)
smtps.start()
starttls.start()
print("submission on 10465 (TLS) and 10587 (STARTTLS)", flush=True)
try:
    while True:
        time.sleep(3600)
finally:
    smtps.stop()
    starttls.stop()
