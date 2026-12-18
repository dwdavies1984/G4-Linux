# Mail (g4-mail): status 2026-12-17

Mail is a working email program in Catalina's three-column layout, with our own icons and words. It
builds with no warnings for x86-64 (the VM) and for PowerPC (the build root, WebKitGTK 2.52.6,
OpenSSL 4.1.1). The 83 unit tests pass on both. It has been tested end to end against a local Dovecot and
submission server. Nothing is committed (the engine is in d206c5d; everything since is uncommitted).

## Files
- **apps/mail:** about 15,000 lines of C.
  - The engine: util, mime, build, tls, imap, smtp, store, sync, account.
  - The window: main, icons, window, viewer, compose, prefs, notify, contacts.
  - The tests: test.c. The program files: g4-mail.desktop and the Makefile (`WEBKIT=0|1`, `LIBSECRET=0|1`,
    `make check`).
- **overlay/g4linux/mail:** mail-1.ebuild (`IUSE="+webkit keyring"`) and metadata.xml. forge/overlay.sh has a
  pack line after g4-dm's.
- **scripts/tests:**
  - mail-server.sh: a private Dovecot 2.4 on 10143/10993, submission on 10465/10587, a bad-certificate
    IMAPS on 11993 and a stand-in ISPDB on 10443, all under /tmp/g4mail/srv.
  - mail-submit.py: the submission server.
  - mail-gen.py: the test mailboxes, all fictional: a small lifelike one and 20,000 messages.
  - mail-app.sh: the GUI harness, on its own display :161, which it refuses to share.
- **Scratch scripts:** overlay/.shchk/mail (ppc.sh, ppc-server.sh, servertest.sh, ui-*.sh, privacy.sh).
- **Screenshots:** out/mail/01–36.

## Verified
- **IMAP:**
  - TLS 1.3 with X25519MLKEM768 (post-quantum), on IMAPS and STARTTLS, x86 (OpenSSL 3.5) and PowerPC
    (OpenSSL 4.1.1).
  - A bad certificate is refused before anything is sent and described in the sheet. Connect works only
    after "Always trust" is ticked, which pins that SHA-256 for host:port in a 0600 file. Tested in the
    window.
- **SMTP:** 465 and 587 STARTTLS. A reply sent from the window is well-formed: RFC 2047 names, the
  References chain, quoted-printable.
- **Account setup through the sheet:** Other, then the stand-in ISPDB, which skips the plain-text server.
  It logs in with a non-ASCII password and stores the password at 0600.
- **IDLE:** new mail shows within about a second. A notification goes to org.freedesktop.Notifications
  (sender and subject only). The Dock badge goes out as com.canonical.Unity.LauncherEntry "Update"
  (count, count-visible).
- **20,000 messages:**
  - On x86, all headers took 2.8 s (the first 400 in 0.27 s), and grouping into conversations took 11 ms
    in the engine.
  - In the window, the list of 13,986 conversations takes 27 ms to build, End and draw takes 0.44 s, and a
    search over 20,000 takes 21 ms.
  - Mail uses 91 MB resident without WebKit.
  - On PowerPC under qemu, the sync took 13.7 s (the first 400 in 0.75 s).
- **HTML:**
  - In WebKit, JavaScript is off (both settings) and the meta refresh and the link were never followed.
  - The remote-content filter let 0 requests through until Load Remote Content, then exactly the
    stylesheet, pixel and background.
  - cid: pictures are served from the message.
- **Attachments:** they open from a 0700 runtime folder and Save All writes to Downloads, correctly
  decoded. Programs and scripts are only ever saved, never opened.
- **Writing:** reply, `--attach` handed to the running Mail, and `mailto:` (subject and body taken;
  attach= ignored). Drafts are saved to the server (Ctrl-S, autosave every 30 s, on close) and open again
  with Edit. Address completion works from Contacts' vCards.
