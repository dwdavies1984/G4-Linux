/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A player window, as QuickTime Player's: just the video, no frame. Move the pointer over
 * it and the title shows in a strip at the top (with the close, minimise and full screen
 * buttons; drag the strip to move the window), and the controls float at the bottom:
 * volume, back 15 seconds, play or pause, ahead 15, full screen, and the time with a
 * scrubber. They fade after a few seconds' stillness while it plays (and in full screen
 * the pointer goes too). Sound alone (a voice memo) shows its name, the controls always.
 *
 * Keys: Space plays or pauses; Left and Right go 5 seconds back or ahead (15 with Shift);
 * Up and Down, the volume; M mutes; F, full screen (Escape leaves it); Home, the start;
 * Page Down and Page Up (or > and <), the next and last in a playlist, else the chapter;
 * Ctrl+W closes, Ctrl+O opens another, Ctrl+L opens a location, Ctrl+Shift+L the library.
 *
 * Where you stopped is kept (store.c) when you pause, close or leave, and once a minute
 * while it plays; opened again, it starts there. Nothing else runs while it's paused.
 */
#include "videos.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	GtkWidget *win, *overlay, *video, *top, *title, *bar, *play, *scrub, *t_now, *t_left, *vol, *full, *audio, *audio_name;
	GtkWidget *prev, *next, *choose;
	gboolean local;        /* a file of its own (not a stream, disc, folder or playlist) */
	gboolean bypassing;    /* the compositor asked to stand aside */
	GtkWidget *lights[3];
	Engine *e;
	char *path, *name;
	guint hide_id, tick_id, save_id;
	gboolean shown, fullscreen, dragging, audio_only, sized, setting, closing;
	GdkCursor *blank;
} Player;

static int open_count;

static void menu_gone(GtkMenuShell *m, gpointer u);

int players_open(void)
{
	return open_count;
}

/* ---- The controls ---- */

static void set_icon(GtkWidget *b, const char *name, int px)
{
	GtkWidget *img = gtk_image_new_from_icon_name(name, GTK_ICON_SIZE_BUTTON);
	gtk_image_set_pixel_size(GTK_IMAGE(img), px);
	gtk_button_set_image(GTK_BUTTON(b), img);
}

static void refresh(Player *p)
{
	if (!p->e)
		return;
	double pos = engine_position(p->e), dur = engine_duration(p->e);
	p->setting = TRUE;
	if (!p->dragging) {
		gtk_range_set_range(GTK_RANGE(p->scrub), 0, MAX(dur, 0.1));
		gtk_range_set_value(GTK_RANGE(p->scrub), pos);
	}
	gtk_range_set_value(GTK_RANGE(p->vol), engine_muted(p->e) ? 0 : engine_volume(p->e));
	p->setting = FALSE;
	gboolean longf = dur >= 3600;
	g_autofree char *a = time_words(pos, longf), *b = time_words(MAX(0, dur - pos), longf);
	g_autofree char *left = g_strdup_printf("-%s", b);
	gtk_label_set_text(GTK_LABEL(p->t_now), a);
	gtk_label_set_text(GTK_LABEL(p->t_left), dur > 0 ? left : "");
	gboolean playing = !engine_paused(p->e) && !engine_ended(p->e);
	set_icon(p->play, playing ? "media-playback-pause-symbolic" : "media-playback-start-symbolic", 26);
	gtk_widget_set_tooltip_text(p->play, playing ? "Pause (Space)" : "Play (Space)");
	set_icon(p->full, p->fullscreen ? "view-restore-symbolic" : "view-fullscreen-symbolic", 15);
}

static gboolean tick(gpointer u)
{
	Player *p = u;
	refresh(p);
	return G_SOURCE_CONTINUE;
}

/* The clock that moves the scrubber: only while the controls show and it plays. */
static void update_tick(Player *p)
{
	gboolean want = p->shown && p->e && !engine_paused(p->e) && !engine_ended(p->e);
	if (want && !p->tick_id)
		p->tick_id = g_timeout_add(250, tick, p);
	else if (!want && p->tick_id) {
		g_source_remove(p->tick_id);
		p->tick_id = 0;
	}
}

/* Where you stopped: for a file (a stream, disc or playlist starts at its start). */
static void save_place(Player *p)
{
	if (p->e && p->local && engine_duration(p->e) > 0 && engine_playlist_count(p->e) <= 1)
		store_set_position(p->path, engine_position(p->e), engine_duration(p->e));
}

static gboolean save_now(gpointer u)
{
	save_place(u);
	return G_SOURCE_CONTINUE;
}

static void show_controls(Player *p, gboolean on)
{
	if (p->shown == on)
		return;
	p->shown = on;
	gtk_widget_set_visible(p->top, on);
	gtk_widget_set_visible(p->bar, on);
	GdkWindow *w = gtk_widget_get_window(p->win);
	if (w)
		gdk_window_set_cursor(w, on || !p->fullscreen ? NULL : p->blank);
	if (on)
		refresh(p);
	update_tick(p);
}

static gboolean hide_later(gpointer u)
{
	Player *p = u;
	p->hide_id = 0;
	if (p->e && !engine_paused(p->e) && !engine_ended(p->e) && !p->audio_only && !p->dragging)
		show_controls(p, FALSE);
	return G_SOURCE_REMOVE;
}

/* Stirred: the controls, and in a few seconds (if it's playing) away again. */
static void player_menus(Player *p);

static void stir(Player *p)
{
	player_menus(p);
	show_controls(p, TRUE);
	if (p->hide_id)
		g_source_remove(p->hide_id);
	p->hide_id = g_timeout_add(2500, hide_later, p);
}

/* While a video plays, the compositor is asked to stand aside (_NET_WM_BYPASS_COMPOSITOR=1).
 * g4-compositor then hands this window to X while it's the focused one and nothing is
 * over it: full screen, the whole screen; in a window, a hole is cut in its overlay where
 * the window is. Each frame then goes straight to the screen instead of waiting for the
 * compositor's pass: on a 12-inch's DVD in a window, from 249 late frames in 30 seconds to
 * 0 to 18 in 20 (about 1%), and from 69% of the processor in all to 55%.
 * Paused, stopped, or sound alone, it's asked back, so the controls' fades and any sheet
 * are composited as usual. (The controls are child windows of this one, not windows of
 * their own, so showing them over the picture doesn't end it; a menu or a tooltip, which
 * are, does, until it closes.) */
