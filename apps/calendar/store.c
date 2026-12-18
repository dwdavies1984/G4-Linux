/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The calendars and their events.
 *
 * Each calendar is a folder of .ics files under ~/.local/share/g4linux/calendars. Reading
 * thousands of files through libical takes a G4 seconds, so each calendar has an index
 * in ~/.cache/g4linux/calendar: for each file, its time and size when read and what the
 * views need (title, place, notes, start and end). A file that hasn't changed since is
 * taken from the index without being read; repeating events, and those with no time
 * zone, are always read. The window opens at once and fills in as they come.
 *
 * An event's full VCALENDAR is kept in memory only for repeating events (they're needed
 * to work out occurrences) and for those opened or changed; others are read again when
 * opened. Writing keeps everything the file had, as other programs and servers wrote
 * it: only what was changed changes. */
#include "cal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <glib/gstdio.h>

#define INDEX_MAGIC "G4CAL-INDEX 2"
#define LOAD_SLICE_US 15000             /* read for this long, then let the window draw */

GPtrArray *calendars;
gboolean store_loaded;
static char *root_dir;

const guint32 palette[7] = {0xff3b30, 0xff9500, 0xffcc00, 0x34c759, 0x1badf8, 0xcc73e1, 0xa2845e};
const char *const palette_names[7] = {"Red", "Orange", "Yellow", "Green", "Blue", "Purple", "Brown"};

char *color_hex(guint32 c)
{
	return g_strdup_printf("#%06x", c & 0xffffff);
}

guint32 parse_color(const char *s, guint32 fallback)
{
	if (!s || s[0] != '#' || strlen(s) < 7)
		return fallback;
	char hex[7];
	memcpy(hex, s + 1, 6);
	hex[6] = 0;
	char *end;
	unsigned long v = strtoul(hex, &end, 16);
	return *end ? fallback : (guint32)v;
}

/* ---- Calendars ---- */

void calendar_free(Calendar *c)
{
	if (!c)
		return;
	if (c->events)
		g_ptr_array_unref(c->events);
	if (c->by_file)
		g_hash_table_unref(c->by_file);
	g_free(c->dir);
	g_free(c->id);
	g_free(c->name);
	g_free(c->account);
	g_free(c);
}

static void event_free(Event *e)
{
	if (!e)
		return;
	if (e->root)
		icalcomponent_free(e->root);
	g_free(e->file);
	g_free(e->uid);
	g_free(e->summary);
	g_free(e->location);
	g_free(e->notes);
	g_free(e);
}

static Calendar *calendar_from(VdirInfo *i)
{
	Calendar *c = g_new0(Calendar, 1);
	c->dir = g_strdup(i->dir);
	c->id = g_path_get_basename(i->dir);
	c->name = g_strdup(i->name);
	c->account = g_strdup(i->account);
	c->readonly = i->readonly;
	c->color = parse_color(i->color, palette[4]);
	c->visible = !g_hash_table_contains(settings.hidden, c->id);
	c->events = g_ptr_array_new_with_free_func((GDestroyNotify)event_free);
	c->by_file = g_hash_table_new(g_str_hash, g_str_equal);
	return c;
}

gboolean calendar_writable(Calendar *c)
{
	return c && !c->readonly && !c->birthdays;
}

Calendar *store_find_dir(const char *dir)
{
	for (guint i = 0; calendars && dir && i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (c->dir && !strcmp(c->dir, dir))
			return c;
	}
	return NULL;
}

Calendar *store_find_id(const char *id)
{
	for (guint i = 0; calendars && id && i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!strcmp(c->id, id))
			return c;
	}
	return NULL;
}

Calendar *store_default_calendar(void)
{
	Calendar *c = store_find_id(settings.default_cal);
	if (calendar_writable(c))
		return c;
	for (guint i = 0; i < calendars->len; i++)
		if (calendar_writable(calendars->pdata[i]) && ((Calendar *)calendars->pdata[i])->visible)
			return calendars->pdata[i];
	for (guint i = 0; i < calendars->len; i++)
		if (calendar_writable(calendars->pdata[i]))
			return calendars->pdata[i];
	return NULL;
}

/* The sidebar's order: each account's (in the order they were added), then On My Mac,
 * then Birthdays; by name within each. */
static int account_rank(const char *id)
{
	static GPtrArray *accs;
	static gint64 when;
	gint64 now = g_get_monotonic_time();
	if (!accs || now - when > 2 * G_USEC_PER_SEC) {
		if (accs)
			g_ptr_array_unref(accs);
		accs = accounts_load();
		when = now;
	}
	for (guint i = 0; id && i < accs->len; i++)
		if (!strcmp(((Account *)accs->pdata[i])->id, id))
			return (int)i;
	return id ? 900 : 1000;
}

