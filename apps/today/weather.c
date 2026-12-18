/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The weather, from MET Norway's free forecast (api.met.no, Locationforecast 2.0), for
 * the place the time zone says (Auckland for New Zealand) or the one chosen in the
 * widget's settings.
 *
 * MET asks those who use it to say who they are (the User-Agent: G4 Linux's name and
 * web address here, nothing about the person), to ask no more often than needed, and
 * to keep to its Expires and Last-Modified. So the forecast is kept in
 * ~/.cache/g4linux/weather.json, asked for again only while the panel is open, and only
 * when the copy is 30 minutes old (and MET says it has expired); the question asks
 * "only if it's changed" (If-Modified-Since). Coordinates go to four decimal places,
 * as MET asks. */
#include "today.h"

#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <math.h>
#include <string.h>
#include <glib/gstdio.h>

#define USER_AGENT "G4LinuxToday/1.0 (https://g4linux.com)"
#define STALE (30 * 60)

static Weather w;
static SoupSession *session;
static gboolean fetching;
static gint64 failed_at;     /* when the last try failed */

const Weather *weather_now(void)
{
	return &w;
}

static char *cache_file(const char *name)
{
	g_autofree char *dir = g_build_filename(g_get_user_cache_dir(), "g4linux", NULL);
	g_mkdir_with_parents(dir, 0700);
	return g_build_filename(dir, name, NULL);
}

static const Place *where(void)
{
	const Place *p = tset.weather_place ? place_named(tset.weather_place) : NULL;
	if (!p) {
		g_autofree char *tz = local_tzid();
		p = place_for_zone(tz);
	}
	return p;
}

/* ---- Words and pictures ---- */

static const struct {
	const char *key, *words, *icon;
} kinds[] = {
	/* (longest first: "heavyrainshowers" before "rain") */
	{"thunder", "Thunderstorms", "weather-storm"},
	{"heavysleet", "Heavy sleet", "weather-snow"},
	{"lightsleet", "Light sleet", "weather-snow"},
	{"sleet", "Sleet", "weather-snow"},
	{"heavysnow", "Heavy snow", "weather-snow"},
	{"lightsnow", "Light snow", "weather-snow"},
	{"snow", "Snow", "weather-snow"},
	{"heavyrainshowers", "Heavy showers", "weather-showers"},
	{"lightrainshowers", "Light showers", "weather-showers-scattered"},
	{"rainshowers", "Showers", "weather-showers-scattered"},
	{"heavyrain", "Heavy rain", "weather-showers"},
	{"lightrain", "Light rain", "weather-showers-scattered"},
	{"rain", "Rain", "weather-showers"},
	{"fog", "Fog", "weather-fog"},
	{"partlycloudy", "Partly cloudy", "weather-few-clouds"},
	{"cloudy", "Cloudy", "weather-overcast"},
	{"fair", "Mostly clear", "weather-few-clouds"},
	{"clearsky", "Clear", "weather-clear"},
};

const char *weather_words(const char *symbol)
{
	if (!symbol)
		return "";
	for (guint i = 0; i < G_N_ELEMENTS(kinds); i++)
		if (strstr(symbol, kinds[i].key)) {
			if (!strcmp(kinds[i].key, "clearsky") && strstr(symbol, "_day"))
				return "Sunny";
			return kinds[i].words;
		}
	return "";
}

const char *weather_icon(const char *symbol)
{
	static char buf[64];
	if (!symbol)
		return "weather-severe-alert";
	for (guint i = 0; i < G_N_ELEMENTS(kinds); i++)
		if (strstr(symbol, kinds[i].key)) {
			gboolean night = strstr(symbol, "_night") != NULL;
			if (night && (g_str_has_suffix(kinds[i].icon, "clear") || g_str_has_suffix(kinds[i].icon, "few-clouds"))) {
				g_snprintf(buf, sizeof buf, "%s-night", kinds[i].icon);
				return buf;
			}
			return kinds[i].icon;
		}
	return "weather-overcast";
}

char *temp_words(double c)
{
	double v = tset.fahrenheit ? c * 9 / 5 + 32 : c;
	long r = lround(v);
	return g_strdup_printf("%ld°", r == 0 ? 0 : r);     /* (no "-0°") */
}

/* ---- Reading MET's answer ---- */

static gint64 iso_time(const char *s)
{
	g_autoptr(GDateTime) t = s ? g_date_time_new_from_iso8601(s, NULL) : NULL;
	return t ? g_date_time_to_unix(t) : 0;
}

static void weather_clear(void)
{
	g_clear_pointer(&w.place, g_free);
	g_clear_pointer(&w.symbol, g_free);
	for (int i = 0; i < w.nhours; i++)
		g_clear_pointer(&w.hours[i].symbol, g_free);
	w.nhours = 0;
	w.have = FALSE;
}

