/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Repeating events and alerts.
 *
 * A repeating event's occurrences are worked out by libical from its rule (RRULE), in
 * the wall-clock time of its own zone, then each is turned into seconds with that
 * zone's rules: a meeting at 9 am every Monday stays at 9 am across a daylight-saving
 * change. Dates taken out (EXDATE) are skipped; occurrences changed on their own are
 * separate VEVENTs in the same file, with a RECURRENCE-ID naming the occurrence they
 * replace.
 *
 * Changing one occurrence makes (or changes) such a VEVENT; changing this and those
 * after ends the old series the day before (UNTIL) and starts a new one, with a new
 * UID, in a file of its own. */
#include "cal.h"

#include <string.h>

#define MAX_STEPS 200000                /* a rule that never matches can't hang us */

static icalcomponent *master_of(icalcomponent *root)
{
	icalcomponent *first = NULL;
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		if (!first)
			first = c;
		if (!icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY))
			return c;
	}
	return first;
}

static const char *text_or_null(const char *s)
{
	return s && *s ? s : NULL;
}

static void add_occ(GArray *out, Event *e, icalcomponent *comp, gint64 start, gint64 end, gint64 rid, gboolean allday)
{
	Occ o = {
		.ev = e, .start = start, .end = end, .rid = rid, .comp = comp, .allday = allday,
		.summary = text_or_null(icalcomponent_get_summary(comp)),
		.location = text_or_null(icalcomponent_get_location(comp)),
	};
	g_array_append_val(out, o);
}

static gboolean overlaps(gint64 s, gint64 e, gint64 from, gint64 to)
{
	return e > s ? s < to && e > from : s >= from && s < to;
}

/* A comp's own start and end. */
static void comp_span(icalcomponent *c, icalcomponent *root, gint64 *start, gint64 *end, gboolean *allday)
{
	icalproperty *ps = icalcomponent_get_first_property(c, ICAL_DTSTART_PROPERTY);
	icalproperty *pe = icalcomponent_get_first_property(c, ICAL_DTEND_PROPERTY);
	icalproperty *pd = icalcomponent_get_first_property(c, ICAL_DURATION_PROPERTY);
	*allday = ps && icalproperty_get_dtstart(ps).is_date;
	*start = prop_time(ps, root);
	if (pe)
		*end = prop_time(pe, root);
	else if (pd)
		*end = *start + icaldurationtype_as_int(icalproperty_get_duration(pd));
	else
		*end = *allday ? add_days(*start, 1) : *start;
	if (*end < *start)
		*end = *start;
	if (*allday && *end == *start)
		*end = add_days(*start, 1);
}

/* Birthdays: every year on the day (28 February for those born on the 29th). */
static void birthday_occurrences(Event *e, gint64 from, gint64 to, GArray *out)
{
	int y1, y2, m, d;
	ymd(from, &y1, &m, &d);
	ymd(to, &y2, &m, &d);
	for (int y = y1; y <= y2; y++) {
		if (e->bday_y && y < e->bday_y)
			continue;
		int day = e->bday_d;
		if (e->bday_m == 2 && day == 29 && days_in_month(y, 2) < 29)
			day = 28;
		gint64 s = day_start(y, e->bday_m, day);
		gint64 en = add_days(s, 1);
		if (overlaps(s, en, from, to)) {
			Occ o = {.ev = e, .start = s, .end = en, .rid = s, .allday = TRUE, .summary = e->summary};
			g_array_append_val(out, o);
		}
	}
}

/* The rule's UNTIL, if it's in UTC, as a wall time in the event's zone (libical compares
 * occurrences with it as written). */
static void until_to_wall(struct icalrecurrencetype *r, const Zone *z, gboolean allday)
{
	if (icaltime_is_null_time(r->until) || r->until.is_date)
		return;
	if (allday) {
		gint64 t = ical_time(r->until, NULL, NULL);
		r->until = unix_to_wall(t, z, TRUE);
		return;
	}
	if (icaltime_is_utc(r->until)) {
		gint64 t = ical_time(r->until, NULL, NULL);
		r->until = unix_to_wall(t, z, FALSE);
	}
	r->until.zone = NULL;
}

