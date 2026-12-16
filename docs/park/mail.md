# Mail (g4-mail): parked 2026-12-17

Brief: a light email client for G4 Linux 27 "Tasman" (Minerale), laid out like Catalina's Mail (three columns:
out/reference/catalina/10-15-Catalina-{Light,Dark}-Mail{,-Preferences}.png), with our own icons and words.
Nothing is committed.

## Done and verified

- **Build root, checked read-only:** OpenSSL 4.1.1, libcurl 8.24 (imap/smtp, OpenSSL), webkit2gtk-4.1 2.52.6,
  sqlite 3.53.4, GTK 3.24.52, GLib 2.88, libnotify 0.8.9. There's **no libsecret, no keyring** (gnome-keyring
  or keepassxc) and no gmime. The probe is overlay/.shchk/mail/probe.sh.
- **apps/mail core, ~6,900 lines of C:** compiles warning-free with `-Wall -Wextra` natively in the VM
  (x86-64). It hasn't been built for PowerPC in the build root yet.
  - `mail.h` holds the shared declarations, including those for the parts not written yet.
  - `util.c`: dates (NZ style), RFC 5322 dates, modified UTF-7, random numbers, wiping.
  - `mime.c`: the MIME tree; base64 (its own decoder: no padding needed, junk stepped over, glued blocks),
    quoted-printable and uuencode; charsets with aliases and fallbacks; UTF-16/32 with no BOM read as
    big-endian whatever the CPU; RFC 2047 (words joined, multibyte split across words); RFC 2231 file names
    (paths stripped); addresses and groups; format=flowed; HTML as text; previews; spotting remote content.
  - `build.c`: outgoing messages. RFC 2047 headers folded to 78 columns, quoted-printable, base64
    attachments, RFC 2231 names, Bcc only in drafts and the Sent copy, no host or program name.
  - `tls.c`: TCP with time limits, a wake pipe and TLS 1.2+. The certificate is checked (SNI, host name,
    the system's authorities) before anything is sent. A refused certificate is described for the warning
    sheet. Exceptions pin one exact SHA-256 for one host:port (trusted-certificates). STARTTLS
    injection is refused. The summary reports the negotiated group and flags post-quantum (X25519MLKEM768).
  - `imap.c`: our own IMAP over OpenSSL. libcurl was not used: it has no IDLE, it returns raw text for
    custom commands, and it can't show a certificate. Covered: literals, LITERAL+, STARTTLS only (never
    plain text), AUTH PLAIN with SASL-IR or LOGIN, LIST-EXTENDED/STATUS/SPECIAL-USE, CONDSTORE SELECT,
    ESEARCH, FETCH of headers, structure, PREVIEW and partial bodies, STORE, MOVE (or COPY+EXPUNGE),
    APPEND with APPENDUID, and IDLE. The debug log redacts secrets and never logs message text.
  - `smtp.c`: submission on 465 or 587 (STARTTLS required). It sends `EHLO [127.0.0.1]`, uses AUTH
    PLAIN/LOGIN, checks SIZE and SMTPUTF8, and dot-stuffs.
  - `store.c`: a SQLite cache in ~/.local/share/g4linux/mail/cache.db (WAL, one connection per thread),
    with headers, threads (a hash of the root Message-ID) and the last 300 bodies.
  - `sync.c`: a worker thread and job queue per account, plus a separate IDLE connection. Big folders come
    in newest first, 400 at a time, with previews for the newest 2,000. It handles UIDVALIDITY changes,
    expunges and CONDSTORE flag changes. Each send runs in its own thread. Events go to the main loop.
  - `account.c`: accounts.conf; presets for iCloud, Google, Yahoo, Outlook.com, Fastmail and Spark/Xtra
    (send.xtra.co.nz:465, checked against Mozilla's ISPDB and Spark's page) and One NZ (Vodafone NZ closed
    its own mail, so these addresses are found by MX). Autoconfig runs HTTPS only: the domain's own
    config, then .well-known, then ISPDB, then MX, then a guess that must pass TLS. Passwords go to
    libsecret when built with `LIBSECRET=1` and a keyring is running. Otherwise they go in a 0600 file,
    and the setup sheet says plainly that the file isn't encrypted.
  - `test.c` (`make check`): **83 tests pass**, covering RFC 2047 in 8 charsets, encodings, MIME trees,
    nesting bombs, attachments, addresses, HTML, flowed text, a build-then-parse round trip and the IMAP
    parser. Two real bugs were found and fixed: unpadded base64 lost its tail, and BOM-less UTF-16 was
    read in the host's byte order.
- **VM:** dovecot-imapd 2.4.1, python3-aiosmtpd and socat are installed with apt. The system Dovecot is
  disabled and stopped. Nothing is left running.

## Written but not yet run

- `scripts/tests/mail-server.sh`: a private Dovecot 2.4 under /tmp/g4mail/srv on 10143/10993, a test CA,
  a self-signed "bad" IMAPS on 11993, and a stand-in ISPDB on 10443. **The Dovecot 2.4 config syntax is
  untested**: check it with `doveconf -c /tmp/g4mail/srv/dovecot.conf -n`.
- `scripts/tests/mail-submit.py`: aiosmtpd on 10465 (TLS) and 10587 (STARTTLS). It delivers by LMTP and
  keeps a copy of each message in received/.
- `scripts/tests/mail-gen.py`: two mailboxes, all fictional. `aroha@g4test.nz` is a small lifelike one
  (threads, HTML with remote pictures, attachments, Māori, Japanese and Russian). `kiri@g4test.nz` has
  20,000 messages.

## Next steps, in order