static const char *symbol_of(JsonObject *data)
{
	static const char *const spans[] = {"next_1_hours", "next_6_hours", "next_12_hours"};
	for (guint i = 0; i < G_N_ELEMENTS(spans); i++) {
		if (!json_object_has_member(data, spans[i]))
			continue;
		JsonObject *o = json_object_get_object_member(data, spans[i]);
		JsonObject *sum = o && json_object_has_member(o, "summary") ? json_object_get_object_member(o, "summary") : NULL;
		if (sum && json_object_has_member(sum, "symbol_code"))
			return json_object_get_string_member(sum, "symbol_code");
	}
	return NULL;
}

static gboolean parse(const char *data, gsize len, const char *place)
{
	g_autoptr(JsonParser) p = json_parser_new();
	if (!json_parser_load_from_data(p, data, (gssize)len, NULL))
		return FALSE;
	JsonNode *root = json_parser_get_root(p);
	JsonObject *o = root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
	JsonObject *props = o && json_object_has_member(o, "properties") ? json_object_get_object_member(o, "properties") : NULL;
	JsonArray *ts = props && json_object_has_member(props, "timeseries") ? json_object_get_array_member(props, "timeseries") : NULL;
	if (!ts || !json_array_get_length(ts))
		return FALSE;
	weather_clear();
	w.place = g_strdup(place);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_autoptr(GDateTime) local = g_date_time_new_now_local();
	int y = g_date_time_get_year(local), m = g_date_time_get_month(local), d = g_date_time_get_day_of_month(local);
	w.high = -1000;
	w.low = 1000;
	gboolean found_now = FALSE;
	for (guint i = 0; i < json_array_get_length(ts); i++) {
		JsonObject *e = json_array_get_object_element(ts, i);
		gint64 t = iso_time(json_object_get_string_member(e, "time"));
		JsonObject *dat = json_object_get_object_member(e, "data");
		JsonObject *inst = dat ? json_object_get_object_member(dat, "instant") : NULL;
		JsonObject *det = inst ? json_object_get_object_member(inst, "details") : NULL;
		if (!t || !det || !json_object_has_member(det, "air_temperature"))
			continue;
		double temp = json_object_get_double_member(det, "air_temperature");
		const char *sym = symbol_of(dat);
		/* Now: the hour we're in (the first one that hasn't ended). */
		if (!found_now && t + 3600 > now) {
			found_now = TRUE;
			w.now = temp;
			w.symbol = g_strdup(sym);
		}
		/* The rest of today's highest and lowest, here. */
		g_autoptr(GDateTime) lt = g_date_time_new_from_unix_local(t);
		if (g_date_time_get_year(lt) == y && g_date_time_get_month(lt) == m && g_date_time_get_day_of_month(lt) == d &&
		    t + 3600 > now) {
			w.high = MAX(w.high, temp);
			w.low = MIN(w.low, temp);
		}
		/* And the next few hours, two apart. */
		if (found_now && t > now && w.nhours < 6 && (t - now) / 3600 % 2 == 0) {
			w.hours[w.nhours].t = t;
			w.hours[w.nhours].temp = temp;
			w.hours[w.nhours].symbol = g_strdup(sym);
			w.nhours++;
		}
	}
	if (w.high < -999) {
		w.high = w.low = w.now;   /* late at night: nothing left of today */
	}
	w.have = found_now;
	return w.have;
}

/* ---- The cache ---- */

typedef struct {
	char *place;
	gint64 fetched, expires;
	char *modified;
} Meta;

static void meta_free(Meta *m)
{
	g_free(m->place);
	g_free(m->modified);
}

static void meta_load(Meta *m)
{
	memset(m, 0, sizeof *m);
	g_autofree char *p = cache_file("weather.ini");
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, p, G_KEY_FILE_NONE, NULL))
		return;
	m->place = g_key_file_get_string(k, "Weather", "place", NULL);
	m->fetched = g_key_file_get_int64(k, "Weather", "fetched", NULL);
	m->expires = g_key_file_get_int64(k, "Weather", "expires", NULL);
	m->modified = g_key_file_get_string(k, "Weather", "last-modified", NULL);
}

static void meta_save(const Meta *m)
{
	g_autofree char *p = cache_file("weather.ini");
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_set_string(k, "Weather", "place", m->place ? m->place : "");
	g_key_file_set_int64(k, "Weather", "fetched", m->fetched);
	g_key_file_set_int64(k, "Weather", "expires", m->expires);
	g_key_file_set_string(k, "Weather", "last-modified", m->modified ? m->modified : "");
	g_key_file_save_to_file(k, p, NULL);
}

void weather_forget(void)
{
	weather_clear();
	g_autofree char *p = cache_file("weather.ini");
	g_remove(p);
}

/* ---- Fetching ---- */