/* Visit each occurrence start of the master's rule and RDATEs, in order, up to to (or
 * forever). fn returns FALSE to stop. */
typedef gboolean (*OccFn)(gint64 start, gpointer user);

static void each_start(icalcomponent *root, icalcomponent *m, gint64 skip_to, gint64 to, OccFn fn, gpointer user)
{
	icalproperty *ps = icalcomponent_get_first_property(m, ICAL_DTSTART_PROPERTY);
	if (!ps)
		return;
	struct icaltimetype ts = icalproperty_get_dtstart(ps);
	gboolean allday = ts.is_date;
	Zone z = prop_zone(ps, root);
	gint64 first = prop_time(ps, root);
	icalproperty *rr = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY);
	g_autoptr(GArray) extra = g_array_new(FALSE, FALSE, sizeof(gint64));
	for (icalproperty *p = icalcomponent_get_first_property(m, ICAL_RDATE_PROPERTY); p;
	     p = icalcomponent_get_next_property(m, ICAL_RDATE_PROPERTY)) {
		struct icaldatetimeperiodtype dp = icalproperty_get_rdate(p);
		icalparameter *tz = icalproperty_get_first_parameter(p, ICAL_TZID_PARAMETER);
		struct icaltimetype t = !icaltime_is_null_time(dp.time) ? dp.time : dp.period.start;
		gint64 v = ical_time(t, tz ? icalparameter_get_tzid(tz) : NULL, root);
		g_array_append_val(extra, v);
	}
	guint xi = 0;
	if (!rr)
		g_array_append_val(extra, first);
	/* RDATEs in order. */
	gint64 *xs = (gint64 *)(void *)extra->data;
	for (guint i = 1; i < extra->len; i++)
		for (guint k = i; k > 0 && xs[k - 1] > xs[k]; k--) {
			gint64 t = xs[k];
			xs[k] = xs[k - 1];
			xs[k - 1] = t;
		}
	if (rr) {
		struct icalrecurrencetype r = icalproperty_get_rrule(rr);
		until_to_wall(&r, &z, allday);
		struct icaltimetype wall = ts;
		wall.zone = NULL;
		icalrecur_iterator *it = icalrecur_iterator_new(r, wall);
		if (it) {
			if (!r.count && skip_to > first + 2 * DAY) {
				struct icaltimetype at = unix_to_wall(skip_to - 2 * DAY, &z, allday);
				if (!allday) {
					at.hour = ts.hour;
					at.minute = ts.minute;
					at.second = ts.second;
				}
				icalrecur_iterator_set_start(it, at);
			}
			int steps = 0;
			for (struct icaltimetype n = icalrecur_iterator_next(it); !icaltime_is_null_time(n) && steps < MAX_STEPS;
			     n = icalrecur_iterator_next(it), steps++) {
				gint64 t = wall_to_unix(n, &z);
				while (xi < extra->len && xs[xi] < t) {
					if (xs[xi] >= to || !fn(xs[xi], user))
						goto done;
					xi++;
				}
				if (t >= to || !fn(t, user))
					goto done;
			}
done:
			icalrecur_iterator_free(it);
		}
	}
	for (; xi < extra->len; xi++)
		if (xs[xi] >= to || !fn(xs[xi], user))
			break;
	zone_clear(&z);
}

typedef struct {
	Event *e;
	icalcomponent *m;
	gint64 from, to, dur;
	int ndays;
	gboolean allday;
	GHashTable *ex;                 /* EXDATEs (seconds) */
	GHashTable *over;               /* RECURRENCE-ID (seconds) -> VEVENT */
	GArray *out;
	gint64 last;
	int count;
} Walk;

