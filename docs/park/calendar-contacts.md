# Calendar and Contacts: parked 17 Dec 2026

Parked part way through writing Calendar's UI. Nothing is committed. No ebuild or `forge/overlay.sh` line exists yet, so no build picks up the new code and the tree builds as before. No Radicale or Xvfb was started.

## Done and verified (compiles, not yet run)

All of these compile `-Wall -Wextra` clean on the forge VM: x86-64, gcc 14, GTK 3.24, libical 3.0.20, libsoup 3.6.5. They haven't been built for PowerPC yet.

**apps/dav/**: shared by both apps; each package's tarball will carry a copy.
- `dav.h`: the shared interface.
- `accounts.c`:
  - Accounts live in `~/.config/g4linux/accounts.ini` (0600), shared by Calendar and Contacts.
  - Provider presets for iCloud, Fastmail, Google and Other.
  - Passwords go to libsecret behind `-DHAVE_LIBSECRET`, or to `~/.config/g4linux/account-passwords` (0600). The dialogs say plainly that this file isn't encrypted.
- `http.c`: the libsoup-3 WebDAV client, used with blocking calls in a sync thread.
  - Discovery: the principal, then the home-set, then `/.well-known`, then the collections.
  - Listing, multiget (falls back to GET), PUT with If-Match / If-None-Match, DELETE, MKCALENDAR and PROPPATCH. XML is read with libxml2 (NONET).
  - Security:
    - The password goes only to the account's host, plus `.icloud.com`, `.fastmail.com` and Google's hosts.
    - It is sent over https only, except to a loopback host or after the person agrees to plain http.
    - Redirects are followed by the client itself, and https never downgrades to http.
    - Replies are capped at 64 MB, and weak ETags are ignored.
- `sync.c`: two-way sync of vdir folders.
  - Each collection folder keeps a `.g4sync.ini` holding the ctag, plus each file's etag, SHA-1 and href.
  - When both sides changed an item, the server wins.
  - Calendars created, renamed or deleted here go to the server at the next sync.
  - A per-account `flock` stops the app and the daemon syncing one account at once.
  - Sync runs in a GTask thread, one at a time.
  - Also here: the `vdir_*` helpers and `vdir_root()`.
- `accounts-ui.c`: the provider chooser and the Add Account dialog. Sign-in is checked in a thread. The Accounts pane edits, removes and changes passwords.

**apps/calendar/**, written so far (each file compiles clean):
- `cal.h`
- `settings.c`
- `time.c`: Olson zones come from the system tzdata through GLib. It falls back to the file's VTIMEZONE, then to Windows zone names. The default zone is Pacific/Auckland.
- `store.c`:
  - vdir loading uses a per-calendar index in `~/.cache/g4linux/calendar`, read in idle slices.
  - Also: the file monitor, undo, new/save/delete/move, and `store_range`.
- `recur.c`:
  - RRULE expansion happens in the event's own zone's wall time, with EXDATE, RDATE and overrides.
  - "Only this event" and "this and future" edits and deletes. A future edit splits the series into a new UID.
  - VALARM helpers.
- `birthdays.c`: a read-only calendar built from Contacts' `.vcf` files.
- `io.c`: import (split per UID, existing UIDs replaced) and export, with their dialogs.
- `window.c`:
  - The toolbar, the sidebar with coloured ticks and account headings, the title with ‹ Today ›, and search.
  - Background sync, the status line, the menu, keys and CSS (light/dark from theme colours).

## Not started

- `apps/calendar`: `grid.c` (Day/Week), `month.c`, `year.c` (also holds the mini-month), `editor.c` (the event popover, plus `ask_scope`, `delete_occ`, `move_occ`, `editor_*`), `prefs.c`, `daemon.c`, `main.c`, the Makefile, `g4-calendar.desktop` and the icon. Every function these must provide is declared in `cal.h`.
- **Contacts:** none of `apps/contacts` is written yet.
- **Tests:** none have run; no Radicale test, DST test, 5,000-event test or screenshots.

## Exact next steps

1. Write the missing Calendar files against `cal.h`.
2. Write `main.c`:
   - Behaviour: GtkApplication `org.g4linux.Calendar` with HANDLES_OPEN, calling `window_open_ics` for each file opened.
   - Startup: call `setlocale`, `settings_load`, `time_init` and `store_init`, in that order.
   - Command-line options:
     - `--daemon` runs `daemon_main` without `gtk_init`.
     - `--sync` runs `sync_now`.
     - `--list FROM TO` prints occurrences, for the DST and recurrence tests.
     - `--import FILE --calendar NAME`.
3. Write `daemon.c`:
   - Own `org.g4linux.CalendarAlerts`; exit if another copy owns it.
   - Each minute, fire VALARMs that fell due since the last check. Keep the last-check time in `~/.local/state/g4linux/calendar-alerts.ini`.
   - Show alerts with `org.freedesktop.Notifications.Notify`, with "Snooze" and "Open" actions; "Open" runs `g4-calendar`.
   - Run a background sync at each account's refresh interval.
   - Also handle VTODO alarms under `~/.local/share/g4linux/reminders` behind a setting, so one daemon can serve both apps (see below).
4. Write the Makefile in the style of `apps/text`, and build `../dav/*.c` into local `dav-*.o` objects.
   - Packages: gtk+-3.0, libical, libsoup-3.0, libxml-2.0, plus libsecret-1 when `LIBSECRET=1`.
5. Write Contacts in `apps/contacts`:
   - Its own vCard 3/4 parser and writer, which keeps unknown properties.
   - Three panes: groups (as KIND:group or X-ADDRESSBOOKSERVER-KIND group cards), the list with search, and the card, edited in place.
   - Pictures as PHOTO base64 at 256 px.
   - Import and export of `.vcf`.
   - CardDAV through `apps/dav`, with `SyncTarget{DAV_CARDDAV}`.
   - `g4-contacts --emails QUERY`, for Mail.
6. Write the test script `scripts/tests/calendar-app.sh`, modelled on `settings-app.sh`, on Xvfb (a new display number):
   - Run Radicale on 127.0.0.1 with throwaway test users. Radicale, libical-dev and libsecret-1-dev are already apt-installed in the forge VM.
   - Cover: a weekly event across the Pacific/Auckland DST change (5 Apr 2027 / 26 Sep 2027), an import of 5,000 events (timed both from a cold start and from the index), and screenshots to `out/catalina-apps/`.
7. Check the PowerPC build: `bin/forge br /var/db/repos/g4linux/.shchk/<script>.sh` (the scratch probes `caldeps.sh` and `caldeps2.sh` are already there).
8. Write the ebuilds `overlay/g4linux/calendar/calendar-1.ebuild` and `contacts/contacts-1.ebuild`, modelled on `terminal-1`.
   - IUSE=keyring for libsecret.
   - DEPEND: dev-libs/libical, net-libs/libsoup:3.0, dev-libs/libxml2, x11-libs/gtk+:3.
   - Use `S=${WORKDIR}/calendar`.

## Packages

- **Build root:** has libical 3.0.20 (it uses the system zoneinfo), libsoup 3.6.6, glib-networking, libxml2 2.15.4 and timezone-data 2026f.
- **Missing:** `app-crypt/libsecret`, and any Secret Service provider such as gnome-keyring. Without them, passwords use the 0600 file.

## Integration changes still needed (proposed, not made)

- **`forge/overlay.sh`:**
  - Let `pack()` take extra directories (`shift 4`, then `tar ... "$dir" "$@"`).
  - Add `pack g4linux/calendar "g4-calendar-@PV@.tar.gz" "$ROOT/apps" calendar dav` and the matching contacts line.
- **`branding/desktop/g4-session`:** after the `g4-files --daemon` line, add `command -v g4-calendar >/dev/null && g4-calendar --daemon > /dev/null 2>&1 &`.
- **`branding/desktop/mimeapps.list`:** `text/calendar=g4-calendar.desktop`, `text/vcard=g4-contacts.desktop`, `text/x-vcard=g4-contacts.desktop`.
- **Branding launchers and icons:**
  - `branding/desktop/applications/Calendar.desktop` and `Contacts.desktop`.
  - Icons drawn in `branding/art/apps/make-icons.py`. Meanwhile, each app installs `hicolor/scalable/apps/g4-calendar.svg` and `g4-contacts.svg`.
  - These need a branding bump.
- **`desktop-4.ebuild`:** add `g4linux/calendar` and `g4linux/contacts` once they've been tested.
- **Reminders:** suggest one daemon. `g4-calendar --daemon` fires both VEVENT and VTODO alarms, and Reminders does not run its own.
  - Reminders can reuse `apps/dav` with `SyncTarget{DAV_CALDAV, "VTODO", ~/.local/share/g4linux/reminders}` and the same vdir layout.
- **Mail:** address books are vdir folders under `~/.local/share/g4linux/contacts/<book>/`. Each has a `displayname` file and one vCard 3.0 or 4.0 per `.vcf`.
  - Mail can read the EMAIL lines there directly, or call `g4-contacts --emails QUERY` once it exists.

## Known limits

- **Google:** it accepts only OAuth for CalDAV/CardDAV, so app passwords are refused. The preset says so; OAuth isn't built.
- **TLS:** the client relies on libsoup's default certificate checks, which haven't been tested against a self-signed server.