static gint cal_order(gconstpointer a, gconstpointer b)
{
	const Calendar *x = *(Calendar *const *)a, *y = *(Calendar *const *)b;
	if (x->birthdays != y->birthdays)
		return x->birthdays ? 1 : -1;
	int rx = account_rank(x->account), ry = account_rank(y->account);
	if (rx != ry)
		return rx - ry;
	g_autofree char *kx = g_utf8_collate_key(x->name, -1), *ky = g_utf8_collate_key(y->name, -1);
	return strcmp(kx, ky);
}

/* ---- Reading an event ---- */

static icalcomponent *find_master(icalcomponent *root)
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

icalcomponent *event_master(Event *e)
{
	icalcomponent *root = event_root(e);
	return root ? find_master(root) : NULL;
}

static char *prop_text(icalcomponent *c, icalproperty_kind k)
{
	icalproperty *p = icalcomponent_get_first_property(c, k);
	const char *v = p ? icalproperty_get_value_as_string(p) : NULL;
	if (!v || !*v)
		return NULL;
	/* Properties are TEXT: get_value_as_string escapes; ask for the text itself. */
	const char *t = NULL;
	switch (k) {
	case ICAL_SUMMARY_PROPERTY: t = icalproperty_get_summary(p); break;
	case ICAL_LOCATION_PROPERTY: t = icalproperty_get_location(p); break;
	case ICAL_DESCRIPTION_PROPERTY: t = icalproperty_get_description(p); break;
	default: t = v; break;
	}
	return t && *t ? g_utf8_make_valid(t, -1) : NULL;
}

