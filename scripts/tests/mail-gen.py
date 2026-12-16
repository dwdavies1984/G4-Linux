#!/usr/bin/env python3
"""Test mailboxes for Mail (see mail-server.sh), written straight into Maildirs:
  aroha  a small, lifelike mailbox for screenshots: threads, HTML with remote
         pictures, attachments, Māori, Japanese and Russian text, odd encodings;
  kiri   20,000 messages over six years, in conversations, for speed.
Everyone in them is made up; the domains are reserved test ones."""
import base64, os, random, struct, sys, time, zlib
from email.header import Header
from email.utils import formatdate, make_msgid

ROOT = sys.argv[1]
NOW = time.mktime((2026, 12, 17, 9, 30, 0, 0, 0, -1))
random.seed(27)
counter = [0]


def maildir(user, folder=""):
    d = os.path.join(ROOT, user, "Maildir", ("." + folder) if folder else "")
    for sub in ("cur", "new", "tmp"):
        os.makedirs(os.path.join(d, sub), exist_ok=True)
    return d


def put(user, folder, when, raw, flags="S"):
    d = maildir(user, folder)
    counter[0] += 1
    name = "%d.M%dP1.g4test" % (int(when), counter[0])
    sub = "cur" if flags or "S" in flags else "new"
    path = os.path.join(d, sub, name + ":2," + "".join(sorted(flags)))
    if isinstance(raw, str):
        raw = raw.encode("utf-8")
    with open(path, "wb") as f:
        f.write(raw.replace(b"\r\n", b"\n").replace(b"\n", b"\r\n"))
    os.utime(path, (when, when))


def hdr(s):
    try:
        s.encode("ascii")
        return s
    except UnicodeEncodeError:
        return Header(s, "utf-8").encode()


def addr(name, email):
    return "%s <%s>" % (hdr(name) if any(ord(c) > 127 for c in name) else '"%s"' % name if "," in name else name, email)


def message(frm, to, subject, when, body, msgid=None, refs=None, ctype="text/plain; charset=utf-8",
            cte="8bit", extra="", cc=None):
    h = ["From: " + frm, "To: " + to]
    if cc:
        h.append("Cc: " + cc)
    h += ["Subject: " + hdr(subject), "Date: " + formatdate(when, localtime=True),
          "Message-ID: " + (msgid or make_msgid(domain="g4test.nz")), "MIME-Version: 1.0"]
    if refs:
        h.append("In-Reply-To: " + refs[-1])
        h.append("References: " + " ".join(refs))
    h += ["Content-Type: " + ctype, "Content-Transfer-Encoding: " + cte]
    return "\n".join(h) + "\n" + extra + "\n" + body


