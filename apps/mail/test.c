/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Mail's tests, with no window: this file stands in for window.c.
 *
 *   mail-test mime                      reading and writing messages (no server)
 *   mail-test imap HOST PORT tls|starttls USER    log in, list, select, fetch
 *   mail-test smtp HOST PORT tls|starttls USER FROM TO   send a message
 *   mail-test sync HOST PORT USER       the worker brings the whole Inbox in (timed)
 *   mail-test idle HOST PORT USER SECONDS   the worker waits; a delivery must arrive
 *   mail-test autoconfig EMAIL          find the settings
 *   mail-test apppw HOST                against scripts/tests/mail-fake-provider.py: Gmail's
 *                                       and Yahoo's refusals, and their app passwords
 *   mail-test oauth HOST                against it too: signing in with Google and Microsoft
 *                                       in the (stand-in) browser, XOAUTH2 and OAUTHBEARER,
 *                                       refreshing, revoked, denied, a stranger's request, Cancel
 *   mail-test oauth-off                 with G4_MAIL_OAUTH_CONF empty: what's said instead
 *
 * The password comes from G4_MAIL_TEST_PASSWORD, never the command line. */
#include "mail.h"
#include <stdio.h>
#include <stdlib.h>
#include <curl/curl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

static int fails, passes;

#define CHECK(cond, ...) do { \
		if (cond) passes++; \
		else { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } \
	} while (0)
#define SAME(got, want) CHECK(!g_strcmp0((got), (want)), "got [%s] want [%s]", (got) ? (got) : "(null)", (want))

/* ---- Stand-ins for the window ---- */

static GMainLoop *loop;
static GAsyncQueue *events;
int setting_int(const char *key, int def) { (void)key; return def; }

void ui_event(Event *e)
{
	Event *c = g_new0(Event, 1);
	*c = *e;
	c->acct = g_strdup(e->acct);
	c->text = g_strdup(e->text);
	c->ids = e->ids ? g_array_ref(e->ids) : NULL;
	c->bytes = e->bytes ? g_bytes_ref(e->bytes) : NULL;
	c->cert = cert_info_copy(e->cert);
	if (e->kind == EV_ERROR || e->kind == EV_CERT)
		printf("  event: %s: %s\n", e->kind == EV_CERT ? "certificate" : "error", e->text ? e->text : "");
	g_async_queue_push(events, c);
}

/* ---- MIME ---- */

static Message *parse(const char *s)
{
	GBytes *b = g_bytes_new(s, strlen(s));
	Message *m = mime_parse(b);
	g_bytes_unref(b);
	return m;
}

static void t_headers(void)
{
	char *s;
	s = rfc2047_decode("=?utf-8?q?Hello_W=C3=B6rld?=");
	SAME(s, "Hello Wörld"); g_free(s);
	/* adjacent encoded words: the space between goes */
	s = rfc2047_decode("=?ISO-8859-1?Q?a?= =?ISO-8859-1?Q?b?=");
	SAME(s, "ab"); g_free(s);
	s = rfc2047_decode("=?ISO-8859-1?Q?a?= b");
	SAME(s, "a b"); g_free(s);
	/* a multibyte character split across two words */
	s = rfc2047_decode("=?UTF-8?B?8J+Y?= =?UTF-8?B?gA==?=");
	SAME(s, "😀"); g_free(s);
	s = rfc2047_decode("=?Shift_JIS?B?k/qWe4zq?=");
	SAME(s, "日本語"); g_free(s);
	s = rfc2047_decode("=?koi8-r?B?8NLJ18XU?=");
	SAME(s, "Привет"); g_free(s);
	s = rfc2047_decode("=?gb2312?B?xOO6ww==?=");
	SAME(s, "你好"); g_free(s);
	s = rfc2047_decode("=?windows-1252?Q?caf=E9_=93quoted=94?=");
	SAME(s, "café “quoted”"); g_free(s);
	s = rfc2047_decode("Re:=?utf-8?B?IE3EgW9yaQ==?=");
	SAME(s, "Re: Māori"); g_free(s);
	s = rfc2047_decode("=?utf-8*mi?Q?M=C4=81ori?=");
	SAME(s, "Māori"); g_free(s);
	s = rfc2047_decode("=?x-unknown?Q?plain?=");
	SAME(s, "plain"); g_free(s);
	/* raw Latin-1 in a header */
	s = rfc2047_decode("caf\xe9");
	SAME(s, "café"); g_free(s);
	/* broken words stay as they are */
	s = rfc2047_decode("=?utf-8?Q?no end");
	SAME(s, "=?utf-8?Q?no end"); g_free(s);
	s = rfc2047_decode("=?iso-2022-jp?B?GyRCJEskWyRzGyhC?=");
	SAME(s, "にほん"); g_free(s);
}

static void t_encodings(void)
{
	const char *qp = "caf=C3=A9 =\r\nmore=3d=XY";
	GBytes *b = qp_decode(qp, strlen(qp), FALSE);
	gsize n;
	const char *d = g_bytes_get_data(b, &n);
	char *s = g_strndup(d, n);
	SAME(s, "café more==XY");
	g_free(s);
	g_bytes_unref(b);
	const char *b64 = "SGVs\r\nbG8g\nV29y bGQ";
	b = b64_decode(b64, strlen(b64));
	d = g_bytes_get_data(b, &n);
	s = g_strndup(d, n);
	SAME(s, "Hello World");
	g_free(s);
	g_bytes_unref(b);
	const char *uu = "begin 644 hi.txt\n,2&5L;&\\@=V]R;&0*\n`\nend\n";
	b = uu_decode(uu, strlen(uu));
	d = g_bytes_get_data(b, &n);
	s = g_strndup(d, n);
	SAME(s, "Hello world\n");
	g_free(s);
	g_bytes_unref(b);
	/* charsets */
	s = charset_to_utf8("\x93hi\x94", 4, "iso-8859-1");
	SAME(s, "“hi”");
	g_free(s);
	s = charset_to_utf8("\xfe\xff\x00h\x00i", 6, "utf-16");
	SAME(s, "hi");
	g_free(s);
	s = charset_to_utf8("\x00h\x00i", 4, "utf-16");    /* no mark: big-endian, as RFC 2781 says */
	SAME(s, "hi");
	g_free(s);
	s = charset_to_utf8("bad \xff\xfe utf8", 12, "utf-8");
	CHECK(g_utf8_validate(s, -1, NULL), "valid utf-8 out of bad input");
	g_free(s);
	s = charset_to_utf8("plain", 5, "no-such-charset");
	SAME(s, "plain");
	g_free(s);
	s = mutf7_decode("Entw&APw-rfe");
	SAME(s, "Entwürfe");
	char *e = mutf7_encode(s);
	SAME(e, "Entw&APw-rfe");
	g_free(s);
	g_free(e);
	s = mutf7_decode("&ZeVnLIqe-");
	SAME(s, "日本語");
	g_free(s);
	s = mutf7_decode("A&-B");
	SAME(s, "A&B");
	g_free(s);
	gint64 t = parse_rfc5322_date("Tue, 15 Dec 2026 13:45:00 +1300");
	CHECK(t == 1797295500, "date %" G_GINT64_FORMAT, t);
	t = parse_rfc5322_date("15 Dec 26 00:45 GMT");
	CHECK(t == 1797295500, "two-digit year %" G_GINT64_FORMAT, t);
	t = parse_rfc5322_date("Tue Dec 15 00:45:00 2026");
	CHECK(t == 1797295500, "asctime-like %" G_GINT64_FORMAT, t);
	CHECK(parse_rfc5322_date("garbage") == 0, "garbage date");
}