/* An event's quick fields, from its VCALENDAR. FALSE if it has no event to show. */
static gboolean fill(Event *e)
{
	icalcomponent *m = find_master(e->root);
	if (!m)
		return FALSE;
	icalproperty *ps = icalcomponent_get_first_property(m, ICAL_DTSTART_PROPERTY);
	if (!ps)
		return FALSE;
	g_free(e->uid);
	g_free(e->summary);
	g_free(e->location);
	g_free(e->notes);
	const char *uid = icalcomponent_get_uid(m);
	e->uid = g_strdup(uid ? uid : e->file);
	e->summary = prop_text(m, ICAL_SUMMARY_PROPERTY);
	e->location = prop_text(m, ICAL_LOCATION_PROPERTY);
	e->notes = prop_text(m, ICAL_DESCRIPTION_PROPERTY);
	struct icaltimetype st = icalproperty_get_dtstart(ps);
	e->allday = st.is_date;
	e->floating = !st.is_date && !icaltime_is_utc(st) && !icalproperty_get_first_parameter(ps, ICAL_TZID_PARAMETER);
	e->start = prop_time(ps, e->root);
	icalproperty *pe = icalcomponent_get_first_property(m, ICAL_DTEND_PROPERTY);
	icalproperty *pd = icalcomponent_get_first_property(m, ICAL_DURATION_PROPERTY);
	if (pe)
		e->end = prop_time(pe, e->root);
	else if (pd)
		e->end = e->allday ? add_days(e->start, icaldurationtype_as_int(icalproperty_get_duration(pd)) / DAY)
				   : e->start + icaldurationtype_as_int(icalproperty_get_duration(pd));
	else
		e->end = e->allday ? add_days(e->start, 1) : e->start;
	if (e->end < e->start)
		e->end = e->start;
	if (e->allday && e->end == e->start)
		e->end = add_days(e->start, 1);
	e->recurs = icalcomponent_get_first_property(m, ICAL_RRULE_PROPERTY) ||
		    icalcomponent_get_first_property(m, ICAL_RDATE_PROPERTY);
	for (icalcomponent *c = icalcomponent_get_first_component(e->root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(e->root, ICAL_VEVENT_COMPONENT))
		if (icalcomponent_get_first_property(c, ICAL_RECURRENCEID_PROPERTY))
			e->recurs = TRUE;
	e->alarm = icalcomponent_get_first_component(m, ICAL_VALARM_COMPONENT) != NULL;
	e->last = e->recurs ? event_last_start(e) : e->start;
	return TRUE;
}

static icalcomponent *parse_file(const char *path, gint64 *mtime, gint64 *size)
{
	GStatBuf st;
	if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size > 16 * 1024 * 1024)
		return NULL;
	g_autofree char *data = NULL;
	if (!g_file_get_contents(path, &data, NULL, NULL))
		return NULL;
	if (mtime)
		*mtime = (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
	if (size)
		*size = st.st_size;
	icalcomponent *c = icalparser_parse_string(data);
	if (c && icalcomponent_isa(c) != ICAL_VCALENDAR_COMPONENT) {
		/* A bare VEVENT: wrap it. */
		icalcomponent *cal = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
		icalcomponent_add_component(cal, c);
		c = cal;
	}
	return c;
}

icalcomponent *event_root(Event *e)
{
	if (e->root || !e->cal || !e->cal->dir)
		return e->root;
	g_autofree char *path = g_build_filename(e->cal->dir, e->file, NULL);
	e->root = parse_file(path, NULL, NULL);
	return e->root;
}

/* ---- The index ---- */

static char *index_path(Calendar *c)
{
	g_autofree char *dir = g_build_filename(g_get_user_cache_dir(), "g4linux", "calendar", NULL);
	g_mkdir_with_parents(dir, 0700);
	g_autofree char *name = g_strconcat(c->id, ".idx", NULL);
	return g_build_filename(dir, name, NULL);
}

static void esc(GString *s, const char *t)
{
	for (const char *p = t ? t : ""; *p; p++) {
		if (*p == '\\')
			g_string_append(s, "\\\\");
		else if (*p == '\t')
			g_string_append(s, "\\t");
		else if (*p == '\n')
			g_string_append(s, "\\n");
		else if (*p == '\r')
			g_string_append(s, "\\r");
		else
			g_string_append_c(s, *p);
	}
}

static char *unesc(const char *t)
{
	GString *s = g_string_new("");
	for (const char *p = t; *p; p++) {
		if (*p == '\\' && p[1]) {
			p++;
			g_string_append_c(s, *p == 't' ? '\t' : *p == 'n' ? '\n' : *p == 'r' ? '\r' : *p);
		} else {
			g_string_append_c(s, *p);
		}
	}
	return g_string_free(s, FALSE);
}

static void date_field(GString *s, gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	g_string_append_printf(s, "%04d%02d%02d", y, m, d);
}

static void index_write(Calendar *c)
{
	if (!c->dir)
		return;
	GString *s = g_string_new(INDEX_MAGIC "\n");
	for (guint i = 0; i < c->events->len; i++) {
		Event *e = c->events->pdata[i];
		esc(s, e->file);
		g_string_append_printf(s, "\t%" G_GINT64_FORMAT "\t%" G_GINT64_FORMAT "\t", e->mtime, e->size);
		if (e->recurs || e->floating) {
			g_string_append(s, e->recurs ? "R\n" : "F\n");
			continue;
		}
		g_string_append_printf(s, "%s%s\t", e->allday ? "A" : "T", e->alarm ? "L" : "");
		esc(s, e->uid);
		g_string_append_c(s, '\t');
		if (e->allday) {
			date_field(s, e->start);
			g_string_append_c(s, '\t');
			date_field(s, e->end);
		} else {
			g_string_append_printf(s, "%" G_GINT64_FORMAT "\t%" G_GINT64_FORMAT, e->start, e->end);
		}
		g_string_append_c(s, '\t');
		esc(s, e->summary);
		g_string_append_c(s, '\t');
		esc(s, e->location);
		g_string_append_c(s, '\t');
		esc(s, e->notes);
		g_string_append_c(s, '\n');
	}
	g_autofree char *path = index_path(c);
	g_file_set_contents_full(path, s->str, (gssize)s->len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
	g_string_free(s, TRUE);
	c->index_dirty = FALSE;
}

/* file -> the line's fields (char**) */
static GHashTable *index_read(Calendar *c)
{
	GHashTable *out = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_strfreev);
	g_autofree char *path = index_path(c);
	g_autofree char *data = NULL;
	if (!g_file_get_contents(path, &data, NULL, NULL) || !g_str_has_prefix(data, INDEX_MAGIC "\n"))
		return out;
	char *line = data + strlen(INDEX_MAGIC) + 1;
	while (*line) {
		char *nl = strchr(line, '\n');
		if (nl)
			*nl = 0;
		char **f = g_strsplit(line, "\t", 10);
		if (g_strv_length(f) >= 4) {
			char *file = unesc(f[0]);
			g_hash_table_replace(out, file, f);
		} else {
			g_strfreev(f);
		}
		if (!nl)
			break;
		line = nl + 1;
	}
	return out;
}

static gint64 date_from_field(const char *s)
{
	if (strlen(s) != 8)
		return 0;
	int v = atoi(s);
	return day_start(v / 10000, v / 100 % 100, v % 100);
}

/* An event from its index line, if the file is as it was then. */
static Event *from_index(Calendar *c, const char *file, char **f, gint64 mtime, gint64 size)
{
	if (g_strv_length(f) < 10 || g_ascii_strtoll(f[1], NULL, 10) != mtime || g_ascii_strtoll(f[2], NULL, 10) != size)
		return NULL;
	const char *flags = f[3];
	if (flags[0] != 'A' && flags[0] != 'T')
		return NULL;
	Event *e = g_new0(Event, 1);
	e->cal = c;
	e->file = g_strdup(file);
	e->mtime = mtime;
	e->size = size;
	e->allday = flags[0] == 'A';
	e->alarm = strchr(flags, 'L') != NULL;
	e->uid = unesc(f[4]);
	if (e->allday) {
		e->start = date_from_field(f[5]);
		e->end = date_from_field(f[6]);
	} else {
		e->start = g_ascii_strtoll(f[5], NULL, 10);
		e->end = g_ascii_strtoll(f[6], NULL, 10);
	}
	e->last = e->start;
	char *s = unesc(f[7]), *l = unesc(f[8]), *n = unesc(f[9]);
	e->summary = *s ? s : (g_free(s), NULL);
	e->location = *l ? l : (g_free(l), NULL);
	e->notes = *n ? n : (g_free(n), NULL);
	return e;
}

static Event *read_event(Calendar *c, const char *file)
{
	g_autofree char *path = g_build_filename(c->dir, file, NULL);
	Event *e = g_new0(Event, 1);
	e->cal = c;
	e->file = g_strdup(file);
	e->root = parse_file(path, &e->mtime, &e->size);
	if (!e->root || !fill(e)) {
		event_free(e);
		return NULL;
	}
	if (!e->recurs) {
		/* Not needed until it's opened. */
		icalcomponent_free(e->root);
		e->root = NULL;
	}
	return e;
}

static void add_event(Calendar *c, Event *e)
{
	Event *old = g_hash_table_lookup(c->by_file, e->file);
	if (old) {
		g_hash_table_remove(c->by_file, old->file);
		g_ptr_array_remove(c->events, old);
	}
	g_ptr_array_add(c->events, e);
	g_hash_table_replace(c->by_file, e->file, e);
}

static void remove_event(Calendar *c, Event *e)
{
	editor_event_gone(e);
	if (selected.ev == e)
		memset(&selected, 0, sizeof selected);
	g_hash_table_remove(c->by_file, e->file);
	g_ptr_array_remove(c->events, e);
}

static gboolean stat_file(const char *dir, const char *file, gint64 *mtime, gint64 *size)
{
	g_autofree char *path = g_build_filename(dir, file, NULL);
	GStatBuf st;
	if (g_stat(path, &st) != 0 || !S_ISREG(st.st_mode))
		return FALSE;
	*mtime = (gint64)st.st_mtim.tv_sec * 1000000 + st.st_mtim.tv_nsec / 1000;
	*size = st.st_size;
	return TRUE;
}

/* ---- Loading ---- */

typedef struct {
	Calendar *cal;
	GPtrArray *files;
	guint next;
	GHashTable *index;
} Pending;

static GQueue load_queue = G_QUEUE_INIT;
static guint load_idle;
static void (*load_done)(gpointer);
static gpointer load_data;

static void pending_free(Pending *p)
{
	g_ptr_array_unref(p->files);
	g_hash_table_unref(p->index);
	g_free(p);
}

static Pending *pending_new(Calendar *c)
{
	Pending *p = g_new0(Pending, 1);
	p->cal = c;
	p->files = g_ptr_array_new_with_free_func(g_free);
	p->index = index_read(c);
	GDir *d = g_dir_open(c->dir, 0, NULL);
	const char *name;
	while (d && (name = g_dir_read_name(d)))
		if (name[0] != '.' && g_str_has_suffix(name, ".ics"))
			g_ptr_array_add(p->files, g_strdup(name));
	if (d)
		g_dir_close(d);
	return p;
}

/* Read one file of a pending calendar; FALSE when the calendar is done. */
static gboolean pending_step(Pending *p)
{
	if (p->next >= p->files->len) {
		if (p->cal->index_dirty || g_hash_table_size(p->index) != p->cal->events->len)
			index_write(p->cal);
		return FALSE;
	}
	const char *file = p->files->pdata[p->next++];
	gint64 mtime, size;
	if (!stat_file(p->cal->dir, file, &mtime, &size))
		return TRUE;
	char **f = g_hash_table_lookup(p->index, file);
	Event *e = f ? from_index(p->cal, file, f, mtime, size) : NULL;
	if (!e) {
		e = read_event(p->cal, file);
		p->cal->index_dirty = TRUE;
	}
	if (e)
		add_event(p->cal, e);
	return TRUE;
}

static gboolean load_slice(gpointer data)
{
	(void)data;
	gint64 until = g_get_monotonic_time() + LOAD_SLICE_US;
	while (!g_queue_is_empty(&load_queue) && g_get_monotonic_time() < until) {
		Pending *p = g_queue_peek_head(&load_queue);
		if (!pending_step(p)) {
			pending_free(g_queue_pop_head(&load_queue));
			window_refresh();
		}
	}
	if (!g_queue_is_empty(&load_queue)) {
		/* Draw what's in so far every so often. */
		static int n;
		if (++n % 8 == 0)
			window_refresh();
		return G_SOURCE_CONTINUE;
	}
	load_idle = 0;
	store_loaded = TRUE;
	if (load_done)
		load_done(load_data);
	return G_SOURCE_REMOVE;
}

static void queue_calendar(Calendar *c)
{
	if (c->dir)
		g_queue_push_tail(&load_queue, pending_new(c));
}

static void make_first_calendars(void)
{
	g_autofree char *marker = g_build_filename(root_dir, ".g4calendar-started", NULL);
	if (g_file_test(marker, G_FILE_TEST_EXISTS))
		return;
	g_autoptr(GPtrArray) have = vdir_list(root_dir);
	if (!have->len) {
		g_autofree char *home = color_hex(palette[4]), *work = color_hex(palette[5]);
		g_free(vdir_create(root_dir, NULL, "Home", home, NULL));
		g_free(vdir_create(root_dir, NULL, "Work", work, NULL));
	}
	g_file_set_contents(marker, "", 0, NULL);
}

void store_init(void)
{
	root_dir = vdir_root(DAV_CALDAV);
	g_mkdir_with_parents(root_dir, 0700);
	make_first_calendars();
	calendars = g_ptr_array_new_with_free_func((GDestroyNotify)calendar_free);
	g_autoptr(GPtrArray) list = vdir_list(root_dir);
	for (guint i = 0; i < list->len; i++)
		g_ptr_array_add(calendars, calendar_from(list->pdata[i]));
	Calendar *b = birthdays_calendar();
	b->visible = settings.birthdays && !g_hash_table_contains(settings.hidden, b->id);
	g_ptr_array_add(calendars, b);
	g_ptr_array_sort(calendars, cal_order);
}

void store_load(void (*done)(gpointer), gpointer data)
{
	load_done = done;
	load_data = data;
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (c->birthdays)
			birthdays_load(c);
		else
			queue_calendar(c);
	}
	if (!load_idle)
		load_idle = g_idle_add_full(G_PRIORITY_DEFAULT_IDLE + 20, load_slice, NULL, NULL);
}