static void update_bypass(Player *p)
{
	GdkWindow *w = gtk_widget_get_window(p->win);
	gboolean want = w && p->e && !p->audio_only && !engine_paused(p->e) && !engine_ended(p->e) &&
			!g_getenv("G4_VIDEOS_NO_BYPASS");   /* (for measuring without it) */
	if (!w || want == p->bypassing)
		return;
	p->bypassing = want;
	GdkAtom prop = gdk_atom_intern_static_string("_NET_WM_BYPASS_COMPOSITOR");
	if (want) {
		gulong v = 1;
		gdk_property_change(w, prop, gdk_atom_intern_static_string("CARDINAL"), 32, GDK_PROP_MODE_REPLACE, (const guchar *)&v, 1);
	} else
		gdk_property_delete(w, prop);
}

static void on_state(gpointer u)
{
	Player *p = u;
	if (p->closing)
		return;
	if (g_getenv("G4_VIDEOS_TEST") && p->e) {
		g_autofree char *chosen = engine_chosen_words(p->e);
		g_printerr("g4-videos: %s: %s at %.1f of %.1f, volume %.0f%s; %s\n", p->name,
			   engine_ended(p->e) ? "ended" : engine_paused(p->e) ? "paused" : "playing", engine_position(p->e),
			   engine_duration(p->e), engine_volume(p->e), engine_muted(p->e) ? " (muted)" : "", chosen);
	}
	/* A stream's, a disc's or a playlist's title is what's playing now (a station's song,
	 * the playlist's file); a file's own is its name. */
	const char *now = p->e ? engine_title(p->e) : NULL;
	int count = p->e ? engine_playlist_count(p->e) : 0;
	if (now && *now && (!p->local || count > 1)) {
		g_autofree char *t = count > 1 ? g_strdup_printf("%s", now) : g_strdup(now);
		gtk_label_set_text(GTK_LABEL(p->title), t);
		gtk_label_set_text(GTK_LABEL(p->audio_name), t);
		gtk_window_set_title(GTK_WINDOW(p->win), t);
	}
	gboolean steps = count > 1 || (p->e && !p->local && engine_duration(p->e) > 0);
	gtk_widget_set_visible(p->prev, steps);
	gtk_widget_set_visible(p->next, steps);
	gboolean playing = p->e && !engine_paused(p->e) && !engine_ended(p->e);
	if (!playing) {
		show_controls(p, TRUE);
		save_place(p);
		if (p->save_id) {
			g_source_remove(p->save_id);
			p->save_id = 0;
		}
	} else if (!p->save_id)
		p->save_id = g_timeout_add_seconds(60, save_now, p);
	if (p->shown)
		refresh(p);
	update_tick(p);
	update_bypass(p);
}

/* ---- Size ---- */

static gboolean close_later(gpointer u);
static void full_screen(Player *p, gboolean on);

static void on_ready(gpointer u, int w, int h, gboolean audio_only)
{
	Player *p = u;
	p->audio_only = audio_only;
	if (g_getenv("G4_VIDEOS_TEST"))
		g_printerr("g4-videos: %s: open, %dx%d%s, from %.1f, drawn by %s\n", p->name, w, h, audio_only ? " (sound only)" : "",
			   engine_position(p->e), engine_renderer(p->e));
	gtk_widget_set_visible(p->audio, audio_only);
	if (audio_only)
		show_controls(p, TRUE);
	if (p->sized || p->fullscreen || (!audio_only && (w <= 0 || h <= 0)))
		return;   /* (sized once, when its size is known) */
	p->sized = TRUE;
	/* Its own size, or smaller to fit four-fifths of the screen. */
	GdkRectangle wa;
	GdkDisplay *d = gdk_display_get_default();
	GdkMonitor *m = gdk_display_get_monitor_at_window(d, gtk_widget_get_window(p->win));
	gdk_monitor_get_workarea(m ? m : gdk_display_get_monitor(d, 0), &wa);
	int W = 480, H = 270;
	if (!audio_only && w > 0 && h > 0) {
		double k = MIN(1.0, MIN(wa.width * 0.8 / w, wa.height * 0.8 / h));
		W = MAX(320, (int)(w * k));
		H = MAX(180, (int)(h * k));
	}
	gtk_window_resize(GTK_WINDOW(p->win), W, H);
	gtk_window_move(GTK_WINDOW(p->win), wa.x + (wa.width - W) / 2, wa.y + (wa.height - H) / 2);
	if (timing_from) {
		g_printerr("g4-videos: playing, %d ms after starting (%s)\n", (int)((g_get_monotonic_time() - timing_from) / 1000),
			   engine_renderer(p->e));
		timing_from = 0;
	}
	/* (for measuring: full screen from the start; close by itself after so many seconds) */
	if (g_getenv("G4_VIDEOS_FULLSCREEN") && !p->fullscreen)
		full_screen(p, TRUE);
	const char *secs = g_getenv("G4_VIDEOS_SECONDS");
	if (secs && atoi(secs) > 0)
		g_timeout_add_seconds((guint)atoi(secs), close_later, p);
}

static void rebuild_engine(Player *p, double at);

static gboolean rebuild_later(gpointer u)
{
	Player *p = u;
	rebuild_engine(p, 0);
	return G_SOURCE_REMOVE;
}

static gboolean close_later(gpointer u)
{
	Player *p = u;
	gtk_window_close(GTK_WINDOW(p->win));
	return G_SOURCE_REMOVE;
}

static void on_failed(gpointer u, const char *why)
{
	Player *p = u;
	if (!g_strcmp0(why, "gl")) {
		/* OpenGL wouldn't do (too old, say): mpv's software renderer instead (later: not
		 * from inside the GL area's own realizing). */
		if (g_getenv("G4_VIDEOS_TIMING"))
			g_printerr("g4-videos: OpenGL can't be used here: the software renderer instead\n");
		g_setenv("G4_VIDEOS_RENDER", "sw", TRUE);
		g_idle_add(rebuild_later, p);
		return;
	}
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(p->win), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE,
					      "“%s” can’t be played.", p->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", why ? why : "");
	gtk_dialog_run(GTK_DIALOG(d));
	gtk_widget_destroy(d);
	gtk_widget_destroy(p->win);
}

static const EngineCalls calls = {on_ready, on_state, on_failed};