static void t_mime(void)
{
	const char *msg =
		"From: =?utf-8?Q?K=C4=ABri?= <kiri@example.nz>\r\n"
		"To: \"Smith, Ann\" <ann@example.com>, bob@example.com (Bob B)\r\n"
		"Subject: =?UTF-8?B?VMSTIHJlbyA=?=\r\n"
		"  =?UTF-8?B?TcSBb3Jp?=\r\n"
		"Date: Tue, 15 Dec 2026 13:45:00 +1300\r\n"
		"Message-ID: <abc@example.nz>\r\n"
		"MIME-Version: 1.0\r\n"
		"Content-Type: multipart/mixed; boundary=\"outer\"\r\n"
		"\r\n"
		"preamble\r\n"
		"--outer\r\n"
		"Content-Type: multipart/alternative; boundary=inner\r\n"
		"\r\n"
		"--inner\r\n"
		"Content-Type: text/plain; charset=iso-8859-1\r\n"
		"Content-Transfer-Encoding: quoted-printable\r\n"
		"\r\n"
		"Caf=E9 au lait\r\n"
		"--inner\r\n"
		"Content-Type: text/html; charset=utf-8\r\n"
		"\r\n"
		"<p>Caf\xc3\xa9 <b>au</b> lait</p>\r\n"
		"--inner--\r\n"
		"--outer\r\n"
		"Content-Type: application/pdf; name*0*=UTF-8''%E2%82%AC%20; name*1=\"report.pdf\"\r\n"
		"Content-Disposition: attachment\r\n"
		"Content-Transfer-Encoding: base64\r\n"
		"\r\n"
		"JVBERi0xLjQK\r\n"
		"--outer\r\n"
		"Content-Type: application/octet-stream\r\n"
		"Content-Disposition: attachment; filename=\"=?utf-8?B?77yh77yi77yj?=.bin\"\r\n"
		"Content-Transfer-Encoding: x-uuencode\r\n"
		"\r\n"
		"begin 644 x\n#86)C\n`\nend\n"
		"--outer\r\n"
		"Content-Type: text/plain; name=../../etc/passwd\r\n"
		"\r\n"
		"sneaky\r\n"
		"--outer--\r\n"
		"epilogue\r\n";
	Message *m = parse(msg);
	SAME(m->subject, "Tē reo Māori");
	SAME(m->from, "Kīri <kiri@example.nz>");
	SAME(m->msgid, "<abc@example.nz>");
	CHECK(m->date == 1797295500, "date");
	gboolean html;
	const Part *p = mime_best_text(m, FALSE, &html);
	CHECK(p && !html, "plain chosen");
	char *t = p ? mime_part_text(p) : NULL;
	SAME(t, "Café au lait");
	g_free(t);
	p = mime_best_text(m, TRUE, &html);
	CHECK(p && html, "html chosen");
	GPtrArray *att = g_ptr_array_new();
	mime_attachments(m, att);
	CHECK(att->len == 3, "3 attachments, got %u", att->len);
	if (att->len == 3) {
		const Part *a = att->pdata[0];
		SAME(a->filename, "€ report.pdf");
		GBytes *b = mime_decode_body(a);
		CHECK(g_bytes_get_size(b) == 9 && !memcmp(g_bytes_get_data(b, NULL), "%PDF-1.4\n", 9), "pdf bytes");
		g_bytes_unref(b);
		a = att->pdata[1];
		SAME(a->filename, "ＡＢＣ.bin");
		b = mime_decode_body(a);
		CHECK(g_bytes_get_size(b) == 3 && !memcmp(g_bytes_get_data(b, NULL), "abc", 3), "uuencoded bytes");
		g_bytes_unref(b);
		a = att->pdata[2];
		SAME(a->filename, "passwd");      /* no path, ever */
	}
	g_ptr_array_free(att, TRUE);
	mime_free(m);

	/* no MIME at all, LF line ends, 8-bit body with no charset */
	m = parse("Subject: hi\nFrom: a@b.c\n\nKia ora \xe2\x80\x94 t\xe9na koe\n");
	p = mime_best_text(m, FALSE, &html);
	t = p ? mime_part_text(p) : NULL;
	CHECK(t && g_utf8_validate(t, -1, NULL) && g_str_has_prefix(t, "Kia ora"), "8-bit without a charset");
	g_free(t);
	mime_free(m);

	/* a multipart with no closing boundary, and a boundary-like line that isn't */
	m = parse("Content-Type: multipart/mixed; boundary=b\n\n--b\nContent-Type: text/plain\n\n--bx not a boundary\nend\n--b\n"
		  "Content-Type: text/plain\n\nsecond");
	CHECK(m->root->kids && m->root->kids->len == 2, "unclosed multipart: %u parts", m->root->kids ? m->root->kids->len : 0);
	p = mime_best_text(m, FALSE, &html);
	t = p ? mime_part_text(p) : NULL;
	SAME(t, "--bx not a boundary\nend");
	g_free(t);
	mime_free(m);

	/* nesting bombs stop */
	GString *bomb = g_string_new(NULL);
	for (int i = 0; i < 200; i++)
		g_string_append_printf(bomb, "Content-Type: multipart/mixed; boundary=b%d\n\n--b%d\n", i, i);
	m = parse(bomb->str);
	CHECK(m->root != NULL, "deep nesting parsed");
	mime_free(m);
	g_string_free(bomb, TRUE);

	/* format=flowed */
	m = parse("Content-Type: text/plain; format=flowed; delsp=no\n\nThis is \nflowed text.\n> quoted \n> more\n-- \nsig\n");
	p = mime_best_text(m, FALSE, &html);
	t = mime_part_text(p);
	SAME(t, "This is flowed text.\n> quoted more\n-- \nsig\n");
	g_free(t);
	mime_free(m);

	/* message/rfc822 inside */
	m = parse("Content-Type: multipart/mixed; boundary=z\n\n--z\nContent-Type: text/plain\n\nSee below\n--z\n"
		  "Content-Type: message/rfc822\n\nSubject: inner\nFrom: x@y.z\n\nInner body\n--z--\n");
	att = g_ptr_array_new();
	mime_attachments(m, att);
	CHECK(att->len == 1 && !strcmp(((Part *)att->pdata[0])->type, "message"), "forwarded message is an attachment");
	g_ptr_array_free(att, TRUE);
	mime_free(m);
}

static void t_addresses(void)
{
	GPtrArray *a = addr_parse("\"Smith, Ann\" <ann@example.com>, bob@example.com (Bob B), =?utf-8?Q?K=C4=ABri?= <k@x.nz>,"
				  " Team: c@d.e, f@g.h;, <bare@angle.nz>");
	CHECK(a->len == 6, "6 addresses, got %u", a->len);
	if (a->len == 6) {
		SAME(((Addr *)a->pdata[0])->name, "Smith, Ann");
		SAME(((Addr *)a->pdata[0])->addr, "ann@example.com");
		SAME(((Addr *)a->pdata[1])->name, "Bob B");
		SAME(((Addr *)a->pdata[2])->name, "Kīri");
		SAME(((Addr *)a->pdata[3])->addr, "c@d.e");
		SAME(((Addr *)a->pdata[5])->addr, "bare@angle.nz");
		char *f = addr_format(a->pdata[0]);
		SAME(f, "\"Smith, Ann\" <ann@example.com>");
		g_free(f);
	}
	addr_list_free(a);
	CHECK(addr_valid("a@b.nz") && !addr_valid("a@b") && !addr_valid("a b@c.nz") && !addr_valid("@c.nz") &&
	      addr_valid("x@localhost"), "address validity");
}

