/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * MPRIS 2 on the session bus (org.mpris.MediaPlayer2.g4music), so the keyboard's
 * play/pause keys, and anything else that speaks it, can drive Music and see what
 * it plays.
 */
#include "music.h"

#define PATH "/org/mpris/MediaPlayer2"

static GDBusConnection *bus;
static guint owner;
static GDBusNodeInfo *info;

static const char *XML =
	"<node>"
	" <interface name='org.mpris.MediaPlayer2'>"
	"  <method name='Raise'/><method name='Quit'/>"
	"  <property name='CanQuit' type='b' access='read'/>"
	"  <property name='CanRaise' type='b' access='read'/>"
	"  <property name='HasTrackList' type='b' access='read'/>"
	"  <property name='Identity' type='s' access='read'/>"
	"  <property name='DesktopEntry' type='s' access='read'/>"
	"  <property name='SupportedUriSchemes' type='as' access='read'/>"
	"  <property name='SupportedMimeTypes' type='as' access='read'/>"
	" </interface>"
	" <interface name='org.mpris.MediaPlayer2.Player'>"
	"  <method name='Next'/><method name='Previous'/><method name='Pause'/><method name='PlayPause'/>"
	"  <method name='Stop'/><method name='Play'/>"
	"  <method name='Seek'><arg direction='in' name='Offset' type='x'/></method>"
	"  <method name='SetPosition'><arg direction='in' name='TrackId' type='o'/><arg direction='in' name='Position' type='x'/></method>"
	"  <method name='OpenUri'><arg direction='in' name='Uri' type='s'/></method>"
	"  <signal name='Seeked'><arg name='Position' type='x'/></signal>"
	"  <property name='PlaybackStatus' type='s' access='read'/>"
	"  <property name='LoopStatus' type='s' access='readwrite'/>"
	"  <property name='Rate' type='d' access='readwrite'/>"
	"  <property name='Shuffle' type='b' access='readwrite'/>"
	"  <property name='Metadata' type='a{sv}' access='read'/>"
	"  <property name='Volume' type='d' access='readwrite'/>"
	"  <property name='Position' type='x' access='read'/>"
	"  <property name='MinimumRate' type='d' access='read'/>"
	"  <property name='MaximumRate' type='d' access='read'/>"
	"  <property name='CanGoNext' type='b' access='read'/>"
	"  <property name='CanGoPrevious' type='b' access='read'/>"
	"  <property name='CanPlay' type='b' access='read'/>"
	"  <property name='CanPause' type='b' access='read'/>"
	"  <property name='CanSeek' type='b' access='read'/>"
	"  <property name='CanControl' type='b' access='read'/>"
	" </interface>"
	"</node>";

static const char *status_text(void)
{
	if (!player_track && !player_station)
		return "Stopped";
	if (player_station)
		return player_playing ? "Playing" : "Stopped";
	return player_paused ? "Paused" : player_playing ? "Playing" : "Stopped";
}

static GVariant *strv1(const char *s)
{
	const char *v[] = {s ? s : "", NULL};
	return g_variant_new_strv(v, -1);
}

static GVariant *metadata(void)
{
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	if (player_track) {
		Track *t = player_track;
		g_autofree char *id = g_strdup_printf("/org/g4linux/Music/Track/%u", g_str_hash(t->path));
		g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path(id));
		g_variant_builder_add(&b, "{sv}", "xesam:title", g_variant_new_string(t->title));
		if (t->artist)
			g_variant_builder_add(&b, "{sv}", "xesam:artist", strv1(t->artist));
		if (t->album)
			g_variant_builder_add(&b, "{sv}", "xesam:album", g_variant_new_string(t->album));
		if (t->album_artist)
			g_variant_builder_add(&b, "{sv}", "xesam:albumArtist", strv1(t->album_artist));
		if (t->number)
			g_variant_builder_add(&b, "{sv}", "xesam:trackNumber", g_variant_new_int32(t->number));
		g_variant_builder_add(&b, "{sv}", "xesam:useCount", g_variant_new_int32(t->plays));
		g_variant_builder_add(&b, "{sv}", "mpris:length", g_variant_new_int64((gint64)t->length * G_USEC_PER_SEC));
		if (t->path[0] == '/') {
			g_autofree char *uri = g_filename_to_uri(t->path, NULL, NULL);
			if (uri)
				g_variant_builder_add(&b, "{sv}", "xesam:url", g_variant_new_string(uri));
		}
		g_autofree char *art = t->akey ? lib_cover_file(t->akey) : NULL;
		if (art && g_file_test(art, G_FILE_TEST_EXISTS)) {
			g_autofree char *uri = g_filename_to_uri(art, NULL, NULL);
			g_variant_builder_add(&b, "{sv}", "mpris:artUrl", g_variant_new_string(uri));
		}
	} else if (player_station) {
		g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path("/org/g4linux/Music/Radio"));
		g_variant_builder_add(&b, "{sv}", "xesam:title",
				      g_variant_new_string(player_stream_title ? player_stream_title : player_station->name));
		g_variant_builder_add(&b, "{sv}", "xesam:artist", strv1(player_station->name));
		g_variant_builder_add(&b, "{sv}", "xesam:url", g_variant_new_string(player_station->url));
	} else {
		g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path("/org/mpris/MediaPlayer2/TrackList/NoTrack"));
	}
	return g_variant_builder_end(&b);
}