void store_load_now(void)
{
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (c->birthdays) {
			birthdays_load(c);
			continue;
		}
		Pending *p = pending_new(c);
		while (pending_step(p))
			;
		pending_free(p);
	}
	store_loaded = TRUE;
}

void store_free_all(void)
{
	if (load_idle) {
		g_source_remove(load_idle);
		load_idle = 0;
	}
	while (!g_queue_is_empty(&load_queue))
		pending_free(g_queue_pop_head(&load_queue));
	if (calendars)
		g_ptr_array_unref(calendars);
	calendars = NULL;
	store_loaded = FALSE;
}

void store_flush(void)
{
	for (guint i = 0; calendars && i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (c->index_dirty)
			index_write(c);
	}
}

static guint flush_id;
static gboolean flush_later(gpointer data)
{
	(void)data;
	flush_id = 0;
	store_flush();
	return G_SOURCE_REMOVE;
}

static void index_changed(Calendar *c)
{
	c->index_dirty = TRUE;
	if (!flush_id)
		flush_id = g_timeout_add_seconds(3, flush_later, NULL);
}

/* ---- Changes from elsewhere ---- */

void store_reload_dir(const char *dir)
{
	Calendar *c = store_find_dir(dir);
	if (!c)
		return;
	VdirInfo *i = vdir_info(dir);
	g_free(c->name);
	c->name = g_strdup(i->name);
	c->color = parse_color(i->color, c->color);
	c->readonly = i->readonly;
	vdir_info_free(i);
	/* Files changed, made or deleted since they were read. */
	g_autoptr(GHashTable) present = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GDir *d = g_dir_open(dir, 0, NULL);
	const char *name;
	gboolean changed = FALSE;
	while (d && (name = g_dir_read_name(d))) {
		if (name[0] == '.' || !g_str_has_suffix(name, ".ics"))
			continue;
		g_hash_table_add(present, g_strdup(name));
		gint64 mtime, size;
		if (!stat_file(dir, name, &mtime, &size))
			continue;
		Event *e = g_hash_table_lookup(c->by_file, name);
		if (e && e->mtime == mtime && e->size == size)
			continue;
		Event *n = read_event(c, name);
		if (e)
			remove_event(c, e);
		if (n)
			add_event(c, n);
		changed = TRUE;
	}
	if (d)
		g_dir_close(d);
	for (guint k = 0; k < c->events->len; k++) {
		Event *e = c->events->pdata[k];
		if (!g_hash_table_contains(present, e->file)) {
			remove_event(c, e);
			k--;
			changed = TRUE;
		}
	}
	if (changed)
		index_changed(c);
}

