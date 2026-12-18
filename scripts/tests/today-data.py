#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Made-up things for Today's tests (scripts/tests/today-app.sh data): a calendar with
events around now, reminders due today, late, later and done, the menu bar's
notification history (today's and yesterday's), and the wallpaper.

    today-data.py HOME
"""
import datetime as dt
import json
import os
import sys
import time

home = sys.argv[1]
share = os.path.join(home, ".local/share/g4linux")
conf = os.path.join(home, ".config/g4linux")
cache = os.path.join(home, ".cache/g4linux")
for d in (share, conf, cache):
    os.makedirs(d, exist_ok=True)

wall = os.path.join(os.environ.get("G4_BUILDROOT", "/"), "usr/share/g4linux/wallpapers/tasman.jpg")
if os.path.exists(wall):
    open(os.path.join(conf, "wallpaper"), "w").write(wall + "\n")

now = dt.datetime.now().astimezone()
day = now.replace(hour=0, minute=0, second=0, microsecond=0)


def utc(t):
    return t.astimezone(dt.timezone.utc).strftime("%Y%m%dT%H%M%SZ")


def write(folder, name, colour, items):
    os.makedirs(folder, exist_ok=True)
    open(os.path.join(folder, "displayname"), "w").write(name + "\n")
    open(os.path.join(folder, "color"), "w").write(colour + "\n")
    for uid, text in items:
        open(os.path.join(folder, uid + ".ics"), "w", newline="").write(
            "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//G4 Linux//Today tests//EN\r\n" + text + "END:VCALENDAR\r\n")


def event(uid, title, start, end, place=""):
    return uid, ("BEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20261201T000000Z\r\nDTSTART:%s\r\nDTEND:%s\r\nSUMMARY:%s\r\n%s"
                 "END:VEVENT\r\n" % (uid, utc(start), utc(end), title, "LOCATION:%s\r\n" % place if place else ""))


hour = now.replace(minute=0, second=0, microsecond=0)
write(os.path.join(share, "calendars/local-home"), "Home", "#1badf8", [
    event("t1", "Design review", hour - dt.timedelta(minutes=40), hour + dt.timedelta(minutes=50), "Kelburn room"),
    event("t2", "Lunch with Aroha", hour + dt.timedelta(hours=2), hour + dt.timedelta(hours=3), "Floriditas"),
    event("t3", "Choir", day + dt.timedelta(hours=19), day + dt.timedelta(hours=21)),
    ("t4", "BEGIN:VEVENT\r\nUID:t4\r\nDTSTAMP:20261201T000000Z\r\nDTSTART;VALUE=DATE:%s\r\nDTEND;VALUE=DATE:%s\r\n"
           "SUMMARY:Summer holidays\r\nEND:VEVENT\r\n" % (day.strftime("%Y%m%d"), (day + dt.timedelta(days=1)).strftime("%Y%m%d"))),
])
write(os.path.join(share, "calendars/local-work"), "Work", "#cc73e1", [
    event("w1", "1:1 with Mike", hour + dt.timedelta(minutes=90), hour + dt.timedelta(minutes=120)),
])


def todo(uid, title, due=None, date=False, done=False):
    lines = ["BEGIN:VTODO", "UID:" + uid, "DTSTAMP:20261201T000000Z", "SUMMARY:" + title]
    if due is not None:
        lines.append("DUE;VALUE=DATE:" + due.strftime("%Y%m%d") if date else "DUE:" + utc(due))
    lines.append("STATUS:COMPLETED" if done else "STATUS:NEEDS-ACTION")
    if done:
        lines.append("COMPLETED:" + utc(now))
    lines.append("END:VTODO")
    return uid, "\r\n".join(lines) + "\r\n"


write(os.path.join(share, "reminders/list-reminders"), "Reminders", "#ff9500", [
    todo("r1", "Pick up the dry cleaning", day + dt.timedelta(hours=17)),
    todo("r2", "Renew the car's registration", day - dt.timedelta(days=1), date=True),
    todo("r3", "Call Mum", day, date=True),
    todo("r4", "Book flights to Nelson", day + dt.timedelta(days=2), date=True),
    todo("r5", "Water the tomatoes", day + dt.timedelta(hours=8), done=True),
    todo("r6", "Someday: learn the ukulele"),
])

t = int(time.time())
yesterday = int((day - dt.timedelta(hours=7)).timestamp())
notes = [
    {"id": 1, "time": yesterday, "app": "Mail", "icon": "g4-mail", "summary": "Kauri Software",
     "body": "Your order has shipped and will arrive on Monday."},
    {"id": 2, "time": t - 3600, "app": "Software Update", "icon": "system-software-update",
     "summary": "G4 Linux 27 is ready", "body": "Restart to finish updating."},
    {"id": 3, "time": t - 1500, "app": "Calendar", "icon": "g4-calendar", "summary": "Design review",
     "body": "Today, %s\nKelburn room" % (hour - dt.timedelta(minutes=40)).strftime("%-I:%M %p").lower()},
    {"id": 4, "time": t - 20, "app": "Music", "icon": "g4-music", "summary": "Hine e Hine",
     "body": "Aroha Chorus — <i>Evensong</i>"},
]
with open(os.path.join(cache, "notifications.jsonl"), "w") as f:
    for n in notes:
        f.write(json.dumps(n, ensure_ascii=False) + "\n")
open(os.path.join(conf, "displays"), "w").write("[Night Tint]\nmode=off\nwarmth=50\nfrom=21:00\nto=07:00\n")