static GVariant *get_prop(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *prop,
			  GError **err, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)err; (void)u;
	if (!strcmp(prop, "CanQuit") || !strcmp(prop, "CanRaise") || !strcmp(prop, "CanControl"))
		return g_variant_new_boolean(TRUE);
	if (!strcmp(prop, "HasTrackList"))
		return g_variant_new_boolean(FALSE);
	if (!strcmp(prop, "Identity"))
		return g_variant_new_string(APP_NAME);
	if (!strcmp(prop, "DesktopEntry"))
		return g_variant_new_string("g4-music");
	if (!strcmp(prop, "SupportedUriSchemes")) {
		const char *v[] = {"file", "http", "https", "cdda", NULL};
		return g_variant_new_strv(v, -1);
	}
	if (!strcmp(prop, "SupportedMimeTypes")) {
		const char *v[] = {"audio/mpeg", "audio/mp4", "audio/flac", "audio/ogg", "audio/x-wav", "audio/x-aiff", "audio/x-ms-wma", NULL};
		return g_variant_new_strv(v, -1);
	}
	if (!strcmp(prop, "PlaybackStatus"))
		return g_variant_new_string(status_text());
	if (!strcmp(prop, "LoopStatus"))
		return g_variant_new_string(player_repeat == REPEAT_ONE ? "Track" : player_repeat == REPEAT_ALL ? "Playlist" : "None");
	if (!strcmp(prop, "Rate") || !strcmp(prop, "MinimumRate") || !strcmp(prop, "MaximumRate"))
		return g_variant_new_double(1.0);
	if (!strcmp(prop, "Shuffle"))
		return g_variant_new_boolean(player_shuffle);
	if (!strcmp(prop, "Metadata"))
		return metadata();
	if (!strcmp(prop, "Volume"))
		return g_variant_new_double(player_get_volume());
	if (!strcmp(prop, "Position")) {
		double p, len;
		player_position(&p, &len);
		return g_variant_new_int64((gint64)(p * G_USEC_PER_SEC));
	}
	if (!strcmp(prop, "CanGoNext") || !strcmp(prop, "CanGoPrevious") || !strcmp(prop, "CanSeek"))
		return g_variant_new_boolean(player_track != NULL);
	if (!strcmp(prop, "CanPlay"))
		return g_variant_new_boolean(TRUE);
	if (!strcmp(prop, "CanPause"))
		return g_variant_new_boolean(player_track != NULL || player_station != NULL);
	return NULL;
}

static gboolean set_prop(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *prop,
			 GVariant *v, GError **err, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)err; (void)u;
	if (!strcmp(prop, "Volume"))
		player_set_volume(g_variant_get_double(v));
	else if (!strcmp(prop, "Shuffle"))
		player_set_shuffle(g_variant_get_boolean(v));
	else if (!strcmp(prop, "LoopStatus")) {
		const char *s = g_variant_get_string(v, NULL);
		player_set_repeat(!strcmp(s, "Track") ? REPEAT_ONE : !strcmp(s, "Playlist") ? REPEAT_ALL : REPEAT_OFF);
	}
	return TRUE;
}