typedef struct {
	void (*done)(void);
	char *place;
	SoupMessage *msg;
} Fetch;

static gint64 http_date(const char *s)
{
	if (!s)
		return 0;
	g_autoptr(GDateTime) t = soup_date_time_new_from_http_string(s);
	return t ? g_date_time_to_unix(t) : 0;
}

static void fetched(GObject *src, GAsyncResult *res, gpointer data)
{
	Fetch *f = data;
	fetching = FALSE;
	GError *err = NULL;
	GBytes *body = soup_session_send_and_read_finish(SOUP_SESSION(src), res, &err);
	guint status = soup_message_get_status(f->msg);
	SoupMessageHeaders *h = soup_message_get_response_headers(f->msg);
	Meta m;
	meta_load(&m);
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	g_debug("the forecast: %u", status);
	if (status == 200 || status == 203 || status == 304)
		failed_at = 0;
	else
		failed_at = now;
	if (body && (status == 200 || status == 203)) {
		gsize len;
		const char *data = g_bytes_get_data(body, &len);
		if (data && len < 4 * 1024 * 1024 && parse(data, len, f->place)) {
			g_autofree char *p = cache_file("weather.json");
			g_file_set_contents(p, data, (gssize)len, NULL);
			g_free(m.place);
			m.place = g_strdup(f->place);
			g_free(m.modified);
			m.modified = g_strdup(soup_message_headers_get_one(h, "Last-Modified"));
			m.expires = http_date(soup_message_headers_get_one(h, "Expires"));
			m.fetched = now;
			meta_save(&m);
			w.fetched = now;
			if (f->done)
				f->done();
		}
	} else if (status == 304) {
		m.fetched = now;
		m.expires = http_date(soup_message_headers_get_one(h, "Expires"));
		meta_save(&m);
	} else if (err) {
		g_printerr("g4-today: the forecast: %s\n", err->message);
	} else {
		g_printerr("g4-today: the forecast: api.met.no answered %u\n", status);
	}
	g_clear_error(&err);
	if (body)
		g_bytes_unref(body);
	meta_free(&m);
	g_object_unref(f->msg);
	g_free(f->place);
	g_free(f);
}

void weather_update(void (*done)(void))
{
	const Place *pl = where();
	gint64 now = g_get_real_time() / G_USEC_PER_SEC;
	Meta m;
	meta_load(&m);
	gboolean same = m.place && !strcmp(m.place, pl->name);
	/* What's kept, if it's for here. */
	if (same && (!w.have || g_strcmp0(w.place, pl->name) || w.fetched != m.fetched)) {
		g_autofree char *p = cache_file("weather.json"), *data = NULL;
		gsize len;
		if (g_file_get_contents(p, &data, &len, NULL) && parse(data, len, pl->name))
			w.fetched = m.fetched;
	}
	if (!same && g_strcmp0(w.place, pl->name))
		weather_clear();
	gboolean stale = !same || now - m.fetched >= STALE;
	if (same && m.expires && now < m.expires && now - m.fetched < 3 * 3600)
		stale = FALSE;          /* MET says its copy holds a while yet */
	/* (and after a failure, offline say, not again for five minutes) */
	if (!stale || fetching || now - failed_at < 5 * 60 || g_getenv("G4_TODAY_NO_NETWORK")) {
		meta_free(&m);
		return;
	}
	const char *test = g_getenv("G4_TODAY_WEATHER_URL");        /* (the tests' stand-in) */
	/* (g_ascii_formatd: a point, whatever the locale's decimal mark) */
	char lat[G_ASCII_DTOSTR_BUF_SIZE], lon[G_ASCII_DTOSTR_BUF_SIZE];
	g_ascii_formatd(lat, sizeof lat, "%.4f", pl->lat);
	g_ascii_formatd(lon, sizeof lon, "%.4f", pl->lon);
	g_autofree char *url = test ? g_strdup(test)
				    : g_strdup_printf("https://api.met.no/weatherapi/locationforecast/2.0/compact?lat=%s&lon=%s", lat, lon);
	SoupMessage *msg = soup_message_new("GET", url);
	if (!msg) {
		meta_free(&m);
		return;
	}
	if (!session)
		session = soup_session_new_with_options("user-agent", USER_AGENT, "timeout", 20, NULL);
	if (same && m.modified && *m.modified)
		soup_message_headers_replace(soup_message_get_request_headers(msg), "If-Modified-Since", m.modified);
	Fetch *f = g_new0(Fetch, 1);
	f->done = done;
	f->place = g_strdup(pl->name);
	f->msg = msg;
	fetching = TRUE;
	g_debug("asking for the forecast for %s", pl->name);
	soup_session_send_and_read_async(session, msg, G_PRIORITY_LOW, NULL, fetched, f);
	meta_free(&m);
}