static void t_html(void)
{
	const char *h = "<html><head><title>T</title><style>p{color:red}</style></head><body>"
			"<p>Kia&nbsp;ora &amp; welcome</p><script>alert(1)</script>"
			"<ul><li>one</li><li>two</li></ul><a href=\"https://g4linux.com/x\">the site</a>"
			"<blockquote>quoted<br>line</blockquote>&#x1F600;&#8212;</body></html>";
	char *t = html_to_text(h, strlen(h));
	SAME(t, "Kia ora & welcome\n\n• one\n• two\nthe site <https://g4linux.com/x>\n> quoted\n> line\n😀—");
	g_free(t);
	CHECK(html_has_remote("<img src=\"https://t.example/pixel.gif\">"), "remote img");
	CHECK(html_has_remote("<div style=\"background:url( //x.y/z)\">"), "remote css");
	CHECK(!html_has_remote("<img src=\"cid:abc\"><a href=\"https://x\">link</a>"), "cid and links aren't remote");
	t = make_preview("Hi Ann,\n\nThe photos are attached.\n\nOn Tue, Bob wrote:\n> old stuff\n", 200);
	SAME(t, "Hi Ann, The photos are attached.");
	g_free(t);
}

static void t_build(void)
{
	Outgoing o = {0};
	o.from_name = "Kīri Te Kanawa";
	o.from_addr = "kiri@g4test.nz";
	o.to = "\"Smith, Ann\" <ann@example.com>, Bjørn <bjorn@example.no>";
	o.cc = "";
	o.bcc = "secret@example.com";
	o.subject = "Hui at the marae — Tēnā koutou, a long subject line that must be folded properly across lines";
	o.body = "Kia ora koutou,\n\nFrom now on, = signs and long lines like this one which goes on and on past seventy-six columns are fine.\n.\n-- \nKīri\n";
	o.attachments = g_ptr_array_new_with_free_func((GDestroyNotify)attach_free);
	Attach *a = g_new0(Attach, 1);
	a->data = g_bytes_new("\x00\x01\x02\xff", 4);
	a->name = g_strdup("Pānui €.bin");
	g_ptr_array_add(o.attachments, a);
	GError *e = NULL;
	GBytes *b = build_message(&o, &e);
	CHECK(b != NULL, "built: %s", e ? e->message : "");
	if (b) {
		gsize n;
		const char *d = g_bytes_get_data(b, &n);
		/* every line ends CRLF and is at most 78 characters */
		gboolean crlf = TRUE, short_lines = TRUE;
		const char *line = d;
		for (gsize i = 0; i < n; i++)
			if (d[i] == '\n') {
				if (i == 0 || d[i - 1] != '\r')
					crlf = FALSE;
				if (d + i - line > 79)
					short_lines = FALSE;
				line = d + i + 1;
			}
		CHECK(crlf, "CRLF line ends");
		CHECK(short_lines, "lines of 78 or fewer");
		CHECK(!g_strstr_len(d, n, "secret@example.com"), "no Bcc in the copy that's sent");
		CHECK(!g_strstr_len(d, n, "User-Agent") && !g_strstr_len(d, n, "X-Mailer"), "no program name");
		Message *m = mime_parse(b);
		SAME(m->subject, o.subject);
		GPtrArray *to = addr_parse(m->to);
		CHECK(to->len == 2, "two To");
		if (to->len == 2) {
			SAME(((Addr *)to->pdata[0])->name, "Smith, Ann");
			SAME(((Addr *)to->pdata[1])->name, "Bjørn");
		}
		addr_list_free(to);
		gboolean html;
		const Part *p = mime_best_text(m, FALSE, &html);
		char *t = p ? mime_part_text(p) : NULL;
		SAME(t, o.body);
		g_free(t);
		GPtrArray *att = g_ptr_array_new();
		mime_attachments(m, att);
		CHECK(att->len == 1, "one attachment back");
		if (att->len == 1) {
			SAME(((Part *)att->pdata[0])->filename, "Pānui €.bin");
			GBytes *ab = mime_decode_body(att->pdata[0]);
			CHECK(g_bytes_get_size(ab) == 4 && !memcmp(g_bytes_get_data(ab, NULL), "\x00\x01\x02\xff", 4), "attachment bytes");
			g_bytes_unref(ab);
		}
		g_ptr_array_free(att, TRUE);
		mime_free(m);
		g_bytes_unref(b);
	}
	o.include_bcc = TRUE;
	g_clear_pointer(&o.msgid, g_free);
	b = build_message(&o, NULL);
	CHECK(b && g_strstr_len(g_bytes_get_data(b, NULL), g_bytes_get_size(b), "Bcc: secret@example.com"), "Bcc kept in a draft");
	if (b)
		g_bytes_unref(b);
	o.to = "not an address";
	g_clear_pointer(&o.msgid, g_free);
	b = build_message(&o, &e);
	CHECK(!b && e, "a bad address is refused");
	g_clear_error(&e);
	g_ptr_array_free(o.attachments, TRUE);
	g_free(o.msgid);
}

static void t_imap_parse(void)
{
	const char *l = "(UID 42 FLAGS (\\Seen $Forwarded) ENVELOPE (\"Tue, 15 Dec 2026 13:45:00 +1300\" "
			"\"=?utf-8?Q?Kia_ora?=\" ((\"Ann\" NIL \"ann\" \"example.com\")) NIL NIL NIL NIL NIL NIL \"<m@x>\") "
			"BODY[HEADER.FIELDS (REFERENCES)] \"\")";
	Node *n = imap_parse_string(l, strlen(l));
	CHECK(n && n->kids->len == 1, "one list");
	Node *f = n ? n->kids->pdata[0] : NULL;
	CHECK(f && f->t == N_LIST && f->kids->len == 8, "8 items, got %u", f ? f->kids->len : 0);
	if (f && f->kids->len == 8) {
		Node *k = f->kids->pdata[6];
		SAME(k->s, "BODY[HEADER.FIELDS (REFERENCES)]");
		CHECK(flags_from_node(f->kids->pdata[3]) == (F_SEEN | F_FORWARDED), "flags");
	}
	node_free(n);
	guint32 u[] = {1, 2, 3, 5, 7, 8, 9, 20};
	char *s = uidset_from_array(u, 8);
	SAME(s, "1:3,5,7:9,20");
	g_free(s);
}

/* ---- App passwords: what the providers say, and what Mail makes of it ---- */

