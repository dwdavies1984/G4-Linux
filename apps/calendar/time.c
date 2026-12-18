/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Time zones and dates.
 *
 * Every time is kept as seconds since 1970 (UTC) and shown in one zone: the system's
 * (Pacific/Auckland on a Mac set up in New Zealand, and when nothing says otherwise),
 * or the one chosen in Settings, Advanced.
 *
 * An event's own times carry their zone's name (TZID=Pacific/Auckland). That name is
 * looked up in the system's time zone files (sys-libs/timezone-data, through GLib),
 * which know every daylight-saving change, past and planned; failing that, the
 * VTIMEZONE written in the event's file (through libical), or Windows' names for
 * zones ("New Zealand Standard Time", from Outlook); failing all, the time is taken
 * as the display zone's, as a "floating" time is. */
#include "cal.h"

#include <langinfo.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

GTimeZone *disp_tz;
char *disp_tzid;
static GHashTable *zones;               /* name -> GTimeZone* (or the "none" marker) */
static gboolean month_first;            /* dates as 12/17/2026 (the locale's order) */
static const char NONE[] = "none";

static const char *const months[12] = {"January", "February", "March", "April", "May", "June", "July",
				       "August", "September", "October", "November", "December"};
static const char *const days[7] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
static const char *const days3[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char *const months3[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

const char *month_name(int m) { return m >= 1 && m <= 12 ? months[m - 1] : ""; }
const char *month_abbr(int m) { return m >= 1 && m <= 12 ? months3[m - 1] : ""; }
const char *day_name(int wd) { return days[((wd % 7) + 7) % 7]; }
const char *day_abbr(int wd) { return days3[((wd % 7) + 7) % 7]; }

/* Windows' names for zones (Outlook and Exchange write these), the common ones. */
static const char *const windows_zones[][2] = {
	{"New Zealand Standard Time", "Pacific/Auckland"}, {"Chatham Islands Standard Time", "Pacific/Chatham"},
	{"AUS Eastern Standard Time", "Australia/Sydney"}, {"E. Australia Standard Time", "Australia/Brisbane"},
	{"Cen. Australia Standard Time", "Australia/Adelaide"}, {"AUS Central Standard Time", "Australia/Darwin"},
	{"W. Australia Standard Time", "Australia/Perth"}, {"Tasmania Standard Time", "Australia/Hobart"},
	{"Fiji Standard Time", "Pacific/Fiji"}, {"Tonga Standard Time", "Pacific/Tongatapu"},
	{"Samoa Standard Time", "Pacific/Apia"}, {"Hawaiian Standard Time", "Pacific/Honolulu"},
	{"Tokyo Standard Time", "Asia/Tokyo"}, {"Korea Standard Time", "Asia/Seoul"},
	{"China Standard Time", "Asia/Shanghai"}, {"Singapore Standard Time", "Asia/Singapore"},
	{"India Standard Time", "Asia/Kolkata"}, {"Arabian Standard Time", "Asia/Dubai"},
	{"Russian Standard Time", "Europe/Moscow"}, {"GMT Standard Time", "Europe/London"},
	{"W. Europe Standard Time", "Europe/Berlin"}, {"Romance Standard Time", "Europe/Paris"},
	{"Central Europe Standard Time", "Europe/Budapest"}, {"Central European Standard Time", "Europe/Warsaw"},
	{"GTB Standard Time", "Europe/Bucharest"}, {"FLE Standard Time", "Europe/Helsinki"},
	{"Eastern Standard Time", "America/New_York"}, {"Central Standard Time", "America/Chicago"},
	{"Mountain Standard Time", "America/Denver"}, {"US Mountain Standard Time", "America/Phoenix"},
	{"Pacific Standard Time", "America/Los_Angeles"}, {"Alaskan Standard Time", "America/Anchorage"},
	{"Atlantic Standard Time", "America/Halifax"}, {"SA Pacific Standard Time", "America/Bogota"},
	{"E. South America Standard Time", "America/Sao_Paulo"}, {"South Africa Standard Time", "Africa/Johannesburg"},
	{"UTC", "UTC"}, {"Coordinated Universal Time", "UTC"}, {"Greenwich Standard Time", "Atlantic/Reykjavik"},
};

static gboolean zone_file_exists(const char *name)
{
	if (!name || !*name || strstr(name, "..") || name[0] == '/')
		return FALSE;
	if (!strcmp(name, "UTC") || !strcmp(name, "GMT"))
		return TRUE;
	const char *dir = g_getenv("TZDIR");
	g_autofree char *path = g_build_filename(dir ? dir : "/usr/share/zoneinfo", name, NULL);
	return g_file_test(path, G_FILE_TEST_IS_REGULAR);
}

/* A zone by name, from the system's files. NULL if it has no such zone. */
static GTimeZone *zone_named(const char *tzid)
{
	if (!tzid || !*tzid)
		return NULL;
	if (!zones)
		zones = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	gpointer hit;
	if (g_hash_table_lookup_extended(zones, tzid, NULL, &hit))
		return hit == NONE ? NULL : hit;
	GTimeZone *z = NULL;
	g_autofree char *name = g_strstrip(g_strdup(tzid));
	/* Names with a prefix: "/freeassociation.sourceforge.net/Pacific/Auckland",
	 * "/mozilla.org/20050126_1/Europe/London": try what follows each slash. */
	for (const char *p = name; p && !z; p = strchr(p + 1, '/')) {
		const char *cand = *p == '/' ? p + 1 : p;
		if (zone_file_exists(cand))
			z = g_time_zone_new_identifier(cand);
	}
	for (guint i = 0; !z && i < G_N_ELEMENTS(windows_zones); i++)
		if (!g_ascii_strcasecmp(name, windows_zones[i][0]))
			z = g_time_zone_new_identifier(windows_zones[i][1]);
	g_hash_table_replace(zones, g_strdup(tzid), z ? (gpointer)z : (gpointer)NONE);
	return z;
}

char *system_tzid(void)
{
	const char *tz = g_getenv("TZ");
	if (tz && *tz) {
		if (*tz == ':')
			tz++;
		const char *zi = strstr(tz, "zoneinfo/");
		if (zi)
			tz = zi + 9;
		if (zone_file_exists(tz))
			return g_strdup(tz);
	}
	g_autofree char *etc = NULL;
	if (g_file_get_contents("/etc/timezone", &etc, NULL, NULL)) {
		g_strstrip(etc);
		if (zone_file_exists(etc))
			return g_strdup(etc);
	}
	g_autofree char *link = g_file_read_link("/etc/localtime", NULL);
	if (link) {
		const char *zi = strstr(link, "zoneinfo/");
		if (zi && zone_file_exists(zi + 9))
			return g_strdup(zi + 9);
	}
	return g_strdup("Pacific/Auckland");
}

void time_init(void)
{
	/* The VTIMEZONEs libical writes are named plainly ("Pacific/Auckland"), as Apple's,
	 * Google's and Fastmail's are, not "/freeassociation.sourceforge.net/...". */
	icaltimezone_set_tzid_prefix("");
	g_free(disp_tzid);
	if (disp_tz)
		g_time_zone_unref(disp_tz);
	disp_tzid = settings.tz && zone_file_exists(settings.tz) ? g_strdup(settings.tz) : system_tzid();
	disp_tz = g_time_zone_new_identifier(disp_tzid);
	if (!disp_tz) {
		g_free(disp_tzid);
		disp_tzid = g_strdup("Pacific/Auckland");
		disp_tz = g_time_zone_new_identifier(disp_tzid);
	}
	if (!disp_tz) {
		g_free(disp_tzid);
		disp_tzid = g_strdup("UTC");
		disp_tz = g_time_zone_new_utc();
	}
	const char *df = nl_langinfo(D_FMT);
	const char *m = strstr(df, "%m"), *d = strstr(df, "%d");
	month_first = m && d && m < d;
}

/* ---- The display zone ---- */

GDateTime *local_dt(gint64 t)
{
	GDateTime *u = g_date_time_new_from_unix_utc(t);
	GDateTime *l = g_date_time_to_timezone(u, disp_tz);
	g_date_time_unref(u);
	return l;
}

gint64 day_start(int y, int m, int d)
{
	/* Out-of-range months and days roll over, as mktime's do. */
	while (m < 1) {
		m += 12;
		y--;
	}
	while (m > 12) {
		m -= 12;
		y++;
	}
	if (y < 1)
		y = 1;
	if (y > 9998)
		y = 9998;
	int extra = 0;
	if (d < 1 || d > days_in_month(y, m)) {
		extra = d - 1;
		d = 1;
	}
	GDateTime *dt = g_date_time_new(disp_tz, y, m, d, 0, 0, 0);
	if (extra) {
		GDateTime *n = g_date_time_add_days(dt, extra);
		g_date_time_unref(dt);
		dt = n;
	}
	gint64 t = g_date_time_to_unix(dt);
	g_date_time_unref(dt);
	return t;
}

void ymd(gint64 t, int *y, int *m, int *d)
{
	GDateTime *dt = local_dt(t);
	g_date_time_get_ymd(dt, y, m, d);
	g_date_time_unref(dt);
}

gint64 day_floor(gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	return day_start(y, m, d);
}

gint64 add_days(gint64 t, int n)
{
	GDateTime *dt = local_dt(t);
	GDateTime *r = g_date_time_add_days(dt, n);
	gint64 out = g_date_time_to_unix(r);
	g_date_time_unref(dt);
	g_date_time_unref(r);
	return out;
}

gint64 add_months(gint64 t, int n)
{
	GDateTime *dt = local_dt(t);
	GDateTime *r = g_date_time_add_months(dt, n);
	gint64 out = g_date_time_to_unix(r);
	g_date_time_unref(dt);
	g_date_time_unref(r);
	return out;
}

int weekday(gint64 t)
{
	GDateTime *dt = local_dt(t);
	int wd = g_date_time_get_day_of_week(dt) % 7;
	g_date_time_unref(dt);
	return wd;
}

int minute_of_day(gint64 t)
{
	GDateTime *dt = local_dt(t);
	int m = g_date_time_get_hour(dt) * 60 + g_date_time_get_minute(dt);
	g_date_time_unref(dt);
	return m;
}

int days_in_month(int y, int m)
{
	static const int n[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0))
		return 29;
	return m >= 1 && m <= 12 ? n[m - 1] : 30;
}

gint64 week_start_of(gint64 t)
{
	gint64 d = day_floor(t);
	int back = (weekday(d) - first_weekday() + 7) % 7;
	return back ? add_days(d, -back) : d;
}

gint64 day_at(gint64 day, int minutes)
{
	int y, m, d;
	ymd(day, &y, &m, &d);
	if (minutes >= 24 * 60)
		return add_days(day_start(y, m, d), minutes / (24 * 60)) + (minutes % (24 * 60)) * 60;
	GDateTime *dt = g_date_time_new(disp_tz, y, m, d, minutes / 60, minutes % 60, 0);
	gint64 t = dt ? g_date_time_to_unix(dt) : day + minutes * 60;
	if (dt)
		g_date_time_unref(dt);
	return t;
}

static int julian_of(gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	GDate g;
	g_date_clear(&g, 1);
	g_date_set_dmy(&g, (GDateDay)d, (GDateMonth)m, (GDateYear)y);
	return (int)g_date_get_julian(&g);
}

int day_diff(gint64 a, gint64 b)
{
	return julian_of(b) - julian_of(a);
}

int iso_week(gint64 t)
{
	GDateTime *dt = local_dt(t);
	int w = g_date_time_get_week_of_year(dt);
	g_date_time_unref(dt);
	return w;
}

/* ---- iCalendar's times ---- */

void zone_clear(Zone *z)
{
	if (z->gtz)
		g_time_zone_unref(z->gtz);
	z->gtz = NULL;
	z->itz = NULL;
}

static const char *prop_tzid(icalproperty *p)
{
	icalparameter *par = icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER);
	return par ? icalparameter_get_tzid(par) : NULL;
}

