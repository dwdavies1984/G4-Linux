#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Test calendars for Calendar (g4-calendar): made-up events only.

    calendar-data.py dst OUT.ics       repeats across New Zealand's daylight-saving changes
    calendar-data.py big OUT.ics N     N events over two years (for speed)
    calendar-data.py week OUT.ics DAY  a pleasant week for screenshots, from DAY (YYYY-MM-DD)
    calendar-data.py contacts DIR N    N made-up vCards (some with birthdays) in DIR
"""
import datetime as dt
import random
import sys
import uuid

VTZ = """BEGIN:VTIMEZONE
TZID:Pacific/Auckland
BEGIN:DAYLIGHT
TZOFFSETFROM:+1200
TZOFFSETTO:+1300
TZNAME:NZDT
DTSTART:20070930T020000
RRULE:FREQ=YEARLY;BYMONTH=9;BYDAY=-1SU
END:DAYLIGHT
BEGIN:STANDARD
TZOFFSETFROM:+1300
TZOFFSETTO:+1200
TZNAME:NZST
DTSTART:20080406T030000
RRULE:FREQ=YEARLY;BYMONTH=4;BYDAY=1SU
END:STANDARD
END:VTIMEZONE
"""


def cal(events):
    return ("BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//G4 Linux//Calendar tests//EN\r\n" +
            VTZ.replace("\n", "\r\n") + "".join(events) + "END:VCALENDAR\r\n")


def ev(uid, summary, start, end=None, extra="", tz="Pacific/Auckland", allday=False):
    lines = ["BEGIN:VEVENT", f"UID:{uid}", "DTSTAMP:20261201T000000Z", f"SUMMARY:{summary}"]
    if allday:
        lines.append(f"DTSTART;VALUE=DATE:{start:%Y%m%d}")
        lines.append(f"DTEND;VALUE=DATE:{(end or start + dt.timedelta(days=1)):%Y%m%d}")
    elif tz == "UTC":
        lines.append(f"DTSTART:{start:%Y%m%dT%H%M%S}Z")
        lines.append(f"DTEND:{end:%Y%m%dT%H%M%S}Z")
    else:
        lines.append(f"DTSTART;TZID={tz}:{start:%Y%m%dT%H%M%S}")
        lines.append(f"DTEND;TZID={tz}:{end:%Y%m%dT%H%M%S}")
    lines += [l for l in extra.split("\n") if l]
    lines.append("END:VEVENT")
    return "\r\n".join(lines) + "\r\n"


def dst(out):
    d = dt.datetime
    events = [
        # Mondays at 9 am, from before the April 2027 change (4 April) to after.
        ev("dst-weekly", "Weekly stand-up", d(2027, 3, 22, 9), d(2027, 3, 22, 9, 30), "RRULE:FREQ=WEEKLY;COUNT=6"),
        # Daily at 7 am across the September 2027 change (26 September), until 29 September.
        ev("dst-daily", "Morning run", d(2027, 9, 23, 7), d(2027, 9, 23, 7, 45),
           "RRULE:FREQ=DAILY;UNTIL=20270928T180000Z"),
        # A call made in New York (9 am there) on dates either side of both countries' changes.
        ev("ny-call", "Call with New York", d(2027, 3, 1, 9), d(2027, 3, 1, 10), "RRULE:FREQ=WEEKLY;COUNT=8",
           tz="America/New_York"),
        # Monthly on the 31st (months without one are skipped, as RFC 5545 says).
        ev("monthly-31", "Month-end report", d(2027, 1, 31, 16), d(2027, 1, 31, 17), "RRULE:FREQ=MONTHLY;COUNT=4"),
        # Yearly, all day.
        ev("anzac", "Anzac Day", d(2027, 4, 25), extra="RRULE:FREQ=YEARLY", allday=True),
        # Weekly with one date taken out and one moved.
        ev("piano", "Piano lesson", d(2027, 3, 3, 16), d(2027, 3, 3, 17),
           "RRULE:FREQ=WEEKLY;COUNT=5\nEXDATE;TZID=Pacific/Auckland:20270317T160000"),
        ev("piano", "Piano lesson (moved)", d(2027, 3, 25, 17), d(2027, 3, 25, 18),
           "RECURRENCE-ID;TZID=Pacific/Auckland:20270324T160000"),
        # A floating time and a UTC one.
        ev("utc", "Server window", d(2027, 4, 3, 13, 30), d(2027, 4, 3, 14, 30), tz="UTC"),
    ]
    open(out, "w", newline="").write(cal(events))


WORDS = ["Coffee", "Lunch", "Meeting", "Call", "Review", "Planning", "Dentist", "Gym", "Swim", "Yoga",
         "Book club", "Dinner", "Football", "Netball", "Rugby", "Choir", "Piano", "School pickup", "Haircut",
         "Standup", "Retro", "Workshop", "Interview", "Flight", "Ferry", "Market", "Walk", "Kayak", "Tramp"]
PLACES = ["Wellington", "Cuba Street", "Te Papa", "Oriental Bay", "Kelburn", "Petone", "Miramar", "", "", ""]


def big(out, n):
    random.seed(4)
    start = dt.datetime(2026, 1, 1, 0)
    events = []
    for i in range(n):
        day = start + dt.timedelta(days=random.randrange(730))
        if random.random() < 0.12:
            events.append(ev(f"big-{i}", random.choice(WORDS), day.date(), allday=True))
            continue
        s = day.replace(hour=random.randrange(7, 20), minute=random.choice([0, 15, 30, 45]))
        e = s + dt.timedelta(minutes=random.choice([30, 45, 60, 60, 90, 120]))
        extra = "LOCATION:" + random.choice(PLACES) + "\nDESCRIPTION:Made-up event number %d" % i
        if random.random() < 0.02:
            extra += "\nRRULE:FREQ=WEEKLY;COUNT=20"
        if random.random() < 0.1:
            extra += "\nBEGIN:VALARM\nACTION:DISPLAY\nDESCRIPTION:Reminder\nTRIGGER:-PT15M\nEND:VALARM"
        events.append(ev(f"big-{i}", random.choice(WORDS), s, e, extra.replace("LOCATION:\n", "")))
    open(out, "w", newline="").write(cal(events))


def week(out, day):
    d0 = dt.datetime.strptime(day, "%Y-%m-%d")
    monday = d0 - dt.timedelta(days=d0.weekday())
    D = lambda n, h, m=0: monday + dt.timedelta(days=n, hours=h, minutes=m)
    events = [
        ev("w1", "Team stand-up", D(0, 9), D(0, 9, 30), "RRULE:FREQ=DAILY;COUNT=5\nLOCATION:Level 3, Cuba Street"),
        ev("w2", "Design review", D(1, 11), D(1, 12, 30), "LOCATION:Kelburn meeting room"),
        ev("w3", "Lunch with Aroha", D(2, 12, 30), D(2, 13, 30), "LOCATION:Floriditas"),
        ev("w4", "Dentist", D(3, 15), D(3, 16), "BEGIN:VALARM\nACTION:DISPLAY\nDESCRIPTION:Reminder\nTRIGGER:-PT30M\nEND:VALARM"),
        ev("w5", "Ferry to Days Bay", D(5, 10), D(5, 10, 30)),
        ev("w6", "Swim at Freyberg", D(1, 7), D(1, 8)),
        ev("w7", "Planning", D(3, 10), D(3, 11, 30)),
        ev("w8", "1:1 with Mike", D(3, 10, 30), D(3, 11)),
        ev("w9", "Choir", D(2, 19), D(2, 21), "LOCATION:St Andrew's on the Terrace"),
        ev("w10", "Release party", D(4, 16, 30), D(4, 18, 30)),
        ev("w11", "Wellington Anniversary", D(0, 0).date(), allday=True),
        ev("w12", "Conference", D(2, 0).date(), D(4, 0).date(), allday=True),
    ]
    open(out, "w", newline="").write(cal(events))


FIRST = ["Aroha", "Mike", "Dylan", "Mere", "Tama", "Sophie", "Liam", "Olivia", "Noah", "Ava", "Wiremu", "Ana",
         "Jack", "Isla", "Hemi", "Grace", "Leo", "Ruby", "Nikau", "Charlotte"]
LAST = ["Ngata", "Smith", "Wilson", "Brown", "Taylor", "Walker", "Te Rangi", "Anderson", "Thompson", "Parata",
        "Clarke", "Williams", "Harris", "King", "Robinson"]


def contacts(outdir, n):
    import os
    random.seed(7)
    os.makedirs(outdir, exist_ok=True)
    for i in range(n):
        f, l = random.choice(FIRST), random.choice(LAST)
        uid = str(uuid.UUID(int=random.getrandbits(128))).upper()
        lines = ["BEGIN:VCARD", "VERSION:3.0", f"UID:{uid}", f"N:{l};{f};;;", f"FN:{f} {l}",
                 f"EMAIL;TYPE=INTERNET,HOME:{f.lower()}.{l.lower().replace(' ', '')}{i}@example.org",
                 f"TEL;TYPE=CELL:+64 21 {random.randrange(100, 999)} {random.randrange(1000, 9999)}"]
        if random.random() < 0.3:
            lines.append("ORG:Kauri Software Ltd;")
        if random.random() < 0.4:
            lines.append(f"BDAY:{random.randrange(1950, 2010)}-{random.randrange(1, 13):02d}-{random.randrange(1, 29):02d}")
        lines.append("END:VCARD")
        open(os.path.join(outdir, uid + ".vcf"), "w", newline="").write("\r\n".join(lines) + "\r\n")


if __name__ == "__main__":
    what = sys.argv[1]
    if what == "dst":
        dst(sys.argv[2])
    elif what == "big":
        big(sys.argv[2], int(sys.argv[3]))
    elif what == "week":
        week(sys.argv[2], sys.argv[3])
    elif what == "contacts":
        contacts(sys.argv[2], int(sys.argv[3]))