static void rebuild_engine(Player *p, double at)
{
	if (p->e) {
		gtk_container_remove(GTK_CONTAINER(p->overlay), engine_widget(p->e));
		engine_free(p->e);
	}
	p->e = engine_new(p->path, at, &calls, p);
	if (!p->e)
		return;
	gtk_container_add(GTK_CONTAINER(p->overlay), engine_widget(p->e));
	gtk_widget_show(engine_widget(p->e));
}

/* ---- Doing things ---- */

static void full_screen(Player *p, gboolean on)
{
	if (on)
		gtk_window_fullscreen(GTK_WINDOW(p->win));
	else
		gtk_window_unfullscreen(GTK_WINDOW(p->win));
}

static void on_play(GtkButton *b, Player *p)
{
	(void)b;
	engine_toggle(p->e);
}

static void on_back(GtkButton *b, Player *p)
{
	(void)b;
	engine_seek(p->e, -15, TRUE);
	stir(p);
}

static void on_ahead(GtkButton *b, Player *p)
{
	(void)b;
	engine_seek(p->e, 15, TRUE);
	stir(p);
}

static void on_full(GtkButton *b, Player *p)
{
	(void)b;
	full_screen(p, !p->fullscreen);
}

static gboolean on_scrub(GtkRange *r, GtkScrollType s, double v, Player *p)
{
	(void)r; (void)s;
	if (p->setting)
		return FALSE;
	engine_seek(p->e, CLAMP(v, 0, engine_duration(p->e)), FALSE);
	g_autofree char *a = time_words(v, engine_duration(p->e) >= 3600);
	gtk_label_set_text(GTK_LABEL(p->t_now), a);
	return FALSE;
}

static gboolean on_scrub_press(GtkWidget *w, GdkEvent *e, Player *p)
{
	(void)w; (void)e;
	p->dragging = TRUE;
	return FALSE;
}

static gboolean on_scrub_release(GtkWidget *w, GdkEvent *e, Player *p)
{
	(void)w; (void)e;
	p->dragging = FALSE;
	stir(p);
	return FALSE;
}

static void on_volume(GtkRange *r, Player *p)
{
	if (p->setting)
		return;
	double v = gtk_range_get_value(r);
	engine_set_mute(p->e, FALSE);
	engine_set_volume(p->e, v);
	vset.volume = v;
}

/* The next or the last: in a playlist, the file; else (a DVD, a CD, a film with
 * chapters) the chapter. */
static void step(Player *p, int d)
{
	if (!p->e)
		return;
	if (engine_playlist_count(p->e) > 1)
		engine_playlist_step(p->e, d);
	else
		engine_step_chapter(p->e, d);
	stir(p);
}

static void on_prev(GtkButton *b, Player *p)
{
	(void)b;
	step(p, -1);
}

static void on_next(GtkButton *b, Player *p)
{
	(void)b;
	step(p, 1);
}

/* ---- Choosing: sound, subtitles, chapters, titles, the playlist ---- */

static void pick(GtkCheckMenuItem *it, Player *p)
{
	if (!gtk_check_menu_item_get_active(it) || !p->e)
		return;
	const char *what = g_object_get_data(G_OBJECT(it), "what");
	gint64 id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(it), "id"));
	if (!strcmp(what, "audio") || !strcmp(what, "sub"))
		engine_set_track(p->e, what, id);
	else if (!strcmp(what, "chapter"))
		engine_set_chapter(p->e, (int)id);
	else if (!strcmp(what, "title"))
		engine_set_title(p->e, (int)id);
	else if (!strcmp(what, "playlist"))
		engine_playlist_go(p->e, (int)id);
}

static void add_subtitle(GtkMenuItem *m, Player *p)
{
	(void)m;
	GtkFileChooserNative *fc = gtk_file_chooser_native_new("Add Subtitles", GTK_WINDOW(p->win), GTK_FILE_CHOOSER_ACTION_OPEN,
							       "Add", "Cancel");
	GtkFileFilter *f = gtk_file_filter_new();
	gtk_file_filter_set_name(f, "Subtitles");
	static const char *const pats[] = {"*.srt", "*.SRT", "*.ass", "*.ssa", "*.vtt", "*.sub", "*.idx", NULL};
	for (int i = 0; pats[i]; i++)
		gtk_file_filter_add_pattern(f, pats[i]);
	gtk_file_chooser_add_filter(GTK_FILE_CHOOSER(fc), f);
	if (p->local) {
		g_autofree char *dir = g_path_get_dirname(p->path);
		gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), dir);
	}
	if (gtk_native_dialog_run(GTK_NATIVE_DIALOG(fc)) == GTK_RESPONSE_ACCEPT && p->e) {
		g_autofree char *file = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(fc));
		if (file)
			engine_add_subtitle(p->e, file);
	}
	g_object_unref(fc);
}

/* A section of radio items (and its heading, greyed): none if there's nothing to choose. */
static gboolean section(GtkWidget *menu, const char *heading, GPtrArray *choices, const char *what, Player *p, gboolean with_off)
{
	if (!choices->len || (choices->len < 2 && !with_off && strcmp(what, "audio")))
		return FALSE;
	if (gtk_container_get_children(GTK_CONTAINER(menu)))
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
	GtkWidget *h = gtk_menu_item_new_with_label(heading);
	gtk_widget_set_sensitive(h, FALSE);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), h);
	GSList *group = NULL;
	gboolean any = FALSE;
	if (with_off) {
		GtkWidget *off = gtk_radio_menu_item_new_with_label(group, "Off");
		group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(off));
		g_object_set_data(G_OBJECT(off), "what", (gpointer)what);
		g_object_set_data(G_OBJECT(off), "id", GINT_TO_POINTER(0));
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), off);
		for (guint i = 0; i < choices->len; i++)
			any |= ((Choice *)choices->pdata[i])->selected;
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(off), !any);
		g_signal_connect(off, "toggled", G_CALLBACK(pick), p);
	}
	for (guint i = 0; i < choices->len && i < 60; i++) {
		Choice *c = choices->pdata[i];
		GtkWidget *it = gtk_radio_menu_item_new_with_label(group, c->label);
		group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(it));
		g_object_set_data(G_OBJECT(it), "what", (gpointer)what);
		g_object_set_data(G_OBJECT(it), "id", GINT_TO_POINTER((int)c->id));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(it), c->selected);
		g_signal_connect(it, "toggled", G_CALLBACK(pick), p);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
	}
	return TRUE;
}