static Zone zone_for(struct icaltimetype t, const char *tzid, icalcomponent *root)
{
	Zone z = {0};
	if (t.is_date)
		return z;
	if (icaltime_is_utc(t)) {
		z.gtz = g_time_zone_new_utc();
		return z;
	}
	if (!tzid)
		return z;                       /* floating */
	GTimeZone *g = zone_named(tzid);
	if (g) {
		z.gtz = g_time_zone_ref(g);
		return z;
	}
	if (root)
		z.itz = icalcomponent_get_timezone(root, tzid);
	if (!z.itz)
		z.itz = icaltimezone_get_builtin_timezone_from_tzid(tzid);
	return z;
}

Zone prop_zone(icalproperty *p, icalcomponent *root)
{
	struct icaltimetype t = icalvalue_get_datetime(icalproperty_get_value(p));
	return zone_for(t, prop_tzid(p), root);
}

gint64 wall_to_unix(struct icaltimetype t, const Zone *z)
{
	if (t.is_date)
		return day_start(t.year, t.month, t.day);
	if (z && z->gtz) {
		GDateTime *dt = g_date_time_new(z->gtz, t.year, t.month, t.day, t.hour, t.minute, t.second);
		if (!dt)
			return 0;
		gint64 out = g_date_time_to_unix(dt);
		g_date_time_unref(dt);
		return out;
	}
	if (z && z->itz) {
		struct icaltimetype w = t;
		w.zone = NULL;
		return (gint64)icaltime_as_timet_with_zone(w, z->itz);
	}
	GDateTime *dt = g_date_time_new(disp_tz, t.year, t.month, t.day, t.hour, t.minute, t.second);
	if (!dt)
		return 0;
	gint64 out = g_date_time_to_unix(dt);
	g_date_time_unref(dt);
	return out;
}

