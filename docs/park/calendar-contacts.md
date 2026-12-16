# Calendar and Contacts: done, 17 Dec 2026 (not committed)

Both apps are written and build warning-free:
- x86-64, gcc 14, at -O2.
- PowerPC, gcc 16, in the build root.
- From their own packed tarballs.

They're tested on the forge VM against a local Radicale, with made-up test users (alice, bob) only.

## Verified

- **CalDAV sync** (`scripts/tests/calendar-sync.sh`): 19 of 19 pass. The checks cover:
  - a wrong password is reported;
  - the password file is 0600, and no password goes in accounts.ini;
  - the server's calendars come down;
  - local events go up, keeping their repeats;
  - changes both ways, and deletes both ways;
  - a conflict keeps the server's copy;
  - a calendar made here is made on the server (MKCALENDAR);
  - a fresh computer gets the same events;
  - an unchanged account fetches nothing;
  - plain http to another host is refused;
  - a sync cut short carries on, with nothing doubled.
- **5,000 events:**
  - Import: 1.4 s.
  - Opening the calendar and listing a month: 0.25 s cold (every file parsed), 0.09 s from the index.
  - Upload to Radicale: about 40 min. It's one PUT per event, as CalDAV requires; nearly all of the time is Radicale slowing down as the collection grows.
  - Upload interrupted at about 4,940, then resumed: completed, with nothing doubled.
  - A fresh download of all 5,406 items: 8.7 s.
  - An unchanged sync: 0.7 s (0.6 s of it Radicale).
- **CardDAV sync** (`scripts/tests/contacts-sync.sh`): 12 of 12 pass. The checks cover:
  - a card put on the server comes down, and changes and deletes go both ways;
  - lines Contacts doesn't show (X-SOCIALPROFILE) are kept;
  - birthdays reach Calendar: 29 February shows on the 28th in non-leap years, and a vCard 4 `--MMDD` birthday has no year.
- **Alerts** (`scripts/tests/calendar-alerts.sh`, with a stand-in notification service): 11 of 11 pass. The checks cover:
  - an alert missed while the computer was off is given when the helper starts;
  - one long over isn't;
  - Snooze, and Show (which runs `g4-calendar --show`);
  - an alert due now arrives on time;
  - a repeating event's alert;
  - a reminder's alert from the same helper (libg4reminders);
  - only one helper runs at a time;
  - nothing is given twice, even after a restart.
- **Repeats, DST and undo** (`g4-calendar --self-test`): 15 of 15 pass on x86-64 and on big-endian PowerPC. The checks cover:
  - only this event, this and all future (split into a new UID), deleting either;
  - undo;
  - files written with TZID and a VTIMEZONE.
- **DST:**
  - A weekly 9 am event stays at 9 am across 4 April 2027, and a daily one across 26 September 2027.
  - A New York 9 am call moves 03:00 → 02:00 → 01:00 NZ time as the US, then NZ, change.
  - A UTC event that spans the change ends at 02:30 NZST.
  - The PowerPC and x86-64 listings are identical.
- **UI** (`scripts/tests/calendar-screens.sh`): drag to create, the popover, adding an account through the Settings dialog, and Contacts' edit round trip. Screenshots are in `out/catalina-apps/` (cal-*, contacts-*, icons.png).

## Integration changes for the coordinator (shared files: not made)

- **`g4-session`**, after the `g4-files --daemon` line:

      # Calendar's helper: alerts for events and reminders, and syncing calendars and
      # contacts in the background (it gives Reminders' alerts too).
      command -v g4-calendar >/dev/null && g4-calendar --daemon > /dev/null 2>&1 &

- **`mimeapps.list`:**
  - `text/calendar=g4-calendar.desktop`
  - `application/ics=g4-calendar.desktop`
  - `text/vcard=g4-contacts.desktop`
  - `text/x-vcard=g4-contacts.desktop`
- **`menu.conf`**, in `[Writing and Pictures]`: `Calendar=g4-calendar` and `Contacts=g4-contacts`.
- **`dock.conf`**: `[Calendar]` (`Icon=calendar`, `Exec=g4-calendar`, `Match=g4-calendar;`) and `[Contacts]` (`Icon=contacts`, `Exec=g4-contacts`, `Match=g4-contacts;`).
- **`desktop-4`**: add `g4linux/calendar` and `g4linux/contacts`.
- **Branding bump**: `/Applications/Calendar.desktop` and `Contacts.desktop`, and the Dock pictures `branding/art/apps/dock/{calendar,contacts}.png` (already generated).

## Not done

- **Google:** it needs OAuth, so app passwords are refused; this is said in the dialog.
- **Real accounts:** no real iCloud or Fastmail accounts were used, as asked.
- **Calendar:** attendees and invitations; editing a second alert or a "Custom" repeat rule (both are kept); webcal subscriptions.
- **Contacts:** making a new address book on a server; "My Card".
- **Speed on a real G4:** not measured.