/* Everything there is to choose, now: QuickTime's speech-bubble menu. */
static void fill_choices(GtkWidget *menu, Player *p)
{
	if (!p->e)
		return;
	g_autoptr(GPtrArray) audio = engine_tracks(p->e, "audio");
	g_autoptr(GPtrArray) subs = engine_tracks(p->e, "sub");
	g_autoptr(GPtrArray) chapters = engine_chapters(p->e);
	g_autoptr(GPtrArray) titles = engine_titles(p->e);
	g_autoptr(GPtrArray) list = engine_playlist(p->e);
	gboolean cd = g_str_has_prefix(p->path, "cdda://");
	if (audio->len > 1)
		section(menu, "Sound", audio, "audio", p, FALSE);
	if (!p->audio_only) {
		section(menu, "Subtitles", subs, "sub", p, TRUE);
		GtkWidget *add = gtk_menu_item_new_with_label("Add Subtitle File…");
		g_signal_connect(add, "activate", G_CALLBACK(add_subtitle), p);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), add);
	}
	if (titles->len > 1)
		section(menu, "Titles", titles, "title", p, FALSE);
	if (chapters->len > 1)
		section(menu, cd ? "Tracks" : "Chapters", chapters, "chapter", p, FALSE);
	if (list->len > 1)
		section(menu, "Playlist", list, "playlist", p, FALSE);
}

static void on_choose(GtkButton *b, Player *p)
{
	GtkWidget *m = gtk_menu_new();
	fill_choices(m, p);
	if (!gtk_container_get_children(GTK_CONTAINER(m))) {
		GtkWidget *none = gtk_menu_item_new_with_label("Nothing to choose");
		gtk_widget_set_sensitive(none, FALSE);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), none);
	}
	gtk_widget_show_all(m);
	g_signal_connect(m, "deactivate", G_CALLBACK(menu_gone), NULL);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_NORTH, GDK_GRAVITY_SOUTH, NULL);
	stir(p);
}

/* ---- The window ---- */

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, Player *p)
{
	(void)w;
	stir(p);
	/* (the edges: the size can be dragged, as with a frame) */
	if (!p->fullscreen) {
		int W = gtk_widget_get_allocated_width(p->win), H = gtk_widget_get_allocated_height(p->win);
		gboolean edge = e->x < 6 || e->y < 3 || e->x > W - 7 || e->y > H - 7;
		static GdkCursor *resize;
		if (!resize)
			resize = gdk_cursor_new_from_name(gdk_display_get_default(), "nwse-resize");
		gdk_window_set_cursor(gtk_widget_get_window(p->win), edge && e->x > W - 16 && e->y > H - 16 ? resize : NULL);
	}
	return FALSE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, Player *p)
{
	(void)w;
	if (e->detail != GDK_NOTIFY_INFERIOR && p->e && !engine_paused(p->e) && !p->audio_only) {
		if (p->hide_id)
			g_source_remove(p->hide_id);
		p->hide_id = g_timeout_add(600, hide_later, p);
	}
	return FALSE;
}

static GtkWidget *player_menu(Player *p);
static void step(Player *p, int d);

static gboolean on_press(GtkWidget *w, GdkEventButton *e, Player *p)
{
	(void)w;
	if (e->button == 3) {
		GtkWidget *m = player_menu(p);
		gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
		return TRUE;
	}
	if (e->button != 1)
		return FALSE;
	if (e->type == GDK_2BUTTON_PRESS) {
		full_screen(p, !p->fullscreen);
		return TRUE;
	}
	int W = gtk_widget_get_allocated_width(p->win), H = gtk_widget_get_allocated_height(p->win);
	if (!p->fullscreen && e->x > W - 16 && e->y > H - 16) {
		gtk_window_begin_resize_drag(GTK_WINDOW(p->win), GDK_WINDOW_EDGE_SOUTH_EAST, 1, (int)e->x_root, (int)e->y_root, e->time);
		return TRUE;
	}
	/* Anywhere else on the picture: moves the window, as the title strip does. */
	if (!p->fullscreen)
		gtk_window_begin_move_drag(GTK_WINDOW(p->win), 1, (int)e->x_root, (int)e->y_root, e->time);
	return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, Player *p)
{
	(void)w;
	guint k = e->keyval;
	gboolean ctrl = (e->state & GDK_CONTROL_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
	if (g_getenv("G4_VIDEOS_TEST"))
		g_printerr("g4-videos: key %s%s%s\n", ctrl ? "Ctrl+" : "", shift ? "Shift+" : "", gdk_keyval_name(k));
	if (!p->e)
		return FALSE;
	if (ctrl && (k == GDK_KEY_w || k == GDK_KEY_q)) {
		gtk_window_close(GTK_WINDOW(p->win));
		return TRUE;
	}
	if (ctrl && k == GDK_KEY_o) {
		open_file_dialog(GTK_WINDOW(p->win));
		return TRUE;
	}
	if (ctrl && (k == GDK_KEY_l || k == GDK_KEY_L)) {
		/* (QuickTime's: Open Location; with Shift, the library) */
		if (shift)
			library_show();
		else
			open_location_dialog(GTK_WINDOW(p->win));
		return TRUE;
	}
	if (ctrl)
		return FALSE;
	switch (k) {
	case GDK_KEY_space:
	case GDK_KEY_k:
		engine_toggle(p->e);
		break;
	case GDK_KEY_Left:
	case GDK_KEY_Right:
		engine_seek(p->e, (k == GDK_KEY_Left ? -1 : 1) * (shift ? 15 : 5), TRUE);
		break;
	case GDK_KEY_Up:
	case GDK_KEY_Down: {
		double v = CLAMP(engine_volume(p->e) + (k == GDK_KEY_Up ? 5 : -5), 0, 100);
		engine_set_mute(p->e, FALSE);
		engine_set_volume(p->e, v);
		vset.volume = v;
		break;
	}
	case GDK_KEY_m:
		engine_set_mute(p->e, !engine_muted(p->e));
		break;
	case GDK_KEY_f:
		full_screen(p, !p->fullscreen);
		break;
	case GDK_KEY_Escape:
		if (!p->fullscreen)
			return FALSE;
		full_screen(p, FALSE);
		break;
	/* The next or the last (Control with the arrows is the window manager's, for spaces). */
	case GDK_KEY_Page_Down:
	case GDK_KEY_Page_Up:
	case GDK_KEY_greater:
	case GDK_KEY_less:
		step(p, k == GDK_KEY_Page_Down || k == GDK_KEY_greater ? 1 : -1);
		break;
	case GDK_KEY_Home:
		engine_seek(p->e, 0, FALSE);
		break;
	default:
		return FALSE;
	}
	stir(p);
	return TRUE;
}

static gboolean on_window_state(GtkWidget *w, GdkEventWindowState *e, Player *p)
{
	(void)w;
	p->fullscreen = (e->new_window_state & GDK_WINDOW_STATE_FULLSCREEN) != 0;
	player_menus(p);
	update_bypass(p);
	gtk_widget_set_margin_bottom(p->bar, p->fullscreen ? 48 : 20);
	if (p->shown)
		refresh(p);
	return FALSE;
}

static gboolean on_delete(GtkWidget *w, GdkEvent *e, Player *p)
{
	(void)w; (void)e;
	p->closing = TRUE;
	save_place(p);
	vset_save();
	return FALSE;
}

static void on_destroy(GtkWidget *w, Player *p)
{
	(void)w;
	p->closing = TRUE;
	if (p->hide_id)
		g_source_remove(p->hide_id);
	if (p->tick_id)
		g_source_remove(p->tick_id);
	if (p->save_id)
		g_source_remove(p->save_id);
	if (p->e) {
		char *s = g_getenv("G4_VIDEOS_TIMING") ? engine_stats(p->e) : NULL;
		if (s)
			g_printerr("g4-videos: %s: %s\n", p->name, s);
		g_free(s);
		engine_free(p->e);
		p->e = NULL;
	}
	g_clear_object(&p->blank);
	g_free(p->path);
	g_free(p->name);
	g_free(p);
	open_count--;
	library_refresh();
}

/* The traffic lights: close, minimise, full screen. */
static gboolean draw_light(GtkWidget *w, cairo_t *cr, gpointer u)
{
	static const double col[3][3] = {{1, .37, .34}, {1, .74, .18}, {.16, .78, .25}};
	int i = GPOINTER_TO_INT(u);
	cairo_arc(cr, 6.5, 6.5, 6, 0, 2 * G_PI);
	cairo_set_source_rgb(cr, col[i][0], col[i][1], col[i][2]);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .25);
	cairo_set_line_width(cr, .8);
	cairo_stroke(cr);
	if (gtk_widget_get_state_flags(gtk_widget_get_parent(w)) & GTK_STATE_FLAG_PRELIGHT) {
		cairo_set_source_rgba(cr, 0, 0, 0, .55);
		cairo_set_line_width(cr, 1.3);
		if (i == 0) {
			cairo_move_to(cr, 4, 4);
			cairo_line_to(cr, 9, 9);
			cairo_move_to(cr, 9, 4);
			cairo_line_to(cr, 4, 9);
		} else if (i == 1) {
			cairo_move_to(cr, 3.5, 6.5);
			cairo_line_to(cr, 9.5, 6.5);
		} else {
			cairo_move_to(cr, 4, 9);
			cairo_line_to(cr, 4, 5.5);
			cairo_line_to(cr, 7.5, 9);
			cairo_close_path(cr);
			cairo_move_to(cr, 9, 4);
			cairo_line_to(cr, 9, 7.5);
			cairo_line_to(cr, 5.5, 4);
			cairo_close_path(cr);
			cairo_fill(cr);
		}
		cairo_stroke(cr);
	}
	return TRUE;
}

