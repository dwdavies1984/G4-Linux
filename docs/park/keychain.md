# The login keychain (Passwords)

G4 Linux's own login keychain: one encrypted store per person, unlocked at login with the
login password, as the Mac's login keychain is. No new libraries: OpenSSL for the
cryptography, SQLite for the store, PAM (already there) for "show".

## Pieces (apps/keychain, package g4linux/keychain)

- `g4-keychaind`: the session's keychain service, one per login, running as the person.
  It holds the master key and is the only program that opens the store.
- `g4-keychain`: a command for scripts and tests: status, unlock, lock, list, get, set,
  delete, passwd. Secrets come and go on standard input and output only.
- `kc-client.c` and `kc-client.h`: the client, plain C. Mail, Calendar, Contacts, Settings,
  and the Passwords app link it in.
- `apps/passwords`: the Passwords app, like Keychain Access (stage 3).

## Cryptography (OpenSSL only)

- **Master key:** 32 random bytes (RAND_bytes), made once when the keychain is made.
- **Key from the password:** scrypt (EVP_KDF "SCRYPT") with r=8, p=1 and a 16-byte random
  salt. N is tuned when the keychain is made, to about 0.5 s on that Mac. N=2^12 is timed,
  scaled to 0.5 s and rounded to a power of two, then kept between 2^13 (8 MiB) and 2^15
  (32 MiB). N, r and p are stored with the salt, so they can be retuned at a re-wrap.
- **Wrapping:** AES-256-GCM, with a fresh random 96-bit nonce each time anything is sealed.
  - The master key is sealed with the password's key; its AAD is "g4kc1 master".
  - Each secret is sealed with the master key; its AAD is "g4kc1", kind, service and account.
    A secret therefore can't be moved to another row, and its row's names can't be changed
    unnoticed.
  - A password change re-wraps the master key and nothing else.
- A wrong password fails GCM's tag check on the master key, so no separate password hash
  is stored.

## The store: ~/.local/share/g4linux/keychain.db (SQLite, mode 0600, folder 0700)

- `meta(k, v)` holds: version, kdf, salt, N, r, p, wrapped (nonce, ciphertext, tag), and
  migrated.
- `items(id, kind, service, account, label, created, modified, secret)`, unique on
  (kind, service, account).
  - The kinds are `web` (service = the site's origin), `mail` (Mail's account id) and
    `account` (Calendar and Contacts' account id).
  - Names are kept in the clear, so the list shows while locked, as on the Mac.
- Wi-Fi passwords aren't copied in: iwd keeps them (/var/lib/iwd, root's), and Passwords
  reads them through g4-settings-helper, which asks for his password (polkit).

## Login, lock, logout

- **At login:** g4-dm's session worker keeps an mlock'd copy of the typed password (the
  whole worker is already mlockall'd). After pam_open_session it starts g4-keychaind as
  the person, with the password on a pipe at its standard input. It writes the password,
  closes the pipe and zeroes its copy. The password is never in argv or the environment.
  The service is a descendant of the worker, so it is ended at logout like the rest of the
  session.
- **The service:** prctl(PR_SET_DUMPABLE, 0), so no core dumps and no ptrace by other
  programs of the same person. mlockall. The master key is zeroed on lock, SIGTERM and exit.
- **Automatic login:** there's no password, so the keychain starts locked. The first
  program to need it, or Passwords, asks for the password.
- **Clients:** a SOCK_SEQPACKET socket, `$XDG_RUNTIME_DIR/g4-keychain`, mode 0600. Every
  connection is checked with SO_PEERCRED and refused unless its uid is the service's own.
- **Lock with the screen:** optional and off by default, as the Mac's login keychain stays
  unlocked.
- **Wrong passwords at unlock:** each costs the scrypt time, plus a 1 s pause after a
  failure.

## Password changes

- **Settings (passwd.c):** after passwd(1) succeeds, it asks the service to `passwd old new`.
- **Changed elsewhere** (root's passwd, the console): at the next login the master key
  won't unwrap. The service keeps the login password (mlock'd) and reports `mismatch`. At
  login, `g4-passwords --check-keychain` (from g4-session) offers two choices:
  - **Update Keychain Password:** asks for the old password and re-wraps with the new.
  - **Make New Keychain:** keeps the old file as keychain-renamed-DATE.db.

## Migration (on the first unlock)

- Mail's ~/.local/share/g4linux/mail/passwords ("id, tab, base64") becomes kind `mail`.
- Calendar and Contacts' ~/.config/g4linux/account-passwords ([Passwords] id=…) becomes
  kind `account`.
- Each old file is overwritten with zeros, fsync'd and removed, and `migrated` is set.
  Shredding is best effort: a journal or flash may still hold old blocks.
- After that, the apps ask the service, and use their old files only when no service runs.

## Known limits, for review

1. Any program running as the person can ask for any secret. That's gnome-keyring's
   model; the Mac adds per-app access lists, and this doesn't.
2. "Show" in Passwords asks for the login password (PAM, through g4-lock-auth) as a check
   in the app's own window. It doesn't stop another program of the person's from asking the
   service directly.
3. At automatic login the keychain stays locked until the password is typed once.
4. The names in the store (sites, account ids) aren't encrypted.