static gboolean visit(gint64 t, gpointer user)
{
	Walk *w = user;
	if (g_hash_table_contains(w->ex, &t) || g_hash_table_contains(w->over, &t))
		return TRUE;
	gint64 end = w->allday ? add_days(t, w->ndays) : t + w->dur;
	if (overlaps(t, end, w->from, w->to))
		add_occ(w->out, w->e, w->m, t, end, t, w->allday);
	return TRUE;
}

void event_occurrences(Event *e, gint64 from, gint64 to, GArray *out)
{
	if (e->cal->birthdays) {
		birthday_occurrences(e, from, to, out);
		return;
	}
	icalcomponent *root = event_root(e);
	icalcomponent *m = root ? master_of(root) : NULL;
	if (!m)
		return;
	Walk w = {.e = e, .m = m, .from = from, .to = to, .allday = e->allday, .out = out};
	w.dur = e->end - e->start;
	if (e->allday) {
		int y1, m1, d1, y2, m2, d2;
		ymd(e->start, &y1, &m1, &d1);
		ymd(e->end, &y2, &m2, &d2);
		GDate a, b;
		g_date_clear(&a, 1);
		g_date_clear(&b, 1);
		g_date_set_dmy(&a, d1, m1, y1);
		g_date_set_dmy(&b, d2, m2, y2);
		w.ndays = MAX(1, g_date_days_between(&a, &b));
	}
	w.ex = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	w.over = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	for (icalproperty *p = icalcomponent_get_first_property(m, ICAL_EXDATE_PROPERTY); p;
	     p = icalcomponent_get_next_property(m, ICAL_EXDATE_PROPERTY)) {
		gint64 *t = g_new(gint64, 1);
		*t = prop_time(p, root);
		g_hash_table_add(w.ex, t);
	}
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		icalproperty *rid = icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY);
		if (!rid || c == m)
			continue;
		gint64 *t = g_new(gint64, 1);
		*t = prop_time(rid, root);
		g_hash_table_replace(w.over, t, c);
		if (icalcomponent_get_status(c) == ICAL_STATUS_CANCELLED)
			continue;
		gint64 s, en;
		gboolean ad;
		comp_span(c, root, &s, &en, &ad);
		if (overlaps(s, en, from, to))
			add_occ(out, e, c, s, en, *t, ad);
	}
	gint64 back = w.allday ? (gint64)w.ndays * DAY + DAY : w.dur;
	each_start(root, m, from - back, to, visit, &w);
	g_hash_table_unref(w.ex);
	g_hash_table_unref(w.over);
}

static gboolean note_last(gint64 t, gpointer user)
{
	Walk *w = user;
	w->last = t;
	return ++w->count < MAX_STEPS;
}

gint64 event_last_start(Event *e)
{
	icalcomponent *root = e->root;
	icalcomponent *m = root ? master_of(root) : NULL;
	if (!m)
		return e->start;
	gint64 last = e->start;
	icalproperty *rr = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY);
	if (rr) {
		struct icalrecurrencetype r = icalproperty_get_rrule(rr);
		if (!r.count && icaltime_is_null_time(r.until))
			return G_MAXINT64;
		if (r.count) {
			Walk w = {.last = e->start};
			each_start(root, m, 0, G_MAXINT64, note_last, &w);
			last = MAX(last, w.last);
		} else {
			last = MAX(last, ical_time(r.until, NULL, root) + DAY);
		}
	}
	for (icalproperty *p = icalcomponent_get_first_property(m, ICAL_RDATE_PROPERTY); p;
	     p = icalcomponent_get_next_property(m, ICAL_RDATE_PROPERTY))
		last = MAX(last, prop_time(p, root));
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		if (c == m)
			continue;
		icalproperty *ps = icalcomponent_get_first_property(c, ICAL_DTSTART_PROPERTY);
		icalproperty *rid = icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY);
		if (ps)
			last = MAX(last, prop_time(ps, root));
		if (rid)
			last = MAX(last, prop_time(rid, root));
	}
	return last;
}

