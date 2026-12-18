/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Audio CDs, as iTunes had them: put one in and it shows in the sidebar under
 * DEVICES with its songs; their names, the album and its cover come from
 * MusicBrainz (by the disc's ID, worked out from its table of contents) and are kept
 * for next time. Double-click a song to play it (GStreamer's cdparanoiasrc, cdda://N),
 * or Import CD to copy it into the Music folder as Artist/Album/NN Name, in the
 * format chosen in Preferences (Opus unless another is chosen), with its tags and
 * cover.
 *
 * The drive (/dev/sr0, or G4_MUSIC_CD) is asked every three seconds whether it has a
 * disc; its table of contents is read once a disc.
 */
#include "music.h"
#include <fcntl.h>
#include <linux/cdrom.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <taglib/tag_c.h>

AudioCD *cd_now;

static GtkWidget *view, *list, *cover, *title_l, *artist_l, *import_btn, *progress, *progress_l, *note;
static gboolean had_disc;
static int lead, starts[100], ntracks, first_track;

static const char *device(void)
{
	const char *d = g_getenv("G4_MUSIC_CD");
	return d && *d ? d : "/dev/sr0";
}

static void cd_free(AudioCD *c)
{
	if (!c)
		return;
	g_free(c->discid); g_free(c->title); g_free(c->artist); g_free(c->genre);
	g_ptr_array_unref(c->tracks);
	g_free(c);
}

/* ---- The disc's ID, as MusicBrainz works it out ---- */

static char *disc_id(int first, int last, int leadout, const int *offsets)
{
	GString *s = g_string_new(NULL);
	g_string_append_printf(s, "%02X%02X%08X", first, last, leadout + 150);
	for (int i = 1; i < 100; i++)
		g_string_append_printf(s, "%08X", i >= first && i <= last ? offsets[i] + 150 : 0);
	g_autoptr(GChecksum) c = g_checksum_new(G_CHECKSUM_SHA1);
	g_checksum_update(c, (const guchar *)s->str, s->len);
	g_string_free(s, TRUE);
	guint8 dig[20];
	gsize n = sizeof dig;
	g_checksum_get_digest(c, dig, &n);
	char *b = g_base64_encode(dig, n);
	for (char *p = b; *p; p++)
		*p = *p == '+' ? '.' : *p == '/' ? '_' : *p == '=' ? '-' : *p;
	return b;
}

/* ---- What's known of discs seen before ---- */

static char *known_file(void)
{
	g_autofree char *d = lib_cache_dir();
	return g_build_filename(d, "cds.ini", NULL);
}

static void apply(AudioCD *c, const char *title, const char *artist, int year, char **titles)
{
	if (title && *title) {
		g_free(c->title);
		c->title = g_strdup(title);
	}
	if (artist && *artist) {
		g_free(c->artist);
		c->artist = g_strdup(artist);
	}
	if (year)
		c->year = year;
	for (guint i = 0; i < c->tracks->len; i++) {
		Track *t = c->tracks->pdata[i];
		if (titles && i < g_strv_length(titles) && *titles[i]) {
			g_free(t->title);
			t->title = g_strdup(titles[i]);
			g_free(t->k_title);
			t->k_title = sort_key(t->title);
		}
		g_free(t->artist);
		t->artist = g_strdup(c->artist ? c->artist : "Unknown Artist");
		g_free(t->album);
		t->album = g_strdup(c->title ? c->title : "Audio CD");
		t->year = c->year;
	}
}

void cd_info_found(const char *title, const char *artist, int year, GStrv titles, const char *release)
{
	(void)release;
	if (!cd_now)
		return;
	cd_now->looked_up = TRUE;
	if (!title) {
		ui_status("MusicBrainz doesn't know this CD.");
		return;
	}
	apply(cd_now, title, artist, year, titles);
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = known_file();
	g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL);
	g_key_file_set_string(k, cd_now->discid, "title", title);
	g_key_file_set_string(k, cd_now->discid, "artist", artist ? artist : "");
	g_key_file_set_integer(k, cd_now->discid, "year", year);
	if (titles)
		g_key_file_set_string_list(k, cd_now->discid, "titles", (const char *const *)titles, g_strv_length(titles));
	g_key_file_save_to_file(k, f, NULL);
	ui_cd_changed();
}

/* ---- Finding a disc ---- */

static AudioCD *read_disc(int fd)
{
	struct cdrom_tochdr h;
	if (ioctl(fd, CDROMREADTOCHDR, &h))
		return NULL;
	int first = h.cdth_trk0, last = h.cdth_trk1, last_audio = 0;
	if (first < 1 || last > 99 || last < first)
		return NULL;
	int data_start = -1;
	for (int t = first; t <= last; t++) {
		struct cdrom_tocentry e = {.cdte_track = t, .cdte_format = CDROM_LBA};
		if (ioctl(fd, CDROMREADTOCENTRY, &e))
			return NULL;
		starts[t] = e.cdte_addr.lba;
		if (e.cdte_ctrl & CDROM_DATA_TRACK) {
			if (data_start < 0 && t > first)
				data_start = e.cdte_addr.lba;
		} else {
			last_audio = t;
		}
	}
	struct cdrom_tocentry e = {.cdte_track = CDROM_LEADOUT, .cdte_format = CDROM_LBA};
	if (ioctl(fd, CDROMREADTOCENTRY, &e) || !last_audio)
		return NULL;
	lead = e.cdte_addr.lba;
	/* An Enhanced CD: its data session isn't music. */
	int leadout = last_audio < last && data_start > 0 ? data_start - 11400 : lead;
	AudioCD *c = g_new0(AudioCD, 1);
	c->discid = disc_id(first, last_audio, leadout, starts);
	c->first = first;
	c->ntracks = last_audio - first + 1;
	c->tracks = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
	for (int t = first; t <= last_audio; t++) {
		Track *tr = g_new0(Track, 1);
		tr->ref = 1;
		tr->path = g_strdup_printf("cdda://%d", t);
		tr->title = g_strdup_printf("Track %d", t);
		tr->number = t;
		int end = t < last_audio ? starts[t + 1] : leadout;
		tr->length = MAX(0, end - starts[t]) / 75;
		tr->artist = g_strdup("Unknown Artist");
		tr->album = g_strdup("Audio CD");
		tr->k_title = sort_key(tr->title);
		tr->k_artist = sort_key(tr->artist);
		tr->k_album = sort_key(tr->album);
		tr->k_genre = g_strdup("");
		tr->hay = g_strdup("");
		tr->akey = g_strconcat("cd:", c->discid, NULL);
		g_ptr_array_add(c->tracks, tr);
	}
	ntracks = c->ntracks;
	first_track = first;
	/* Seen before? */
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = known_file();
	if (g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL) && g_key_file_has_group(k, c->discid)) {
		g_autofree char *title = g_key_file_get_string(k, c->discid, "title", NULL);
		g_autofree char *artist = g_key_file_get_string(k, c->discid, "artist", NULL);
		g_auto(GStrv) titles = g_key_file_get_string_list(k, c->discid, "titles", NULL, NULL);
		apply(c, title, artist, g_key_file_get_integer(k, c->discid, "year", NULL), titles);
		c->looked_up = TRUE;
	}
	return c;
}