static void call(GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *method,
		 GVariant *params, GDBusMethodInvocation *inv, gpointer u)
{
	(void)c; (void)sender; (void)path; (void)iface; (void)u;
	if (!strcmp(method, "Raise")) {
		if (app_window)
			gtk_window_present(GTK_WINDOW(app_window));
	} else if (!strcmp(method, "Quit")) {
		if (app_window) {
			save_settings();
			gtk_widget_destroy(app_window);
		}
	} else if (!strcmp(method, "Next")) {
		player_next();
	} else if (!strcmp(method, "Previous")) {
		player_previous();
	} else if (!strcmp(method, "Pause")) {
		if (player_playing && !player_paused)
			player_toggle();
	} else if (!strcmp(method, "Play")) {
		if (!player_playing || player_paused)
			player_toggle();
	} else if (!strcmp(method, "PlayPause")) {
		player_toggle();
	} else if (!strcmp(method, "Stop")) {
		player_stop();
	} else if (!strcmp(method, "Seek")) {
		gint64 off;
		g_variant_get(params, "(x)", &off);
		double p, len;
		if (player_position(&p, &len))
			player_seek(p + off / (double)G_USEC_PER_SEC);
	} else if (!strcmp(method, "SetPosition")) {
		const char *id;
		gint64 to;
		g_variant_get(params, "(&ox)", &id, &to);
		player_seek(to / (double)G_USEC_PER_SEC);
	} else if (!strcmp(method, "OpenUri")) {
		const char *uri;
		g_variant_get(params, "(&s)", &uri);
		g_autofree char *path = g_filename_from_uri(uri, NULL, NULL);
		Track *t = path ? track_new_from_file(path) : NULL;
		if (t) {
			g_autoptr(GPtrArray) one = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
			g_ptr_array_add(one, t);
			player_play_list(one, 0);
		}
	}
	g_dbus_method_invocation_return_value(inv, NULL);
}

static const GDBusInterfaceVTable vtable = {call, get_prop, set_prop, {0}};

static void on_bus(GDBusConnection *c, const char *name, gpointer u)
{
	(void)name; (void)u;
	bus = c;
	for (int i = 0; info->interfaces[i]; i++)
		g_dbus_connection_register_object(c, PATH, info->interfaces[i], &vtable, NULL, NULL, NULL);
}

void mpris_init(void)
{
	info = g_dbus_node_info_new_for_xml(XML, NULL);
	if (!info)
		return;
	owner = g_bus_own_name(G_BUS_TYPE_SESSION, "org.mpris.MediaPlayer2.g4music", G_BUS_NAME_OWNER_FLAGS_NONE, on_bus, NULL, NULL,
			       NULL, NULL);
}

void mpris_changed(void)
{
	if (!bus)
		return;
	GVariantBuilder b;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&b, "{sv}", "PlaybackStatus", g_variant_new_string(status_text()));
	g_variant_builder_add(&b, "{sv}", "Metadata", metadata());
	g_variant_builder_add(&b, "{sv}", "Volume", g_variant_new_double(player_get_volume()));
	g_variant_builder_add(&b, "{sv}", "Shuffle", g_variant_new_boolean(player_shuffle));
	g_variant_builder_add(&b, "{sv}", "LoopStatus",
			      g_variant_new_string(player_repeat == REPEAT_ONE ? "Track" : player_repeat == REPEAT_ALL ? "Playlist" : "None"));
	g_variant_builder_add(&b, "{sv}", "CanGoNext", g_variant_new_boolean(player_track != NULL));
	g_variant_builder_add(&b, "{sv}", "CanGoPrevious", g_variant_new_boolean(player_track != NULL));
	g_variant_builder_add(&b, "{sv}", "CanSeek", g_variant_new_boolean(player_track != NULL));
	g_dbus_connection_emit_signal(bus, NULL, PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
				      g_variant_new("(sa{sv}as)", "org.mpris.MediaPlayer2.Player", &b, NULL), NULL);
}

void mpris_seeked(double pos)
{
	if (bus)
		g_dbus_connection_emit_signal(bus, NULL, PATH, "org.mpris.MediaPlayer2.Player", "Seeked",
					      g_variant_new("(x)", (gint64)(pos * G_USEC_PER_SEC)), NULL);
}