static void on_light(GtkButton *b, Player *p)
{
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "light"));
	if (i == 0)
		gtk_window_close(GTK_WINDOW(p->win));
	else if (i == 1)
		gtk_window_iconify(GTK_WINDOW(p->win));
	else
		full_screen(p, !p->fullscreen);
}

static gboolean on_light_cross(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)e; (void)u;
	GtkWidget *row = gtk_widget_get_parent(w);
	GList *kids = gtk_container_get_children(GTK_CONTAINER(row));
	for (GList *k = kids; k; k = k->next)
		gtk_widget_queue_draw(k->data);
	g_list_free(kids);
	return FALSE;
}

static gboolean on_strip_press(GtkWidget *w, GdkEventButton *e, Player *p)
{
	(void)w;
	if (e->button == 1 && e->type == GDK_2BUTTON_PRESS) {
		full_screen(p, !p->fullscreen);
		return TRUE;
	}
	if (e->button == 1 && !p->fullscreen) {
		gtk_window_begin_move_drag(GTK_WINDOW(p->win), 1, (int)e->x_root, (int)e->y_root, e->time);
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *tool(const char *icon, int px, const char *tip)
{
	GtkWidget *b = gtk_button_new();
	set_icon(b, icon, px);
	gtk_widget_set_tooltip_text(b, tip);
	gtk_widget_set_can_focus(b, FALSE);
	gtk_button_set_relief(GTK_BUTTON(b), GTK_RELIEF_NONE);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	return b;
}

static void on_drop(GtkWidget *w, GdkDragContext *c, int x, int y, GtkSelectionData *d, guint info, guint t, Player *p)
{
	(void)w; (void)x; (void)y; (void)info; (void)p;
	g_auto(GStrv) uris = gtk_selection_data_get_uris(d);
	for (int i = 0; uris && uris[i]; i++) {
		g_autofree char *f = g_filename_from_uri(uris[i], NULL, NULL);
		if (f)
			player_open(f);
	}
	gtk_drag_finish(c, uris != NULL, FALSE, t);
}

/* ---- The menu (right-click) ---- */

static void m_open(GtkMenuItem *m, Player *p)
{
	(void)m;
	open_file_dialog(GTK_WINDOW(p->win));
}

static void m_library(GtkMenuItem *m, Player *p)
{
	(void)m; (void)p;
	library_show();
}

static void m_record(GtkMenuItem *m, Player *p)
{
	(void)m; (void)p;
	new_screen_recording();
}

static void m_location(GtkMenuItem *m, Player *p)
{
	(void)m;
	open_location_dialog(GTK_WINDOW(p->win));
}

static void m_folder(GtkMenuItem *m, Player *p)
{
	(void)m;
	open_folder_dialog(GTK_WINDOW(p->win));
}

static void m_info(GtkMenuItem *m, Player *p)
{
	(void)m;
	g_autofree char *s = engine_stats(p->e);
	GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(p->win), GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
					      "%s", p->name);
	gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(d), "%s", s);
	g_signal_connect(d, "response", G_CALLBACK(gtk_widget_destroy), NULL);
	gtk_widget_show(d);
}