static void t_app_password_units(void)
{
	CHECK(imap_refusal_is_auth("[ALERT] Application-specific password required: "
				   "https://support.google.com/accounts/answer/185833 (Failure)"), "Gmail's app-password alert");
	CHECK(imap_refusal_is_auth("[AUTHENTICATIONFAILED] Invalid credentials (Failure)"), "Gmail's invalid credentials");
	CHECK(imap_refusal_is_auth("[ALERT] Please log in via your web browser: "
				   "https://support.google.com/mail/accounts/answer/78754 (Failure)"), "Gmail's web-browser alert");
	CHECK(imap_refusal_is_auth("[ALERT] Please verify your account by going to https://login.yahoo.com"), "a verify alert");
	CHECK(!imap_refusal_is_auth("[ALERT] Your mailbox is almost full"), "an alert about something else");
	CHECK(!imap_refusal_is_auth("[TRYCREATE] No folder"), "another code");
	char *c = app_password_clean("abcd efgh ijkl mnop");
	SAME(c, "abcdefghijklmnop");
	g_free(c);
	c = app_password_clean(" abcd\u00a0efgh\u202fijkl\tmnop\n");
	SAME(c, "abcdefghijklmnop");
	g_free(c);
	c = app_password_clean("abcd-efgh-ijkl-mnop");   /* (hyphens are part of some) */
	SAME(c, "abcd-efgh-ijkl-mnop");
	g_free(c);
	Account *a = account_new();
	g_free(a->provider);
	a->provider = g_strdup("other");
	a->imap_host = g_strdup("IMAP.gmail.com");
	const Provider *p = provider_for_account(a);
	SAME(p ? p->id : NULL, "gmail");
	const AppPassword *apw = app_password_for(a);
	CHECK(apw && apw->length == 16 && strstr(apw->url, "myaccount.google.com/apppasswords"), "Google's app passwords page");
	SAME(apw ? apw->button : NULL, "Open Google’s App Passwords Page");
	g_free(a->imap_host);
	a->imap_host = g_strdup("imap.xtra.co.nz");
	CHECK(!app_password_for(a), "Xtra takes the normal password");
	g_free(a->provider);
	a->provider = g_strdup("yahoo");
	apw = app_password_for(a);
	CHECK(apw && !strcmp(apw->who, "Yahoo"), "Yahoo's");
	account_free(a);
	CHECK(provider_for_email("someone@googlemail.com") && provider_for_email("someone@googlemail.com")->app_password,
	      "googlemail.com is Google's, app password up front");
}

/* ---- Signing in with Google and Microsoft: the parts that need no server ---- */