void store_rescan(void)
{
	g_autoptr(GPtrArray) list = vdir_list(root_dir);
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	for (guint i = 0; i < list->len; i++) {
		VdirInfo *info = list->pdata[i];
		g_hash_table_add(seen, info->dir);
		Calendar *c = store_find_dir(info->dir);
		if (c) {
			store_reload_dir(info->dir);
			g_free(c->account);
			c->account = g_strdup(info->account);
			continue;
		}
		c = calendar_from(info);
		g_ptr_array_add(calendars, c);
		if (store_loaded) {
			Pending *p = pending_new(c);
			while (pending_step(p))
				;
			pending_free(p);
		} else {
			queue_calendar(c);
		}
	}
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (c->dir && !g_hash_table_contains(seen, c->dir)) {
			if (selected.ev && selected.ev->cal == c)
				memset(&selected, 0, sizeof selected);
			g_ptr_array_remove_index(calendars, i--);
		}
	}
	g_ptr_array_sort(calendars, cal_order);
}

static GFileMonitor *root_mon;
static GHashTable *dir_mons;            /* dir -> GFileMonitor */
static GHashTable *dirty_dirs;
static guint watch_id;
static void (*watch_changed)(void);
static gboolean rescan_needed;
static void watch_dirs(void);

static gboolean watch_fire(gpointer data)
{
	(void)data;
	watch_id = 0;
	if (rescan_needed) {
		rescan_needed = FALSE;
		store_rescan();
		watch_dirs();
	}
	GHashTableIter it;
	gpointer key;
	g_hash_table_iter_init(&it, dirty_dirs);
	while (g_hash_table_iter_next(&it, &key, NULL))
		store_reload_dir(key);
	g_hash_table_remove_all(dirty_dirs);
	if (watch_changed)
		watch_changed();
	return G_SOURCE_REMOVE;
}