/* ---- The simple rules the popover offers ---- */

static gboolean array_empty(const short *a)
{
	return a[0] == ICAL_RECURRENCE_ARRAY_MAX;
}

void rule_get(icalcomponent *m, RepeatRule *r)
{
	memset(r, 0, sizeof *r);
	icalproperty *rr = m ? icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY) : NULL;
	if (!rr) {
		r->repeat = REPEAT_NONE;
		return;
	}
	struct icalrecurrencetype t = icalproperty_get_rrule(rr);
	gboolean plain = t.interval <= 1 && array_empty(t.by_second) && array_empty(t.by_minute) &&
			 array_empty(t.by_hour) && array_empty(t.by_month_day) && array_empty(t.by_year_day) &&
			 array_empty(t.by_week_no) && array_empty(t.by_set_pos) &&
			 (array_empty(t.by_month) || t.freq == ICAL_YEARLY_RECURRENCE) &&
			 (array_empty(t.by_day) || (t.freq == ICAL_WEEKLY_RECURRENCE && t.by_day[1] == ICAL_RECURRENCE_ARRAY_MAX));
	switch (t.freq) {
	case ICAL_DAILY_RECURRENCE: r->repeat = REPEAT_DAILY; break;
	case ICAL_WEEKLY_RECURRENCE: r->repeat = REPEAT_WEEKLY; break;
	case ICAL_MONTHLY_RECURRENCE: r->repeat = REPEAT_MONTHLY; break;
	case ICAL_YEARLY_RECURRENCE: r->repeat = REPEAT_YEARLY; break;
	default: r->repeat = REPEAT_CUSTOM; break;
	}
	if (!plain)
		r->repeat = REPEAT_CUSTOM;
	if (t.count) {
		r->ends = ENDS_COUNT;
		r->count = t.count;
	} else if (!icaltime_is_null_time(t.until)) {
		r->ends = ENDS_UNTIL;
		gint64 u = ical_time(t.until, NULL, NULL);
		r->until = day_floor(u);
	} else {
		r->ends = ENDS_NEVER;
	}
}

void rule_set(icalcomponent *m, const RepeatRule *r, gboolean allday)
{
	if (r->repeat == REPEAT_CUSTOM)
		return;
	icalproperty *old;
	while ((old = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY))) {
		icalcomponent_remove_property(m, old);
		icalproperty_free(old);
	}
	if (r->repeat == REPEAT_NONE)
		return;
	struct icalrecurrencetype t;
	icalrecurrencetype_clear(&t);
	t.freq = r->repeat == REPEAT_DAILY ? ICAL_DAILY_RECURRENCE : r->repeat == REPEAT_WEEKLY ? ICAL_WEEKLY_RECURRENCE
		 : r->repeat == REPEAT_MONTHLY ? ICAL_MONTHLY_RECURRENCE : ICAL_YEARLY_RECURRENCE;
	t.interval = 1;
	if (r->ends == ENDS_COUNT && r->count > 0) {
		t.count = r->count;
	} else if (r->ends == ENDS_UNTIL && r->until) {
		if (allday) {
			Zone z = {0};
			t.until = unix_to_wall(r->until, &z, TRUE);
		} else {
			/* The end of that day, in UTC (RFC 5545 asks for UTC with a zoned DTSTART). */
			gint64 end = add_days(day_floor(r->until), 1) - 1;
			t.until = icaltime_from_timet_with_zone((time_t)end, 0, icaltimezone_get_utc_timezone());
		}
	}
	icalcomponent_add_property(m, icalproperty_new_rrule(t));
}

const char *event_rule_words(Event *e)
{
	if (!e->recurs)
		return NULL;
	RepeatRule r;
	rule_get(event_master(e), &r);
	static const char *const w[] = {NULL, "Every Day", "Every Week", "Every Month", "Every Year", "Custom"};
	return w[r.repeat];
}

/* ---- Changing part of a series ---- */