static void t_oauth_units(void)
{
	/* RFC 7636, appendix B */
	char *c = oauth_pkce_challenge("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk");
	SAME(c, "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
	g_free(c);
	const char *j = "{ \"access_token\" : \"ya29.a\\\"b\\\\c\\/d\", \"expires_in\": 3599,"
			" \"nested\": {\"refresh_token\": \"no\", \"a\": [1, {\"b\": \"}\"}]},"
			" \"refresh_token\":\"1//0e\", \"u\": \"\\u00e9\\ud83d\\ude00\", \"t\": true }";
	char *v = oauth_json_get(j, "access_token");
	SAME(v, "ya29.a\"b\\c/d");
	g_free(v);
	v = oauth_json_get(j, "expires_in");
	SAME(v, "3599");
	g_free(v);
	v = oauth_json_get(j, "refresh_token");
	SAME(v, "1//0e");   /* the top level's, not the nested one */
	g_free(v);
	v = oauth_json_get(j, "u");
	SAME(v, "é😀");
	g_free(v);
	v = oauth_json_get(j, "t");
	SAME(v, "true");
	g_free(v);
	CHECK(!oauth_json_get(j, "b") && !oauth_json_get(j, "missing") && !oauth_json_get("[1]", "a") && !oauth_json_get("", "a"),
	      "absent keys");
	v = oauth_json_get("{\"error\":\"invalid_grant\",\"error_codes\":[70000],\"error_description\":\"AADSTS70000: no\"}",
			   "error_description");
	SAME(v, "AADSTS70000: no");
	g_free(v);
	v = oauth_json_get("{\"a\":\"unterminated", "a");   /* (whatever it is, no crash) */
	g_free(v);
	const Provider *g = provider_by_id("gmail"), *o = provider_by_id("outlook"), *y = provider_by_id("yahoo");
	SAME(oauth_service_for_provider(g), "google");
	SAME(oauth_service_for_provider(o), "microsoft");
	CHECK(!oauth_service_for_provider(y), "Yahoo: no sign-in of Mail's");
	SAME(oauth_name("microsoft"), "Microsoft");
}

/* ---- Against a server ---- */

static Account *test_account(int argc, char **argv, int first)
{
	Account *a = account_new();
	a->id = g_strdup("t1");
	a->imap_host = g_strdup(argv[first]);
	a->imap_port = atoi(argv[first + 1]);
	a->imap_sec = SEC_TLS;
	a->email = g_strdup(argc > first + 2 ? argv[first + 2] : "test@example.com");
	a->imap_user = g_strdup(a->email);
	a->smtp_host = g_strdup(argv[first]);
	a->smtp_port = 465;
	a->desc = g_strdup("Test");
	const char *pw = g_getenv("G4_MAIL_TEST_PASSWORD");
	if (pw)
		secret_store(a->id, pw, NULL);
	if (!accounts)
		accounts = g_ptr_array_new();
	g_ptr_array_add(accounts, a);
	return a;
}

static int t_imap(int argc, char **argv)
{
	if (argc < 6)
		return 2;
	GError *e = NULL;
	gint64 t0 = g_get_monotonic_time();
	Imap *im = imap_connect(argv[2], atoi(argv[3]), !strcmp(argv[4], "tls"), argv[5], g_getenv("G4_MAIL_TEST_PASSWORD"), FALSE, &e);
	if (!im) {
		printf("connect: %s (code %d)\n", e->message, e->code);
		CertInfo *c = conn_take_cert_problem();
		if (c)
			printf("certificate: %s | %s | %s\n", c->subject, c->sha256, c->problem);
		cert_info_free(c);
		return 1;
	}
	printf("connected in %d ms: %s\n", (int)((g_get_monotonic_time() - t0) / 1000), imap_tls_summary(im));
	printf("IDLE %d CONDSTORE %d ESEARCH %d MOVE %d UIDPLUS %d PREVIEW %d LIST-STATUS %d SPECIAL-USE %d\n",
	       imap_has(im, "IDLE"), imap_has(im, "CONDSTORE"), imap_has(im, "ESEARCH"), imap_has(im, "MOVE"),
	       imap_has(im, "UIDPLUS"), imap_has(im, "PREVIEW"), imap_has(im, "LIST-STATUS"), imap_has(im, "SPECIAL-USE"));
	GPtrArray *fs = g_ptr_array_new();
	if (!imap_list(im, fs, &e)) {
		printf("list: %s\n", e->message);
		return 1;
	}
	for (guint i = 0; i < fs->len; i++) {
		ImapFolder *f = fs->pdata[i];
		printf("  folder %-20s role %d total %d unseen %d\n", f->name, f->role, f->total, f->unseen);
	}
	ImapSelected sel;
	if (!imap_select(im, "INBOX", FALSE, &sel, &e)) {
		printf("select: %s\n", e->message);
		return 1;
	}
	printf("INBOX: %u messages, uidvalidity %u, uidnext %u, modseq %" G_GUINT64_FORMAT "\n", sel.exists, sel.uidvalidity,
	       sel.uidnext, sel.modseq);
	GArray *uids = g_array_new(FALSE, FALSE, sizeof(guint32));
	t0 = g_get_monotonic_time();
	imap_uid_search(im, "ALL", uids, &e);
	printf("UID SEARCH ALL: %u in %d ms\n", uids->len, (int)((g_get_monotonic_time() - t0) / 1000));
	if (uids->len) {
		guint take = MIN(uids->len, 400);
		char *set = uidset_from_array(&g_array_index(uids, guint32, uids->len - take), take);
		GPtrArray *hs = g_ptr_array_new_with_free_func((GDestroyNotify)imap_header_free);
		t0 = g_get_monotonic_time();
		gboolean ok = imap_fetch_headers(im, set, TRUE, hs, &e);
		printf("headers of the newest %u: %s, %u in %d ms\n", take, ok ? "ok" : e->message, hs->len,
		       (int)((g_get_monotonic_time() - t0) / 1000));
		if (hs->len) {
			ImapHeader *h = hs->pdata[hs->len - 1];
			printf("  newest: uid %u from [%s] subject [%s] attach %d preview [%.60s] text %s/%s/%s\n", h->uid,
			       h->from_name ? h->from_name : h->from_addr, h->subject, h->attach, h->preview ? h->preview : "",
			       h->text_section ? h->text_section : "-", h->text_encoding ? h->text_encoding : "-",
			       h->text_charset ? h->text_charset : "-");
			GBytes *b = imap_fetch_message(im, h->uid, &e);
			printf("  whole message: %" G_GSIZE_FORMAT " bytes\n", b ? g_bytes_get_size(b) : 0);
			if (b)
				g_bytes_unref(b);
		}
		g_ptr_array_free(hs, TRUE);
		g_free(set);
	}
	imap_close(im);
	return 0;
}

static int t_smtp(int argc, char **argv)
{
	if (argc < 8)
		return 2;
	Outgoing o = {0};
	o.from_name = "G4 Mail test";
	o.from_addr = argv[6];
	o.to = argv[7];
	o.subject = "Test from mail-test ✉";
	o.body = "Sent by Mail's tests.\n";
	GError *e = NULL;
	GBytes *b = build_message(&o, &e);
	GPtrArray *r = g_ptr_array_new();
	g_ptr_array_add(r, argv[7]);
	gint64 t0 = g_get_monotonic_time();
	gboolean ok = smtp_send(argv[2], atoi(argv[3]), !strcmp(argv[4], "tls"), argv[5], g_getenv("G4_MAIL_TEST_PASSWORD"), FALSE,
				argv[6], r, b, &e);
	printf("smtp: %s in %d ms\n", ok ? "sent" : e->message, (int)((g_get_monotonic_time() - t0) / 1000));
	return ok ? 0 : 1;
}

/* Wait for events until `until` says so (or the time's up). */
static Event *wait_event(int seconds, EventKind kind)
{
	gint64 end = g_get_monotonic_time() + (gint64)seconds * G_USEC_PER_SEC;
	while (g_get_monotonic_time() < end) {
		g_main_context_iteration(NULL, FALSE);
		Event *e = g_async_queue_timeout_pop(events, 20000);
		if (!e)
			continue;
		if (e->kind == kind)
			return e;
		event_free(e);
	}
	return NULL;
}

static int t_sync(int argc, char **argv)
{
	Account *a = test_account(argc, argv, 2);
	sqlite3 *db = store_open();
	gint64 t0 = g_get_monotonic_time();
	sync_start(a);
	gint64 inbox = 0;
	int first_ms = -1, total = 0, want = -1;
	while ((g_get_monotonic_time() - t0) < 600 * G_USEC_PER_SEC) {
		Event *e = wait_event(5, EV_FOLDER_CHANGED);
		if (!inbox)
			inbox = store_folder_role(db, a->id, ROLE_INBOX);
		if (!inbox)
			continue;
		Folder *f = store_folder(db, inbox);
		GArray *u = store_uids(db, inbox);
		total = u->len;
		g_array_unref(u);
		if (f && want < 0) {
			ImapSelected s;
			GError *er = NULL;
			char *pw = secret_lookup(a->id);
			Imap *im = imap_connect(a->imap_host, a->imap_port, TRUE, a->imap_user, pw, FALSE, &er);
			wipe_free(pw);
			if (im && imap_select(im, "INBOX", TRUE, &s, &er))
				want = s.exists;
			imap_close(im);
		}
		if (total > 0 && first_ms < 0) {
			first_ms = (int)((g_get_monotonic_time() - t0) / 1000);
			printf("first %d headers in the cache after %d ms\n", total, first_ms);
		}
		folder_free(f);
		if (e)
			event_free(e);
		if (want >= 0 && total >= want)
			break;
	}
	printf("all %d of %d headers in the cache after %d ms\n", total, want, (int)((g_get_monotonic_time() - t0) / 1000));
	/* a page of the list, as the window reads it */
	t0 = g_get_monotonic_time();
	sqlite3_stmt *s;
	sqlite3_prepare_v2(db, "SELECT id, thread, flags FROM msgs WHERE folder=? ORDER BY date DESC", -1, &s, NULL);
	sqlite3_bind_int64(s, 1, inbox);
	GHashTable *threads = g_hash_table_new(g_int64_hash, g_int64_equal);
	int rows = 0;
	static gint64 keys[100000];
	while (sqlite3_step(s) == SQLITE_ROW) {
		keys[rows % 100000] = sqlite3_column_int64(s, 1);
		g_hash_table_add(threads, &keys[rows % 100000]);
		rows++;
	}
	sqlite3_finalize(s);
	printf("ordering %d messages into %u conversations: %d ms\n", rows, g_hash_table_size(threads),
	       (int)((g_get_monotonic_time() - t0) / 1000));
	g_hash_table_unref(threads);
	sync_stop(a);
	store_close(db);
	g_usleep(500000);
	return want >= 0 && total >= want ? 0 : 1;
}

static int t_idle(int argc, char **argv)
{
	Account *a = test_account(argc, argv, 2);
	int secs = argc > 5 ? atoi(argv[5]) : 60;
	sync_start(a);
	/* the first sync isn't "new mail" */
	Event *e;
	while ((e = wait_event(30, EV_FOLDER_CHANGED))) {
		sqlite3 *db = store_open();
		gint64 inbox = store_folder_role(db, a->id, ROLE_INBOX);
		store_close(db);
		gboolean is_inbox = e->folder == inbox;
		event_free(e);
		if (is_inbox)
			break;
	}
	printf("ready: deliver a message now (waiting %d s)\n", secs);
	fflush(stdout);
	gint64 t0 = g_get_monotonic_time();
	e = wait_event(secs, EV_NEW_MAIL);
	if (e) {
		printf("new mail: %u message(s) after %d ms\n", e->ids->len, (int)((g_get_monotonic_time() - t0) / 1000));
		event_free(e);
	} else {
		printf("no new mail seen\n");
	}
	sync_stop(a);
	g_usleep(300000);
	return e ? 0 : 1;
}

/* Against the fake Gmail and Yahoo (scripts/tests/mail-fake-provider.py): log in with the
 * normal password, a wrong one, and the app password as Google shows it (with spaces),
 * by IMAP and SMTP, and through the worker as the window sees it. */
static Account *fake_account(const char *id, const char *provider, const char *email, const char *host, int imap_port,
			     int smtp_port)
{
	Account *a = account_new();
	a->id = g_strdup(id);
	g_free(a->provider);
	a->provider = g_strdup(provider);
	a->email = g_strdup(email);
	a->imap_user = g_strdup(email);
	a->smtp_user = g_strdup(email);
	a->imap_host = g_strdup(host);
	a->smtp_host = g_strdup(host);
	a->imap_port = imap_port;
	a->smtp_port = smtp_port;
	a->imap_sec = a->smtp_sec = SEC_TLS;
	a->desc = g_strdup(email);
	if (!accounts)
		accounts = g_ptr_array_new();
	g_ptr_array_add(accounts, a);
	return a;
}

static void try_imap(Account *a, const char *pass, int want_code, const char *want_text)
{
	GError *e = NULL;
	Imap *im = imap_connect(a->imap_host, a->imap_port, TRUE, a->imap_user, pass, FALSE, &e);
	if (want_code < 0) {
		CHECK(im != NULL, "%s: IMAP signs in (%s)", a->email, e ? e->message : "");
		if (im) {
			GPtrArray *fs = g_ptr_array_new();
			CHECK(imap_list(im, fs, &e) && fs->len >= 2, "%s: folders listed", a->email);
			g_ptr_array_free(fs, TRUE);
		}
	} else {
		CHECK(!im && e && e->code == want_code, "%s: IMAP refused with code %d, got %d (%s)", a->email, want_code,
		      e ? e->code : -1, e ? e->message : "signed in");
		CHECK(e && strstr(e->message, want_text), "%s: says [%s], got [%s]", a->email, want_text, e ? e->message : "");
		printf("  IMAP %s: %s\n", a->email, e ? e->message : "");
	}
	imap_close(im);
	g_clear_error(&e);
}

static void try_smtp(Account *a, const char *pass, int want_code, const char *want_text)
{
	GError *e = NULL;
	gboolean ok = smtp_check(a->smtp_host, a->smtp_port, TRUE, a->smtp_user, pass, FALSE, &e);
	if (want_code < 0) {
		CHECK(ok, "%s: SMTP signs in (%s)", a->email, e ? e->message : "");
	} else {
		CHECK(!ok && e && e->code == want_code, "%s: SMTP refused with code %d, got %d (%s)", a->email, want_code,
		      e ? e->code : -1, e ? e->message : "signed in");
		CHECK(e && strstr(e->message, want_text), "%s: says [%s], got [%s]", a->email, want_text, e ? e->message : "");
		printf("  SMTP %s: %s\n", a->email, e ? e->message : "");
	}
	g_clear_error(&e);
}

static int t_apppw(const char *host)
{
	Account *g = fake_account("g1", "gmail", "aroha.test@gmail.com", host, 12993, 12465);
	/* the normal password, with 2-Step Verification on: Google wants an app password */
	try_imap(g, "kauri-normal-pass", MAIL_ERR_AUTH, "Application-specific password required");
	try_smtp(g, "kauri-normal-pass", MAIL_ERR_AUTH, "5.7.9 Application-specific password required");
	/* a wrong one */
	try_imap(g, "not-my-password", MAIL_ERR_AUTH, "Invalid credentials");
	try_smtp(g, "not-my-password", MAIL_ERR_AUTH, "5.7.8 Username and Password not accepted");
	/* each of those gets the app-password sheet: the account is Google's */
	const AppPassword *apw = app_password_for(g);
	CHECK(apw && !strcmp(apw->who, "Google"), "Gmail's refusals lead to Google's app-password sheet");
	/* the app password as Google shows it, pasted: spaces and all */
	char *clean = app_password_clean("wxyz abcd efgh jkmn");
	try_imap(g, clean, -1, NULL);
	try_smtp(g, clean, -1, NULL);
	/* no 2-Step Verification: the normal password is just refused */
	Account *t = fake_account("g2", "gmail", "tane.test@gmail.com", host, 12993, 12465);
	try_imap(t, "rimu-normal-pass", MAIL_ERR_AUTH, "Invalid credentials");
	/* Google wanting the sign-in confirmed in a browser: an [ALERT] about logging in */
	Account *w = fake_account("g3", "other", "web.test@gmail.com", host, 12993, 12465);
	try_imap(w, "totara-normal-pass", MAIL_ERR_AUTH, "Please log in via your web browser");
	/* Yahoo's */
	Account *y = fake_account("y1", "yahoo", "mere.test@yahoo.com", host, 12994, 12466);
	try_imap(y, "pohutukawa-normal", MAIL_ERR_AUTH, "Invalid credentials");
	try_smtp(y, "pohutukawa-normal", MAIL_ERR_AUTH, "5.7.0");
	apw = app_password_for(y);
	CHECK(apw && !strcmp(apw->who, "Yahoo"), "Yahoo's refusals lead to Yahoo's app-password sheet");
	try_imap(y, "qrstuvwxyzabcdef", -1, NULL);
	/* through the worker, as the window sees it: the normal password kept, then the error
	 * event the window answers with password_sheet(), which shows Google's app-password
	 * sheet for this account */
	secret_store(g->id, "kauri-normal-pass", NULL);
	sync_start(g);
	Event *ev = wait_event(30, EV_ERROR);
	CHECK(ev && ev->code == MAIL_ERR_AUTH && ev->text && strstr(ev->text, "Application-specific password required"),
	      "the worker reports Gmail's refusal as a sign-in problem (code %d: %s)", ev ? ev->code : -1, ev ? ev->text : "none");
	if (ev)
		event_free(ev);
	sync_stop(g);
	/* the app password, kept as the sheet keeps it: the worker gets on */
	secret_store(g->id, clean, NULL);
	sync_start(g);
	ev = wait_event(30, EV_ONLINE);
	CHECK(ev != NULL, "with the app password the worker connects (%s)", ev && ev->text ? ev->text : "");
	if (ev)
		event_free(ev);
	sync_stop(g);
	secret_forget(g->id);
	wipe_free(clean);
	g_usleep(300000);
	printf("%d passed, %d failed\n", passes, fails);
	return fails ? 1 : 0;
}

/* The fake provider's /admin: a GET, its JSON */
static size_t on_admin_data(char *p, size_t size, size_t n, void *u)
{
	g_string_append_len(u, p, size * n);
	return size * n;
}

static char *admin(const char *host, const char *what)
{
	char *url = g_strdup_printf("https://%s:12443/admin/%s", host, what);
	GString *b = g_string_new(NULL);
	CURL *c = curl_easy_init();
	curl_easy_setopt(c, CURLOPT_URL, url);
	curl_easy_setopt(c, CURLOPT_CAINFO, g_getenv("SSL_CERT_FILE"));
	curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_admin_data);
	curl_easy_setopt(c, CURLOPT_WRITEDATA, b);
	curl_easy_perform(c);
	curl_easy_cleanup(c);
	g_free(url);
	return g_string_free(b, FALSE);
}

