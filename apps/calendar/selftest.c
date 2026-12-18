/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-calendar --self-test: changing parts of a repeating event, as the popover and
 * dragging do (only this occurrence, this and those after), deleting them, and undo,
 * checked against the occurrences that result. It works in a calendar of its own,
 * "Self Test", which it takes away afterwards. For the test scripts; prints PASS or
 * FAIL for each check. */
#include "cal.h"

#include <stdio.h>
#include <string.h>

static int passed, failed;

static void check(const char *what, gboolean ok)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", what);
	if (ok)
		passed++;
	else
		failed++;
}

static GArray *occs(Calendar *c)
{
	GArray *all = store_range(day_start(2027, 2, 1), day_start(2027, 6, 1), TRUE);
	GArray *out = g_array_new(FALSE, TRUE, sizeof(Occ));
	for (guint i = 0; i < all->len; i++)
		if (g_array_index(all, Occ, i).ev->cal == c)
			g_array_append_val(out, g_array_index(all, Occ, i));
	g_array_unref(all);
	return out;
}

static Occ *find_on(GArray *a, int y, int m, int d)
{
	gint64 day = day_start(y, m, d);
	for (guint i = 0; i < a->len; i++) {
		Occ *o = &g_array_index(a, Occ, i);
		if (day_floor(o->start) == day)
			return o;
	}
	return NULL;
}

static int count_at(GArray *a, int minutes)
{
	int n = 0;
	for (guint i = 0; i < a->len; i++)
		n += minute_of_day(g_array_index(a, Occ, i).start) == minutes;
	return n;
}

int self_test(void)
{
	store_load_now();
	g_autofree char *root = vdir_root(DAV_CALDAV);
	g_autofree char *dir = vdir_create(root, NULL, "Self Test", "#34c759", NULL);
	store_rescan();
	Calendar *c = store_find_dir(dir);
	check("a calendar to test in", c != NULL);
	if (!c)
		return 1;

	/* Mondays at 9 am, eight of them, from 1 March 2027 (across 4 April's change). */
	gint64 s = day_at(day_start(2027, 3, 1), 9 * 60);
	Event *e = event_new(c, s, s + 3600, FALSE, "Weekly");
	g_autofree char *uid = g_strdup(e->uid);
	RepeatRule r = {.repeat = REPEAT_WEEKLY, .ends = ENDS_COUNT, .count = 8};
	rule_set(event_master(e), &r, FALSE);
	event_save(e, NULL);
	g_autoptr(GArray) a = occs(c);
	check("eight Mondays", a->len == 8 && count_at(a, 9 * 60) == 8);

	/* Only 15 March: at 11, and renamed. */
	Occ o = *find_on(a, 2027, 3, 15);
	undo_mark(e);
	icalcomponent *t = occ_target(&o, SCOPE_ONE, NULL);
	icalcomponent_set_summary(t, "Moved");
	gint64 ns = day_at(day_start(2027, 3, 15), 11 * 60);
	icalproperty *p = icalcomponent_get_first_property(t, ICAL_DTSTART_PROPERTY);
	set_prop_time(p, ns, FALSE);
	p = icalcomponent_get_first_property(t, ICAL_DTEND_PROPERTY);
	set_prop_time(p, ns + 3600, FALSE);
	event_save(e, NULL);
	g_array_unref(a);
	a = occs(c);
	Occ *m = find_on(a, 2027, 3, 15);
	check("only this one moved", a->len == 8 && m && minute_of_day(m->start) == 11 * 60 && !g_strcmp0(m->summary, "Moved"));
	check("the others stay at 9", count_at(a, 9 * 60) == 7);

	/* Delete only 22 March. */
	o = *find_on(a, 2027, 3, 22);
	occ_delete(&o, SCOPE_ONE, NULL);
	g_array_unref(a);
	a = occs(c);
	check("only that one deleted", a->len == 7 && !find_on(a, 2027, 3, 22));

	/* From 5 April on: at 2 pm. */
	o = *find_on(a, 2027, 4, 5);
	undo_begin();
	undo_mark(e);
	Event *split = NULL;
	t = occ_target(&o, SCOPE_FUTURE, &split);
	ns = day_at(day_start(2027, 4, 5), 14 * 60);
	p = icalcomponent_get_first_property(t, ICAL_DTSTART_PROPERTY);
	set_prop_time(p, ns, FALSE);
	p = icalcomponent_get_first_property(t, ICAL_DTEND_PROPERTY);
	set_prop_time(p, ns + 3600, FALSE);
	event_save(e, NULL);
	if (split)
		event_save(split, NULL);
	undo_end();
	g_array_unref(a);
	a = occs(c);
	check("this and those after: a new series", split != NULL && split != e && g_strcmp0(split->uid, e->uid));
	check("before it, as they were", find_on(a, 2027, 3, 29) && minute_of_day(find_on(a, 2027, 3, 29)->start) == 9 * 60);
	check("from it, at 2 pm (across the change to standard time)", count_at(a, 14 * 60) == 3);
	check("none lost, none doubled", a->len == 7);

	/* Delete the new series from 12 April. */
	o = *find_on(a, 2027, 4, 12);
	occ_delete(&o, SCOPE_FUTURE, NULL);
	g_array_unref(a);
	a = occs(c);
	check("delete this and those after", a->len == 5 && find_on(a, 2027, 4, 5) && !find_on(a, 2027, 4, 12));

	/* Undo, twice: the deletion, then the split. */
	undo_last();
	g_array_unref(a);
	a = occs(c);
	check("undo brings them back", a->len == 7);
	undo_last();
	store_reload_dir(c->dir);
	g_array_unref(a);
	a = occs(c);
	check("undo the split", a->len == 7 && count_at(a, 14 * 60) == 0);
	e = event_find_uid(uid);           /* (read again by the undo) */
	check("the event is there after undo", e != NULL);
	if (!e)
		return 1;

	/* An all-day event moved a day by dragging. */
	Event *ad = event_new(c, day_start(2027, 5, 10), day_start(2027, 5, 11), TRUE, "Day off");
	Occ ao = {.ev = ad, .start = ad->start, .end = ad->end, .allday = TRUE};
	icalcomponent *at = occ_target(&ao, SCOPE_ALL, NULL);
	set_prop_time(icalcomponent_get_first_property(at, ICAL_DTSTART_PROPERTY), day_start(2027, 5, 11), TRUE);
	set_prop_time(icalcomponent_get_first_property(at, ICAL_DTEND_PROPERTY), day_start(2027, 5, 12), TRUE);
	event_save(ad, NULL);
	g_array_unref(a);
	a = occs(c);
	check("an all-day event moved a day", find_on(a, 2027, 5, 11) && !find_on(a, 2027, 5, 10));

	/* Its file as other programs will read it. */
	g_autofree char *path = g_build_filename(c->dir, e->file, NULL);
	g_autofree char *text = NULL;
	g_file_get_contents(path, &text, NULL, NULL);
	check("written with its zone, and the zone's rules", text && strstr(text, "DTSTART;TZID=Pacific/Auckland:20270301T090000") &&
						     strstr(text, "BEGIN:VTIMEZONE") && strstr(text, "TZID:Pacific/Auckland"));
	g_autoptr(GError) err = NULL;
	vdir_delete(c->dir, &err);
	printf("self-test: %d passed, %d failed\n", passed, failed);
	return failed ? 1 : 0;
}