/* Set p to time t, written as `like` is (its zone, or a date). */
static void set_like(icalproperty *p, gint64 t, icalproperty *like, icalcomponent *root)
{
	struct icaltimetype lt = icalvalue_get_datetime(icalproperty_get_value(like));
	icalproperty_remove_parameter_by_kind(p, ICAL_TZID_PARAMETER);
	icalproperty_remove_parameter_by_kind(p, ICAL_VALUE_PARAMETER);
	if (lt.is_date) {
		set_prop_time(p, t, TRUE);
		return;
	}
	Zone z = prop_zone(like, root);
	struct icaltimetype w = unix_to_wall(t, &z, FALSE);
	if (icaltime_is_utc(lt)) {
		w = icaltime_from_timet_with_zone((time_t)t, 0, icaltimezone_get_utc_timezone());
	} else {
		icalparameter *tz = icalproperty_get_first_parameter(like, ICAL_TZID_PARAMETER);
		if (tz)
			icalproperty_add_parameter(p, icalparameter_new_tzid(icalparameter_get_tzid(tz)));
	}
	icalproperty_set_value(p, icalvalue_new_datetime(w));
	zone_clear(&z);
}

static icalproperty *new_like(icalproperty_kind kind, gint64 t, icalproperty *like, icalcomponent *root)
{
	icalproperty *p = icalproperty_new(kind);
	set_like(p, t, like, root);
	return p;
}

static void drop_props(icalcomponent *c, icalproperty_kind k)
{
	icalproperty *p;
	while ((p = icalcomponent_get_first_property(c, k))) {
		icalcomponent_remove_property(c, p);
		icalproperty_free(p);
	}
}

static icalcomponent *find_override(icalcomponent *root, icalcomponent *m, gint64 rid)
{
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		icalproperty *p = icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY);
		if (c != m && p && prop_time(p, root) == rid)
			return c;
	}
	return NULL;
}

typedef struct {
	gint64 before;
	int n;
} Count;

static gboolean count_before(gint64 t, gpointer user)
{
	Count *c = user;
	if (t >= c->before)
		return FALSE;
	c->n++;
	return TRUE;
}

/* End the master's rule just before rid. */
static void end_before(icalcomponent *root, icalcomponent *m, gint64 rid)
{
	icalproperty *rr = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY);
	icalproperty *ps = icalcomponent_get_first_property(m, ICAL_DTSTART_PROPERTY);
	if (!rr || !ps)
		return;
	struct icalrecurrencetype r = icalproperty_get_rrule(rr);
	gboolean allday = icalproperty_get_dtstart(ps).is_date;
	if (r.count) {
		Count c = {.before = rid};
		each_start(root, m, 0, rid, count_before, &c);
		r.count = MAX(c.n, 1);
	} else if (allday) {
		Zone z = {0};
		r.until = unix_to_wall(add_days(rid, -1), &z, TRUE);
	} else {
		r.until = icaltime_from_timet_with_zone((time_t)(rid - 1), 0, icaltimezone_get_utc_timezone());
	}
	icalproperty_set_rrule(rr, r);
	/* Those after it changed on their own, and dates taken out after it, go. */
	GPtrArray *gone = g_ptr_array_new();
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		icalproperty *p = icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY);
		if (c != m && p && prop_time(p, root) >= rid)
			g_ptr_array_add(gone, c);
	}
	for (guint i = 0; i < gone->len; i++) {
		icalcomponent_remove_component(root, gone->pdata[i]);
		icalcomponent_free(gone->pdata[i]);
	}
	g_ptr_array_set_size(gone, 0);
	for (icalproperty *p = icalcomponent_get_first_property(m, ICAL_EXDATE_PROPERTY); p;
	     p = icalcomponent_get_next_property(m, ICAL_EXDATE_PROPERTY))
		if (prop_time(p, root) >= rid)
			g_ptr_array_add(gone, p);
	for (guint i = 0; i < gone->len; i++) {
		icalcomponent_remove_property(m, gone->pdata[i]);
		icalproperty_free(gone->pdata[i]);
	}
	g_ptr_array_free(gone, TRUE);
}