static int stat_of(const char *host, const char *key)
{
	char *j = admin(host, "stats"), *v = oauth_json_get(j, key);
	int n = v ? atoi(v) : -1;
	g_free(v);
	g_free(j);
	return n;
}

typedef struct {
	gboolean done;
	char *refresh, *access, *msg;
	int expires, code;
} Signed;

static void on_signed(const char *refresh, const char *access, int expires_in, const GError *err, gpointer u)
{
	Signed *r = u;
	r->done = TRUE;
	r->refresh = g_strdup(refresh);
	r->access = g_strdup(access);
	r->expires = expires_in;
	r->code = err ? err->code : -1;
	r->msg = err ? g_strdup(err->message) : NULL;
}

static void signed_clear(Signed *r)
{
	g_free(r->refresh);
	g_free(r->access);
	g_free(r->msg);
	memset(r, 0, sizeof *r);
}

static void spin(int ms, gboolean *until)
{
	gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
	while ((!until || !*until) && g_get_monotonic_time() < end) {
		while (g_main_context_iteration(NULL, FALSE))
			;
		g_usleep(10000);
	}
}

/* Sign in in the stand-in browser; the flow's answer in r */
static OAuthFlow *sign_in(const char *svc, const char *email, Signed *r, int wait_ms)
{
	signed_clear(r);
	GError *e = NULL;
	OAuthFlow *f = oauth_signin(svc, email, on_signed, r, &e);
	CHECK(f != NULL, "%s: the sign-in starts (%s)", svc, e ? e->message : "");
	g_clear_error(&e);
	if (f && wait_ms)
		spin(wait_ms, &r->done);
	return f;
}