struct icaltimetype unix_to_wall(gint64 t, const Zone *z, gboolean date)
{
	struct icaltimetype out = icaltime_null_time();
	if (z && z->itz && !z->gtz) {
		out = icaltime_from_timet_with_zone((time_t)t, date, z->itz);
		out.zone = NULL;
		return out;
	}
	GDateTime *u = g_date_time_new_from_unix_utc(t);
	GDateTime *l = g_date_time_to_timezone(u, z && z->gtz ? z->gtz : disp_tz);
	out.year = g_date_time_get_year(l);
	out.month = g_date_time_get_month(l);
	out.day = g_date_time_get_day_of_month(l);
	if (date) {
		out.is_date = 1;
	} else {
		out.hour = g_date_time_get_hour(l);
		out.minute = g_date_time_get_minute(l);
		out.second = g_date_time_get_second(l);
	}
	g_date_time_unref(u);
	g_date_time_unref(l);
	return out;
}

gint64 ical_time(struct icaltimetype t, const char *tzid, icalcomponent *root)
{
	if (icaltime_is_null_time(t))
		return 0;
	Zone z = zone_for(t, tzid, root);
	gint64 out = wall_to_unix(t, &z);
	zone_clear(&z);
	return out;
}

gint64 prop_time(icalproperty *p, icalcomponent *root)
{
	if (!p)
		return 0;
	struct icaltimetype t = icalvalue_get_datetime(icalproperty_get_value(p));
	return ical_time(t, prop_tzid(p), root);
}