icalcomponent *occ_target(Occ *o, Scope s, Event **split)
{
	if (split)
		*split = NULL;
	Event *e = o->ev;
	icalcomponent *root = event_root(e);
	icalcomponent *m = root ? master_of(root) : NULL;
	if (!m)
		return NULL;
	if (!e->recurs || s == SCOPE_ALL || (s == SCOPE_FUTURE && o->rid <= e->start))
		return m;
	icalproperty *ps = icalcomponent_get_first_property(m, ICAL_DTSTART_PROPERTY);
	if (s == SCOPE_ONE) {
		icalcomponent *ov = find_override(root, m, o->rid);
		if (ov)
			return ov;
		ov = icalcomponent_new_clone(m);
		drop_props(ov, ICAL_RRULE_PROPERTY);
		drop_props(ov, ICAL_RDATE_PROPERTY);
		drop_props(ov, ICAL_EXDATE_PROPERTY);
		drop_props(ov, ICAL_RECURRENCEID_PROPERTY);
		drop_props(ov, ICAL_DURATION_PROPERTY);
		drop_props(ov, ICAL_DTSTART_PROPERTY);
		drop_props(ov, ICAL_DTEND_PROPERTY);
		icalcomponent_add_property(ov, new_like(ICAL_RECURRENCEID_PROPERTY, o->rid, ps, root));
		icalcomponent_add_property(ov, new_like(ICAL_DTSTART_PROPERTY, o->start, ps, root));
		icalcomponent_add_property(ov, new_like(ICAL_DTEND_PROPERTY, o->end, ps, root));
		icalcomponent_add_component(root, ov);
		return ov;
	}
	/* This and those after: a new series from here. */
	icalcomponent *nroot = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
	icalcomponent_add_property(nroot, icalproperty_new_version("2.0"));
	icalcomponent_add_property(nroot, icalproperty_new_prodid("-//G4 Linux//Calendar " CAL_VERSION "//EN"));
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VTIMEZONE_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VTIMEZONE_COMPONENT))
		icalcomponent_add_component(nroot, icalcomponent_new_clone(c));
	icalcomponent *nm = icalcomponent_new_clone(m);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *uid = g_ascii_strup(uuid, -1);
	icalcomponent_set_uid(nm, uid);
	drop_props(nm, ICAL_DTSTART_PROPERTY);
	drop_props(nm, ICAL_DTEND_PROPERTY);
	drop_props(nm, ICAL_DURATION_PROPERTY);
	drop_props(nm, ICAL_EXDATE_PROPERTY);
	icalcomponent_add_property(nm, new_like(ICAL_DTSTART_PROPERTY, o->start, ps, root));
	icalcomponent_add_property(nm, new_like(ICAL_DTEND_PROPERTY, o->end, ps, root));
	/* A counted rule: the new series has what was left. */
	icalproperty *rr = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY);
	icalproperty *nrr = icalcomponent_get_first_property(nm, ICAL_RRULE_PROPERTY);
	if (rr && nrr) {
		struct icalrecurrencetype r = icalproperty_get_rrule(rr);
		if (r.count) {
			Count c = {.before = o->rid};
			each_start(root, m, 0, o->rid, count_before, &c);
			r.count = MAX(r.count - c.n, 1);
			icalproperty_set_rrule(nrr, r);
		}
	}
	icalcomponent_add_component(nroot, nm);
	end_before(root, m, o->rid);
	GError *err = NULL;
	Event *n = event_from_root(e->cal, nroot, &err);
	if (!n) {
		g_printerr("g4-calendar: %s\n", err ? err->message : "couldn't split the event");
		g_clear_error(&err);
		return m;
	}
	if (split)
		*split = n;
	return master_of(n->root);
}