static void keep(Account *a, Signed *r)
{
	if (!r->refresh || !r->access)
		return;   /* (the sign-in failed: said already) */
	char *label = g_strdup_printf("Mail sign-in (%s)", oauth_name(oauth_service_for(a)));
	secret_store_labelled(a->id, r->refresh, label, NULL);
	oauth_remember(a->id, r->access, r->expires);
	g_free(label);
}

static gboolean imap_ok(Account *a, int *code, char **msg)
{
	GError *e = NULL;
	Imap *im = account_imap_connect(a, &e);
	if (code)
		*code = e ? e->code : -1;
	if (msg)
		*msg = e ? g_strdup(e->message) : NULL;
	gboolean ok = im != NULL;
	if (im) {
		GPtrArray *fs = g_ptr_array_new();
		ok = imap_list(im, fs, NULL) && fs->len >= 2;
		g_ptr_array_free(fs, TRUE);
	} else {
		printf("  IMAP %s: %s\n", a->email, e ? e->message : "?");
	}
	imap_close(im);
	g_clear_error(&e);
	return ok;
}

static gboolean send_ok(Account *a, const char *subject)
{
	Outgoing o = {0};
	o.from_name = "Test";
	o.from_addr = a->email;
	o.to = "mere@example.org";
	o.subject = (char *)subject;
	o.body = "Sent by mail-test oauth.\n";
	GBytes *b = build_message(&o, NULL);
	GPtrArray *r = g_ptr_array_new();
	g_ptr_array_add(r, "mere@example.org");
	GError *e = NULL;
	gboolean ok = b && account_smtp(a, r, b, &e);
	if (!ok)
		printf("  SMTP %s: %s\n", a->email, e ? e->message : "?");
	g_clear_error(&e);
	g_ptr_array_free(r, TRUE);
	if (b)
		g_bytes_unref(b);
	g_free(o.msgid);
	return ok;
}

/* the port a flow waits on, from its page's redirect_uri */
static int flow_port(OAuthFlow *f)
{
	const char *u = strstr(oauth_flow_url(f), "redirect_uri=");
	const char *p = u ? strstr(u, "%3A") : NULL;
	p = p ? strstr(p + 3, "%3A") : NULL;
	return p ? atoi(p + 3) : 0;
}

/* a GET to the port, as anything else on this computer could send: the status, or 0 */
static int knock(int port, const char *path)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	struct sockaddr_in a = {0};
	a.sin_family = AF_INET;
	a.sin_port = htons(port);
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	int status = 0;
	if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0) {
		char *rq = g_strdup_printf("GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path);
		if (write(fd, rq, strlen(rq)) > 0) {
			char buf[512] = "";
			ssize_t n = read(fd, buf, sizeof buf - 1);
			if (n > 12)
				status = atoi(buf + 9);
		}
		g_free(rq);
	}
	close(fd);
	return status;
}

static int t_oauth(const char *host)
{
	CHECK(oauth_configured("google") && oauth_configured("microsoft"), "the test oauth.conf is read");
	g_free(admin(host, "mode?m=consent"));
	Signed r = {0};

	/* Google: the whole sign-in */
	printf("-- Google: sign in in the browser\n");
	sign_in("google", "kiri.test@gmail.com", &r, 20000);
	CHECK(r.done && r.code < 0, "signed in with Google (%s)", r.msg ? r.msg : "");
	CHECK(r.refresh && g_str_has_prefix(r.refresh, "1//0fake-") && r.access && r.expires == 3599, "tokens back");
	CHECK(stat_of(host, "code") == 1 && stat_of(host, "bad_state_or_pkce") == 0, "the code exchanged once, PKCE checked");
	Account *g = fake_account("o1", "gmail", "kiri.test@gmail.com", host, 12993, 12465);
	g->oauth = TRUE;
	keep(g, &r);
	int x0 = stat_of(host, "xoauth2");
	CHECK(imap_ok(g, NULL, NULL), "Gmail IMAP with the token");
	CHECK(send_ok(g, "Kia ora from XOAUTH2"), "Gmail SMTP with the token");
	CHECK(stat_of(host, "xoauth2") == x0 + 2, "XOAUTH2, where both are offered");
	CHECK(stat_of(host, "sent") >= 1, "the message arrived");

	/* the server refuses the kept token (it ran out early): a fresh one, once */
	printf("-- the token refused: refreshed\n");
	int rf = stat_of(host, "refresh"), bad = stat_of(host, "bearer_refused");
	g_free(admin(host, "expire?user=kiri.test@gmail.com"));
	CHECK(imap_ok(g, NULL, NULL), "IMAP again after a refresh");
	CHECK(stat_of(host, "refresh") == rf + 1 && stat_of(host, "bearer_refused") == bad + 1, "one refusal, one refresh");
	g_free(admin(host, "expire?user=kiri.test@gmail.com"));
	CHECK(send_ok(g, "After the refresh"), "SMTP again after a refresh");
	CHECK(stat_of(host, "refresh") == rf + 2, "SMTP refreshed too");

	/* the kept token about to run out: refreshed before it's used */
	gboolean fresh = TRUE;
	char *tok = oauth_access_token(g, FALSE, &fresh, NULL);
	CHECK(tok && !fresh, "the kept token, from memory");
	oauth_remember(g->id, tok, 60);
	wipe_free(tok);
	rf = stat_of(host, "refresh");
	bad = stat_of(host, "bearer_refused");
	CHECK(imap_ok(g, NULL, NULL), "IMAP with a token refreshed ahead of time");
	CHECK(stat_of(host, "refresh") == rf + 1 && stat_of(host, "bearer_refused") == bad, "refreshed before, never refused");

	/* OAUTHBEARER where only that is offered */
	printf("-- OAUTHBEARER\n");
	Account *b = fake_account("o3", "gmail", "kiri.test@gmail.com", host, 12996, 12467);
	b->oauth = TRUE;
	char *rt = secret_lookup(g->id);
	secret_store(b->id, rt, NULL);
	wipe_free(rt);
	int ob = stat_of(host, "oauthbearer");
	CHECK(imap_ok(b, NULL, NULL) && send_ok(b, "Kia ora from OAUTHBEARER"), "IMAP and SMTP by OAUTHBEARER");
	g_free(admin(host, "expire?user=kiri.test@gmail.com"));
	CHECK(imap_ok(b, NULL, NULL), "OAUTHBEARER refused (invalid_token), refreshed, in");
	CHECK(stat_of(host, "oauthbearer") >= ob + 4, "OAUTHBEARER used (%d)", stat_of(host, "oauthbearer") - ob);

	/* revoked: sign in again */
	printf("-- revoked\n");
	g_free(admin(host, "revoke?user=kiri.test@gmail.com"));
	int code = 0;
	char *msg = NULL;
	CHECK(!imap_ok(g, &code, &msg) && code == MAIL_ERR_SIGNIN && msg && strstr(msg, "Token has been expired or revoked"),
	      "revoked: sign in again (code %d: %s)", code, msg ? msg : "");
	g_free(msg);
	sync_start(g);
	Event *ev = wait_event(30, EV_ERROR);
	CHECK(ev && ev->code == MAIL_ERR_SIGNIN, "the worker says so too, for the window's sign-in sheet (%d: %s)", ev ? ev->code : -1,
	      ev ? ev->text : "none");
	if (ev)
		event_free(ev);
	sync_stop(g);
	sign_in("google", g->email, &r, 20000);
	CHECK(r.done && r.code < 0, "signed in again");
	keep(g, &r);
	CHECK(imap_ok(g, NULL, NULL), "and in");
	sync_start(g);
	ev = wait_event(30, EV_ONLINE);
	CHECK(ev != NULL, "the worker connects again");
	if (ev)
		event_free(ev);
	sync_stop(g);

	/* Microsoft: Outlook's IMAP, SMTP with STARTTLS, refresh tokens that rotate */
	printf("-- Microsoft\n");
	sign_in("microsoft", "rangi.test@outlook.com", &r, 20000);
	CHECK(r.done && r.code < 0 && r.refresh && g_str_has_prefix(r.refresh, "M.C5fake-"), "signed in with Microsoft (%s)",
	      r.msg ? r.msg : "");
	Account *m = fake_account("o2", "outlook", "rangi.test@outlook.com", host, 12995, 12587);
	m->smtp_sec = SEC_STARTTLS;
	m->oauth = TRUE;
	keep(m, &r);
	CHECK(imap_ok(m, NULL, NULL), "Outlook IMAP with the token");
	CHECK(send_ok(m, "Kia ora from Outlook"), "Outlook SMTP (STARTTLS) with the token");
	char *old = secret_lookup(m->id);
	oauth_forget(m->id);
	CHECK(imap_ok(m, NULL, NULL), "refreshed");
	char *now = secret_lookup(m->id);
	CHECK(old && now && strcmp(old, now), "the new refresh token kept");
	oauth_forget(m->id);
	CHECK(imap_ok(m, NULL, NULL), "and it works (the old one is used up)");
	wipe_free(old);
	wipe_free(now);
	g_free(admin(host, "revoke?user=rangi.test@outlook.com"));
	CHECK(!imap_ok(m, &code, &msg) && code == MAIL_ERR_SIGNIN && msg && strstr(msg, "AADSTS70000") && !strstr(msg, "Trace ID"),
	      "Microsoft's revoked: sign in again, its first words only (%s)", msg ? msg : "");
	g_free(msg);
	/* a password to Outlook: refused, as Microsoft does */
	GError *e = NULL;
	Imap *im = imap_connect(host, 12995, TRUE, m->email, "a-password", FALSE, &e);
	CHECK(!im && e && e->code == MAIL_ERR_AUTH, "Outlook refuses a password (%s)", e ? e->message : "");
	imap_close(im);
	g_clear_error(&e);

	/* the person says no */
	printf("-- denied\n");
	g_free(admin(host, "mode?m=deny"));
	sign_in("google", "kiri.test@gmail.com", &r, 20000);
	CHECK(r.done && r.code == MAIL_ERR_SIGNIN && r.msg && strstr(r.msg, "didn’t allow"), "denied (%s)", r.msg ? r.msg : "");

	/* someone else knocks on the port; then Cancel */
	printf("-- a stranger's request, then Cancel\n");
	g_free(admin(host, "mode?m=hang"));
	int a0 = stat_of(host, "authorize");
	OAuthFlow *f = sign_in("google", "kiri.test@gmail.com", &r, 0);
	gint64 end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
	while (stat_of(host, "authorize") == a0 && g_get_monotonic_time() < end)
		spin(100, NULL);
	int port = f ? flow_port(f) : 0;
	CHECK(port > 1024, "it waits on a port of its own (%d)", port);
	CHECK(knock(port, "/?code=4%2F0stolen&state=not-ours") == 400, "a request without Mail's state is refused");
	CHECK(knock(port, "/favicon.ico") == 404, "anything else: not found");
	spin(300, NULL);
	CHECK(!r.done, "and Mail keeps waiting for its own");
	oauth_flow_cancel(f);
	spin(1500, NULL);
	CHECK(!r.done, "Cancel: no answer comes");
	CHECK(knock(port, "/") == 0, "Cancel: the port is closed");
	g_free(admin(host, "mode?m=consent"));
	signed_clear(&r);
	g_usleep(300000);
	printf("%d passed, %d failed\n", passes, fails);
	return fails ? 1 : 0;
}