static void on_dir_change(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent ev, gpointer data)
{
	(void)m; (void)other; (void)ev;
	const char *dir = data;
	g_autofree char *base = g_file_get_basename(f);
	if (!dir) {
		rescan_needed = TRUE;           /* the root: calendars added or removed */
	} else if (base && (!strcmp(base, "displayname") || !strcmp(base, "color") || !strcmp(base, ".g4sync.ini") ||
			    g_str_has_suffix(base, ".ics"))) {
		g_hash_table_add(dirty_dirs, g_strdup(dir));
	} else {
		return;
	}
	if (watch_id)
		g_source_remove(watch_id);
	watch_id = g_timeout_add(800, watch_fire, NULL);
}

static void watch_dirs(void)
{
	for (guint i = 0; i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!c->dir || g_hash_table_contains(dir_mons, c->dir))
			continue;
		g_autoptr(GFile) f = g_file_new_for_path(c->dir);
		GFileMonitor *m = g_file_monitor_directory(f, G_FILE_MONITOR_NONE, NULL, NULL);
		if (!m)
			continue;
		char *key = g_strdup(c->dir);
		g_signal_connect(m, "changed", G_CALLBACK(on_dir_change), key);
		g_hash_table_replace(dir_mons, key, m);
	}
}

void store_watch(void (*changed)(void))
{
	watch_changed = changed;
	if (!dir_mons) {
		dir_mons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
		dirty_dirs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		g_autoptr(GFile) f = g_file_new_for_path(root_dir);
		root_mon = g_file_monitor_directory(f, G_FILE_MONITOR_NONE, NULL, NULL);
		if (root_mon)
			g_signal_connect(root_mon, "changed", G_CALLBACK(on_dir_change), NULL);
	}
	watch_dirs();
}

/* ---- Ranges ---- */

static gint occ_order(gconstpointer a, gconstpointer b)
{
	const Occ *x = a, *y = b;
	if (x->allday != y->allday)
		return x->allday ? -1 : 1;
	if (x->start != y->start)
		return x->start < y->start ? -1 : 1;
	if (x->end != y->end)
		return x->end > y->end ? -1 : 1;
	return g_strcmp0(x->summary, y->summary);
}

GArray *store_range(gint64 from, gint64 to, gboolean all)
{
	GArray *out = g_array_new(FALSE, TRUE, sizeof(Occ));
	for (guint i = 0; calendars && i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		if (!all && !c->visible)
			continue;
		for (guint k = 0; k < c->events->len; k++) {
			Event *e = c->events->pdata[k];
			if (e->recurs || c->birthdays) {
				if (e->start < to && (e->last == G_MAXINT64 || e->last + (e->end - e->start) + 2 * DAY >= from))
					event_occurrences(e, from, to, out);
				continue;
			}
			gboolean in = e->end > e->start ? e->start < to && e->end > from : e->start >= from && e->start < to;
			if (!in)
				continue;
			Occ o = {.ev = e, .start = e->start, .end = e->end, .summary = e->summary,
				 .location = e->location, .allday = e->allday};
			g_array_append_val(out, o);
		}
	}
	g_array_sort(out, occ_order);
	return out;
}

static int julian(gint64 t)
{
	int y, m, d;
	ymd(t, &y, &m, &d);
	GDate g;
	g_date_clear(&g, 1);
	g_date_set_dmy(&g, (GDateDay)d, (GDateMonth)m, (GDateYear)y);
	return (int)g_date_get_julian(&g);
}