def png(w, h, rgb):
    raw = b"".join(b"\x00" + bytes(rgb) * w for _ in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + \
        chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


PDF = (b"%PDF-1.4\n1 0 obj<</Type/Catalog/Pages 2 0 R>>endobj\n2 0 obj<</Type/Pages/Kids[3 0 R]/Count 1>>endobj\n"
       b"3 0 obj<</Type/Page/Parent 2 0 R/MediaBox[0 0 595 842]/Contents 4 0 R/Resources<</Font<</F1 5 0 R>>>>>>endobj\n"
       b"4 0 obj<</Length 58>>stream\nBT /F1 24 Tf 72 760 Td (Tramp itinerary: Abel Tasman) Tj ET\nendstream endobj\n"
       b"5 0 obj<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>endobj\ntrailer<</Root 1 0 R>>\n%%EOF\n")


def b64(data):
    s = base64.b64encode(data).decode()
    return "\n".join(s[i:i + 76] for i in range(0, len(s), 76))


def mixed(frm, to, subject, when, text, atts, **kw):
    b = "=_test_" + str(counter[0])
    parts = ["--" + b, "Content-Type: text/plain; charset=utf-8", "Content-Transfer-Encoding: 8bit", "", text]
    for name, ctype, data, disp in atts:
        parts += ["--" + b, "Content-Type: %s; name=\"%s\"" % (ctype, name) if all(ord(c) < 128 for c in name)
                  else "Content-Type: %s" % ctype, disp, "Content-Transfer-Encoding: base64", "", b64(data)]
    parts.append("--" + b + "--")
    return message(frm, to, subject, when, "\n".join(parts) + "\n", ctype='multipart/mixed; boundary="%s"' % b,
                   cte="7bit", **kw)


ME = "Aroha Rāwiri <aroha@g4test.nz>"
DAY = 86400


def aroha():
    u = "aroha"
    # a conversation: three in the Inbox, Aroha's reply in Sent
    t1 = make_msgid(domain="example.org")
    t2 = make_msgid(domain="g4test.nz")
    t3 = make_msgid(domain="example.net")
    put(u, "", NOW - 3 * DAY - 7200, message("Mere Ngata <mere@example.org>", ME, "Abel Tasman tramp in January", NOW - 3 * DAY - 7200,
        "Kia ora Aroha,\n\nAre you still keen for the Coast Track in January? DOC huts open for bookings on Monday,\n"
        "so if we want Anchorage and Bark Bay we should book first thing.\n\nI was thinking we start at Mārahau on the 9th and\n"
        "walk out at Tōtaranui on the 12th. The water taxi back is about $55 each.\n\nNgā mihi,\nMere\n", msgid=t1))
    put(u, "Sent", NOW - 3 * DAY, message(ME, "Mere Ngata <mere@example.org>", "Re: Abel Tasman tramp in January", NOW - 3 * DAY,
        "Yes! Count me in. I'll book Anchorage for the 9th and Bark Bay for the 10th.\n\nShall we ask Tom too?\n\n"
        "On 14/12/2026, at 7:30 am, Mere Ngata <mere@example.org> wrote:\n> Are you still keen for the Coast Track in January?\n",
        msgid=t2, refs=[t1]))
    put(u, "", NOW - 2 * DAY - 3000, message("Tom Wilson <tom.wilson@example.net>", ME + ", Mere Ngata <mere@example.org>",
        "Re: Abel Tasman tramp in January", NOW - 2 * DAY - 3000,
        "I'm in. I can drive from Nelson, there's room for four in the wagon.\n\nTom\n", msgid=t3, refs=[t1, t2],
        cc="Mere Ngata <mere@example.org>"), "")
    put(u, "", NOW - 5 * 3600, mixed("Mere Ngata <mere@example.org>", ME, "Re: Abel Tasman tramp in January", NOW - 5 * 3600,
        "Great, all booked. Itinerary attached, and a picture of the track map.\n\nMere\n",
        [("Itinerary.pdf", "application/pdf", PDF, "Content-Disposition: attachment"),
         ("track-map.png", "image/png", png(64, 40, (60, 140, 90)), "Content-Disposition: attachment")],
        refs=[t1, t2, t3]), "")
    # a newsletter in HTML, with pictures from the web (blocked until asked)
    html = ("<html><head><style>body{font-family:Georgia,serif;color:#333} h1{color:#2a6f4e}</style></head><body>"
            "<img src=\"https://newsletter.example.com/banner.jpg\" width=\"600\" alt=\"Tramping Club\">"
            "<h1>December newsletter</h1><p>Kia ora koutou! The summer programme is out, with trips to "
            "<b>Kahurangi</b>, the <b>Heaphy</b> and Nelson Lakes.</p>"
            "<ul><li>Saturday 9 January: Mt Arthur day walk</li><li>16&ndash;18 January: Lake Angelus</li></ul>"
            "<p><a href=\"https://tramping.example.com/programme\">See the whole programme</a></p>"
            "<img src=\"https://track.example.com/open.gif?id=8812\" width=\"1\" height=\"1\">"
            "<script>document.write('scripts never run in Mail')</script></body></html>")
    put(u, "", NOW - 1 * DAY - 9000, message("Top of the South Tramping Club <news@tramping.example.com>", ME,
        "December newsletter: the summer programme", NOW - 1 * DAY - 9000, html, ctype="text/html; charset=utf-8"), "")
    put(u, "", NOW - 4 * 3600, message("Priya Patel <priya@example.com>", ME, "Lunch Thursday?", NOW - 4 * 3600,
        "Hey, are you free for lunch on Thursday? The new place on Trafalgar Street has good dumplings.\n\nP\n"), "")
    put(u, "", NOW - 2 * 3600, message("Hamish McKenzie <hamish@example.co.nz>", ME, "Photos from the weekend", NOW - 2 * 3600,
        "Here are a few from Kaiteriteri. The light at sunset was unreal.\n\nHamish\n"), "F")
    put(u, "", NOW - 1800, message("Nelson Public Library <library@example.org>", ME, "Your holds are ready to collect",
        NOW - 1800, "Kia ora,\n\n2 items are waiting for you at Elma Turner Library:\n\n  • Tūpuna: the ancestors\n"
        "  • The Bone People\n\nPlease collect them by 24 December.\n"), "")
    put(u, "", NOW - 6 * DAY, message("=?utf-8?Q?Wiremu_T=C4=81wh=C4=AB?= <wiremu@example.org>", ME,
        "Hui ā-whānau ki Motueka", NOW - 6 * DAY,
        "Tēnā koe e Aroha,\n\nKo te hui ā-whānau ki te marae o Te Āwhina, ā te 27 o Tīhema.\nHaere mai!\n\nWiremu\n"))
    # Japanese in ISO-2022-JP, Russian in KOI8-R, Latin-1 in quoted-printable
    jp = "山田さん\n\n来月のネルソン旅行の件です。よろしくお願いします。\n"
    put(u, "", NOW - 8 * DAY, ("From: =?ISO-2022-JP?B?GyRCOzNFRBsoQg==?= <yamada@example.jp>\nTo: " + ME +
        "\nSubject: =?ISO-2022-JP?B?GyRCJU0layU9JXMbKEI=?=\nDate: " + formatdate(NOW - 8 * DAY, localtime=True) +
        "\nMessage-ID: <jp1@example.jp>\nMIME-Version: 1.0\nContent-Type: text/plain; charset=ISO-2022-JP\n"
        "Content-Transfer-Encoding: 7bit\n\n").encode() + jp.encode("iso-2022-jp"))
    ru = "Здравствуйте!\n\nСпасибо за фотографии из Новой Зеландии.\n\nОльга\n"
    put(u, "", NOW - 9 * DAY, ("From: =?koi8-r?B?78zYx8E=?= <olga@example.ru>\nTo: " + ME +
        "\nSubject: =?koi8-r?B?5s/Uz8fSwcbJyQ==?=\nDate: " + formatdate(NOW - 9 * DAY, localtime=True) +
        "\nMessage-ID: <ru1@example.ru>\nMIME-Version: 1.0\nContent-Type: text/plain; charset=koi8-r\n"
        "Content-Transfer-Encoding: 8bit\n\n").encode() + ru.encode("koi8-r"))
    put(u, "", NOW - 10 * DAY, message("Jacques Durand <jacques@example.fr>", ME, "Café à Nelson", NOW - 10 * DAY,
        "Bonjour Aroha,=0A=0ANous arriverons =E0 Nelson le 3 janvier. Le caf=E9 pr=E8s du port, =E7a te va ?=0A=0AJacques=0A",
        ctype="text/plain; charset=iso-8859-1", cte="quoted-printable"))
    # a file name in RFC 2231, and a forwarded message inside
    put(u, "", NOW - 11 * DAY, mixed("Tom Wilson <tom.wilson@example.net>", ME, "Fwd: Hut booking confirmation", NOW - 11 * DAY,
        "Forwarding the confirmation, and my notes.\n",
        [("notes.txt", "text/plain; charset=utf-8", "Te Pukatea Bay — swim!\nAnchorage — 4 bunks\n".encode(),
          "Content-Disposition: attachment; filename*=UTF-8''Te%20P%C5%ABkatea%20notes.txt")]))
    for i, (who, em, subj, body) in enumerate([
            ("Sam O'Connor", "sam@example.com", "Bike for sale", "Still keen on the bike? I can drop it round on Saturday.\n"),
            ("Ana Silva", "ana@example.com", "Recipe: kawakawa tea", "Pick young leaves, steep for five minutes. Lovely with honey.\n"),
            ("Rāwiri whānau", "whanau@example.org", "Christmas at the bach", "Bring a plate! We'll have the hāngī going by 2.\n"),
            ("Dr Lucy Chen", "reception@clinic.example.com", "Appointment reminder", "Your appointment is on 5 January at 10:15 am.\n"),
            ("Te Reo Class", "kura@example.org", "Week 12: kīwaha", "Kia kaha tonu! This week's phrases are attached in the notes.\n"),
            ("Ben Hart", "ben@example.net", "Quiz night", "Team name ideas? I vote for 'Quizteama Aguilera'.\n"),
            ]):
        put(u, "", NOW - (12 + i * 2) * DAY, message("%s <%s>" % (hdr(who) if any(ord(c) > 127 for c in who) else who, em),
            ME, subj, NOW - (12 + i * 2) * DAY, body))
    # Drafts, Junk, Trash, Archive
    put(u, "Drafts", NOW - 3600, message(ME, "Priya Patel <priya@example.com>", "Re: Lunch Thursday?", NOW - 3600,
        "Thursday works! 12:30?\n"), "SD")
    put(u, "Junk", NOW - 2 * DAY, message("Prize Dept <winner@prizes.example>", ME, "You have WON!!!", NOW - 2 * DAY,
        "Click here to claim.\n"))
    put(u, "Trash", NOW - 20 * DAY, message("Old Newsletter <old@example.com>", ME, "Last month's news", NOW - 20 * DAY, "Old.\n"))
    put(u, "Archive", NOW - 60 * DAY, message("Mere Ngata <mere@example.org>", ME, "Photos from Matariki", NOW - 60 * DAY,
        "The stars were amazing.\n"))
    print("aroha: a small mailbox")


def kiri():
    u = "kiri"
    me = "Kiri Hōhepa <kiri@g4test.nz>"
    first = ["Mere", "Tom", "Priya", "Hamish", "Ana", "Wiremu", "Sam", "Lucy", "Ben", "Olga", "Jacques", "Aiko", "Rangi",
             "Sione", "Grace", "Liam", "Mia", "Noah", "Isla", "Tama", "Hine", "Oliver", "Charlotte", "Jack"]
    last = ["Ngata", "Wilson", "Patel", "McKenzie", "Silva", "Tāwhī", "O'Connor", "Chen", "Hart", "Smirnova", "Durand",
            "Tanaka", "Parata", "Tuilagi", "Brown", "Taylor", "Walker", "Thompson", "Rāwiri", "Kingi"]
    topics = ["the budget", "Friday's meeting", "the school fair", "the new roster", "holiday plans", "the club AGM",
              "the garden", "your quote", "the invoice", "the report", "Matariki", "the trip", "the car", "rugby on Saturday",
              "the book group", "the hui", "the quiz", "the move", "the photos", "the recipe"]
    words = ("kia ora thanks again for this the plan looks good let me know what you think we could meet on Tuesday "
             "afternoon if that suits I have attached the notes and will send the rest later cheers").split()
    n = 20000
    start = NOW - 6 * 365 * DAY
    ids, subjects, senders = [], [], []
    for i in range(n):
        when = start + (NOW - start) * (i / n) + random.randint(0, 3000)
        name = random.choice(first) + " " + random.choice(last)
        email = name.lower().replace(" ", ".").replace("'", "").replace("ā", "a").replace("ī", "i").replace("ō", "o") + "@example.org"
        frm = "%s <%s>" % (hdr(name) if any(ord(c) > 127 for c in name) else name, email)
        refs = None
        if ids and random.random() < 0.3:
            j = random.randint(max(0, i - 200), i - 1)
            subj = subjects[j] if subjects[j].startswith("Re: ") else "Re: " + subjects[j]
            refs = ids[j]
        else:
            subj = random.choice(["About ", "Re: ", "Question about ", "Notes on ", "Update: ", ""]).replace("Re: ", "") + \
                random.choice(topics)
            subj = subj[0].upper() + subj[1:]
        body = " ".join(random.choice(words) for _ in range(random.randint(20, 120))).capitalize() + ".\n\n" + name.split()[0] + "\n"
        mid = make_msgid(idstring=str(i), domain="example.org")
        r = (refs or []) + [ids[j]] if refs is not None else None
        if refs is not None:
            r = refs + [ids[j]]
        flags = "" if i > n - 40 else ("S" if random.random() < 0.97 else "")
        if random.random() < 0.01:
            flags += "F"
        if i % 97 == 0:
            raw = mixed(frm, me, subj, when, body, [("notes-%d.txt" % i, "text/plain", body.encode(), "Content-Disposition: attachment")],
                        msgid=mid, refs=r)
        else:
            raw = message(frm, me, subj, when, body, msgid=mid, refs=r)
        put(u, "", when, raw, flags)
        ids.append(r + [mid] if r else [mid])
        ids[-1] = ids[-1][-3:]
        subjects.append(subj)
    maildir(u, "Sent")
    maildir(u, "Drafts")
    print("kiri: %d messages" % n)


aroha()
kiri()