/* G4_MAIL_OAUTH_CONF empty, as G4 Linux ships until it's registered */
static int t_oauth_off(void)
{
	CHECK(!oauth_configured("google") && !oauth_configured("microsoft"), "no client IDs");
	GError *e = NULL;
	OAuthFlow *f = oauth_signin("microsoft", "rangi.test@outlook.com", on_signed, NULL, &e);
	CHECK(!f && e && strstr(e->message, "can’t sign in to Microsoft yet"), "no sign-in without one (%s)", e ? e->message : "");
	g_clear_error(&e);
	Account *g = fake_account("o9", "gmail", "kiri.test@gmail.com", "localhost", 12993, 12465);
	g->oauth = TRUE;
	char *t = oauth_access_token(g, FALSE, NULL, &e);
	CHECK(!t && e && e->code == MAIL_ERR_SIGNIN, "an account signed in before: sign in again (%s)", e ? e->message : "");
	g_clear_error(&e);
	CHECK(app_password_for(g) != NULL, "and Google's falls back to its app password");
	printf("%d passed, %d failed\n", passes, fails);
	return fails ? 1 : 0;
}

static int t_autoconfig(const char *email)
{
	Account *a = account_new();
	a->email = g_strdup(email);
	GString *log = g_string_new(NULL);
	GError *e = NULL;
	gboolean ok = autoconfig_find(a, log, &e);
	printf("%s", log->str);
	if (ok)
		printf("IMAP %s:%d %s user %s\nSMTP %s:%d %s user %s\n", a->imap_host, a->imap_port,
		       a->imap_sec == SEC_TLS ? "TLS" : "STARTTLS", a->imap_user, a->smtp_host, a->smtp_port,
		       a->smtp_sec == SEC_TLS ? "TLS" : "STARTTLS", a->smtp_user);
	else
		printf("not found: %s\n", e->message);
	return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
	mail_debug = g_getenv("G4_MAIL_DEBUG") != NULL;
	events = g_async_queue_new();
	loop = g_main_loop_new(NULL, FALSE);
	const char *what = argc > 1 ? argv[1] : "mime";
	int r = 0;
	if (!strcmp(what, "mime")) {
		t_headers();
		t_encodings();
		t_mime();
		t_addresses();
		t_html();
		t_build();
		t_imap_parse();
		t_app_password_units();
		t_oauth_units();
		printf("%d passed, %d failed\n", passes, fails);
		r = fails ? 1 : 0;
	} else if (!strcmp(what, "imap")) {
		r = t_imap(argc, argv);
	} else if (!strcmp(what, "smtp")) {
		r = t_smtp(argc, argv);
	} else if (!strcmp(what, "sync") && argc >= 4) {
		r = t_sync(argc, argv);
	} else if (!strcmp(what, "idle") && argc >= 4) {
		r = t_idle(argc, argv);
	} else if (!strcmp(what, "oauth")) {
		r = t_oauth(argc > 2 ? argv[2] : "localhost");
	} else if (!strcmp(what, "oauth-off")) {
		r = t_oauth_off();
	} else if (!strcmp(what, "apppw")) {
		r = t_apppw(argc > 2 ? argv[2] : "localhost");
	} else if (!strcmp(what, "autoconfig") && argc >= 3) {
		r = t_autoconfig(argv[2]);
	} else {
		printf("see the top of test.c\n");
		r = 2;
	}
	return r;
}