1. `bin/forge run scripts/tests/mail-server.sh setup && … start`, and fix the Dovecot config until it runs.
2. In the VM, set `SSL_CERT_FILE=/tmp/g4mail/srv/ca.pem` and `G4_MAIL_TEST_PASSWORD=…`, then run each:
   - `mail-test imap localhost 10993 tls aroha@g4test.nz`, and the same on 10143 with starttls;
   - the bad-certificate check on port 11993, which must fail with code MAIL_ERR_CERT and a description;
   - `mail-test smtp localhost 10465 tls …` and 10587 starttls;
   - `mail-test sync localhost 10993 kiri@g4test.nz` for timing on 20k messages;
   - `mail-test idle …` while sending to it;
   - `G4_MAIL_ISPDB=https://localhost:10443/v1.1/ mail-test autoconfig x@g4test.nz`, which must skip the
     plain-text server.
3. Build for PowerPC in the build root through overlay/.shchk (warning-free, no emerging), and run
   `mail-test mime` there under qemu (QEMU_CPU=7447a) for the big-endian check.
4. Write the window (≈4–5k lines). The plan is in mail.h:
   - `main.c`: GtkApplication org.g4linux.Mail; CSS for light and dark matching Catalina; umask 077;
     `mailto:` handling.
   - `icons.c`: cairo line icons (get mail, compose, archive, trash, junk, reply, reply all, forward, flag,
     move, sidebar, filter, send, attach, mailbox icons).
   - `window.c`:
     - Toolbar: Get Mail, Compose, Archive, Trash|Junk, Reply|Reply All|Forward, Flag, Move to…, Search.
     - Favourites bar: Mailboxes, Inbox, Sent, Drafts (n).
     - Sidebar: a GtkTreeStore with count pills, unified Inbox, account sections.
     - Message list: a paged LIST_ONLY GtkTreeModel over an in-memory order array with fixed-height rows,
       and a custom cell renderer (sender, date, subject, two lines of preview, unread dot, flag, clip,
       thread count). It has "Sort by Date ⌄" and a filter. Search is local LIKE, then server UID SEARCH TEXT.
     - The title reads "Inbox (n messages, n unread)".
   - `viewer.c`: a header with an initials avatar and a Details link; a remote-content banner; one shared
     WebKitWebView with JavaScript off, a content filter blocking http/https/ftp/ws, the `cid:` scheme,
     an ephemeral context, the sandbox when bwrap exists, and links opening outside. Plain text uses a
     GtkTextView with coloured quote levels. Attachments open via $XDG_RUNTIME_DIR/g4-mail (0600) or save
     to Downloads. Messages are marked read on view.
   - `compose.c`: To/Cc/Bcc/Subject/From with completion from the cache, plain text, signatures,
     reply/reply all/forward (attachments carried), drafts saved to the server every 30 s, replacing the
     old one by UID, and a Sent copy unless the server keeps its own.
   - `prefs.c`: Catalina-style tabs (General, Accounts, Viewing, Composing, Signatures); the account
     sheet (provider list, then name, address and password, then manual fields); the certificate sheet
     (Trust is only enabled by a tick after Show Certificate); the account info sheet showing the TLS
     summary.
   - `notify.c`: org.freedesktop.Notifications over GDBus (default action opens the message), and the Dock
     badge through `com.canonical.Unity.LauncherEntry` Update {count, count-visible}.
5. Add g4-mail.desktop (Name=Mail, MimeType=x-scheme-handler/mailto), set `UI` and `all: g4-mail` in the
   Makefile, run the GUI tests (scripts/tests/mail-app.sh in the style of settings-app.sh, with Xvfb, g4-wm
   and the build root's G4 theme, WhiteSur and Inter), and take screenshots to out/mail/ (light, dark,
   Preferences, compose, certificate sheet, 20k list).

## Integration changes still needed (none made)

- `overlay/g4linux/mail/mail-1.ebuild` and `metadata.xml`, modelled on terminal-1, with IUSE="+webkit keyring".
  Depends on gtk+:3, dev-db/sqlite, dev-libs/openssl, net-misc/curl, webkit-gtk:4.1 (webkit) and
  app-crypt/libsecret (keyring).
- forge/overlay.sh: `pack g4linux/mail "g4-mail-@PV@.tar.gz" "$ROOT/apps" mail`.
- A metapackage: probably web-3, which already has WebKit, or apps-5.
- shell/dock.conf: a Mail entry, and a `mail` line in icons-1.ebuild's Dock list (WhiteSur `mail-client`
  or `internet-mail`).
- branding/desktop/mimeapps.list: `x-scheme-handler/mailto=g4-mail.desktop`.
- **g4-shell's Dock badge:** subscribe to `com.canonical.Unity.LauncherEntry` `Update` signals on the
  session bus (`app_uri` "application://g4-mail.desktop", a{sv} with "count" (x) and "count-visible" (b)),
  map the desktop file to the Dock item, draw a red badge at the icon's top right, and clear it when the
  sender's bus name goes away.
- **For a keyring:** app-crypt/libsecret plus a Secret Service (gnome-keyring, or keepassxc), unlocked at
  login through pam_gnome_keyring in g4-dm. Until then passwords live in the 0600 file.
- **OAuth2 (Outlook.com needs it; Google and Yahoo would prefer it):**
  - our own client IDs (Google's restricted scope needs verification and a CASA assessment);
  - a browser flow with a loopback redirect and PKCE;
  - token storage and refresh;
  - SASL XOAUTH2 or OAUTHBEARER in imap.c and smtp.c.
- **Security note for review:** WebKitGTK 2.52.6 has known CVEs (it's the last version that works
  big-endian). Mail keeps JavaScript off and remote loads blocked, which removes most of that exposure.