static gboolean destroy_later(gpointer w)
{
	gtk_widget_destroy(w);
	return G_SOURCE_REMOVE;
}

static void menu_gone(GtkMenuShell *m, gpointer u)
{
	(void)u;
	g_idle_add(destroy_later, m);
}

static GtkWidget *player_menu(Player *p)
{
	GtkWidget *m = gtk_menu_new();
	struct {
		const char *label;
		GCallback cb;
	} items[] = {{"Open File…", G_CALLBACK(m_open)}, {"Open Location…", G_CALLBACK(m_location)},
		     {"Open Folder…", G_CALLBACK(m_folder)}, {"Show Library", G_CALLBACK(m_library)},
		     {"New Screen Recording", G_CALLBACK(m_record)}, {NULL, NULL}, {"Movie Inspector", G_CALLBACK(m_info)}};
	for (guint i = 0; i < G_N_ELEMENTS(items); i++) {
		GtkWidget *it = items[i].label ? gtk_menu_item_new_with_label(items[i].label) : gtk_separator_menu_item_new();
		if (items[i].cb)
			g_signal_connect(it, "activate", items[i].cb, p);
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	/* (and what there is to choose, as the bubble on the controls has) */
	GtkWidget *more = gtk_menu_new();
	fill_choices(more, p);
	if (gtk_container_get_children(GTK_CONTAINER(more))) {
		gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
		GList *kids = gtk_container_get_children(GTK_CONTAINER(more));
		for (GList *k = kids; k; k = k->next) {
			g_object_ref(k->data);
			gtk_container_remove(GTK_CONTAINER(more), k->data);
			gtk_menu_shell_append(GTK_MENU_SHELL(m), k->data);
			g_object_unref(k->data);
		}
		g_list_free(kids);
	}
	gtk_widget_destroy(more);
	gtk_widget_show_all(m);
	/* (let go once it's closed: later, or the chosen item would go before it acts) */
	g_signal_connect(m, "deactivate", G_CALLBACK(menu_gone), NULL);
	return m;
}

static const char CSS[] =
	".videos-player { background: #000000; }"
	".videos-player .strip { background: alpha(#1e1e1e, 0.62); padding: 0 8px; min-height: 26px; }"
	".videos-player .strip label { color: #e6e6e6; font-size: 13px; }"
	".videos-player .strip button { padding: 0; margin: 0 3px; min-width: 13px; min-height: 13px; border: none; background: none; box-shadow: none; }"
	".videos-player .controls { background: alpha(#3a3632, 0.72); border-radius: 10px; padding: 6px 14px 8px;"
	"  border: 1px solid alpha(#ffffff, 0.08); }"
	".videos-player .controls button { color: #f2f2f2; padding: 2px 6px; min-height: 22px; background: none; border: none; box-shadow: none; }"
	".videos-player .controls button:hover { color: #ffffff; background: alpha(#ffffff, 0.10); }"
	".videos-player .controls image { color: #f2f2f2; }"
	".videos-player .controls label { color: #e8e8e8; font-size: 12px; font-feature-settings: 'tnum'; }"
	".videos-player .controls scale trough { min-height: 3px; background: alpha(#ffffff, 0.30); border: none; border-radius: 2px; }"
	".videos-player .controls scale highlight { background: alpha(#ffffff, 0.85); border: none; border-radius: 2px; }"
	".videos-player .controls scale.volume highlight { background: #3b8af5; }"
	".videos-player .controls scale slider { min-width: 11px; min-height: 11px; margin: -5px; background: #f2f2f2; border: none;"
	"  border-radius: 6px; box-shadow: 0 1px 2px alpha(#000000, 0.4); }"
	".videos-player .controls scale.scrub slider { min-width: 3px; min-height: 13px; border-radius: 1px; margin: -6px -1px; }"
	".videos-player .audio label { color: #e8e8e8; }"
	".videos-player .audio image { color: alpha(#ffffff, 0.45); }"
	".videos-player .audio .name { font-size: 16px; font-weight: 600; }";

/* The G4 theme's colour names (g4_text, g4_accent...), for when another GTK theme is in use: the theme's own
 * colors-light.css at the lowest priority, so when G4 is the theme its colours (Light or Dark) always win,
 * and under any other theme no window of ours goes black for want of a name. */
static void g4_colour_fallback(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	for (const char *const *d = g_get_system_data_dirs(); *d; d++) {
		char *f = g_build_filename(*d, "themes", "G4", "gtk-3.0", "colors-light.css", NULL);
		gboolean have = g_file_test(f, G_FILE_TEST_EXISTS);
		if (have) {
			GtkCssProvider *p = gtk_css_provider_new();
			if (gtk_css_provider_load_from_path(p, f, NULL))
				gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p),
									  GTK_STYLE_PROVIDER_PRIORITY_FALLBACK);
			g_object_unref(p);
		}
		g_free(f);
		if (have)
			return;
	}
}

/* ---- The menu bar's menus' actions for this video's window (win.*: library.c has the menus), as its keys ---- */

#define P_ACTION(name, ...) \
	static void p_##name(GSimpleAction *a, GVariant *v, gpointer data) { (void)a; (void)v; Player *p = data; if (!p->e) return; __VA_ARGS__; stir(p); }
P_ACTION(play_pause, engine_toggle(p->e))
P_ACTION(beginning, engine_seek(p->e, 0, FALSE))
P_ACTION(back, engine_seek(p->e, -5, TRUE))
P_ACTION(ahead, engine_seek(p->e, 5, TRUE))
P_ACTION(previous, step(p, -1))
P_ACTION(next, step(p, 1))
P_ACTION(mute, engine_set_mute(p->e, !engine_muted(p->e)))
P_ACTION(fullscreen, full_screen(p, !p->fullscreen))
P_ACTION(volume_up, engine_set_mute(p->e, FALSE); vset.volume = CLAMP(engine_volume(p->e) + 5, 0, 100); engine_set_volume(p->e, vset.volume))
P_ACTION(volume_down, engine_set_mute(p->e, FALSE); vset.volume = CLAMP(engine_volume(p->e) - 5, 0, 100); engine_set_volume(p->e, vset.volume))

static void p_close(GSimpleAction *a, GVariant *v, gpointer p) { (void)a; (void)v; gtk_window_close(GTK_WINDOW(((Player *)p)->win)); }