void set_prop_time(icalproperty *p, gint64 t, gboolean date)
{
	icalproperty_remove_parameter_by_kind(p, ICAL_TZID_PARAMETER);
	icalproperty_remove_parameter_by_kind(p, ICAL_VALUE_PARAMETER);
	gboolean utc = !strcmp(disp_tzid, "UTC");
	Zone z = {0};
	struct icaltimetype w = unix_to_wall(t, &z, date);
	if (date) {
		icalproperty_set_value(p, icalvalue_new_date(w));
		icalproperty_add_parameter(p, icalparameter_new_value(ICAL_VALUE_DATE));
		return;
	}
	if (utc) {
		w = icaltime_from_timet_with_zone((time_t)t, 0, icaltimezone_get_utc_timezone());
		icalproperty_set_value(p, icalvalue_new_datetime(w));
		return;
	}
	icalproperty_set_value(p, icalvalue_new_datetime(w));
	icalproperty_add_parameter(p, icalparameter_new_tzid(disp_tzid));
}

icalproperty *new_time_prop(icalproperty_kind kind, gint64 t, gboolean date)
{
	icalproperty *p = icalproperty_new(kind);
	set_prop_time(p, t, date);
	return p;
}

void ensure_vtimezone(icalcomponent *root)
{
	if (!strcmp(disp_tzid, "UTC") || icalcomponent_get_timezone(root, disp_tzid))
		return;
	icaltimezone *z = icaltimezone_get_builtin_timezone(disp_tzid);
	icalcomponent *vtz = z ? icaltimezone_get_component(z) : NULL;
	if (!vtz)
		return;
	icalcomponent *copy = icalcomponent_new_clone(vtz);
	icalproperty *id = icalcomponent_get_first_property(copy, ICAL_TZID_PROPERTY);
	if (id)
		icalproperty_set_tzid(id, disp_tzid);
	/* Only the rules from a few years back: the whole history is long. */
	icaltimezone_truncate_vtimezone(copy, icaltime_from_day_of_year(1, 2000), icaltime_from_day_of_year(1, 2100), 0);
	/* Before the events, as is usual. */
	GPtrArray *rest = g_ptr_array_new();
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_ANY_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_ANY_COMPONENT))
		if (icalcomponent_isa(c) != ICAL_VTIMEZONE_COMPONENT)
			g_ptr_array_add(rest, c);
	for (guint i = 0; i < rest->len; i++)
		icalcomponent_remove_component(root, rest->pdata[i]);
	icalcomponent_add_component(root, copy);
	for (guint i = 0; i < rest->len; i++)
		icalcomponent_add_component(root, rest->pdata[i]);
	g_ptr_array_free(rest, TRUE);
}