gboolean occ_delete(Occ *o, Scope s, GError **err)
{
	Event *e = o->ev;
	if (!e->recurs || s == SCOPE_ALL || (s == SCOPE_FUTURE && o->rid <= e->start))
		return event_delete(e, err);
	icalcomponent *root = event_root(e);
	icalcomponent *m = root ? master_of(root) : NULL;
	if (!m)
		return event_delete(e, err);
	undo_mark(e);
	if (s == SCOPE_ONE) {
		icalcomponent *ov = find_override(root, m, o->rid);
		if (ov) {
			icalcomponent_remove_component(root, ov);
			icalcomponent_free(ov);
		}
		icalproperty *ps = icalcomponent_get_first_property(m, ICAL_DTSTART_PROPERTY);
		icalcomponent_add_property(m, new_like(ICAL_EXDATE_PROPERTY, o->rid, ps, root));
	} else {
		end_before(root, m, o->rid);
	}
	return event_save(e, err);
}

/* ---- Alerts ---- */

int event_alert(icalcomponent *ev)
{
	icalcomponent *a = ev ? icalcomponent_get_first_component(ev, ICAL_VALARM_COMPONENT) : NULL;
	if (!a)
		return -1;
	icalproperty *tp = icalcomponent_get_first_property(a, ICAL_TRIGGER_PROPERTY);
	if (!tp)
		return -2;
	struct icaltriggertype t = icalproperty_get_trigger(tp);
	icalparameter *rel = icalproperty_get_first_parameter(tp, ICAL_RELATED_PARAMETER);
	if (!icaltime_is_null_time(t.time) || (rel && icalparameter_get_related(rel) == ICAL_RELATED_END))
		return -2;
	return -icaldurationtype_as_int(t.duration) / 60;
}

void event_set_alert(icalcomponent *ev, int minutes, gboolean allday)
{
	(void)allday;
	icalcomponent *a;
	if (minutes == -1) {
		while ((a = icalcomponent_get_first_component(ev, ICAL_VALARM_COMPONENT))) {
			icalcomponent_remove_component(ev, a);
			icalcomponent_free(a);
		}
		return;
	}
	if (minutes == -2)
		return;
	a = icalcomponent_get_first_component(ev, ICAL_VALARM_COMPONENT);
	if (a) {
		icalcomponent_remove_component(ev, a);
		icalcomponent_free(a);
	}
	a = icalcomponent_new(ICAL_VALARM_COMPONENT);
	icalcomponent_add_property(a, icalproperty_new_action(ICAL_ACTION_DISPLAY));
	icalcomponent_add_property(a, icalproperty_new_description("Reminder"));
	struct icaltriggertype t;
	memset(&t, 0, sizeof t);
	t.time = icaltime_null_time();
	t.duration = icaldurationtype_from_int(-minutes * 60);
	icalcomponent_add_property(a, icalproperty_new_trigger(t));
	icalcomponent_add_component(ev, a);
}

const char *alert_words(int minutes, gboolean allday)
{
	static char buf[64];
	if (minutes == -1)
		return "None";
	if (minutes == -2)
		return "Custom";
	if (allday) {
		switch (minutes) {
		case -540: return "On the day (9 am)";
		case 900: return "1 day before (9 am)";
		case 2340: return "2 days before (9 am)";
		case 9540: return "1 week before (9 am)";
		case 0: return "At midnight";
		}
	}
	switch (minutes) {
	case 0: return "At time of event";
	case 60: return "1 hour before";
	case 120: return "2 hours before";
	case 1440: return "1 day before";
	case 2880: return "2 days before";
	case 10080: return "1 week before";
	}
	if (minutes < 0)
		g_snprintf(buf, sizeof buf, "%d minutes after", -minutes);
	else if (minutes % 1440 == 0)
		g_snprintf(buf, sizeof buf, "%d days before", minutes / 1440);
	else if (minutes % 60 == 0)
		g_snprintf(buf, sizeof buf, "%d hours before", minutes / 60);
	else
		g_snprintf(buf, sizeof buf, "%d minutes before", minutes);
	return buf;
}
