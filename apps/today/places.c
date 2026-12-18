/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Cities: for the weather (where to ask about) and the World Clock (what time it is
 * there). The first city of each time zone is where the weather is for a Mac in that
 * zone, unless the widget's settings choose another; Auckland when the zone has none. */
#include "today.h"

#include <string.h>

const Place places[] = {
	/* New Zealand first: the zone's city, then the rest north to south. */
	{"Auckland", "Pacific/Auckland", -36.8485, 174.7633},
	{"Whangārei", "Pacific/Auckland", -35.7251, 174.3237},
	{"Hamilton", "Pacific/Auckland", -37.7870, 175.2793},
	{"Tauranga", "Pacific/Auckland", -37.6878, 176.1651},
	{"Rotorua", "Pacific/Auckland", -38.1368, 176.2497},
	{"Gisborne", "Pacific/Auckland", -38.6623, 178.0176},
	{"Napier", "Pacific/Auckland", -39.4928, 176.9120},
	{"New Plymouth", "Pacific/Auckland", -39.0556, 174.0752},
	{"Palmerston North", "Pacific/Auckland", -40.3523, 175.6082},
	{"Wellington", "Pacific/Auckland", -41.2865, 174.7762},
	{"Nelson", "Pacific/Auckland", -41.2706, 173.2840},
	{"Blenheim", "Pacific/Auckland", -41.5134, 173.9612},
	{"Christchurch", "Pacific/Auckland", -43.5321, 172.6362},
	{"Greymouth", "Pacific/Auckland", -42.4504, 171.2108},
	{"Queenstown", "Pacific/Auckland", -45.0312, 168.6626},
	{"Dunedin", "Pacific/Auckland", -45.8788, 170.5028},
	{"Invercargill", "Pacific/Auckland", -46.4132, 168.3538},
	{"Chatham Islands", "Pacific/Chatham", -43.9560, -176.5590},
	/* Australia and the Pacific. */
	{"Sydney", "Australia/Sydney", -33.8688, 151.2093},
	{"Melbourne", "Australia/Melbourne", -37.8136, 144.9631},
	{"Brisbane", "Australia/Brisbane", -27.4698, 153.0251},
	{"Adelaide", "Australia/Adelaide", -34.9285, 138.6007},
	{"Perth", "Australia/Perth", -31.9505, 115.8605},
	{"Hobart", "Australia/Hobart", -42.8821, 147.3272},
	{"Darwin", "Australia/Darwin", -12.4634, 130.8456},
	{"Suva", "Pacific/Fiji", -18.1248, 178.4501},
	{"Apia", "Pacific/Apia", -13.8333, -171.7667},
	{"Nukuʻalofa", "Pacific/Tongatapu", -21.1394, -175.2018},
	{"Rarotonga", "Pacific/Rarotonga", -21.2367, -159.7777},
	{"Honolulu", "Pacific/Honolulu", 21.3069, -157.8583},
	/* Asia. */
	{"Tokyo", "Asia/Tokyo", 35.6762, 139.6503},
	{"Seoul", "Asia/Seoul", 37.5665, 126.9780},
	{"Shanghai", "Asia/Shanghai", 31.2304, 121.4737},
	{"Hong Kong", "Asia/Hong_Kong", 22.3193, 114.1694},
	{"Taipei", "Asia/Taipei", 25.0330, 121.5654},
	{"Singapore", "Asia/Singapore", 1.3521, 103.8198},
	{"Bangkok", "Asia/Bangkok", 13.7563, 100.5018},
	{"Jakarta", "Asia/Jakarta", -6.2088, 106.8456},
	{"Manila", "Asia/Manila", 14.5995, 120.9842},
	{"Kolkata", "Asia/Kolkata", 22.5726, 88.3639},
	{"Mumbai", "Asia/Kolkata", 19.0760, 72.8777},
	{"Dubai", "Asia/Dubai", 25.2048, 55.2708},
	/* Europe and Africa. */
	{"London", "Europe/London", 51.5074, -0.1278},
	{"Dublin", "Europe/Dublin", 53.3498, -6.2603},
	{"Paris", "Europe/Paris", 48.8566, 2.3522},
	{"Berlin", "Europe/Berlin", 52.5200, 13.4050},
	{"Amsterdam", "Europe/Amsterdam", 52.3676, 4.9041},
	{"Madrid", "Europe/Madrid", 40.4168, -3.7038},
	{"Rome", "Europe/Rome", 41.9028, 12.4964},
	{"Stockholm", "Europe/Stockholm", 59.3293, 18.0686},
	{"Oslo", "Europe/Oslo", 59.9139, 10.7522},
	{"Helsinki", "Europe/Helsinki", 60.1699, 24.9384},
	{"Athens", "Europe/Athens", 37.9838, 23.7275},
	{"Moscow", "Europe/Moscow", 55.7558, 37.6173},
	{"Cairo", "Africa/Cairo", 30.0444, 31.2357},
	{"Johannesburg", "Africa/Johannesburg", -26.2041, 28.0473},
	{"Nairobi", "Africa/Nairobi", -1.2921, 36.8219},
	/* The Americas. */
	{"New York", "America/New_York", 40.7128, -74.0060},
	{"Toronto", "America/Toronto", 43.6532, -79.3832},
	{"Chicago", "America/Chicago", 41.8781, -87.6298},
	{"Denver", "America/Denver", 39.7392, -104.9903},
	{"Phoenix", "America/Phoenix", 33.4484, -112.0740},
	{"Los Angeles", "America/Los_Angeles", 34.0522, -118.2437},
	{"San Francisco", "America/Los_Angeles", 37.7749, -122.4194},
	{"Vancouver", "America/Vancouver", 49.2827, -123.1207},
	{"Anchorage", "America/Anchorage", 61.2181, -149.9003},
	{"Mexico City", "America/Mexico_City", 19.4326, -99.1332},
	{"São Paulo", "America/Sao_Paulo", -23.5505, -46.6333},
	{"Buenos Aires", "America/Argentina/Buenos_Aires", -34.6037, -58.3816},
	{"Santiago", "America/Santiago", -33.4489, -70.6693},
	{"Lima", "America/Lima", -12.0464, -77.0428},
	/* Antarctica: Scott Base. */
	{"Scott Base", "Antarctica/McMurdo", -77.8494, 166.7681},
	{"UTC", "UTC", 0, 0},
};
const int n_places = G_N_ELEMENTS(places);