static gboolean poll_drive(gpointer u)
{
	(void)u;
	int fd = open(device(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return G_SOURCE_CONTINUE;
	int st = ioctl(fd, CDROM_DRIVE_STATUS, CDSL_CURRENT);
	gboolean disc = st == CDS_DISC_OK;
	if (disc && !had_disc) {
		int kind = ioctl(fd, CDROM_DISC_STATUS, 0);
		AudioCD *c = kind == CDS_AUDIO || kind == CDS_MIXED ? read_disc(fd) : NULL;
		if (c) {
			cd_free(cd_now);
			cd_now = c;
			ui_cd_changed();
			if (!c->looked_up)
				online_cd_lookup(c->discid, c->ntracks);
		}
	} else if (!disc && had_disc && cd_now && !cd_importing()) {
		if (player_track && g_str_has_prefix(player_track->path, "cdda:"))
			player_stop();
		cd_free(cd_now);
		cd_now = NULL;
		ui_cd_changed();
	}
	had_disc = disc;
	close(fd);
	return G_SOURCE_CONTINUE;
}

void cd_eject(void)
{
	if (cd_importing())
		return;
	if (player_track && g_str_has_prefix(player_track->path, "cdda:"))
		player_stop();
	int fd = open(device(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd >= 0) {
		ioctl(fd, CDROMEJECT, 0);
		close(fd);
	}
	poll_drive(NULL);
}

/* ---- Importing ---- */

static struct {
	gboolean on, stop;
	GstElement *pipe;
	guint index, done, timer;
	char *dir, *tmp, *final, *ext, *format;
	AudioCD *cd;               /* a copy of what's being imported */
} imp;

gboolean cd_importing(void)
{
	return imp.on;
}

static char *safe(const char *s)
{
	g_autofree char *c = g_strdup(s && *s ? s : "Unknown");
	for (char *p = c; *p; p++)
		if (*p == '/' || *p == '\\' || (unsigned char)*p < 32 || *p == ':' || *p == '?' || *p == '*' || *p == '"' ||
		    *p == '<' || *p == '>' || *p == '|')
			*p = *p == ':' ? '-' : '_';
	char *t = g_strstrip(c);
	while (*t == '.')
		t++;
	char *out = g_utf8_substring(t, 0, MIN(g_utf8_strlen(t, -1), 100));
	return *out ? out : (g_free(out), g_strdup("Unknown"));
}

static const char *pipeline_for(const char *format, const char **ext)
{
	if (!strcmp(format, "vorbis")) {
		*ext = "ogg";
		return "audioconvert ! vorbisenc quality=0.5 ! oggmux";
	}
	if (!strcmp(format, "mp3")) {
		*ext = "mp3";
		return "audioconvert ! lamemp3enc target=bitrate bitrate=192 cbr=true";
	}
	if (!strcmp(format, "flac")) {
		*ext = "flac";
		return "audioconvert ! flacenc";
	}
	*ext = "opus";
	return "audioconvert ! audioresample ! opusenc bitrate=128000 ! oggmux";
}

static const char *encoder_of(const char *format)
{
	return !strcmp(format, "vorbis") ? "vorbisenc" : !strcmp(format, "mp3") ? "lamemp3enc" : !strcmp(format, "flac") ? "flacenc" : "opusenc";
}

static void tag_file(const char *path, Track *t, AudioCD *c)
{
	TagLib_File *f = taglib_file_new(path);
	if (!f || !taglib_file_is_valid(f)) {
		if (f)
			taglib_file_free(f);
		return;
	}
	TagLib_Tag *tag = taglib_file_tag(f);
	taglib_tag_set_title(tag, t->title);
	taglib_tag_set_artist(tag, t->artist ? t->artist : "Unknown Artist");
	taglib_tag_set_album(tag, c->title ? c->title : "Audio CD");
	taglib_tag_set_track(tag, t->number - c->first + 1);
	if (c->year)
		taglib_tag_set_year(tag, c->year);
	if (c->artist)
		taglib_property_set(f, "ALBUMARTIST", c->artist);
	g_autofree char *count = g_strdup_printf("%d", c->ntracks);
	taglib_property_set(f, "TRACKTOTAL", count);
	g_autofree char *key = g_strconcat("cd:", c->discid, NULL);
	g_autofree char *art = lib_cover_file(key);
	gchar *data = NULL;
	gsize len = 0;
	if (g_file_get_contents(art, &data, &len, NULL) && len > 0) {
		TAGLIB_COMPLEX_PROPERTY_PICTURE(pic, data, (unsigned int)len, "Cover", "image/jpeg", "Front Cover");
		taglib_complex_property_set(f, "PICTURE", pic);
	}
	taglib_file_save(f);
	taglib_file_free(f);
	g_free(data);
}

static void import_next(void);

static void import_end(const char *msg)
{
	if (imp.timer)
		g_source_remove(imp.timer);
	imp.timer = 0;
	if (imp.pipe) {
		gst_element_set_state(imp.pipe, GST_STATE_NULL);
		gst_object_unref(imp.pipe);
		imp.pipe = NULL;
	}
	if (imp.tmp)
		unlink(imp.tmp);
	g_clear_pointer(&imp.tmp, g_free);
	g_clear_pointer(&imp.final, g_free);
	/* The cover beside the songs. */
	if (imp.done && imp.dir) {
		g_autofree char *key = g_strconcat("cd:", imp.cd->discid, NULL);
		g_autofree char *art = lib_cover_file(key), *jpg = g_build_filename(imp.dir, "cover.jpg", NULL);
		if (g_file_test(art, G_FILE_TEST_EXISTS) && !g_file_test(jpg, G_FILE_TEST_EXISTS)) {
			g_autoptr(GFile) a = g_file_new_for_path(art), b = g_file_new_for_path(jpg);
			g_file_copy(a, b, G_FILE_COPY_NONE, NULL, NULL, NULL, NULL);
		}
	}
	g_clear_pointer(&imp.dir, g_free);
	g_clear_pointer(&imp.format, g_free);
	cd_free(imp.cd);
	imp.cd = NULL;
	imp.on = FALSE;
	ui_status(msg);
	cd_view_refresh();
	if (imp.done)
		lib_scan();
}

static gboolean import_progress(gpointer u)
{
	(void)u;
	if (!imp.pipe || !imp.cd)
		return G_SOURCE_CONTINUE;
	Track *t = imp.cd->tracks->pdata[imp.index];
	gint64 pos = 0;
	double frac = 0;
	if (gst_element_query_position(imp.pipe, GST_FORMAT_TIME, &pos) && t->length > 0)
		frac = CLAMP(pos / (double)GST_SECOND / t->length, 0, 1);
	double all = (imp.index + frac) / imp.cd->tracks->len;
	gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), all);
	g_autofree char *m = g_strdup_printf("Importing “%s” (%u of %u)… %d%%", t->title, imp.index + 1, imp.cd->tracks->len,
					     (int)(frac * 100));
	gtk_label_set_text(GTK_LABEL(progress_l), m);
	ui_status(m);
	return G_SOURCE_CONTINUE;
}

static gboolean on_import_bus(GstBus *b, GstMessage *m, gpointer u)
{
	(void)b; (void)u;
	if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS) {
		gst_element_set_state(imp.pipe, GST_STATE_NULL);
		gst_object_unref(imp.pipe);
		imp.pipe = NULL;
		if (rename(imp.tmp, imp.final) == 0) {
			tag_file(imp.final, imp.cd->tracks->pdata[imp.index], imp.cd);
			imp.done++;
		}
		g_clear_pointer(&imp.tmp, g_free);
		g_clear_pointer(&imp.final, g_free);
		imp.index++;
		import_next();
		return G_SOURCE_REMOVE;
	}
	if (GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
		g_autoptr(GError) e = NULL;
		gst_message_parse_error(m, &e, NULL);
		g_printerr("music: importing: %s\n", e ? e->message : "?");
		g_autofree char *msg = g_strdup_printf("Importing stopped: %s", e ? e->message : "the CD couldn't be read");
		import_end(msg);
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static void import_next(void)
{
	if (imp.stop || imp.index >= imp.cd->tracks->len) {
		g_autofree char *m = g_strdup_printf("Imported %u song%s from “%s”.", imp.done, imp.done == 1 ? "" : "s",
						     imp.cd->title ? imp.cd->title : "Audio CD");
		import_end(m);
		return;
	}
	Track *t = imp.cd->tracks->pdata[imp.index];
	g_autofree char *name = safe(t->title);
	g_autofree char *base = g_strdup_printf("%02d %s.%s", t->number - imp.cd->first + 1, name, imp.ext);
	imp.final = g_build_filename(imp.dir, base, NULL);
	imp.tmp = g_strconcat(imp.final, ".part", NULL);
	const char *ext;
	const char *chain = pipeline_for(imp.format, &ext);
	g_autofree char *desc = g_strdup_printf("cdparanoiasrc name=cd ! %s ! filesink name=out", chain);
	g_autoptr(GError) e = NULL;
	imp.pipe = gst_parse_launch(desc, &e);
	if (!imp.pipe) {
		g_autofree char *m = g_strdup_printf("Importing couldn't start: %s", e ? e->message : "?");
		import_end(m);
		return;
	}
	GstElement *src = gst_bin_get_by_name(GST_BIN(imp.pipe), "cd"), *out = gst_bin_get_by_name(GST_BIN(imp.pipe), "out");
	g_object_set(src, "device", device(), "track", t->number, NULL);
	g_object_set(out, "location", imp.tmp, NULL);
	gst_object_unref(src);
	gst_object_unref(out);
	GstBus *bus = gst_element_get_bus(imp.pipe);
	gst_bus_add_watch(bus, on_import_bus, NULL);
	gst_object_unref(bus);
	gst_element_set_state(imp.pipe, GST_STATE_PLAYING);
	import_progress(NULL);
}

void cd_import(void)
{
	if (!cd_now)
		return;
	if (imp.on) {
		imp.stop = TRUE;
		if (imp.pipe) {
			gst_element_set_state(imp.pipe, GST_STATE_NULL);
			gst_object_unref(imp.pipe);
			imp.pipe = NULL;
		}
		import_next();
		return;
	}
	g_autofree char *fmt = g_key_file_get_string(settings, "Import", "format", NULL);
	if (!fmt)
		fmt = g_strdup("opus");
	if (!player_have("cdparanoiasrc")) {
		ui_show_error("This CD can't be imported yet", "Importing needs GStreamer's CD plug-in (gst-plugins-cdparanoia).");
		return;
	}
	if (!player_have(encoder_of(fmt))) {
		g_autofree char *m = g_strdup_printf("GStreamer's %s isn't installed. Choose another format in Preferences.", encoder_of(fmt));
		ui_show_error("That format isn't available", m);
		return;
	}
	if (player_track && g_str_has_prefix(player_track->path, "cdda:"))
		player_stop();
	memset(&imp, 0, sizeof imp);
	imp.on = TRUE;
	imp.format = g_steal_pointer(&fmt);
	/* A copy, so the disc's own list can change meanwhile. */
	imp.cd = g_new0(AudioCD, 1);
	imp.cd->discid = g_strdup(cd_now->discid);
	imp.cd->title = g_strdup(cd_now->title);
	imp.cd->artist = g_strdup(cd_now->artist);
	imp.cd->year = cd_now->year;
	imp.cd->first = cd_now->first;
	imp.cd->ntracks = cd_now->ntracks;
	imp.cd->tracks = g_ptr_array_new_with_free_func((GDestroyNotify)track_unref);
	for (guint i = 0; i < cd_now->tracks->len; i++)
		g_ptr_array_add(imp.cd->tracks, track_ref(cd_now->tracks->pdata[i]));
	g_auto(GStrv) folders = lib_folders();
	g_autofree char *who = safe(cd_now->artist ? cd_now->artist : "Unknown Artist");
	g_autofree char *what = safe(cd_now->title ? cd_now->title : "Audio CD");
	imp.dir = g_build_filename(folders[0], who, what, NULL);
	g_mkdir_with_parents(imp.dir, 0755);
	const char *ext;
	pipeline_for(imp.format, &ext);
	imp.ext = (char *)ext;
	imp.timer = g_timeout_add(500, import_progress, NULL);
	cd_view_refresh();
	import_next();
}

/* ---- The view ---- */

static void on_import(GtkButton *b, gpointer u)
{
	(void)b; (void)u;
	cd_import();
}

void cd_view_refresh(void)
{
	if (!view)
		return;
	if (!cd_now) {
		gtk_label_set_text(GTK_LABEL(title_l), "No CD");
		gtk_label_set_text(GTK_LABEL(artist_l), "");
		songs_view_set(list, NULL);
		gtk_widget_set_sensitive(import_btn, FALSE);
		return;
	}
	gtk_label_set_text(GTK_LABEL(title_l), cd_now->title ? cd_now->title : "Audio CD");
	g_autofree char *who = cd_now->year ? g_strdup_printf("%s · %d", cd_now->artist ? cd_now->artist : "Unknown Artist", cd_now->year)
					    : g_strdup(cd_now->artist ? cd_now->artist : "Unknown Artist");
	gtk_label_set_text(GTK_LABEL(artist_l), who);
	songs_view_set(list, cd_now->tracks);
	g_autofree char *key = g_strconcat("cd:", cd_now->discid, NULL);
	g_autofree char *art = lib_cover_file(key);
	g_autoptr(GdkPixbuf) p = g_file_test(art, G_FILE_TEST_EXISTS) ? gdk_pixbuf_new_from_file_at_scale(art, 120, 120, FALSE, NULL) : NULL;
	if (p) {
		gtk_image_set_from_pixbuf(GTK_IMAGE(cover), p);
	} else {
		cairo_surface_t *s = ui_icon("disc", 110, 0.55, 0.57, 0.62);
		gtk_image_set_from_surface(GTK_IMAGE(cover), s);
		cairo_surface_destroy(s);
	}
	gtk_widget_set_sensitive(import_btn, TRUE);
	gtk_button_set_label(GTK_BUTTON(import_btn), imp.on ? "Stop Importing" : "Import CD");
	gtk_widget_set_visible(progress, imp.on);
	gtk_widget_set_visible(progress_l, imp.on);
	g_autofree char *fmt = g_key_file_get_string(settings, "Import", "format", NULL);
	g_autofree char *where = NULL;
	g_auto(GStrv) folders = lib_folders();
	where = g_strdup_printf("Imports into %s as %s.", folders[0],
				!g_strcmp0(fmt, "mp3") ? "MP3" : !g_strcmp0(fmt, "flac") ? "FLAC" : !g_strcmp0(fmt, "vorbis") ? "Ogg Vorbis" : "Opus");
	gtk_label_set_text(GTK_LABEL(note), where);
}

GtkWidget *cd_view_new(void)
{
	view = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
	gtk_container_set_border_width(GTK_CONTAINER(head), 16);
	cover = gtk_image_new();
	gtk_box_pack_start(GTK_BOX(head), cover, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	title_l = gtk_label_new("");
	artist_l = gtk_label_new("");
	note = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(title_l), 0);
	gtk_label_set_xalign(GTK_LABEL(artist_l), 0);
	gtk_label_set_xalign(GTK_LABEL(note), 0);
	PangoAttrList *big = pango_attr_list_new();
	pango_attr_list_insert(big, pango_attr_scale_new(1.5));
	pango_attr_list_insert(big, pango_attr_weight_new(PANGO_WEIGHT_SEMIBOLD));
	gtk_label_set_attributes(GTK_LABEL(title_l), big);
	pango_attr_list_unref(big);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	gtk_box_pack_start(GTK_BOX(words), title_l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), artist_l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), note, FALSE, FALSE, 0);
	import_btn = gtk_button_new_with_label("Import CD");
	gtk_widget_set_halign(import_btn, GTK_ALIGN_START);
	gtk_widget_set_margin_top(import_btn, 6);
	g_signal_connect(import_btn, "clicked", G_CALLBACK(on_import), NULL);
	gtk_box_pack_start(GTK_BOX(words), import_btn, FALSE, FALSE, 0);
	progress = gtk_progress_bar_new();
	progress_l = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(progress_l), 0);
	gtk_widget_set_no_show_all(progress, TRUE);
	gtk_widget_set_no_show_all(progress_l, TRUE);
	gtk_box_pack_start(GTK_BOX(words), progress, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), progress_l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(head), words, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(view), head, FALSE, FALSE, 0);
	list = songs_view_new(FALSE);
	GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sw), list);
	gtk_box_pack_start(GTK_BOX(view), sw, TRUE, TRUE, 0);
	return view;
}

void cd_init(void)
{
	(void)ntracks; (void)first_track; (void)lead;
	poll_drive(NULL);
	g_timeout_add_seconds(3, poll_drive, NULL);
}