static void player_actions_add(Player *p)
{
	static const GActionEntry actions[] = {
		{"close", p_close, NULL, NULL, NULL, {0}}, {"play-pause", p_play_pause, NULL, NULL, NULL, {0}},
		{"beginning", p_beginning, NULL, NULL, NULL, {0}}, {"back", p_back, NULL, NULL, NULL, {0}},
		{"ahead", p_ahead, NULL, NULL, NULL, {0}}, {"previous", p_previous, NULL, NULL, NULL, {0}},
		{"next", p_next, NULL, NULL, NULL, {0}}, {"volume-up", p_volume_up, NULL, NULL, NULL, {0}},
		{"volume-down", p_volume_down, NULL, NULL, NULL, {0}}, {"mute", NULL, NULL, "false", p_mute, {0}},
		{"fullscreen", NULL, NULL, "false", p_fullscreen, {0}},
	};
	g_action_map_add_action_entries(G_ACTION_MAP(p->win), actions, G_N_ELEMENTS(actions), p);
}

/* The ticks: Mute and Full Screen, as the video is */
static void player_menus(Player *p)
{
	GAction *a;
	if (!p->win)
		return;
	if ((a = g_action_map_lookup_action(G_ACTION_MAP(p->win), "fullscreen")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(p->fullscreen));
	if (p->e && (a = g_action_map_lookup_action(G_ACTION_MAP(p->win), "mute")))
		g_simple_action_set_state(G_SIMPLE_ACTION(a), g_variant_new_boolean(engine_muted(p->e)));
}

void player_open(const char *path)
{
	static gboolean css_done;
	if (!css_done) {
		g4_colour_fallback();
		GtkCssProvider *css = gtk_css_provider_new();
		gtk_css_provider_load_from_data(css, CSS, -1, NULL);
		gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
							  GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
		g_object_unref(css);
		css_done = TRUE;
	}
	Player *p = g_new0(Player, 1);
	gboolean stream = is_url(path), cd = g_str_has_prefix(path, "cdda://");
	p->path = stream || cd ? g_strdup(path) : g_canonicalize_filename(path, NULL);
	g_autofree char *base = g_path_get_basename(p->path);
	const char *dot = strrchr(base, '.');
	GStatBuf st;
	gboolean file = !stream && !cd && g_stat(p->path, &st) == 0 && S_ISREG(st.st_mode);
	gboolean dvd = !stream && !cd && is_dvd(p->path);
	p->local = file && !is_playlist_name(base);
	if (cd)
		p->name = g_strdup("Audio CD");
	else if (stream) {
		/* (its host, until it says its own name) */
		g_autoptr(GUri) u = g_uri_parse(p->path, G_URI_FLAGS_NONE, NULL);
		p->name = g_strdup(u && g_uri_get_host(u) ? g_uri_get_host(u) : p->path);
	} else if (dvd) {
		char *label = g_str_has_prefix(p->path, "/dev/") ? disc_title(p->path) : NULL;
		p->name = label ? label : g_strdelimit(g_strdup(base), "_", ' ');
	} else
		p->name = !file || !dot || dot == base ? g_strdup(base) : g_strndup(base, (gsize)(dot - base));
	if (p->local)
		store_seen(p->path, (gint64)st.st_mtime, (gint64)st.st_size);

	/* (a GtkApplicationWindow, for the menu bar's menus; never a menu bar over the video itself: its keys and
	 * controls have them all, under any desktop) */
	p->win = gtk_application_window_new(app);
	gtk_application_window_set_show_menubar(GTK_APPLICATION_WINDOW(p->win), FALSE);
	player_actions_add(p);
	gtk_window_set_title(GTK_WINDOW(p->win), p->name);
	gtk_window_set_icon_name(GTK_WINDOW(p->win), "g4-videos");
	gtk_window_set_decorated(GTK_WINDOW(p->win), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(p->win), 640, 360);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->win), "videos-player");
	gtk_widget_add_events(p->win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_LEAVE_NOTIFY_MASK);
	g_signal_connect(p->win, "motion-notify-event", G_CALLBACK(on_motion), p);
	g_signal_connect(p->win, "leave-notify-event", G_CALLBACK(on_leave), p);
	g_signal_connect(p->win, "button-press-event", G_CALLBACK(on_press), p);
	g_signal_connect(p->win, "key-press-event", G_CALLBACK(on_key), p);
	g_signal_connect(p->win, "window-state-event", G_CALLBACK(on_window_state), p);
	g_signal_connect(p->win, "delete-event", G_CALLBACK(on_delete), p);
	g_signal_connect(p->win, "destroy", G_CALLBACK(on_destroy), p);
	gtk_drag_dest_set(p->win, GTK_DEST_DEFAULT_ALL, NULL, 0, GDK_ACTION_COPY);
	gtk_drag_dest_add_uri_targets(p->win);
	g_signal_connect(p->win, "drag-data-received", G_CALLBACK(on_drop), p);
	p->blank = gdk_cursor_new_for_display(gdk_display_get_default(), GDK_BLANK_CURSOR);

	p->overlay = gtk_overlay_new();
	gtk_container_add(GTK_CONTAINER(p->win), p->overlay);

	/* The title strip. */
	p->top = gtk_event_box_new();
	gtk_widget_set_valign(p->top, GTK_ALIGN_START);
	GtkWidget *strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(strip), "strip");
	gtk_container_add(GTK_CONTAINER(p->top), strip);
	g_signal_connect(p->top, "button-press-event", G_CALLBACK(on_strip_press), p);
	GtkWidget *lights = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	static const char *const tips[3] = {"Close", "Minimise", "Full Screen"};
	for (int i = 0; i < 3; i++) {
		GtkWidget *b = gtk_button_new();
		GtkWidget *d = gtk_drawing_area_new();
		gtk_widget_set_size_request(d, 13, 13);
		g_signal_connect(d, "draw", G_CALLBACK(draw_light), GINT_TO_POINTER(i));
		gtk_container_add(GTK_CONTAINER(b), d);
		gtk_widget_set_tooltip_text(b, tips[i]);
		gtk_widget_set_can_focus(b, FALSE);
		gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
		g_object_set_data(G_OBJECT(b), "light", GINT_TO_POINTER(i));
		g_signal_connect(b, "clicked", G_CALLBACK(on_light), p);
		g_signal_connect(b, "enter-notify-event", G_CALLBACK(on_light_cross), NULL);
		g_signal_connect(b, "leave-notify-event", G_CALLBACK(on_light_cross), NULL);
		gtk_box_pack_start(GTK_BOX(lights), b, FALSE, FALSE, 0);
		p->lights[i] = b;
	}
	gtk_box_pack_start(GTK_BOX(strip), lights, FALSE, FALSE, 0);
	p->title = gtk_label_new(p->name);
	gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_MIDDLE);
	gtk_box_set_center_widget(GTK_BOX(strip), p->title);
	gtk_widget_set_no_show_all(p->top, TRUE);
	gtk_widget_show_all(strip);
	gtk_overlay_add_overlay(GTK_OVERLAY(p->overlay), p->top);

	/* Sound alone: its name. */
	p->audio = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->audio), "audio");
	gtk_widget_set_halign(p->audio, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(p->audio, GTK_ALIGN_CENTER);
	gtk_widget_set_margin_bottom(p->audio, 60);
	GtkWidget *note = gtk_image_new_from_icon_name("audio-x-generic-symbolic", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(note), 48);
	gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
	p->audio_name = gtk_label_new(p->name);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->audio_name), "name");
	gtk_label_set_ellipsize(GTK_LABEL(p->audio_name), PANGO_ELLIPSIZE_MIDDLE);
	gtk_label_set_max_width_chars(GTK_LABEL(p->audio_name), 40);
	gtk_box_pack_start(GTK_BOX(p->audio), note, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->audio), p->audio_name, FALSE, FALSE, 0);
	gtk_widget_show_all(p->audio);
	gtk_widget_set_no_show_all(p->audio, TRUE);   /* (after: show_all does nothing to one so marked) */
	gtk_widget_hide(p->audio);
	gtk_overlay_add_overlay(GTK_OVERLAY(p->overlay), p->audio);
	gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(p->overlay), p->audio, TRUE);

	/* The controls. */
	p->bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->bar), "controls");
	gtk_widget_set_halign(p->bar, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(p->bar, GTK_ALIGN_END);
	gtk_widget_set_margin_bottom(p->bar, 20);
	gtk_widget_set_size_request(p->bar, 420, -1);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
	GtkWidget *quiet = gtk_image_new_from_icon_name("audio-volume-low-symbolic", GTK_ICON_SIZE_MENU);
	p->vol = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
	gtk_scale_set_draw_value(GTK_SCALE(p->vol), FALSE);
	gtk_widget_set_size_request(p->vol, 64, -1);
	gtk_widget_set_can_focus(p->vol, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->vol), "volume");
	gtk_range_set_value(GTK_RANGE(p->vol), vset.volume);
	g_signal_connect(p->vol, "value-changed", G_CALLBACK(on_volume), p);
	GtkWidget *loud = gtk_image_new_from_icon_name("audio-volume-high-symbolic", GTK_ICON_SIZE_MENU);
	GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	gtk_box_pack_start(GTK_BOX(vbox), quiet, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(vbox), p->vol, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(vbox), loud, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), vbox, FALSE, FALSE, 0);
	GtkWidget *mid = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	GtkWidget *back = tool("media-seek-backward-symbolic", 20, "Back 15 seconds");
	g_signal_connect(back, "clicked", G_CALLBACK(on_back), p);
	p->play = tool("media-playback-start-symbolic", 26, "Play (Space)");
	g_signal_connect(p->play, "clicked", G_CALLBACK(on_play), p);
	GtkWidget *ahead = tool("media-seek-forward-symbolic", 20, "Ahead 15 seconds");
	g_signal_connect(ahead, "clicked", G_CALLBACK(on_ahead), p);
	p->prev = tool("media-skip-backward-symbolic", 16, "Previous (Page Up)");
	g_signal_connect(p->prev, "clicked", G_CALLBACK(on_prev), p);
	p->next = tool("media-skip-forward-symbolic", 16, "Next (Page Down)");
	g_signal_connect(p->next, "clicked", G_CALLBACK(on_next), p);
	gtk_box_pack_start(GTK_BOX(mid), p->prev, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), back, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), p->play, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), ahead, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(mid), p->next, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(p->prev, TRUE);
	gtk_widget_set_no_show_all(p->next, TRUE);
	gtk_box_set_center_widget(GTK_BOX(row), mid);
	p->full = tool("view-fullscreen-symbolic", 15, "Full Screen (F)");
	g_signal_connect(p->full, "clicked", G_CALLBACK(on_full), p);
	gtk_box_pack_end(GTK_BOX(row), p->full, FALSE, FALSE, 0);
	/* Sound, subtitles, chapters, the playlist: QuickTime's speech bubble. */
	p->choose = tool("media-view-subtitles-symbolic", 15, "Sound, Subtitles and Chapters");
	g_signal_connect(p->choose, "clicked", G_CALLBACK(on_choose), p);
	gtk_box_pack_end(GTK_BOX(row), p->choose, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->bar), row, FALSE, FALSE, 0);
	GtkWidget *row2 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	p->t_now = gtk_label_new("0:00");
	p->t_left = gtk_label_new("");
	gtk_label_set_width_chars(GTK_LABEL(p->t_now), 7);
	gtk_label_set_width_chars(GTK_LABEL(p->t_left), 8);
	gtk_label_set_xalign(GTK_LABEL(p->t_now), 0);
	gtk_label_set_xalign(GTK_LABEL(p->t_left), 1);
	p->scrub = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 1, 0.1);
	gtk_scale_set_draw_value(GTK_SCALE(p->scrub), FALSE);
	gtk_widget_set_can_focus(p->scrub, FALSE);
	gtk_style_context_add_class(gtk_widget_get_style_context(p->scrub), "scrub");
	g_signal_connect(p->scrub, "change-value", G_CALLBACK(on_scrub), p);
	g_signal_connect(p->scrub, "button-press-event", G_CALLBACK(on_scrub_press), p);
	g_signal_connect(p->scrub, "button-release-event", G_CALLBACK(on_scrub_release), p);
	gtk_box_pack_start(GTK_BOX(row2), p->t_now, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row2), p->scrub, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(row2), p->t_left, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(p->bar), row2, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(p->bar, TRUE);
	gtk_widget_show_all(row);
	gtk_widget_show_all(row2);
	gtk_overlay_add_overlay(GTK_OVERLAY(p->overlay), p->bar);

	open_count++;
	rebuild_engine(p, p->local ? store_resume_at(p->path) : 0);
	if (!p->e) {
		gtk_widget_destroy(p->win);
		return;
	}
	gtk_widget_show_all(p->overlay);
	gtk_widget_show(p->win);
	stir(p);
}