/* ---- Words ---- */

static char *clock_words(int h, int m, gboolean compact)
{
	if (use_24h())
		return g_strdup_printf("%02d:%02d", h, m);
	int h12 = h % 12 ? h % 12 : 12;
	const char *ap = h < 12 ? "am" : "pm";
	if (compact && m == 0)
		return g_strdup_printf("%d %s", h12, ap);
	return g_strdup_printf("%d:%02d %s", h12, m, ap);
}

char *fmt_time(gint64 t)
{
	GDateTime *dt = local_dt(t);
	char *s = clock_words(g_date_time_get_hour(dt), g_date_time_get_minute(dt), TRUE);
	g_date_time_unref(dt);
	return s;
}

char *fmt_time_full(gint64 t)
{
	GDateTime *dt = local_dt(t);
	char *s = clock_words(g_date_time_get_hour(dt), g_date_time_get_minute(dt), FALSE);
	g_date_time_unref(dt);
	return s;
}

char *fmt_hour(int h)
{
	if (use_24h())
		return g_strdup_printf("%02d:00", h % 24);
	if (h % 24 == 12)
		return g_strdup("Noon");
	return clock_words(h % 24, 0, TRUE);
}

char *fmt_date(gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	if (month_first)
		return g_strdup_printf("%s, %s %d, %d", day_abbr(weekday(t)), month_name(m), d, y);
	return g_strdup_printf("%s %d %s %d", day_abbr(weekday(t)), d, month_name(m), y);
}

char *fmt_date_short(gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	return month_first ? g_strdup_printf("%d/%d/%d", m, d, y) : g_strdup_printf("%d/%d/%d", d, m, y);
}

char *fmt_span(gint64 start, gint64 end, gboolean allday)
{
	int y1, m1, d1, y2, m2, d2;
	ymd(start, &y1, &m1, &d1);
	g_autofree char *date = month_first ? g_strdup_printf("%s %d, %d", month_abbr(m1), d1, y1)
					    : g_strdup_printf("%s %d %s %d", day_abbr(weekday(start)), d1, month_abbr(m1), y1);
	if (allday) {
		gint64 last = add_days(end, -1);
		if (last <= start)
			return g_strdup_printf("%s, all day", date);
		ymd(last, &y2, &m2, &d2);
		g_autofree char *to = month_first ? g_strdup_printf("%s %d, %d", month_abbr(m2), d2, y2)
						  : g_strdup_printf("%s %d %s %d", day_abbr(weekday(last)), d2, month_abbr(m2), y2);
		return g_strdup_printf("%s to %s", date, to);
	}
	g_autofree char *a = fmt_time(start), *b = fmt_time(end);
	ymd(end, &y2, &m2, &d2);
	if (end <= start || (y1 == y2 && m1 == m2 && d1 == d2) || end == day_start(y2, m2, d2))
		return end > start ? g_strdup_printf("%s, %s to %s", date, a, b) : g_strdup_printf("%s, %s", date, a);
	g_autofree char *to = month_first ? g_strdup_printf("%s %d, %d", month_abbr(m2), d2, y2)
					  : g_strdup_printf("%s %d %s %d", day_abbr(weekday(end)), d2, month_abbr(m2), y2);
	return g_strdup_printf("%s, %s to %s, %s", date, a, to, b);
}