void store_day_counts(gint64 from, int days, int *counts)
{
	memset(counts, 0, sizeof(int) * days);
	gint64 to = add_days(from, days);
	g_autoptr(GArray) occ = store_range(from, to, FALSE);
	int j0 = julian(from);
	for (guint i = 0; i < occ->len; i++) {
		Occ *o = &g_array_index(occ, Occ, i);
		int a = julian(MAX(o->start, from)) - j0;
		gint64 last = o->end > o->start ? o->end - 1 : o->start;
		int b = julian(MIN(last, to - 1)) - j0;
		for (int d = MAX(a, 0); d <= b && d < days; d++)
			counts[d]++;
	}
}

/* ---- Writing ---- */

static void stamp(icalcomponent *root)
{
	struct icaltimetype now = icaltime_current_time_with_zone(icaltimezone_get_utc_timezone());
	for (icalcomponent *c = icalcomponent_get_first_component(root, ICAL_VEVENT_COMPONENT); c;
	     c = icalcomponent_get_next_component(root, ICAL_VEVENT_COMPONENT)) {
		icalproperty *p = icalcomponent_get_first_property(c, ICAL_DTSTAMP_PROPERTY);
		if (p)
			icalproperty_set_dtstamp(p, now);
		else
			icalcomponent_add_property(c, icalproperty_new_dtstamp(now));
		p = icalcomponent_get_first_property(c, ICAL_LASTMODIFIED_PROPERTY);
		if (p)
			icalproperty_set_lastmodified(p, now);
		else
			icalcomponent_add_property(c, icalproperty_new_lastmodified(now));
	}
}

gboolean event_save(Event *e, GError **err)
{
	if (!e->root || !e->cal->dir) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "The event can't be saved.");
		return FALSE;
	}
	stamp(e->root);
	char *data = icalcomponent_as_ical_string_r(e->root);
	g_autofree char *path = g_build_filename(e->cal->dir, e->file, NULL);
	gboolean ok = vdir_write(path, data, strlen(data), err);
	free(data);
	if (!ok)
		return FALSE;
	stat_file(e->cal->dir, e->file, &e->mtime, &e->size);
	fill(e);
	index_changed(e->cal);
	return TRUE;
}

Event *event_new(Calendar *c, gint64 start, gint64 end, gboolean allday, const char *summary)
{
	if (!calendar_writable(c))
		return NULL;
	icalcomponent *root = icalcomponent_new(ICAL_VCALENDAR_COMPONENT);
	icalcomponent_add_property(root, icalproperty_new_version("2.0"));
	icalcomponent_add_property(root, icalproperty_new_prodid("-//G4 Linux//Calendar " CAL_VERSION "//EN"));
	icalcomponent *ev = icalcomponent_new(ICAL_VEVENT_COMPONENT);
	g_autofree char *uuid = g_uuid_string_random();
	g_autofree char *uid = g_ascii_strup(uuid, -1);
	icalcomponent_set_uid(ev, uid);
	struct icaltimetype now = icaltime_current_time_with_zone(icaltimezone_get_utc_timezone());
	icalcomponent_add_property(ev, icalproperty_new_created(now));
	icalcomponent_add_property(ev, new_time_prop(ICAL_DTSTART_PROPERTY, start, allday));
	icalcomponent_add_property(ev, new_time_prop(ICAL_DTEND_PROPERTY, end, allday));
	icalcomponent_add_property(ev, icalproperty_new_summary(summary ? summary : "New Event"));
	int alert = allday ? settings.alert_allday : settings.alert_event;
	if (alert != -1)
		event_set_alert(ev, alert, allday);
	icalcomponent_add_component(root, ev);
	if (!allday)
		ensure_vtimezone(root);
	Event *e = g_new0(Event, 1);
	e->cal = c;
	e->file = vdir_item_name(uid, ".ics");
	e->root = root;
	g_autofree char *path = g_build_filename(c->dir, e->file, NULL);
	undo_mark_new(path);
	GError *err = NULL;
	if (!event_save(e, &err)) {
		g_printerr("g4-calendar: %s\n", err->message);
		g_error_free(err);
		event_free(e);
		return NULL;
	}
	add_event(c, e);
	return e;
}

static gboolean name_taken(Calendar *c, const char *name)
{
	g_autofree char *p = g_build_filename(c->dir, name, NULL);
	return g_hash_table_contains(c->by_file, name) || g_file_test(p, G_FILE_TEST_EXISTS);
}