const Place *place_named(const char *name)
{
	for (int i = 0; name && i < n_places; i++)
		if (!g_utf8_collate(places[i].name, name))
			return &places[i];
	return NULL;
}

const Place *place_for_zone(const char *tzid)
{
	for (int i = 0; tzid && i < n_places; i++)
		if (!strcmp(places[i].tzid, tzid))
			return &places[i];
	/* "Europe/Lisbon": a city in the table by the zone's own name. */
	const char *slash = tzid ? strrchr(tzid, '/') : NULL;
	if (slash) {
		g_autofree char *city = g_strdup(slash + 1);
		g_strdelimit(city, "_", ' ');
		const Place *p = place_named(city);
		if (p)
			return p;
	}
	return &places[0];
}

static gboolean zone_exists(const char *name)
{
	if (!name || !*name || strstr(name, "..") || name[0] == '/')
		return FALSE;
	g_autofree char *path = g_build_filename("/usr/share/zoneinfo", name, NULL);
	return g_file_test(path, G_FILE_TEST_IS_REGULAR);
}

char *local_tzid(void)
{
	const char *tz = g_getenv("TZ");
	if (tz && *tz) {
		if (*tz == ':')
			tz++;
		const char *zi = strstr(tz, "zoneinfo/");
		if (zi)
			tz = zi + 9;
		if (zone_exists(tz))
			return g_strdup(tz);
	}
	g_autofree char *etc = NULL;
	if (g_file_get_contents("/etc/timezone", &etc, NULL, NULL) && zone_exists(g_strstrip(etc)))
		return g_strdup(etc);
	g_autofree char *link = g_file_read_link("/etc/localtime", NULL);
	const char *zi = link ? strstr(link, "zoneinfo/") : NULL;
	if (zi && zone_exists(zi + 9))
		return g_strdup(zi + 9);
	return g_strdup("Pacific/Auckland");
}