static int month_from_word(const char *w)
{
	if (strlen(w) < 3)
		return 0;
	for (int i = 0; i < 12; i++)
		if (!g_ascii_strncasecmp(w, months3[i], 3))
			return i + 1;
	return 0;
}

gboolean parse_date(const char *s, int *y, int *m, int *d)
{
	if (!s)
		return FALSE;
	g_autofree char *t = g_strstrip(g_ascii_strdown(s, -1));
	GDateTime *now = local_dt(g_get_real_time() / G_USEC_PER_SEC);
	int ny = g_date_time_get_year(now);
	g_date_time_unref(now);
	if (!strcmp(t, "today") || !strcmp(t, "tomorrow") || !strcmp(t, "yesterday")) {
		gint64 day = day_floor(g_get_real_time() / G_USEC_PER_SEC);
		day = add_days(day, !strcmp(t, "tomorrow") ? 1 : !strcmp(t, "yesterday") ? -1 : 0);
		ymd(day, y, m, d);
		return TRUE;
	}
	/* Split into numbers and words. */
	g_auto(GStrv) parts = g_regex_split_simple("[\\s/.,-]+", t, 0, 0);
	int nums[3], nn = 0, mon = 0;
	for (int i = 0; parts[i]; i++) {
		if (!*parts[i])
			continue;
		if (g_ascii_isdigit(parts[i][0])) {
			if (nn < 3)
				nums[nn++] = atoi(parts[i]);
		} else if (!mon) {
			mon = month_from_word(parts[i]);
		}
	}
	int yy = ny, mm = 0, dd = 0;
	if (mon) {
		mm = mon;
		if (nn >= 1)
			dd = nums[0];
		if (nn >= 2)
			yy = nums[1];
	} else if (nn == 3 && nums[0] > 31) {
		yy = nums[0];                   /* 2026-12-17 */
		mm = nums[1];
		dd = nums[2];
	} else if (nn >= 2) {
		mm = month_first ? nums[0] : nums[1];
		dd = month_first ? nums[1] : nums[0];
		if (nn == 3)
			yy = nums[2];
	} else {
		return FALSE;
	}
	if (yy < 100)
		yy += 2000;
	if (mm < 1 || mm > 12 || dd < 1 || dd > days_in_month(yy, mm) || yy > 9000)
		return FALSE;
	*y = yy;
	*m = mm;
	*d = dd;
	return TRUE;
}

gboolean parse_time(const char *s, int *minutes)
{
	if (!s)
		return FALSE;
	g_autofree char *t = g_ascii_strdown(s, -1);
	g_strstrip(t);
	if (!strcmp(t, "noon") || !strcmp(t, "midday")) {
		*minutes = 12 * 60;
		return TRUE;
	}
	if (!strcmp(t, "midnight")) {
		*minutes = 0;
		return TRUE;
	}
	int h = -1, m = 0;
	const char *p = t;
	if (!g_ascii_isdigit(*p))
		return FALSE;
	char *end;
	long first = strtol(p, &end, 10);
	if (end - p >= 3 && *end != ':' && *end != '.') {
		h = (int)(first / 100);         /* 1730 */
		m = (int)(first % 100);
	} else {
		h = (int)first;
		if (*end == ':' || *end == '.') {
			p = end + 1;
			if (!g_ascii_isdigit(*p))
				return FALSE;
			m = (int)strtol(p, &end, 10);
		}
	}
	while (*end == ' ')
		end++;
	gboolean pm = FALSE, am = FALSE;
	if (*end == 'p')
		pm = TRUE;
	else if (*end == 'a')
		am = TRUE;
	else if (*end)
		return FALSE;
	if (pm || am) {
		if (h < 1 || h > 12)
			return FALSE;
		h %= 12;
		if (pm)
			h += 12;
	}
	if (h < 0 || h > 23 || m < 0 || m > 59)
		return FALSE;
	*minutes = h * 60 + m;
	return TRUE;
}