Event *event_from_root(Calendar *c, icalcomponent *root, GError **err)
{
	icalcomponent *m = find_master(root);
	const char *uid = m ? icalcomponent_get_uid(m) : NULL;
	Event *e = g_new0(Event, 1);
	e->cal = c;
	e->root = root;
	g_autofree char *name = vdir_item_name(uid, ".ics");
	/* Not over another event's file. */
	g_autofree char *stem = g_strndup(name, strlen(name) - 4);
	for (int n = 2; name_taken(c, name); n++) {
		g_free(name);
		name = g_strdup_printf("%s-%d.ics", stem, n);
	}
	e->file = g_steal_pointer(&name);
	g_autofree char *path = g_build_filename(c->dir, e->file, NULL);
	undo_mark_new(path);
	if (!event_save(e, err)) {
		event_free(e);
		return NULL;
	}
	add_event(c, e);
	return e;
}

gboolean event_delete(Event *e, GError **err)
{
	Calendar *c = e->cal;
	g_autofree char *path = g_build_filename(c->dir, e->file, NULL);
	undo_mark(e);
	if (g_unlink(path) != 0 && errno != ENOENT) {
		g_set_error(err, G_FILE_ERROR, g_file_error_from_errno(errno), "Couldn't delete the event: %s", g_strerror(errno));
		return FALSE;
	}
	remove_event(c, e);
	index_changed(c);
	return TRUE;
}

gboolean event_move_to(Event *e, Calendar *to, GError **err)
{
	if (!calendar_writable(to) || to == e->cal)
		return to == e->cal;
	icalcomponent *root = event_root(e);
	if (!root) {
		g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "The event couldn't be read.");
		return FALSE;
	}
	icalcomponent *copy = icalcomponent_new_clone(root);
	Calendar *from = e->cal;
	undo_begin();
	Event *n = g_new0(Event, 1);
	n->cal = to;
	n->file = vdir_item_name(e->uid, ".ics");
	n->root = copy;
	g_autofree char *path = g_build_filename(to->dir, n->file, NULL);
	undo_mark_new(path);
	if (!event_save(n, err)) {
		undo_end();
		event_free(n);
		return FALSE;
	}
	add_event(to, n);
	gboolean ok = event_delete(e, err);
	undo_end();
	index_changed(from);
	return ok;
}

Event *event_find_uid(const char *uid)
{
	for (guint i = 0; uid && calendars && i < calendars->len; i++) {
		Calendar *c = calendars->pdata[i];
		for (guint k = 0; k < c->events->len; k++) {
			Event *e = c->events->pdata[k];
			if (e->uid && !strcmp(e->uid, uid))
				return e;
		}
	}
	return NULL;
}

/* ---- Undo ---- */

typedef struct {
	char *path;
	char *data;             /* what it held; NULL: it didn't exist */
	guint group;
} Undo;

static GQueue undos = G_QUEUE_INIT;
static guint undo_group, undo_counter;
static gboolean grouping;

static void undo_free(Undo *u)
{
	g_free(u->path);
	g_free(u->data);
	g_free(u);
}

static void undo_push(const char *path, char *data)
{
	Undo *u = g_new0(Undo, 1);
	u->path = g_strdup(path);
	u->data = data;
	u->group = grouping ? undo_group : ++undo_counter;
	g_queue_push_head(&undos, u);
	while (g_queue_get_length(&undos) > 60)
		undo_free(g_queue_pop_tail(&undos));
}

void undo_begin(void)
{
	grouping = TRUE;
	undo_group = ++undo_counter;
}

void undo_end(void)
{
	grouping = FALSE;
}

void undo_mark(Event *e)
{
	if (!e->cal->dir)
		return;
	g_autofree char *path = g_build_filename(e->cal->dir, e->file, NULL);
	char *data = NULL;
	g_file_get_contents(path, &data, NULL, NULL);
	undo_push(path, data);
}

void undo_mark_new(const char *path)
{
	undo_push(path, NULL);
}

gboolean undo_possible(void)
{
	return !g_queue_is_empty(&undos);
}

gboolean undo_last(void)
{
	Undo *first = g_queue_peek_head(&undos);
	if (!first)
		return FALSE;
	guint group = first->group;
	g_autoptr(GHashTable) dirs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	while ((first = g_queue_peek_head(&undos)) && first->group == group) {
		Undo *u = g_queue_pop_head(&undos);
		if (u->data)
			vdir_write(u->path, u->data, strlen(u->data), NULL);
		else
			g_unlink(u->path);
		/* Read it again even if its time and size look the same (file times are coarse:
		 * an undo straight after a change can write within the same few milliseconds). */
		g_autofree char *dir = g_path_get_dirname(u->path), *file = g_path_get_basename(u->path);
		Calendar *c = store_find_dir(dir);
		Event *e = c ? g_hash_table_lookup(c->by_file, file) : NULL;
		if (e)
			e->mtime = -1;
		g_hash_table_add(dirs, g_steal_pointer(&dir));
		undo_free(u);
	}
	GHashTableIter it;
	gpointer key;
	g_hash_table_iter_init(&it, dirs);
	while (g_hash_table_iter_next(&it, &key, NULL))
		store_reload_dir(key);
	return TRUE;
}