- **The window:** threads, search (local, plus the server's TEXT search), delete to Trash, flags, dark
  appearance, and Preferences (five tabs).

## App passwords (2026-12-18)
Google, Yahoo, iCloud and Fastmail take only app passwords from mail programs. Mail now says so before
anything is tried, and again whenever one of them refuses:
- **Adding an account:** once the address (or the provider chosen) is one of those, the form shows why ("Google
  needs an app password for Mail. Your normal Google password won’t work here."), three steps, a button that
  opens the provider's page in the default browser (Google's: https://myaccount.google.com/apppasswords), and
  the field becomes App Password. An address at your own domain whose mail Google keeps switches to the same
  form after the first refusal.
- **Later refusals:** `password_sheet()` shows the same sheet for those accounts, whatever the refusal: Gmail's
  `[ALERT] Application-specific password required`, `[AUTHENTICATIONFAILED] Invalid credentials`,
  `[ALERT] Please log in via your web browser`, SMTP's 534 5.7.9 and 535 5.7.8, and Yahoo's equivalents.
  An "other" account typed in by hand at imap.gmail.com counts as Google's.
- **Pasting:** the spaces Google shows the password with (and non-breaking ones) are taken out; Google's and
  Fastmail's must then be 16 characters, else the sheet says it isn't an app password.
- **IMAP:** `[ALERT]` with words about logging in now counts as a sign-in problem (MAIL_ERR_AUTH).
- **Tests:** scripts/tests/mail-fake-provider.py answers logging in as Gmail does, word for word (and as
  Yahoo does); scripts/tests/mail-app-password.sh runs `mail-test apppw` against it (25 checks, by IMAP,
  SMTP and the worker). In the window (mail-app.sh with `G4MT_CA`): the sheet, a pasted normal password
  caught, the app password with spaces signing in, and the button opening Google's page.

## Signing in with Google and Microsoft (2026-12-18)
Built and tested against stand-ins; waiting only for G4 Linux's own registrations, which Dylan makes
(docs/park/mail-oauth.md has the steps and how it works).
- **What it is:** OAuth 2.0 in the default browser, with PKCE and a 127.0.0.1 loopback (oauth.c).
  - Tokens come over Mail's own TLS. The refresh token goes in the login keychain; access tokens stay in
    memory.
  - XOAUTH2 for IMAP and SMTP, and OAUTHBEARER where only that is offered.
- **Adding an account:** "Sign in with Google…" and "Sign in with Microsoft…", then the "Finish signing in
  in Browser…" sheet, which has Cancel.
- **When a sign-in ends:** "Sign in to Google again".
- **oauth.conf ships empty:**
  - Google accounts keep the app-password sheet.
  - Outlook.com says its sign-in "arrives in an update".
- **Fixed on the way:**
  - imap_connect emptied the capability list before logging in, so Mail always used LOGIN and never
    AUTHENTICATE PLAIN or SASL-IR.
  - A sign-in thread's answer could run on that thread, which then joined itself; it is now always queued
    on the main loop.
- **Tests:** scripts/tests/mail-app-password.sh test runs `mail-test oauth` (43 checks) and
  `mail-test oauth-off` (4). The window's sheets are in out/mail/oauth-*.png.

## Bugs found and fixed while testing
- Unpadded base64 lost its end.
- UTF-16 with no BOM was read in the host's byte order.
- The certificate wasn't available to the sheet.
- WebKit's content rules can't use "|".
- A use-after-free in Load Remote Content.
- A prepared statement left mid-step kept a stale WAL snapshot (new mail wasn't visible).
- An account with no id yet crashed `account_by_id`.
- GTK passes NULL size pointers.
- Scroll position was lost on background updates.
- GLib's figure-space padding of hours.

## Not done / not checked
- **OAuth2:** built (above). What's left is G4 Linux's registrations with Google and Microsoft, which are
  Dylan's to make (docs/park/mail-oauth.md), and Google's verification, including a CASA assessment, before
  it's open to everyone. Yahoo's OAuth isn't done: app passwords work there.
- **The ebuild isn't test-built:** that needs `bin/forge overlay` (it rewrites every package's tarball and
  Manifest) and an emerge, neither of which I ran in the shared build root.
- **Not run on a G4:** neither real hardware nor the emulated G4. The memory of WebKit's web process on
  512 MB Macs needs looking at.
- **Untested paths:**
  - LIBSECRET=1;
  - clicking a notification (no notification server in the test);
  - servers without UIDPLUS (old drafts would stay) or without CONDSTORE (flags synced for the newest
    3,000 only);
  - sending from a provider that keeps its own Sent copy.
- **Missing features:**
  - rich-text writing and spelling;
  - rules, junk filtering, VIPs, muting;
  - folders: no creating or renaming, and no moving between accounts;
  - a stacked conversation view (one message at a time with a strip of the others).
- **Accounts:** Mail keeps its own (~/.config/g4linux/mail/accounts.conf), separate from apps/dav's
  accounts.ini.
