/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * capture.h: screenshots and screen recordings (G4 Linux 27), in g4-shell.
 *
 *   Command-Shift-3          the whole screen
 *   Command-Shift-4          a part of it, dragged out with a crosshair (its size beside
 *                            the pointer); Space for a window instead; Escape to stop
 *   Command-Shift-5          the toolbar, as Catalina's: capture the screen, a window or
 *                            a part; record the screen or a part; Options (where to
 *                            save, a timer, the microphone, the pointer and clicks)
 *   ...with Control          to the clipboard instead of a file
 *   Command-Control-Escape   stop recording (or the stop button in the menu bar)
 *
 * Screenshots are PNGs, "Screenshot 2026-12-15 at 19.42.10.png", on the Desktop (in
 * Pictures if there's no Desktop folder) or wherever Options says. A shutter sounds, and
 * a small picture of the shot slides in at the bottom right for four seconds: click it
 * to open it in Pictures, or drag it into a folder or a program.
 *
 * Recordings are MPEG-4 (.mp4) made by ffmpeg: the screen through x11grab, the
 * microphone through ALSA. MPEG-4 Part 2 is the lightest real encoder there is for a
 * G4 (this ffmpeg has no x264, and is built without AltiVec). When the part is too big
 * for this processor to encode as it goes, it records almost raw (QuickTime Animation,
 * which keeps only what changed, line by line) at a rate the G4 can keep up with, and
 * makes the .mp4 after you stop, in the background at nice 19. (rec_plan has the
 * numbers.)
 *
 * The keys are taken on the root window, with Caps Lock and Num Lock too, as the
 * compositor takes F9. g4-wm has Command with Option, M, W, H, Tab and `; none of
 * these. Settings: ~/.config/g4linux/screenshot.
 *
 * Included by g4-shell.c after the popovers' helpers.
 */
#include <sys/resource.h>
#include <sys/syscall.h>
#include <X11/XKBlib.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/shape.h>

/* ------------------------------------------------------------- Settings -- */

enum { SAVE_DESKTOP, SAVE_DOCUMENTS, SAVE_PICTURES, SAVE_CLIPBOARD, SAVE_OTHER };
enum { TB_SCREEN, TB_WINDOW, TB_PORTION, TB_REC_SCREEN, TB_REC_PORTION, TB_MODES };

static struct {
	int save;                       /* where shots and recordings go */
	char *other;                    /* the folder Other Location… chose */
	int timer;                      /* 0, 5 or 10 seconds */
	char *mic;                      /* an ALSA device ("plughw:CARD=...,DEV=0") chosen; NULL: none chosen */
	gboolean mic_none;              /* None chosen (else, with no device chosen, the built-in one: cap_mic) */
	gboolean thumbnail, remember, pointer, clicks;
	int mode;                       /* the toolbar's last choice */
	GdkRectangle last;              /* the last part chosen (0 wide: none yet) */
	char *encode;                   /* "auto", "live" or "later": how recordings are encoded */
} cap = {.save = SAVE_DESKTOP, .thumbnail = TRUE, .remember = TRUE, .pointer = TRUE, .mode = TB_PORTION};

static void cap_load(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = settings_file("screenshot");
	if (!g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL))
		return;
	g_autofree char *save = g_key_file_get_string(k, "Screenshot", "SaveTo", NULL);
	static const char *names[] = {"desktop", "documents", "pictures", "clipboard"};
	for (int i = 0; save && i < 4; i++)
		if (!strcmp(save, names[i]))
			cap.save = i;
	if (save && save[0] == '/') {
		cap.save = SAVE_OTHER;
		cap.other = g_strdup(save);
	}
	cap.timer = g_key_file_get_integer(k, "Screenshot", "Timer", NULL);
	if (cap.timer != 5 && cap.timer != 10)
		cap.timer = 0;
	/* "none": None was chosen. Empty (as an earlier g4-shell saved it, untouched) or not
	 * there: nothing chosen yet, so the built-in microphone. */
	cap.mic = g_key_file_get_string(k, "Screenshot", "Microphone", NULL);
	if (cap.mic && !strcmp(cap.mic, "none")) {
		g_clear_pointer(&cap.mic, g_free);
		cap.mic_none = TRUE;
	} else if (cap.mic && !*cap.mic)
		g_clear_pointer(&cap.mic, g_free);
	GError *e = NULL;
	gboolean b;
#define FLAG(key, field) b = g_key_file_get_boolean(k, "Screenshot", key, &e); if (!e) cap.field = b; g_clear_error(&e);
	FLAG("ShowThumbnail", thumbnail)
	FLAG("RememberSelection", remember)
	FLAG("ShowPointer", pointer)
	FLAG("ShowClicks", clicks)
#undef FLAG
	int mode = g_key_file_get_integer(k, "Screenshot", "Mode", &e);
	if (!e && mode >= 0 && mode < TB_MODES)
		cap.mode = mode;
	g_clear_error(&e);
	gsize n = 0;
	g_autofree int *r = g_key_file_get_integer_list(k, "Screenshot", "Selection", &n, NULL);
	if (r && n == 4 && r[2] >= 8 && r[3] >= 8)
		cap.last = (GdkRectangle){r[0], r[1], r[2], r[3]};
	cap.encode = g_key_file_get_string(k, "Screenshot", "Encode", NULL);
}

static void cap_save(void)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	static const char *names[] = {"desktop", "documents", "pictures", "clipboard"};
	g_key_file_set_string(k, "Screenshot", "SaveTo", cap.save == SAVE_OTHER && cap.other ? cap.other : names[MIN(cap.save, 3)]);
	g_key_file_set_integer(k, "Screenshot", "Timer", cap.timer);
	if (cap.mic || cap.mic_none)
		g_key_file_set_string(k, "Screenshot", "Microphone", cap.mic ? cap.mic : "none");
	g_key_file_set_boolean(k, "Screenshot", "ShowThumbnail", cap.thumbnail);
	g_key_file_set_boolean(k, "Screenshot", "RememberSelection", cap.remember);
	g_key_file_set_boolean(k, "Screenshot", "ShowPointer", cap.pointer);
	g_key_file_set_boolean(k, "Screenshot", "ShowClicks", cap.clicks);
	g_key_file_set_integer(k, "Screenshot", "Mode", cap.mode);
	if (cap.last.width) {
		int r[4] = {cap.last.x, cap.last.y, cap.last.width, cap.last.height};
		g_key_file_set_integer_list(k, "Screenshot", "Selection", r, 4);
	}
	if (cap.encode)
		g_key_file_set_string(k, "Screenshot", "Encode", cap.encode);
	g_autofree char *f = settings_file("screenshot"), *dir = g_path_get_dirname(f);
	g_mkdir_with_parents(dir, 0755);
	g_key_file_save_to_file(k, f, NULL);
}

/* Where a shot or a recording goes: the folder chosen, else the Desktop, else
 * Pictures, else home. */
static char *cap_folder(void)
{
	const char *want = NULL;
	if (cap.save == SAVE_DOCUMENTS)
		want = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
	else if (cap.save == SAVE_PICTURES)
		want = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	else if (cap.save == SAVE_OTHER)
		want = cap.other;
	if (want && g_file_test(want, G_FILE_TEST_IS_DIR))
		return g_strdup(want);
	const char *desk = g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
	g_autofree char *desk2 = g_build_filename(g_get_home_dir(), "Desktop", NULL);
	const char *pics = g_get_user_special_dir(G_USER_DIRECTORY_PICTURES);
	g_autofree char *pics2 = g_build_filename(g_get_home_dir(), "Pictures", NULL);
	const char *home = g_get_home_dir();
	const char *order[] = {desk, desk2, pics, pics2};
	for (guint i = 0; i < G_N_ELEMENTS(order); i++)
		if (order[i] && strcmp(order[i], home) && g_file_test(order[i], G_FILE_TEST_IS_DIR))
			return g_strdup(order[i]);
	return g_strdup(home);
}

/* "Screenshot 2026-12-15 at 19.42.10.png", one that isn't there yet. */
static char *cap_name(const char *what, const char *ext)
{
	g_autofree char *dir = cap_folder();
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *stamp = g_date_time_format(now, "%Y-%m-%d at %H.%M.%S");
	for (int n = 1;; n++) {
		g_autofree char *base = n == 1 ? g_strdup_printf("%s %s.%s", what, stamp, ext)
					       : g_strdup_printf("%s %s (%d).%s", what, stamp, n, ext);
		char *path = g_build_filename(dir, base, NULL);
		if (!g_file_test(path, G_FILE_TEST_EXISTS))
			return path;
		g_free(path);
	}
}

/* ------------------------------------------------------------------ Keys -- */

static unsigned int numlock_mask;

static void read_numlock(void)
{
	XModifierKeymap *m = XGetModifierMapping(dpy);
	KeyCode nl = XKeysymToKeycode(dpy, XK_Num_Lock);
	numlock_mask = 0;
	for (int i = 0; m && i < 8; i++)
		for (int j = 0; j < m->max_keypermod; j++)
			if (nl && m->modifiermap[i * m->max_keypermod + j] == nl)
				numlock_mask = 1u << i;
	if (m)
		XFreeModifiermap(m);
}

/* A key with its modifiers, and with Caps Lock and Num Lock as well. */
static void grab_combo(KeySym sym, unsigned int mods)
{
	KeyCode k = XKeysymToKeycode(dpy, sym);
	if (!k)
		return;
	unsigned int locks[] = {0, LockMask, numlock_mask, LockMask | numlock_mask};
	for (int i = 0; i < 4; i++) {
		if (i >= 2 && !numlock_mask)
			break;
		XGrabKey(dpy, k, mods | locks[i], root, False, GrabModeAsync, GrabModeAsync);
	}
}

static void shortcuts_grab(void);                              /* (shortcuts.h) */
static gboolean shortcut_run(KeySym sym, unsigned int mods, gboolean run_it);

static void grab_desktop_keys(void)
{
	read_numlock();
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	KeySym digits[] = {XK_3, XK_4, XK_5};
	for (int i = 0; i < 3; i++) {
		grab_combo(digits[i], Mod4Mask | ShiftMask);
		grab_combo(digits[i], Mod4Mask | ShiftMask | ControlMask);
	}
	grab_combo(XK_space, Mod4Mask);
	grab_combo(XK_Escape, Mod4Mask | ControlMask);
	shortcuts_grab();                         /* Launchpad's and Look Up's (shortcuts.h) */
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}

/* ------------------------------------------------------------- Grabbing -- */

/* Take the keyboard for a window of ours (all of it: owner_events off, so keys come to it
 * whichever of our windows the X focus is on) and, if asked, the pointer (owner_events on,
 * so our other windows, such as the toolbar, still get their clicks; a click anywhere
 * else comes to this window). X refuses GDK's grab while the key that opened the window
 * is held (its XGrabKey grab is the older, core kind, which a newer XInput 2 grab can't
 * take over, even our own), so it's tried again every 25 ms until the key is let go. */
static struct {
	GtkWidget *w;
	GdkCursor *cursor;
	gboolean pointer;
	int tries;
	guint timer;
} hold;

/* The hotkey last pressed, until it's let go (desktop_repeat, below). */
static KeyCode held_key;
static gint64 held_at;

static void grab_cancel(void)
{
	if (hold.timer)
		g_source_remove(hold.timer);
	hold.timer = 0;
	if (hold.w)
		g_object_remove_weak_pointer(G_OBJECT(hold.w), (gpointer *)&hold.w);
	hold.w = NULL;
	g_clear_object(&hold.cursor);
}

static gboolean grab_try(gpointer u)
{
	(void)u;
	if (!hold.w || !gtk_widget_get_visible(hold.w) || ++hold.tries > 80) {
		hold.timer = 0;
		grab_cancel();
		return G_SOURCE_REMOVE;
	}
	GdkSeat *seat = gdk_display_get_default_seat(gdk_display_get_default());
	GdkWindow *win = gtk_widget_get_window(hold.w);
	GdkGrabStatus k = gdk_seat_grab(seat, win, GDK_SEAT_CAPABILITY_KEYBOARD, FALSE, NULL, NULL, NULL, NULL);
	GdkGrabStatus p = hold.pointer ? gdk_seat_grab(seat, win, GDK_SEAT_CAPABILITY_ALL_POINTING, TRUE, hold.cursor, NULL, NULL, NULL)
				       : GDK_GRAB_SUCCESS;
	if (k == GDK_GRAB_SUCCESS && p == GDK_GRAB_SUCCESS) {
		held_key = 0;            /* the key's repeats and release now come to this window */
		hold.timer = 0;
		grab_cancel();
		return G_SOURCE_REMOVE;
	}
	return G_SOURCE_CONTINUE;
}

static void grab_hold(GtkWidget *w, GdkCursor *cursor, gboolean pointer)
{
	grab_cancel();
	hold.w = w;
	g_object_add_weak_pointer(G_OBJECT(w), (gpointer *)&hold.w);
	hold.cursor = cursor ? g_object_ref(cursor) : NULL;
	hold.pointer = pointer;
	hold.tries = 0;
	if (grab_try(NULL))
		hold.timer = g_timeout_add(25, grab_try, NULL);
}

static void grab_release(void)
{
	grab_cancel();
	gdk_seat_ungrab(gdk_display_get_default_seat(gdk_display_get_default()));
}

/* ------------------------------------------------------------- Grabbing -- */

/* What is on the screen in a rectangle: read straight from the X server (cairo uses
 * shared memory for it), so it is one copy, however busy the screen. (Screenshots, like
 * everything of the shell's, are of the main display: x and y count from its corner.) */
static cairo_surface_t *grab_screen(int x, int y, int w, int h)
{
	x += MX;
	y += MY;
	cairo_surface_t *src = cairo_xlib_surface_create(dpy, root, DefaultVisual(dpy, DefaultScreen(dpy)), RW, RH);
	cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	cairo_t *cr = cairo_create(img);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, src, -x, -y);
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_surface_destroy(src);
	return img;
}

/* ------------------------------------------------- The floating picture -- */

#define THUMB_MAX_W 184
#define THUMB_MAX_H 124
#define THUMB_PAD 5
static struct {
	GtkWidget *win;
	cairo_surface_t *pic;           /* the shot, small */
	char *file;
	gboolean saved, open_when_saved, video, hover, leaving;
	int w, h, x, tx, y;
	guint anim, timer;
	int progress;                   /* a recording being saved: how far, 0-100 */
} th;

static void thumb_destroy(void)
{
	if (th.anim)
		g_source_remove(th.anim);
	if (th.timer)
		g_source_remove(th.timer);
	th.anim = th.timer = 0;
	if (th.win)
		gtk_widget_destroy(th.win);
	th.win = NULL;
	g_clear_pointer(&th.pic, cairo_surface_destroy);
	g_clear_pointer(&th.file, g_free);
	th.leaving = th.hover = FALSE;
}

static void thumb_open(void)
{
	if (!th.file)
		return;
	if (!th.saved) {
		th.open_when_saved = TRUE;
		return;
	}
	g_autofree char *q = g_shell_quote(th.file);
	g_autofree char *cmd = th.video ? g_strdup_printf("xdg-open %s || g4-run media vlc %s", q, q)
					: g_strdup_printf("exec g4-pictures %s", q);
	run(cmd);
}

static gboolean thumb_step(gpointer u)
{
	(void)u;
	int d = th.tx - th.x;
	th.x += abs(d) <= 2 ? d : d * 2 / 7;
	gtk_window_move(GTK_WINDOW(th.win), MX + th.x, MY + th.y);
	if (th.x != th.tx)
		return G_SOURCE_CONTINUE;
	th.anim = 0;
	if (th.leaving)
		thumb_destroy();
	return G_SOURCE_REMOVE;
}

static void thumb_leave(void)
{
	if (!th.win || th.leaving)
		return;
	th.leaving = TRUE;
	th.tx = SW + 8;
	if (!th.anim)
		th.anim = g_timeout_add(16, thumb_step, NULL);
}

static gboolean thumb_expired(gpointer u)
{
	(void)u;
	th.timer = 0;
	if (th.hover || (th.video && !th.saved))
		return G_SOURCE_REMOVE;          /* it goes when the pointer leaves, or once it's saved */
	thumb_leave();
	return G_SOURCE_REMOVE;
}

static gboolean thumb_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	gboolean glass = gdk_screen_is_composited(gtk_widget_get_screen(w));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	/* A white mount with a hairline, the picture in it, and (for a recording) a play mark. */
	rounded(cr, .5, .5, th.w - 1, th.h - 1, 7);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, glass ? .22 : .35);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	cairo_save(cr);
	rounded(cr, THUMB_PAD, THUMB_PAD, th.w - 2 * THUMB_PAD, th.h - 2 * THUMB_PAD, 3);
	cairo_clip(cr);
	cairo_set_source_surface(cr, th.pic, THUMB_PAD, THUMB_PAD);
	cairo_paint(cr);
	cairo_restore(cr);
	if (th.video && !th.saved) {
		/* Being saved: "Saving" over it, and how far. */
		double bh = 26;
		cairo_rectangle(cr, THUMB_PAD, th.h - THUMB_PAD - bh, th.w - 2 * THUMB_PAD, bh);
		cairo_set_source_rgba(cr, 0, 0, 0, .55);
		cairo_fill(cr);
		g_autofree char *t = th.progress > 0 ? g_strdup_printf("Saving %d%%", th.progress) : g_strdup("Saving…");
		PangoLayout *l = gtk_widget_create_pango_layout(w, t);
		PangoFontDescription *fd = pango_font_description_from_string("Inter SemiBold 9");
		pango_layout_set_font_description(l, fd);
		pango_font_description_free(fd);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_move_to(cr, (th.w - lw) / 2.0, th.h - THUMB_PAD - bh + 4);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		double bw = th.w - 2 * THUMB_PAD - 16;
		cairo_rectangle(cr, THUMB_PAD + 8, th.h - THUMB_PAD - 6, bw, 2);
		cairo_set_source_rgba(cr, 1, 1, 1, .3);
		cairo_fill(cr);
		cairo_rectangle(cr, THUMB_PAD + 8, th.h - THUMB_PAD - 6, bw * th.progress / 100.0, 2);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	} else if (th.video) {
		double cx = th.w / 2.0, cy = th.h / 2.0;
		cairo_arc(cr, cx, cy, 17, 0, 2 * G_PI);
		cairo_set_source_rgba(cr, 0, 0, 0, .5);
		cairo_fill(cr);
		cairo_move_to(cr, cx - 5, cy - 9);
		cairo_line_to(cr, cx + 9, cy);
		cairo_line_to(cr, cx - 5, cy + 9);
		cairo_close_path(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	}
	return TRUE;
}

static gboolean thumb_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->button == 1) {
		thumb_open();
		if (th.saved)
			thumb_leave();
	} else if (e->button == 3) {
		thumb_leave();
	}
	return TRUE;
}

static gboolean thumb_cross(GtkWidget *w, GdkEventCrossing *e, gpointer u)
{
	(void)w; (void)u;
	if (e->detail == GDK_NOTIFY_INFERIOR)
		return FALSE;
	th.hover = e->type == GDK_ENTER_NOTIFY;
	if (!th.hover && !th.timer && !th.leaving)
		th.timer = g_timeout_add(1500, thumb_expired, NULL);
	return FALSE;
}

/* Dragged away: the file itself, wherever it's dropped. */
static void thumb_drag_get(GtkWidget *w, GdkDragContext *c, GtkSelectionData *d, guint info, guint t, gpointer u)
{
	(void)w; (void)c; (void)info; (void)t; (void)u;
	if (!th.file || !th.saved)
		return;
	g_autofree char *uri = g_filename_to_uri(th.file, NULL, NULL);
	char *uris[] = {uri, NULL};
	gtk_selection_data_set_uris(d, uris);
}
static void thumb_drag_begin(GtkWidget *w, GdkDragContext *c, gpointer u)
{
	(void)w; (void)u;
	if (th.pic)
		gtk_drag_set_icon_surface(c, th.pic);
}
static void thumb_drag_end(GtkWidget *w, GdkDragContext *c, gpointer u)
{
	(void)w; (void)c; (void)u;
	thumb_leave();
}

/* The picture of what was just taken, sliding in at the bottom right. */
static void thumb_show(cairo_surface_t *shot, const char *file, gboolean video)
{
	thumb_destroy();
	if (!cap.thumbnail || !shot)
		return;
	int sw = cairo_image_surface_get_width(shot), sh = cairo_image_surface_get_height(shot);
	double k = MIN((double)THUMB_MAX_W / sw, (double)THUMB_MAX_H / sh);
	if (k > 1)
		k = 1;
	int pw = MAX(24, (int)(sw * k)), ph = MAX(16, (int)(sh * k));
	th.pic = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
	cairo_t *cr = cairo_create(th.pic);
	/* A checkerboard under a shot with transparent edges (a window with its shadow). */
	cairo_set_source_rgb(cr, .93, .93, .94);
	cairo_paint(cr);
	cairo_scale(cr, (double)pw / sw, (double)ph / sh);
	cairo_set_source_surface(cr, shot, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_destroy(cr);
	th.file = g_strdup(file);
	th.video = video;
	th.saved = FALSE;
	th.progress = 0;
	th.w = pw + 2 * THUMB_PAD;
	th.h = ph + 2 * THUMB_PAD;
	th.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_window_set_type_hint(GTK_WINDOW(th.win), GDK_WINDOW_TYPE_HINT_NOTIFICATION);
	gtk_widget_set_app_paintable(th.win, TRUE);
	GdkScreen *s = gtk_widget_get_screen(th.win);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(th.win, gdk_screen_get_rgba_visual(s));
	gtk_window_set_default_size(GTK_WINDOW(th.win), th.w, th.h);
	gtk_widget_set_size_request(th.win, th.w, th.h);
	gtk_widget_add_events(th.win, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
	g_signal_connect(th.win, "draw", G_CALLBACK(thumb_draw), NULL);
	g_signal_connect(th.win, "button-release-event", G_CALLBACK(thumb_release), NULL);
	g_signal_connect(th.win, "enter-notify-event", G_CALLBACK(thumb_cross), NULL);
	g_signal_connect(th.win, "leave-notify-event", G_CALLBACK(thumb_cross), NULL);
	static GtkTargetEntry uri_target = {"text/uri-list", 0, 0};
	gtk_drag_source_set(th.win, GDK_BUTTON1_MASK, &uri_target, 1, GDK_ACTION_COPY | GDK_ACTION_MOVE);
	g_signal_connect(th.win, "drag-data-get", G_CALLBACK(thumb_drag_get), NULL);
	g_signal_connect(th.win, "drag-begin", G_CALLBACK(thumb_drag_begin), NULL);
	g_signal_connect(th.win, "drag-end", G_CALLBACK(thumb_drag_end), NULL);
	th.x = SW + 8;
	th.tx = SW - th.w - 14;
	/* In the bottom right corner, or above the Dock if the Dock reaches under it. */
	th.y = SH - th.h - 14;
	if ((SW + dock_w) / 2 + 4 > th.tx)
		th.y = SH - DOCK_H - DOCK_UP - th.h - 10;
	gtk_window_move(GTK_WINDOW(th.win), MX + th.x, MY + th.y);
	gtk_widget_realize(th.win);
	if (!gdk_screen_is_composited(s))
		cut(gtk_widget_get_window(th.win), th.w, th.h, 7);
	gtk_widget_show(th.win);
	th.anim = g_timeout_add(16, thumb_step, NULL);
	th.timer = g_timeout_add(4000, thumb_expired, NULL);
}

static void thumb_saved(const char *file)
{
	if (!th.file || g_strcmp0(th.file, file))
		return;
	th.saved = TRUE;
	if (th.win) {
		gtk_widget_queue_draw(th.win);
		/* Saved: it stays four seconds more, as a screenshot's does. */
		if (th.timer)
			g_source_remove(th.timer);
		th.timer = th.leaving ? 0 : g_timeout_add(4000, thumb_expired, NULL);
	}
	if (th.open_when_saved) {
		th.open_when_saved = FALSE;
		thumb_open();
		thumb_leave();
	}
}

/* --------------------------------------------------------------- Saving -- */

static void shutter(void)
{
	run("exec aplay -q " DATA "/sounds/shutter.wav");
}

typedef struct { GdkPixbuf *pb; char *file; } SaveJob;

static void save_job_free(SaveJob *j)
{
	g_object_unref(j->pb);
	g_free(j->file);
	g_free(j);
}

static void save_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src; (void)c;
	SaveJob *j = data;
	/* Linux's nice is per thread: the menu bar and the pointer come first. */
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
	g_autofree char *dir = g_path_get_dirname(j->file), *base = g_path_get_basename(j->file);
	g_autofree char *tmp = g_strdup_printf("%s/.%s.part", dir, base);
	/* zlib's level 4: on a G4, a third quicker than its default for a few per cent more. */
	gboolean ok = gdk_pixbuf_save(j->pb, tmp, "png", NULL, "compression", "4", NULL) && g_rename(tmp, j->file) == 0;
	if (!ok)
		g_unlink(tmp);
	g_task_return_boolean(t, ok);
}

static void save_done(GObject *src, GAsyncResult *res, gpointer data)
{
	(void)src;
	SaveJob *j = data;
	if (g_task_propagate_boolean(G_TASK(res), NULL))
		thumb_saved(j->file);
	else {
		g_autofree char *dir = g_path_get_dirname(j->file);
		g_autofree char *say = g_strdup_printf("G4 Linux couldn't write it in %s. Is the disk full?", dir);
		notice("The screenshot wasn't saved", say);
		thumb_destroy();
	}
	save_job_free(j);
}

/* A finished shot: to the clipboard, or to a file (written on a thread of its own, so
 * the desktop doesn't wait for PNG's compression), with its sound and picture. */
static void shot_deliver(cairo_surface_t *img, gboolean clip)
{
	if (!img)
		return;
	shutter();
	int w = cairo_image_surface_get_width(img), h = cairo_image_surface_get_height(img);
	GdkPixbuf *pb = gdk_pixbuf_get_from_surface(img, 0, 0, w, h);
	if (!pb) {
		cairo_surface_destroy(img);
		return;
	}
	if (clip || cap.save == SAVE_CLIPBOARD) {
		gtk_clipboard_set_image(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), pb);
		g_object_unref(pb);
		cairo_surface_destroy(img);
		return;
	}
	SaveJob *j = g_new0(SaveJob, 1);
	j->pb = pb;
	j->file = cap_name("Screenshot", "png");
	thumb_show(img, j->file, FALSE);
	cairo_surface_destroy(img);
	GTask *t = g_task_new(NULL, NULL, save_done, j);
	g_task_set_task_data(t, j, NULL);
	g_task_run_in_thread(t, save_thread);
	g_object_unref(t);
}

/* -------------------------------------------------------------- The timer -- */

/* A count down in the middle of the screen, gone before the shot is taken. */
static struct {
	GtkWidget *win;
	int left;
	guint timer;
	void (*then)(gpointer);
	gpointer data;
} cd;

static gboolean cd_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	rounded(cr, 0, 0, 120, 120, 20);
	cairo_set_source_rgba(cr, .1, .1, .11, .78);
	cairo_fill(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(w, NULL);
	g_autofree char *t = g_strdup_printf("<span font_family='Inter' weight='300' size='%d' color='#ffffff'>%d</span>", 54 * PANGO_SCALE, cd.left);
	pango_layout_set_markup(l, t, -1);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, (120 - lw) / 2.0, (120 - lh) / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static gboolean cd_fire(gpointer u)
{
	(void)u;
	cd.timer = 0;
	if (cd.then)
		cd.then(cd.data);
	return G_SOURCE_REMOVE;
}

static gboolean cd_tick(gpointer u)
{
	(void)u;
	if (--cd.left > 0) {
		gtk_widget_queue_draw(cd.win);
		return G_SOURCE_CONTINUE;
	}
	gtk_widget_destroy(cd.win);
	cd.win = NULL;
	/* A moment for what was under it to be drawn again. */
	cd.timer = g_timeout_add(180, cd_fire, NULL);
	return G_SOURCE_REMOVE;
}

static void cd_cancel(void)
{
	if (cd.timer)
		g_source_remove(cd.timer);
	cd.timer = 0;
	if (cd.win)
		gtk_widget_destroy(cd.win);
	cd.win = NULL;
}

/* fn(data) after the timer's seconds (with a count down), or after a moment for the
 * screen to be redrawn where our own windows were. */
static void after_timer(int seconds, void (*fn)(gpointer), gpointer data)
{
	cd_cancel();
	cd.then = fn;
	cd.data = data;
	if (seconds <= 0) {
		cd.timer = g_timeout_add(160, cd_fire, NULL);
		return;
	}
	cd.left = seconds;
	cd.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(cd.win, TRUE);
	GdkScreen *s = gtk_widget_get_screen(cd.win);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(cd.win, gdk_screen_get_rgba_visual(s));
	gtk_window_set_default_size(GTK_WINDOW(cd.win), 120, 120);
	gtk_window_move(GTK_WINDOW(cd.win), MX + (SW - 120) / 2, MY + (SH - 120) / 2);
	g_signal_connect(cd.win, "draw", G_CALLBACK(cd_draw), NULL);
	gtk_widget_realize(cd.win);
	if (!gdk_screen_is_composited(s))
		cut(gtk_widget_get_window(cd.win), 120, 120, 20);
	/* It doesn't take clicks: they go to what's under it. */
	cairo_region_t *none = cairo_region_create();
	gdk_window_input_shape_combine_region(gtk_widget_get_window(cd.win), none, 0, 0);
	cairo_region_destroy(none);
	gtk_widget_show(cd.win);
	cd.timer = g_timeout_add(1000, cd_tick, NULL);
}

/* -------------------------------------------------- The whole screen (3) -- */

static void shot_screen_now(gpointer clip)
{
	shot_deliver(grab_screen(0, 0, SW, SH), GPOINTER_TO_INT(clip));
}

/* A part of the screen, as it is now (after the toolbar's timer). */
static void shot_part_now(gpointer data)
{
	GdkRectangle *r = data, screen = {0, 0, SW, SH}, q;
	cairo_surface_t *img = gdk_rectangle_intersect(r, &screen, &q) && q.width >= 2 && q.height >= 2
		? grab_screen(q.x, q.y, q.width, q.height) : NULL;
	g_free(r);
	shot_deliver(img, FALSE);
}

static void shot_screen(gboolean clip, int timer)
{
	gboolean showing = th.win != NULL;
	thumb_destroy();
	if (timer > 0 || showing)
		after_timer(timer, shot_screen_now, GINT_TO_POINTER(clip));
	else
		shot_screen_now(GINT_TO_POINTER(clip));
}

/* ------------------------------------------- Windows, for picking one -- */

typedef struct {
	Window w;
	GdkRectangle r;
	cairo_region_t *hit;            /* where it takes clicks (its input shape), on the screen */
} PickWin;

static void pickwin_clear(gpointer p) { cairo_region_destroy(((PickWin *)p)->hit); }

/* A window's shape (bounding or input) as a region on the screen, or its rectangle. */
static cairo_region_t *shape_region(Window w, int kind, GdkRectangle *r)
{
	cairo_region_t *reg = cairo_region_create();
	int n = 0, order;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	XRectangle *rs = XShapeGetRectangles(dpy, w, kind, &n, &order);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	for (int i = 0; rs && i < n; i++) {
		cairo_rectangle_int_t q = {r->x + rs[i].x, r->y + rs[i].y, rs[i].width, rs[i].height};
		cairo_region_union_rectangle(reg, &q);
	}
	if (rs)
		XFree(rs);
	if (!n) {
		cairo_rectangle_int_t q = {r->x, r->y, r->width, r->height};
		cairo_region_union_rectangle(reg, &q);
	}
	cairo_rectangle_int_t whole = {r->x, r->y, r->width, r->height};
	cairo_region_intersect_rectangle(reg, &whole);
	return reg;
}

/* The windows on the screen now, front first: the frames g4-wm puts programs in, the
 * menu bar and the Dock, menus. Not the desktop, nor our own picking windows. */
/* The toolbar's window, while it's up (for windows_now, before the toolbar's code). */
static Window tool_xid;

/* One of the capture tools' own windows: the toolbar, the floating picture, the count. */
static gboolean own_tool(Window w)
{
	GtkWidget *ours[] = {th.win, cd.win};
	for (guint i = 0; i < G_N_ELEMENTS(ours); i++)
		if (ours[i] && gtk_widget_get_realized(ours[i]) && GDK_WINDOW_XID(gtk_widget_get_window(ours[i])) == w)
			return TRUE;
	return w && w == tool_xid;
}

static GArray *windows_now(void)
{
	GArray *out = g_array_new(FALSE, FALSE, sizeof(PickWin));
	g_array_set_clear_func(out, pickwin_clear);
	Window r, parent, *kids = NULL;
	unsigned int n = 0;
	gdk_x11_display_error_trap_push(gdk_display_get_default());
	if (XQueryTree(dpy, root, &r, &parent, &kids, &n)) {
		for (unsigned int i = n; i-- > 0;) {
			XWindowAttributes a;
			if (!XGetWindowAttributes(dpy, kids[i], &a) || a.map_state != IsViewable || a.class != InputOutput)
				continue;
			if (a.width < 6 || a.height < 6 || (a.width >= SW && a.height >= SH))
				continue;
			if (has_atom(kids[i], "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP") || own_tool(kids[i]))
				continue;
			/* (As the main display has it: the picking window covers that.) */
			PickWin p = {kids[i], {a.x - MX, a.y - MY, a.width + 2 * a.border_width, a.height + 2 * a.border_width}, NULL};
			p.hit = shape_region(kids[i], ShapeInput, &p.r);
			g_array_append_val(out, p);
		}
	}
	if (kids)
		XFree(kids);
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
	return out;
}

/* The soft shadow the Mac gives a window shot: a blurred copy of its shape. */
#define SHADOW_M 30
static cairo_surface_t *with_shadow(cairo_surface_t *win, cairo_region_t *shape)
{
	int w = cairo_image_surface_get_width(win), h = cairo_image_surface_get_height(win);
	int W = w + 2 * SHADOW_M, H = h + 2 * SHADOW_M;
	/* The shape, white on black, blurred three times over (nearly Gaussian). */
	cairo_surface_t *m = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
	cairo_t *cr = cairo_create(m);
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_translate(cr, SHADOW_M, SHADOW_M);     /* the window sits inside the margin */
	gdk_cairo_region(cr, shape);
	cairo_fill(cr);
	cairo_destroy(cr);
	cairo_surface_flush(m);
	guint32 *px = (guint32 *)cairo_image_surface_get_data(m);
	int stride = cairo_image_surface_get_stride(m) / 4;
	guint32 *tmp = g_new(guint32, MAX(W, H));
	for (int pass = 0; pass < 3; pass++) {
		for (int j = 0; j < H; j++)
			blur_line(px + j * stride, tmp, W, 1, 7);
		for (int i = 0; i < W; i++)
			blur_line(px + i, tmp, H, stride, 7);
	}
	g_free(tmp);
	/* Its brightness becomes the shadow's darkness (premultiplied black: only alpha). */
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
	guint32 *o = (guint32 *)cairo_image_surface_get_data(out);
	int ostride = cairo_image_surface_get_stride(out) / 4;
	for (int j = 0; j < H; j++)
		for (int i = 0; i < W; i++) {
			int sj = j - 8;                      /* falling a little below it */
			guint32 v = sj >= 0 && sj < H ? px[sj * stride + i] & 255 : 0;
			o[j * ostride + i] = (guint32)(v * 150 / 255) << 24;
		}
	cairo_surface_mark_dirty(out);
	cairo_surface_destroy(m);
	cr = cairo_create(out);
	cairo_translate(cr, SHADOW_M, SHADOW_M);
	gdk_cairo_region(cr, shape);                 /* (the shape is in the window's own terms) */
	cairo_clip(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_surface(cr, win, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	return out;
}

/* A window, as a picture. With the compositor, its own picture (all of it, even what
 * other windows cover) with a shadow on a transparent ground; without one, the frame
 * as it is on the screen, cut to its rounded shape. */
static cairo_surface_t *window_shot(PickWin *p, cairo_surface_t *frozen)
{
	GdkRectangle r = p->r;
	GdkRectangle onscreen = r;
	GdkRectangle screen = {0, 0, SW, SH};
	if (!gdk_rectangle_intersect(&onscreen, &screen, &onscreen))
		return NULL;
	cairo_region_t *shape = shape_region(p->w, ShapeBounding, &r);
	cairo_region_translate(shape, -r.x, -r.y);
	cairo_surface_t *img = NULL;
	int ev, er;
	if (gdk_screen_is_composited(gdk_screen_get_default()) && XCompositeQueryExtension(dpy, &ev, &er)) {
		XWindowAttributes a;
		GdkDisplay *gd = gdk_display_get_default();
		gdk_x11_display_error_trap_push(gd);
		Pixmap pm = XGetWindowAttributes(dpy, p->w, &a) ? XCompositeNameWindowPixmap(dpy, p->w) : None;
		XSync(dpy, False);
		if (gdk_x11_display_error_trap_pop(gd))
			pm = None;
		if (pm) {
			cairo_surface_t *xs = cairo_xlib_surface_create(dpy, pm, a.visual, a.width, a.height);
			img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, a.width, a.height);
			cairo_t *cr = cairo_create(img);
			cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
			cairo_set_source_surface(cr, xs, 0, 0);
			cairo_paint(cr);
			cairo_destroy(cr);
			cairo_surface_destroy(xs);
			gdk_x11_display_error_trap_push(gd);
			XFreePixmap(dpy, pm);
			gdk_x11_display_error_trap_pop_ignored(gd);
			if (a.depth != 32) {
				/* An opaque window: no alpha to trust in its picture. */
				cairo_surface_t *opaque = cairo_image_surface_create(CAIRO_FORMAT_RGB24, a.width, a.height);
				cr = cairo_create(opaque);
				cairo_set_source_surface(cr, img, 0, 0);
				cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
				cairo_paint(cr);
				cairo_destroy(cr);
				cairo_surface_destroy(img);
				img = opaque;
			}
			cairo_surface_t *out = with_shadow(img, shape);
			cairo_surface_destroy(img);
			cairo_region_destroy(shape);
			return out;
		}
	}
	/* The frame as it shows: cut from the screen as it was, outside its shape clear. */
	img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, r.width, r.height);
	cairo_t *cr = cairo_create(img);
	gdk_cairo_region(cr, shape);
	cairo_clip(cr);
	if (frozen)
		cairo_set_source_surface(cr, frozen, -r.x, -r.y);
	else {
		cairo_surface_t *now = grab_screen(0, 0, SW, SH);
		cairo_set_source_surface(cr, now, -r.x, -r.y);
		cairo_surface_destroy(now);
	}
	cairo_paint(cr);
	cairo_destroy(cr);
	cairo_region_destroy(shape);
	return img;
}

/* ------------------------------------------- Picking a part or a window (4) -- */

enum { PICK_REGION, PICK_WINDOW };
static void tb_close(void);
static void tb_act(void);

static struct {
	GtkWidget *win;
	cairo_surface_t *shot;          /* the screen as it was (an image) */
	cairo_surface_t *server;        /* the same, kept on the X server: quick to draw again */
	int mode;
	gboolean clip;                  /* Control: to the clipboard */
	gboolean toolbar;               /* the toolbar's: a selection that stays, to adjust */
	gboolean recording;             /* (toolbar) a part to record, not to capture */
	gboolean dragging, have;
	int grip;                       /* what is being dragged: -1 a new one, 0-7 a handle, 8 all of it */
	double ax, ay, bx, by;          /* the selection's corners, as dragged */
	double gx, gy;                  /* where a move or resize started */
	GdkRectangle orig;
	double px, py;                  /* the pointer */
	GArray *wins;
	int hover;
	GdkCursor *cross, *camera;
} pk;

static void pick_rect(GdkRectangle *r)
{
	r->x = (int)floor(MIN(pk.ax, pk.bx));
	r->y = (int)floor(MIN(pk.ay, pk.by));
	r->width = (int)ceil(MAX(pk.ax, pk.bx)) - r->x;
	r->height = (int)ceil(MAX(pk.ay, pk.by)) - r->y;
}

/* The little label of the selection's size, by the pointer (or under the selection). */
static void readout_box(GdkRectangle *box)
{
	GdkRectangle r;
	pick_rect(&r);
	int x = (int)pk.px + 16, y = (int)pk.py + 16;
	if (!pk.dragging && pk.toolbar) {
		x = r.x + r.width / 2 - 40;
		y = r.y + r.height + 10;
	}
	if (x + 96 > SW) x = (int)pk.px - 104;
	if (y + 26 > SH) y = (int)pk.py - 34;
	*box = (GdkRectangle){x, y, 96, 26};
}

static void pick_handles(GdkRectangle *r, double hx[8], double hy[8])
{
	double xs[3] = {r->x, r->x + r->width / 2.0, r->x + r->width};
	double ys[3] = {r->y, r->y + r->height / 2.0, r->y + r->height};
	int k = 0;
	for (int j = 0; j < 3; j++)
		for (int i = 0; i < 3; i++)
			if (i != 1 || j != 1) {
				hx[k] = xs[i];
				hy[k] = ys[j];
				k++;
			}
}

static gboolean pick_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)w; (void)u;
	cairo_set_source_surface(cr, pk.server, 0, 0);
	cairo_paint(cr);
	GdkRectangle r;
	pick_rect(&r);
	if (pk.mode == PICK_WINDOW) {
		if (pk.hover >= 0) {
			PickWin *p = &g_array_index(pk.wins, PickWin, pk.hover);
			gdk_cairo_region(cr, p->hit);
			cairo_set_source_rgba(cr, .30, .58, 1, .34);
			cairo_fill(cr);
		}
		return TRUE;
	}
	if (pk.toolbar && pk.have) {
		/* The rest of the screen dimmed; the part kept bright, dashed round, with handles. */
		cairo_rectangle(cr, 0, 0, SW, SH);
		cairo_rectangle(cr, r.x, r.y, r.width, r.height);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
		cairo_set_source_rgba(cr, 0, 0, 0, .38);
		cairo_fill(cr);
		cairo_set_fill_rule(cr, CAIRO_FILL_RULE_WINDING);
		double dash[] = {4, 3};
		cairo_set_line_width(cr, 1);
		cairo_set_source_rgba(cr, 1, 1, 1, .95);
		cairo_set_dash(cr, dash, 2, 0);
		cairo_rectangle(cr, r.x + .5, r.y + .5, r.width - 1, r.height - 1);
		cairo_stroke(cr);
		cairo_set_dash(cr, NULL, 0, 0);
		double hx[8], hy[8];
		pick_handles(&r, hx, hy);
		for (int i = 0; i < 8; i++) {
			cairo_arc(cr, hx[i], hy[i], 4.5, 0, 2 * G_PI);
			cairo_set_source_rgb(cr, 1, 1, 1);
			cairo_fill_preserve(cr);
			cairo_set_source_rgba(cr, 0, 0, 0, .45);
			cairo_stroke(cr);
		}
	} else if (pk.dragging) {
		cairo_rectangle(cr, r.x, r.y, r.width, r.height);
		cairo_set_source_rgba(cr, .55, .55, .58, .30);
		cairo_fill(cr);
		cairo_rectangle(cr, r.x + .5, r.y + .5, r.width - 1, r.height - 1);
		cairo_set_source_rgba(cr, 1, 1, 1, .85);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
	}
	if (pk.dragging || (pk.toolbar && pk.have)) {
		GdkRectangle b;
		readout_box(&b);
		g_autofree char *t = g_strdup_printf("%d × %d", r.width, r.height);
		PangoLayout *l = gtk_widget_create_pango_layout(w, NULL);
		PangoFontDescription *f = pango_font_description_from_string("Inter 10");
		pango_layout_set_font_description(l, f);
		pango_font_description_free(f);
		pango_layout_set_text(l, t, -1);
		int lw, lh;
		pango_layout_get_pixel_size(l, &lw, &lh);
		double bw = lw + 16;
		rounded(cr, b.x, b.y, bw, b.height, 6);
		cairo_set_source_rgba(cr, .1, .1, .11, .8);
		cairo_fill(cr);
		cairo_move_to(cr, b.x + 8, b.y + (b.height - lh) / 2.0);
		cairo_set_source_rgb(cr, 1, 1, 1);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
	return TRUE;
}

/* Draw again only where something changed: the selection's old and new places and the
 * label's, or the old and new windows under the pointer. */
static void pick_damage(GdkRectangle *before_sel, GdkRectangle *before_box, int before_hover)
{
	GdkRectangle r, b;
	pick_rect(&r);
	readout_box(&b);
	b.width += 140;
	if (pk.mode == PICK_WINDOW) {
		int hs[2] = {before_hover, pk.hover};
		for (int i = 0; i < 2; i++)
			if (hs[i] >= 0) {
				GdkRectangle q = g_array_index(pk.wins, PickWin, hs[i]).r;
				gtk_widget_queue_draw_area(pk.win, q.x, q.y, q.width, q.height);
			}
		return;
	}
	if (pk.toolbar) {
		gtk_widget_queue_draw(pk.win);     /* the dimming moves with it */
		return;
	}
	GdkRectangle all[] = {*before_sel, r, *before_box, b};
	for (int i = 0; i < 4; i++)
		gtk_widget_queue_draw_area(pk.win, all[i].x - 8, all[i].y - 8, all[i].width + 16, all[i].height + 16);
}

static void pick_close(void)
{
	if (!pk.win)
		return;
	grab_release();
	gtk_widget_destroy(pk.win);
	pk.win = NULL;
	g_clear_pointer(&pk.shot, cairo_surface_destroy);
	g_clear_pointer(&pk.server, cairo_surface_destroy);
	g_clear_pointer(&pk.wins, g_array_unref);
	g_clear_object(&pk.cross);
	g_clear_object(&pk.camera);
}

static void pick_grab(void)
{
	if (!pk.win)
		return;
	GdkCursor *c = pk.mode == PICK_WINDOW ? pk.camera : pk.toolbar ? NULL : pk.cross;
	grab_hold(pk.win, c, TRUE);
}

static int pick_window_at(double x, double y)
{
	for (guint i = 0; pk.wins && i < pk.wins->len; i++)
		if (cairo_region_contains_point(g_array_index(pk.wins, PickWin, i).hit, (int)x, (int)y))
			return i;
	return -1;
}

static void pick_set_mode(int mode)
{
	pk.mode = mode;
	pk.hover = mode == PICK_WINDOW ? pick_window_at(pk.px, pk.py) : -1;
	gdk_window_set_cursor(gtk_widget_get_window(pk.win), mode == PICK_WINDOW ? pk.camera : pk.toolbar ? NULL : pk.cross);
	pick_grab();
	gtk_widget_queue_draw(pk.win);
}

/* The camera the pointer becomes over windows. */
static GdkCursor *camera_cursor(void)
{
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 32, 32);
	cairo_t *cr = cairo_create(s);
	for (int pass = 0; pass < 2; pass++) {
		/* A white outline first, then the black body, so it shows on anything. */
		cairo_set_line_width(cr, pass ? 0 : 3);
		cairo_set_source_rgb(cr, pass ? .1 : 1, pass ? .1 : 1, pass ? .11 : 1);
		rounded(cr, 4, 10, 24, 16, 3);
		cairo_move_to(cr, 11, 10);
		cairo_line_to(cr, 13, 6.5);
		cairo_line_to(cr, 19, 6.5);
		cairo_line_to(cr, 21, 10);
		cairo_close_path(cr);
		if (pass)
			cairo_fill(cr);
		else
			cairo_stroke(cr);
	}
	cairo_arc(cr, 16, 18, 5, 0, 2 * G_PI);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_fill(cr);
	cairo_arc(cr, 16, 18, 3, 0, 2 * G_PI);
	cairo_set_source_rgb(cr, .1, .1, .11);
	cairo_fill(cr);
	cairo_destroy(cr);
	GdkCursor *c = gdk_cursor_new_from_surface(gdk_display_get_default(), s, 16, 18);
	cairo_surface_destroy(s);
	return c;
}

static void pick_finish_region(gboolean clip)
{
	GdkRectangle r;
	pick_rect(&r);
	GdkRectangle screen = {0, 0, SW, SH};
	gdk_rectangle_intersect(&r, &screen, &r);
	cairo_surface_t *img = NULL;
	if (r.width >= 2 && r.height >= 2) {
		img = cairo_image_surface_create(CAIRO_FORMAT_RGB24, r.width, r.height);
		cairo_t *cr = cairo_create(img);
		cairo_set_source_surface(cr, pk.shot, -r.x, -r.y);
		cairo_paint(cr);
		cairo_destroy(cr);
	}
	pick_close();
	shot_deliver(img, clip);
}

static void pick_finish_window(gboolean clip)
{
	if (pk.hover < 0)
		return;
	PickWin *p = &g_array_index(pk.wins, PickWin, pk.hover);
	cairo_surface_t *img = window_shot(p, pk.shot);
	gboolean toolbar = pk.toolbar;
	pick_close();
	if (toolbar)
		tb_close();
	shot_deliver(img, clip);
}

static int pick_grip_at(double x, double y)
{
	GdkRectangle r;
	pick_rect(&r);
	double hx[8], hy[8];
	pick_handles(&r, hx, hy);
	for (int i = 0; i < 8; i++)
		if (fabs(x - hx[i]) <= 7 && fabs(y - hy[i]) <= 7)
			return i;
	if (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height)
		return 8;
	return -1;
}

static gboolean tb_press(GtkWidget *w, GdkEventButton *e, gpointer u);
static gboolean tb_release(GtkWidget *w, GdkEventButton *e, gpointer u);
static gboolean tb_motion(GtkWidget *w, GdkEventMotion *e, gpointer u);
static gboolean tb_at(double xr, double yr, double *tx, double *ty);
static void tb_raise(void);

/* A click meant for the toolbar that came to the picking window instead (it was below
 * it for a moment: on a G4 the picking window can take a while to set up): given to the
 * toolbar, with the toolbar's own coordinates, and the toolbar put back on top. Without
 * this, in Capture Selected Window, that click took a picture of the window under it. */
static gboolean pick_to_toolbar(GdkEvent *e)
{
	double xr, yr, tx, ty;
	if (!pk.toolbar || !gdk_event_get_root_coords(e, &xr, &yr) || !tb_at(xr, yr, &tx, &ty))
		return FALSE;
	GdkEvent *c = gdk_event_copy(e);
	if (c->type == GDK_MOTION_NOTIFY) {
		c->motion.x = tx;
		c->motion.y = ty;
		tb_motion(NULL, &c->motion, NULL);
	} else {
		c->button.x = tx;
		c->button.y = ty;
		if (c->type == GDK_BUTTON_RELEASE)
			tb_release(NULL, &c->button, NULL);
		else
			tb_press(NULL, &c->button, NULL);
	}
	gdk_event_free(c);
	tb_raise();
	return TRUE;
}

static gboolean pick_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (pick_to_toolbar((GdkEvent *)e))
		return TRUE;
	if (e->type != GDK_BUTTON_PRESS)
		return TRUE;
	if (e->button == 3 && !pk.toolbar) {
		pick_close();
		return TRUE;
	}
	if (e->button != 1)
		return TRUE;
	if (pk.mode == PICK_WINDOW) {
		pick_finish_window(pk.clip || (e->state & GDK_CONTROL_MASK));
		return TRUE;
	}
	pk.px = e->x;
	pk.py = e->y;
	pk.grip = pk.toolbar && pk.have ? pick_grip_at(e->x, e->y) : -1;
	pk.dragging = TRUE;
	pick_rect(&pk.orig);
	pk.gx = e->x;
	pk.gy = e->y;
	if (pk.grip < 0) {
		pk.ax = pk.bx = e->x;
		pk.ay = pk.by = e->y;
	}
	gtk_widget_queue_draw(pk.win);
	return TRUE;
}

static gboolean pick_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)w; (void)u;
	if (!pk.dragging && pick_to_toolbar((GdkEvent *)e))
		return TRUE;
	GdkRectangle sel, box;
	pick_rect(&sel);
	readout_box(&box);
	int hover = pk.hover;
	pk.px = e->x;
	pk.py = e->y;
	if (pk.mode == PICK_WINDOW) {
		pk.hover = pick_window_at(e->x, e->y);
		if (pk.hover != hover)
			pick_damage(&sel, &box, hover);
		return TRUE;
	}
	if (!pk.dragging) {
		if (pk.toolbar && pk.have) {
			/* The pointer says what a drag would do: move, resize, or start again. */
			static const char *names[] = {"nw-resize", "n-resize", "ne-resize", "w-resize", "e-resize",
						      "sw-resize", "s-resize", "se-resize", "move"};
			int g = pick_grip_at(e->x, e->y);
			g_autoptr(GdkCursor) c = g >= 0 ? gdk_cursor_new_from_name(gdk_display_get_default(), names[g]) : NULL;
			gdk_window_set_cursor(gtk_widget_get_window(pk.win), c ? c : pk.cross);
		}
		return TRUE;
	}
	double dx = e->x - pk.gx, dy = e->y - pk.gy;
	GdkRectangle o = pk.orig;
	if (pk.grip < 0) {
		pk.bx = CLAMP(e->x, 0, SW);
		pk.by = CLAMP(e->y, 0, SH);
	} else if (pk.grip == 8) {
		double x = CLAMP(o.x + dx, 0, SW - o.width), y = CLAMP(o.y + dy, 0, SH - o.height);
		pk.ax = x; pk.ay = y; pk.bx = x + o.width; pk.by = y + o.height;
	} else {
		/* Handles: 0 1 2 across the top, 3 4 the sides, 5 6 7 across the bottom. */
		double l = o.x, t = o.y, r = o.x + o.width, b = o.y + o.height;
		int g = pk.grip;
		if (g == 0 || g == 3 || g == 5) l = CLAMP(l + dx, 0, r - 8);
		if (g == 2 || g == 4 || g == 7) r = CLAMP(r + dx, l + 8, SW);
		if (g <= 2) t = CLAMP(t + dy, 0, b - 8);
		if (g >= 5) b = CLAMP(b + dy, t + 8, SH);
		pk.ax = l; pk.ay = t; pk.bx = r; pk.by = b;
	}
	pick_damage(&sel, &box, hover);
	return TRUE;
}

static gboolean pick_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (!pk.dragging && pick_to_toolbar((GdkEvent *)e))
		return TRUE;
	if (e->button != 1 || !pk.dragging)
		return TRUE;
	pk.dragging = FALSE;
	GdkRectangle r;
	pick_rect(&r);
	if (pk.toolbar) {
		if (r.width < 8 || r.height < 8) {
			/* A click, not a drag: the selection stays as it was. */
			pk.ax = pk.orig.x; pk.ay = pk.orig.y;
			pk.bx = pk.orig.x + pk.orig.width; pk.by = pk.orig.y + pk.orig.height;
		}
		pk.have = TRUE;
		pick_rect(&cap.last);
		gtk_widget_queue_draw(pk.win);
		return TRUE;
	}
	if (r.width < 3 || r.height < 3) {
		pick_close();                   /* a click without a drag: nothing taken */
		return TRUE;
	}
	pick_finish_region(pk.clip || (e->state & GDK_CONTROL_MASK));
	return TRUE;
}

static gboolean pick_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Escape) {
		gboolean toolbar = pk.toolbar;
		pick_close();
		if (toolbar)
			tb_close();
	} else if (e->keyval == GDK_KEY_space && !pk.toolbar && !pk.dragging) {
		pick_set_mode(pk.mode == PICK_WINDOW ? PICK_REGION : PICK_WINDOW);
	} else if ((e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter) && pk.toolbar) {
		tb_act();
	} else if (e->keyval == GDK_KEY_Control_L || e->keyval == GDK_KEY_Control_R) {
		pk.clip = TRUE;
	}
	return TRUE;
}

/* The picking window: the screen as it was, held still, over everything. */
static void pick_open(int mode, gboolean clip, cairo_surface_t *frozen, gboolean toolbar)
{
	pick_close();
	pk.shot = frozen ? cairo_surface_reference(frozen) : grab_screen(0, 0, SW, SH);
	pk.mode = mode;
	pk.clip = clip;
	pk.toolbar = toolbar;
	pk.dragging = FALSE;
	pk.hover = -1;
	pk.wins = windows_now();
	pk.cross = gdk_cursor_new_from_name(gdk_display_get_default(), "crosshair");
	pk.camera = camera_cursor();
	pk.have = toolbar;
	if (toolbar) {
		GdkRectangle r = cap.remember && cap.last.width ? cap.last : (GdkRectangle){SW / 4, SH / 4, SW / 2, SH / 2};
		pk.ax = r.x; pk.ay = r.y; pk.bx = r.x + r.width; pk.by = r.y + r.height;
	}
	Window rr, cc;
	int rx = 0, ry = 0, wx, wy;
	unsigned int mask;
	XQueryPointer(dpy, root, &rr, &cc, &rx, &ry, &wx, &wy, &mask);
	pk.px = rx - MX;          /* (the picking window's own terms: it covers the main display) */
	pk.py = ry - MY;
	if (mode == PICK_WINDOW)
		pk.hover = pick_window_at(pk.px, pk.py);

	pk.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_window_move(GTK_WINDOW(pk.win), MX, MY);
	gtk_window_set_default_size(GTK_WINDOW(pk.win), SW, SH);
	gtk_widget_set_app_paintable(pk.win, TRUE);
	gtk_widget_add_events(pk.win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
					      GDK_KEY_PRESS_MASK | GDK_KEY_RELEASE_MASK);
	g_signal_connect(pk.win, "draw", G_CALLBACK(pick_draw), NULL);
	g_signal_connect(pk.win, "button-press-event", G_CALLBACK(pick_press), NULL);
	g_signal_connect(pk.win, "button-release-event", G_CALLBACK(pick_release), NULL);
	g_signal_connect(pk.win, "motion-notify-event", G_CALLBACK(pick_motion), NULL);
	g_signal_connect(pk.win, "key-press-event", G_CALLBACK(pick_key), NULL);
	gtk_widget_realize(pk.win);
	GdkWindow *gw = gtk_widget_get_window(pk.win);
	pk.server = gdk_window_create_similar_surface(gw, CAIRO_CONTENT_COLOR, SW, SH);
	cairo_t *cr = cairo_create(pk.server);
	cairo_set_source_surface(cr, pk.shot, 0, 0);
	cairo_paint(cr);
	cairo_destroy(cr);
	gdk_window_set_cursor(gw, mode == PICK_WINDOW ? pk.camera : toolbar ? NULL : pk.cross);
	gtk_widget_show(pk.win);
	pick_grab();
}

/* -------------------------------------------------------------- Recording -- */

/* A recording, once it's stopped: its ffmpeg finishing, then (on a G4, for anything big)
 * made into MPEG-4 in the background. A job of its own, so another recording can start
 * while it saves, and with a notification that shows how far it's got. */
typedef struct {
	char *file, *part, *raw;         /* the .mp4 to end with; where ffmpeg writes it; the raw one */
	cairo_surface_t *first;          /* the first frame, for its picture */
	int fps;
	gboolean later, boost;
	gint64 duration_us;              /* how long it is */
	guint note;                      /* its notification */
	gint64 noted_at;
	int pct;
	GString *err;                    /* ffmpeg's last words */
} RecJob;

static struct {
	GPid pid;
	gboolean on, stopping;           /* recording; stopped, ffmpeg finishing */
	RecJob *job;                     /* what it's recording into */
	gint64 started;
	guint tick, poll;
	gboolean was_down;
	GtkWidget *menubar;              /* the menu bar's right-hand items: the stop pill goes left of them */
} rec;

static gboolean mic_boost(const char *dev);
static const char *cap_mic(void);
static void tb_meter_stop(void);

/* Everything the recorder does, said on stderr (the session's log, ~/.cache/g4linux). */
static void rec_log(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void rec_log(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *m = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_printerr("g4-shell: recording: %s\n", m);
}

/* A ring where the pointer clicked, growing and fading: drawn on the screen, so it's in
 * the recording. It takes no clicks itself. */
typedef struct { GtkWidget *win; int step; } Ring;
#define RING 56

static gboolean ring_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	Ring *r = u;
	gboolean glass = gdk_screen_is_composited(gtk_widget_get_screen(w));
	double t = r->step / 12.0, rad = 9 + 15 * t;
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_arc(cr, RING / 2.0, RING / 2.0, rad, 0, 2 * G_PI);
	cairo_set_line_width(cr, 4);
	cairo_set_source_rgba(cr, .15, .15, .16, glass ? .75 * (1 - t * .8) : 1);
	cairo_stroke(cr);
	return TRUE;
}

static void ring_shape(Ring *r)
{
	if (gdk_screen_is_composited(gtk_widget_get_screen(r->win)))
		return;
	/* Without the compositor: the window is the ring. */
	double t = r->step / 12.0, rad = 9 + 15 * t;
	cairo_region_t *reg = cairo_region_create();
	for (int y = 0; y < RING; y++) {
		double dy = y + .5 - RING / 2.0;
		double ro = rad + 2, ri = rad - 2;
		if (fabs(dy) >= ro)
			continue;
		double xo = sqrt(ro * ro - dy * dy), xi = fabs(dy) < ri ? sqrt(ri * ri - dy * dy) : 0;
		cairo_rectangle_int_t a = {(int)(RING / 2.0 - xo), y, (int)(xo - xi) + 1, 1};
		cairo_rectangle_int_t b = {(int)(RING / 2.0 + xi), y, (int)(xo - xi) + 1, 1};
		cairo_region_union_rectangle(reg, &a);
		cairo_region_union_rectangle(reg, &b);
	}
	gdk_window_shape_combine_region(gtk_widget_get_window(r->win), reg, 0, 0);
	cairo_region_destroy(reg);
}

static gboolean ring_step(gpointer u)
{
	Ring *r = u;
	if (++r->step > 12) {
		gtk_widget_destroy(r->win);
		g_free(r);
		return G_SOURCE_REMOVE;
	}
	ring_shape(r);
	gtk_widget_queue_draw(r->win);
	return G_SOURCE_CONTINUE;
}

static void ring_show(int x, int y)
{
	Ring *r = g_new0(Ring, 1);
	r->win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(r->win, TRUE);
	GdkScreen *s = gtk_widget_get_screen(r->win);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(r->win, gdk_screen_get_rgba_visual(s));
	gtk_window_set_default_size(GTK_WINDOW(r->win), RING, RING);
	gtk_window_move(GTK_WINDOW(r->win), x - RING / 2, y - RING / 2);
	g_signal_connect(r->win, "draw", G_CALLBACK(ring_draw), r);
	gtk_widget_realize(r->win);
	cairo_region_t *none = cairo_region_create();
	gdk_window_input_shape_combine_region(gtk_widget_get_window(r->win), none, 0, 0);
	cairo_region_destroy(none);
	ring_shape(r);
	gtk_widget_show(r->win);
	g_timeout_add(25, ring_step, r);
}

/* The pointer's buttons, looked at thirty times a second while recording: a press
 * shows a ring. (No extension needed; a click is longer than a thirtieth.) */
static gboolean rec_poll(gpointer u)
{
	(void)u;
	Window r, c;
	int rx, ry, wx, wy;
	unsigned int mask = 0;
	XQueryPointer(dpy, root, &r, &c, &rx, &ry, &wx, &wy, &mask);
	gboolean down = (mask & (Button1Mask | Button2Mask | Button3Mask)) != 0;
	if (down && !rec.was_down)
		ring_show(rx, ry);
	rec.was_down = down;
	return G_SOURCE_CONTINUE;
}

/* ---- The stop button: a red pill in the menu bar, left of its other items ----
 * A little window of its own over the menu bar, so however many items the bar has at
 * 1024 wide, it can't be pushed off. Its stop square and the time; a click anywhere on
 * it stops the recording (so does Command-Control-Escape). */
#define PILL_H 18             /* (two pixels clear above and below, in the 22-pixel bar) */
static struct {
	GtkWidget *win;
	int w;
	gboolean hot, down;
	char *text;
} stopper;

static void rec_stop(void);

static gboolean stopper_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	gboolean glass = gdk_screen_is_composited(gtk_widget_get_screen(w));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	rounded(cr, 0, 0, stopper.w, PILL_H, PILL_H / 2.0);
	double k = stopper.down ? .80 : stopper.hot ? 1.08 : 1;
	cairo_set_source_rgba(cr, MIN(1, .96 * k), .24 * k, .21 * k, glass ? .95 : 1);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	rounded(cr, 9, (PILL_H - 9) / 2.0, 9, 9, 2);
	cairo_fill(cr);
	PangoLayout *l = gtk_widget_create_pango_layout(w, stopper.text ? stopper.text : "");
	PangoFontDescription *fd = pango_font_description_from_string("Inter SemiBold 9");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_move_to(cr, 24, (PILL_H - lh) / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static gboolean stopper_cross(GtkWidget *w, GdkEventCrossing *e, gpointer u)
{
	(void)u;
	stopper.hot = e->type == GDK_ENTER_NOTIFY;
	if (!stopper.hot)
		stopper.down = FALSE;
	gtk_widget_queue_draw(w);
	return FALSE;
}

static gboolean stopper_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->button == 1 && e->type == GDK_BUTTON_PRESS) {
		stopper.down = TRUE;
		gtk_widget_queue_draw(w);
	}
	return TRUE;
}

static gboolean stopper_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	gboolean was = stopper.down;
	stopper.down = FALSE;
	gtk_widget_queue_draw(w);
	if (e->button == 1 && was && e->x >= 0 && e->y >= 0 && e->x < stopper.w && e->y < PILL_H) {
		rec_log("stop asked for (the menu bar's button)");
		rec_stop();
	}
	return TRUE;
}

/* Its size and place: the time's width, just left of the menu bar's right-hand items. */
static void stopper_place(void)
{
	if (!stopper.win)
		return;
	PangoLayout *l = gtk_widget_create_pango_layout(stopper.win, stopper.text ? stopper.text : "");
	PangoFontDescription *fd = pango_font_description_from_string("Inter SemiBold 9");
	pango_layout_set_font_description(l, fd);
	pango_font_description_free(fd);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	g_object_unref(l);
	int w = 24 + MAX(lw, 26) + 10;
	int right = SW - 300;
	if (rec.menubar && gtk_widget_get_realized(rec.menubar)) {
		/* Where the right-hand items start, in the menu bar's window (at 0, 0). */
		GtkWidget *top = gtk_widget_get_toplevel(rec.menubar);
		int tx = 0, ty = 0, ox = 0, oy = 0;
		gtk_widget_translate_coordinates(rec.menubar, top, 0, 0, &tx, &ty);
		gdk_window_get_origin(gtk_widget_get_window(top), &ox, &oy);
		right = ox + tx - MX;
	}
	int x = MX + CLAMP(right - w - 6, 4, SW - w - 4);
	if (w != stopper.w) {
		stopper.w = w;
		gtk_widget_set_size_request(stopper.win, w, PILL_H);
		gtk_window_resize(GTK_WINDOW(stopper.win), w, PILL_H);
		if (gtk_widget_get_realized(stopper.win) && !gdk_screen_is_composited(gtk_widget_get_screen(stopper.win)))
			cut(gtk_widget_get_window(stopper.win), w, PILL_H, PILL_H / 2);
	}
	gtk_window_move(GTK_WINDOW(stopper.win), x, MY + (BAR - PILL_H) / 2);
	gtk_widget_queue_draw(stopper.win);
}

static void stopper_show(const char *text)
{
	g_free(stopper.text);
	stopper.text = g_strdup(text);
	if (!stopper.win) {
		stopper.win = gtk_window_new(GTK_WINDOW_POPUP);
		gtk_widget_set_app_paintable(stopper.win, TRUE);
		GdkScreen *s = gtk_widget_get_screen(stopper.win);
		if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
			gtk_widget_set_visual(stopper.win, gdk_screen_get_rgba_visual(s));
		gtk_widget_set_tooltip_text(stopper.win, "Stop Recording (Command-Control-Escape)");
		gtk_widget_add_events(stopper.win, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_ENTER_NOTIFY_MASK |
							GDK_LEAVE_NOTIFY_MASK);
		g_signal_connect(stopper.win, "draw", G_CALLBACK(stopper_draw), NULL);
		g_signal_connect(stopper.win, "enter-notify-event", G_CALLBACK(stopper_cross), NULL);
		g_signal_connect(stopper.win, "leave-notify-event", G_CALLBACK(stopper_cross), NULL);
		g_signal_connect(stopper.win, "button-press-event", G_CALLBACK(stopper_press), NULL);
		g_signal_connect(stopper.win, "button-release-event", G_CALLBACK(stopper_release), NULL);
		gtk_widget_realize(stopper.win);
		stopper.w = 0;
	}
	stopper_place();
	gtk_widget_show(stopper.win);
	gdk_window_raise(gtk_widget_get_window(stopper.win));
}

static void stopper_hide(void)
{
	if (stopper.win)
		gtk_widget_destroy(stopper.win);
	stopper.win = NULL;
	stopper.hot = stopper.down = FALSE;
}

static gboolean rec_tick(gpointer u)
{
	(void)u;
	if (!rec.on || rec.stopping) {
		rec.tick = 0;
		return G_SOURCE_REMOVE;
	}
	gint64 s = (g_get_monotonic_time() - rec.started) / G_USEC_PER_SEC;
	g_autofree char *t = g_strdup_printf("%d:%02d", (int)(s / 60), (int)(s % 60));
	if (g_strcmp0(t, stopper.text))
		stopper_show(t);
	return G_SOURCE_CONTINUE;
}

/* The encoding into MPEG-4: what a G4 can keep up with. A key frame each 10 s, no
 * B-frames (they cost a second look at each frame), quality 5 on ffmpeg's 2-31 scale:
 * sharp enough for text. Sound: AAC, mono, 64 kbit/s. */
static void rec_video_args(GPtrArray *a, int fps)
{
	const char *v[] = {"-c:v", "mpeg4", "-q:v", "5", "-bf", "0", "-mbd", "simple", "-pix_fmt", "yuv420p", "-threads", "1"};
	for (guint i = 0; i < G_N_ELEMENTS(v); i++)
		g_ptr_array_add(a, g_strdup(v[i]));
	g_ptr_array_add(a, g_strdup("-g"));
	g_ptr_array_add(a, g_strdup_printf("%d", fps * 10));
}
/* The built-in microphone's gain. The PowerBooks' sound chips (snd-powermac's Snapper,
 * Tumbler..., snd-aoa's) have no capture gain in Linux, and their microphone records some
 * 25-30 dB quieter than speech should be (speech near -45 dBFS, its peaks near -30, on a
 * 12-inch). So the sound is raised 20 dB, and a limiter stops a loud moment clipping. On
 * a G4 that costs about 0.3% of the processor (measured on a PC with SIMD off, scaled):
 * ffmpeg's dynaudnorm, which follows the level as Voice Memos does, costs 2.5% and raises
 * the hiss between words; a fixed gain doesn't. A USB microphone is left as it is.
 * (The mixer's "Mic" control is the microphone played back through the speakers: it's
 * never touched here, or the speakers would howl.) */
#define MIC_GAIN "volume=20dB,alimiter=limit=0.9:level=false"
#define MIC_GAIN_FACTOR 10.0            /* 20 dB, for the meter */

static void rec_audio_args(GPtrArray *a, gboolean boost)
{
	if (boost) {
		g_ptr_array_add(a, g_strdup("-af"));
		g_ptr_array_add(a, g_strdup(MIC_GAIN));
	}
	const char *v[] = {"-c:a", "aac", "-b:a", "64k", "-ac", "1"};
	for (guint i = 0; i < G_N_ELEMENTS(v); i++)
		g_ptr_array_add(a, g_strdup(v[i]));
}

/* ---- Saving ---- */

static void rec_job_free(RecJob *j)
{
	g_free(j->file);
	g_free(j->part);
	g_free(j->raw);
	if (j->first)
		cairo_surface_destroy(j->first);
	if (j->err)
		g_string_free(j->err, TRUE);
	g_free(j);
}

static char *rec_job_error(RecJob *j)
{
	if (!j->err || !j->err->len)
		return g_strdup("");
	g_auto(GStrv) lines = g_strsplit(g_strstrip(j->err->str), "\n", -1);
	guint n = g_strv_length(lines);
	return n ? g_strdup(lines[n - 1]) : g_strdup("");
}

/* Its first frame, small, for the notification's picture. */
static GdkPixbuf *rec_picture(RecJob *j)
{
	if (!j->first)
		return NULL;
	int w = cairo_image_surface_get_width(j->first), h = cairo_image_surface_get_height(j->first);
	double k = 80.0 / MAX(w, h);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, MAX(1, (int)(w * k)), MAX(1, (int)(h * k)));
	cairo_t *cr = cairo_create(s);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, j->first, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
	cairo_paint(cr);
	cairo_destroy(cr);
	GdkPixbuf *p = gdk_pixbuf_get_from_surface(s, 0, 0, cairo_image_surface_get_width(s), cairo_image_surface_get_height(s));
	cairo_surface_destroy(s);
	return p;
}

/* The finished recording's notification: Open, Show in Files; a click opens it. */
static void rec_note_act(const char *key, gpointer data)
{
	const char *file = data;
	g_autofree char *q = g_shell_quote(file);
	g_autofree char *cmd = !strcmp(key, "show") ? g_strdup_printf("exec g4-files %s", q)
						    : g_strdup_printf("xdg-open %s || g4-run media vlc %s", q, q);
	run(cmd);
}

static void rec_job_done(RecJob *j, gboolean ok, const char *why)
{
	g_autoptr(GdkPixbuf) pic = rec_picture(j);
	g_autofree char *base = g_path_get_basename(j->file);
	if (ok) {
		rec_log("saved %s", j->file);
		static const char *const actions[] = {"default", "Open", "show", "Show in Files", "open", "Open", NULL};
		j->note = note_send(j->note, "Screenshot", "Screen Recording Saved", base, pic, actions, -1, 8000, rec_note_act,
				    g_strdup(j->file), g_free);
		thumb_saved(j->file);
	} else {
		rec_log("not saved: %s", why && *why ? why : "(ffmpeg said nothing)");
		g_autofree char *say = g_strdup_printf("ffmpeg stopped before it could finish it%s%s", why && *why ? ": " : ".",
						       why && *why ? why : "");
		j->note = note_send(j->note, "Screenshot", "Screen Recording Couldn't Be Saved", say, pic, NULL, -1, 0, NULL, NULL, NULL);
		if (th.file && !g_strcmp0(th.file, j->file))
			thumb_destroy();
	}
	rec_job_free(j);
}

/* ffmpeg's words, line by line: kept for when it fails, and said on stderr. */
typedef struct { RecJob *job; GDataInputStream *in; } RecRead;

static void rec_err_read(GObject *src, GAsyncResult *res, gpointer u)
{
	RecRead *r = u;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL, NULL);
	if (!line) {
		g_object_unref(r->in);
		g_free(r);
		return;
	}
	g_printerr("g4-shell: ffmpeg: %s\n", line);
	if (r->job && r->job->err && r->job->err->len < 8192)
		g_string_append_printf(r->job->err, "%s\n", line);
	g_data_input_stream_read_line_async(r->in, G_PRIORITY_DEFAULT, NULL, rec_err_read, r);
}

static void rec_follow(GSubprocess *p, RecJob *j)
{
	if (!j->err)
		j->err = g_string_new("");
	RecRead *r = g_new0(RecRead, 1);
	r->job = j;
	r->in = g_data_input_stream_new(g_subprocess_get_stderr_pipe(p));
	g_data_input_stream_read_line_async(r->in, G_PRIORITY_DEFAULT, NULL, rec_err_read, r);
}

/* How far the encoding has got (ffmpeg's -progress: out_time_us=...): the notification's
 * bar and the floating picture's, at most twice a second (cheap on a G4). */
static void rec_progress_read(GObject *src, GAsyncResult *res, gpointer u)
{
	RecRead *r = u;
	g_autofree char *line = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(src), res, NULL, NULL);
	if (!line) {
		g_object_unref(r->in);
		g_free(r);
		return;
	}
	RecJob *j = r->job;
	if (g_str_has_prefix(line, "out_time_us=") && j->duration_us > 0) {
		gint64 us = g_ascii_strtoll(line + 12, NULL, 10);
		int pct = (int)CLAMP(us * 100 / j->duration_us, 0, 99);
		gint64 now = g_get_monotonic_time();
		if (pct != j->pct && now - j->noted_at >= 500000) {
			j->pct = pct;
			j->noted_at = now;
			rec_log("saving %d%%", pct);
			note_progress(j->note, pct);
			if (th.file && !g_strcmp0(th.file, j->file)) {
				th.progress = pct;
				if (th.win)
					gtk_widget_queue_draw(th.win);
			}
		}
	}
	g_data_input_stream_read_line_async(r->in, G_PRIORITY_DEFAULT, NULL, rec_progress_read, r);
}

static void rec_encoded(GObject *src, GAsyncResult *res, gpointer u)
{
	RecJob *j = u;
	GSubprocess *p = G_SUBPROCESS(src);
	gboolean ok = g_subprocess_wait_finish(p, res, NULL) && g_subprocess_get_if_exited(p) && g_subprocess_get_exit_status(p) == 0;
	rec_log("made into MPEG-4: %s (exit %d)", ok ? "done" : "failed",
		g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1);
	g_autofree char *why = rec_job_error(j);
	if (ok)
		ok = g_rename(j->part, j->file) == 0;
	else
		g_unlink(j->part);
	if (j->raw)
		g_unlink(j->raw);
	rec_job_done(j, ok, why);
}

/* After a recording made almost raw: the .mp4 made from it, in the background, at the
 * lowest priority, telling how far it's got. */
static void rec_encode_later(RecJob *j)
{
	g_autoptr(GPtrArray) a = g_ptr_array_new_with_free_func(g_free);
	const char *head[] = {"nice", "-n", "19", "ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-nostats",
			      "-progress", "pipe:1", "-y", "-i"};
	for (guint i = 0; i < G_N_ELEMENTS(head); i++)
		g_ptr_array_add(a, g_strdup(head[i]));
	g_ptr_array_add(a, g_strdup(j->raw));
	rec_video_args(a, j->fps);
	rec_audio_args(a, j->boost);         /* (recorded as it came: the gain is added now) */
	g_ptr_array_add(a, g_strdup("-f"));
	g_ptr_array_add(a, g_strdup("mp4"));
	g_ptr_array_add(a, g_strdup(j->part));
	g_ptr_array_add(a, NULL);
	g_autofree char *line = g_strjoinv(" ", (char **)a->pdata);
	rec_log("making it MPEG-4: %s", line);
	GSubprocess *p = g_subprocess_newv((const char *const *)a->pdata,
					   G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, NULL);
	if (!p) {
		rec_job_done(j, FALSE, "ffmpeg is missing");
		return;
	}
	rec_follow(p, j);
	RecRead *r = g_new0(RecRead, 1);
	r->job = j;
	r->in = g_data_input_stream_new(g_subprocess_get_stdout_pipe(p));
	g_data_input_stream_read_line_async(r->in, G_PRIORITY_DEFAULT, NULL, rec_progress_read, r);
	g_subprocess_wait_async(p, NULL, rec_encoded, j);
	g_object_unref(p);
}

/* Stopped (or ffmpeg ended by itself): the recording is now a job of its own. Its picture
 * comes up at once, with "Saving", and a notification with its progress. */
static void rec_job_begin(void)
{
	RecJob *j = rec.job;
	if (!j || j->note)
		return;
	j->duration_us = g_get_monotonic_time() - rec.started;
	thumb_show(j->first, j->file, TRUE);
	g_autoptr(GdkPixbuf) pic = rec_picture(j);
	g_autofree char *base = g_path_get_basename(j->file);
	j->note = note_send(0, "Screenshot", "Saving Screen Recording", base, pic, NULL, 0, 0, NULL, NULL, NULL);
}

static void rec_exited(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)u;
	GSubprocess *p = G_SUBPROCESS(src);
	g_subprocess_wait_finish(p, res, NULL);
	RecJob *j = rec.job;
	/* ffmpeg ends with 255 when it's interrupted, having written its file properly. */
	int code = g_subprocess_get_if_exited(p) ? g_subprocess_get_exit_status(p) : -1;
	gboolean asked = rec.stopping;
	rec_log("ffmpeg ended (exit %d%s)", code, asked ? ", as asked" : ", by itself");
	if (rec.tick)
		g_source_remove(rec.tick);
	if (rec.poll)
		g_source_remove(rec.poll);
	rec.tick = rec.poll = 0;
	rec.on = rec.stopping = FALSE;
	rec.pid = 0;
	rec.job = NULL;
	stopper_hide();
	if (!j)
		return;
	if (!j->note) {
		rec.job = j;                 /* (ended by itself: begin the job here) */
		rec_job_begin();
		rec.job = NULL;
	}
	gboolean ok = (code == 0 || code == 255) && g_file_test(j->later ? j->raw : j->part, G_FILE_TEST_EXISTS);
	g_autofree char *why = rec_job_error(j);
	if (ok && j->later) {
		rec_encode_later(j);
		return;
	}
	if (ok)
		ok = g_rename(j->part, j->file) == 0;
	else {
		if (j->part)
			g_unlink(j->part);
		if (j->raw)
			g_unlink(j->raw);
	}
	rec_job_done(j, ok, why);
}

/* How fast this processor is, in MHz (the G4's "clock" in /proc/cpuinfo). */
G_GNUC_UNUSED static int cpu_mhz(void)
{
	g_autofree char *info = NULL;
	if (!g_file_get_contents("/proc/cpuinfo", &info, NULL, NULL))
		return 0;
	const char *keys[] = {"clock", "cpu MHz"};
	for (guint k = 0; k < G_N_ELEMENTS(keys); k++) {
		for (char *l = strstr(info, keys[k]); l; l = strstr(l + 1, keys[k])) {
			if (l != info && l[-1] != '\n')
				continue;
			char *c = strchr(l, ':');
			if (c)
				return atoi(c + 1);
		}
	}
	return 0;
}

/* How fast to record, and whether this processor can encode MPEG-4 as it goes.
 *
 * Measured on a desktop PC with SIMD off (this ffmpeg has no AltiVec) and scaled to a
 * G4, which does the same work about twelve times slower: MPEG-4 costs about 290 ms a
 * frame of the 12-inch's whole screen on a 1.5 GHz G4 (most of it turning the screen's
 * colours into YUV), QuickTime Animation about 70. So on a G4, MPEG-4 as it records only
 * for a small part (up to 1500 pixels a second per MHz: 450x330 at 15 frames a second
 * at 1.5 GHz); anything bigger is recorded as Animation, at as many frames a second as
 * leave the processor about half free (4500 pixels a second per MHz: 8 a second for the
 * 12-inch's screen at 1.5 GHz, 6 at 1 GHz), and made into MPEG-4 after. A desktop PC
 * keeps up with anything: 15 a second for a part, 10 for the screen, live.
 * Encode=live or later, and Fps=, in the settings say otherwise. */
static void rec_plan(int w, int h, int *fps, gboolean *later)
{
	double px = (double)w * h;
	*fps = px <= 640.0 * 480 ? 15 : 10;
	*later = FALSE;
#if defined(__powerpc__) || defined(__ppc__) || defined(__PPC__)
	int mhz = cpu_mhz();
	double per = mhz > 0 ? mhz : 1000;
	if (px * *fps > per * 1500) {
		*later = TRUE;
		*fps = CLAMP((int)(per * 4500 / px), 5, *fps);
	}
#endif
	if (cap.encode && !strcmp(cap.encode, "live"))
		*later = FALSE;
	else if (cap.encode && !strcmp(cap.encode, "later"))
		*later = TRUE;
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *f = settings_file("screenshot");
	int want = g_key_file_load_from_file(k, f, G_KEY_FILE_NONE, NULL) ? g_key_file_get_integer(k, "Screenshot", "Fps", NULL) : 0;
	if (want >= 2 && want <= 30)
		*fps = want;
}

static void rec_start_now(gpointer data)
{
	GdkRectangle *r = data;
	/* MPEG-4 wants even sizes. */
	int x = r->x, y = r->y, w = r->width & ~1, h = r->height & ~1;
	g_free(r);
	if (w < 16 || h < 16 || rec.on)
		return;
	RecJob *j = g_new0(RecJob, 1);
	rec_plan(w, h, &j->fps, &j->later);
	const char *mic = cap_mic();
	j->boost = mic && mic_boost(mic);
	j->file = cap_name("Screen Recording", "mp4");
	g_autofree char *dir = g_path_get_dirname(j->file), *base = g_path_get_basename(j->file);
	j->part = g_strdup_printf("%s/.%s.part", dir, base);
	if (j->later) {
		g_autofree char *cache = g_build_filename(g_get_user_cache_dir(), "g4linux", NULL);
		g_mkdir_with_parents(cache, 0700);
		/* (Named for the time too: one may still be saving as another starts.) */
		j->raw = g_strdup_printf("%s/recording-%d-%" G_GINT64_FORMAT ".mov", cache, (int)getpid(), g_get_real_time() / 1000);
	}
	j->first = grab_screen(x, y, w, h);

	g_autoptr(GPtrArray) a = g_ptr_array_new_with_free_func(g_free);
	const char *head[] = {"ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
			      "-f", "x11grab", "-thread_queue_size", "64"};
	for (guint i = 0; i < G_N_ELEMENTS(head); i++)
		g_ptr_array_add(a, g_strdup(head[i]));
	g_ptr_array_add(a, g_strdup("-framerate"));
	g_ptr_array_add(a, g_strdup_printf("%d", j->fps));
	g_ptr_array_add(a, g_strdup("-draw_mouse"));
	g_ptr_array_add(a, g_strdup(cap.pointer ? "1" : "0"));
	g_ptr_array_add(a, g_strdup("-video_size"));
	g_ptr_array_add(a, g_strdup_printf("%dx%d", w, h));
	g_ptr_array_add(a, g_strdup("-i"));
	g_ptr_array_add(a, g_strdup_printf("%s+%d,%d", DisplayString(dpy), MX + x, MY + y));
	if (mic) {
		const char *m[] = {"-f", "alsa", "-thread_queue_size", "1024", "-sample_rate", "44100", "-channels", "2", "-i"};
		for (guint i = 0; i < G_N_ELEMENTS(m); i++)
			g_ptr_array_add(a, g_strdup(m[i]));
		g_ptr_array_add(a, g_strdup(mic));
	}
	if (j->later) {
		/* QuickTime Animation: run-length, line by line against the frame before, so a
		 * still desktop costs next to nothing; the sound as it comes. */
		const char *v[] = {"-c:v", "qtrle", "-pix_fmt", "rgb24", "-c:a", "pcm_s16le", "-f", "mov"};
		for (guint i = 0; i < G_N_ELEMENTS(v); i++)
			g_ptr_array_add(a, g_strdup(v[i]));
		g_ptr_array_add(a, g_strdup(j->raw));
	} else {
		rec_video_args(a, j->fps);
		if (mic)
			rec_audio_args(a, j->boost);
		g_ptr_array_add(a, g_strdup("-f"));
		g_ptr_array_add(a, g_strdup("mp4"));
		g_ptr_array_add(a, g_strdup(j->part));
	}
	g_ptr_array_add(a, NULL);
	g_autofree char *line = g_strjoinv(" ", (char **)a->pdata);
	rec_log("starting: %s", line);
	g_autoptr(GError) err = NULL;
	GSubprocess *p = g_subprocess_newv((const char *const *)a->pdata, G_SUBPROCESS_FLAGS_STDERR_PIPE, &err);
	if (!p) {
		rec_log("ffmpeg didn't start: %s", err ? err->message : "?");
		notice("Screen recording needs ffmpeg", "G4 Linux records the screen with ffmpeg, which isn't installed.");
		rec_job_free(j);
		return;
	}
	const char *id = g_subprocess_get_identifier(p);
	rec.pid = id ? atoi(id) : 0;
	rec.on = TRUE;
	rec.stopping = FALSE;
	rec.job = j;
	rec.started = g_get_monotonic_time();
	rec_log("recording (ffmpeg %d), %dx%d at %d frames a second, %s, microphone %s%s", (int)rec.pid, w, h, j->fps,
		j->later ? "made into MPEG-4 after" : "MPEG-4 as it goes", mic ? mic : "none", j->boost ? " (+20 dB)" : "");
	rec_follow(p, j);
	g_subprocess_wait_async(p, NULL, rec_exited, NULL);
	g_object_unref(p);
	stopper_show("0:00");
	rec.tick = g_timeout_add(500, rec_tick, NULL);
	if (cap.clicks)
		rec.poll = g_timeout_add(33, rec_poll, NULL);
}

/* Stop: at once the time stops and the button goes; ffmpeg is asked to finish, and the
 * recording's picture and its "Saving" notification come up straight away. */
static void rec_stop(void)
{
	if (!rec.on || rec.stopping || !rec.pid)
		return;
	rec.stopping = TRUE;
	if (rec.tick)
		g_source_remove(rec.tick);
	if (rec.poll)
		g_source_remove(rec.poll);
	rec.tick = rec.poll = 0;
	stopper_hide();
	rec_log("stopping (asking ffmpeg %d to finish)", (int)rec.pid);
	kill(rec.pid, SIGINT);           /* ffmpeg finishes the file, and ends */
	rec_job_begin();
}

static void rec_start(GdkRectangle r, int timer)
{
	if (rec.on) {
		/* (Only for the moment the last one's ffmpeg is finishing; saving doesn't stop it.) */
		note_send(0, "Screenshot", "Still Finishing the Last Recording", "Try again in a moment.", NULL, NULL, -1, 3000,
			  NULL, NULL, NULL);
		return;
	}
	thumb_destroy();
	tb_meter_stop();
	after_timer(timer, rec_start_now, g_memdup2(&r, sizeof r));
}

/* The menu bar's right-hand items: the stop pill goes just left of them. */
static void capture_bar_item(GtkWidget *menubar)
{
	rec.menubar = menubar;
}

/* --------------------------------------------------- The toolbar (5) -- */

#define TB_H 54
typedef struct { int x, w; } Span;
static struct {
	GtkWidget *win, *menu;
	cairo_surface_t *frozen;        /* the screen as it was when the toolbar came */
	int mode, hot, down;
	Span close, modes[TB_MODES], meter, options, action;
	int width;
	snd_pcm_t *pcm;
	guint meter_timer;
	double level;
	GdkCursor *camera;              /* the pointer, outside it, in the whole-screen modes */
	gint64 opened_at;
	gboolean boost;                 /* the meter shows the level after the built-in mic's gain */
	GtkWidget *menu_meter;          /* the meter in Options, while it's open */
} tb;

enum { HOT_NONE = -1, HOT_CLOSE = 100, HOT_OPTIONS, HOT_ACTION, HOT_SCREEN };

static gboolean tb_recording_mode(void) { return tb.mode == TB_REC_SCREEN || tb.mode == TB_REC_PORTION; }

/* The microphones: every ALSA device that captures, the Mac's own called Built-in. */
typedef struct { char *dev, *name; gboolean builtin; } Mic;
static void mic_free(gpointer p)
{
	Mic *m = p;
	g_free(m->dev);
	g_free(m->name);
	g_free(m);
}
static GPtrArray *mics_now(void)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(mic_free);
	int card = -1;
	while (snd_card_next(&card) == 0 && card >= 0) {
		char hw[16];
		snprintf(hw, sizeof hw, "hw:%d", card);
		snd_ctl_t *ctl;
		if (snd_ctl_open(&ctl, hw, 0) < 0)
			continue;
		snd_ctl_card_info_t *info;
		snd_ctl_card_info_alloca(&info);
		if (snd_ctl_card_info(ctl, info) < 0) {
			snd_ctl_close(ctl);
			continue;
		}
		const char *id = snd_ctl_card_info_get_id(info), *name = snd_ctl_card_info_get_name(info);
		const char *driver = snd_ctl_card_info_get_driver(info);
		g_autofree char *all = g_strdup_printf("%s %s %s", id, name, driver);
		const char *own[] = {"AOA", "Apple", "PMac", "Snapper", "Tumbler", "Burgundy", "DACA", "AWACS", "Onyx", "Toonie"};
		gboolean builtin = FALSE;
		for (guint i = 0; i < G_N_ELEMENTS(own); i++)
			builtin |= strstr(all, own[i]) != NULL;
		int dev = -1;
		while (snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
			snd_pcm_info_t *pi;
			snd_pcm_info_alloca(&pi);
			snd_pcm_info_set_device(pi, dev);
			snd_pcm_info_set_subdevice(pi, 0);
			snd_pcm_info_set_stream(pi, SND_PCM_STREAM_CAPTURE);
			if (snd_ctl_pcm_info(ctl, pi) < 0)
				continue;
			Mic *m = g_new0(Mic, 1);
			m->dev = g_strdup_printf("plughw:CARD=%s,DEV=%d", id, dev);
			m->name = builtin ? g_strdup("Built-in Microphone") : dev ? g_strdup_printf("%s (%d)", name, dev) : g_strdup(name);
			m->builtin = builtin;
			g_ptr_array_add(out, m);
		}
		snd_ctl_close(ctl);
	}
	return out;
}

/* Is this the Mac's own microphone, which recordings raise by 20 dB (MIC_GAIN)? */
static gboolean mic_boost(const char *dev)
{
	g_autoptr(GPtrArray) mics = mics_now();
	for (guint i = 0; dev && i < mics->len; i++) {
		Mic *m = mics->pdata[i];
		if (!strcmp(m->dev, dev))
			return m->builtin;
	}
	return FALSE;
}

/* The microphone to record with: the one chosen; if none has been, the Mac's own (the
 * built-in, raised 20 dB), if there is one; nothing only if None was chosen. */
static const char *cap_mic(void)
{
	static char *builtin;
	static gint64 looked;
	if (cap.mic || cap.mic_none)
		return cap.mic;
	gint64 now = g_get_monotonic_time();
	if (!looked || now - looked > 10 * G_USEC_PER_SEC) {     /* (a USB one may come and go) */
		looked = now;
		g_clear_pointer(&builtin, g_free);
		g_autoptr(GPtrArray) mics = mics_now();
		for (guint i = 0; i < mics->len && !builtin; i++)
			if (((Mic *)mics->pdata[i])->builtin)
				builtin = g_strdup(((Mic *)mics->pdata[i])->dev);
	}
	return builtin;
}

/* The microphone's level, for the meters in the toolbar and in Options: ALSA read a
 * twentieth of a second at a time, without waiting, and shown as it will be recorded
 * (after the built-in microphone's gain), so speech shows as speech. */
static gboolean tb_meter_tick(gpointer u)
{
	(void)u;
	short buf[1024];
	int peak = 0;
	for (int tries = 0; tb.pcm && tries < 8; tries++) {
		snd_pcm_sframes_t n = snd_pcm_readi(tb.pcm, buf, G_N_ELEMENTS(buf));
		if (n == -EAGAIN)
			break;
		if (n < 0) {
			snd_pcm_recover(tb.pcm, (int)n, 1);
			break;
		}
		for (snd_pcm_sframes_t i = 0; i < n; i++)
			peak = MAX(peak, abs(buf[i]));
	}
	if (tb.boost)
		peak = MIN(32767, (int)(peak * MIC_GAIN_FACTOR));
	double level = peak > 0 ? CLAMP((20 * log10(peak / 32768.0) + 54) / 54, 0, 1) : 0;
	tb.level = MAX(level, tb.level * .8);
	if (tb.win)
		gtk_widget_queue_draw_area(tb.win, tb.meter.x, 0, tb.meter.w, TB_H);
	if (tb.menu_meter)
		gtk_widget_queue_draw(tb.menu_meter);
	return G_SOURCE_CONTINUE;
}

static void tb_meter_stop(void)
{
	if (tb.meter_timer)
		g_source_remove(tb.meter_timer);
	tb.meter_timer = 0;
	if (tb.pcm)
		snd_pcm_close(tb.pcm);
	tb.pcm = NULL;
	tb.level = 0;
}

static void tb_meter_start(void)
{
	tb_meter_stop();
	const char *mic = cap_mic();
	if (!mic || (!tb_recording_mode() && !tb.menu_meter))
		return;
	tb.boost = mic_boost(mic);
	if (snd_pcm_open(&tb.pcm, mic, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK) < 0) {
		tb.pcm = NULL;
		return;
	}
	if (snd_pcm_set_params(tb.pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED, 1, 16000, 1, 250000) < 0 ||
	    snd_pcm_start(tb.pcm) < 0) {
		snd_pcm_close(tb.pcm);
		tb.pcm = NULL;
		return;
	}
	tb.meter_timer = g_timeout_add(50, tb_meter_tick, NULL);
}

static PangoLayout *tb_text(GtkWidget *w, const char *s, gboolean bold)
{
	PangoLayout *l = gtk_widget_create_pango_layout(w, s);
	PangoFontDescription *f = pango_font_description_from_string(bold ? "Inter Medium 10" : "Inter 10");
	pango_layout_set_font_description(l, f);
	pango_font_description_free(f);
	return l;
}

/* Lay the toolbar out: the close button; capture the screen, a window, a part; record
 * the screen, a part; the meter (recording with a microphone); Options; the button. */
static void tb_layout(void)
{
	int x = 10;
	tb.close = (Span){x, 30};
	x += 30 + 14;
	for (int i = 0; i < TB_MODES; i++) {
		if (i == TB_REC_SCREEN)
			x += 14;
		tb.modes[i] = (Span){x, 42};
		x += 44;
	}
	x += 12;
	PangoLayout *l = tb_text(tb.win, "Options", FALSE);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	g_object_unref(l);
	tb.options = (Span){x, lw + 32};
	x += lw + 36;
	/* Recording with a microphone: it shows, with its level, beside Record. */
	gboolean meter = tb_recording_mode() && cap_mic();
	tb.meter = (Span){x, meter ? 22 : 0};
	x += meter ? 28 : 0;
	l = tb_text(tb.win, tb_recording_mode() ? "Record" : "Capture", TRUE);
	pango_layout_get_pixel_size(l, &lw, &lh);
	g_object_unref(l);
	tb.action = (Span){x, lw + 28};
	x += lw + 28 + 10;
	tb.width = x;
}

/* The pictures on the toolbar's buttons: our own. A screen, a window, a dashed part;
 * the recording ones with a dot in a ring. */
static void tb_glyph(cairo_t *cr, int mode, double cx, double cy)
{
	double w = 22, h = 15, x = cx - w / 2, y = cy - h / 2 - (mode >= TB_REC_SCREEN ? 1 : 0);
	cairo_set_line_width(cr, 1.5);
	if (mode == TB_PORTION || mode == TB_REC_PORTION) {
		double dash[] = {2.5, 2};
		cairo_set_dash(cr, dash, 2, 0);
		cairo_rectangle(cr, x + .75, y + .75, w - 1.5, h - 1.5);
		cairo_stroke(cr);
		cairo_set_dash(cr, NULL, 0, 0);
	} else {
		rounded(cr, x + .75, y + .75, w - 1.5, h - 1.5, 2);
		cairo_stroke(cr);
		if (mode == TB_SCREEN || mode == TB_REC_SCREEN) {
			rounded(cr, x + 3, y + 3, w - 6, h - 6, 1);
			cairo_fill(cr);
		} else {
			/* A window: its title bar, and a smaller window in the screen. */
			rounded(cr, x + 4, y + 3.5, w - 8, h - 7, 1.5);
			cairo_stroke(cr);
			cairo_rectangle(cr, x + 4, y + 3.5, w - 8, 2.5);
			cairo_fill(cr);
		}
	}
	if (mode >= TB_REC_SCREEN) {
		double rx = x + w - 1, ry = y + h - 1;
		cairo_save(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
		cairo_arc(cr, rx, ry, 6.5, 0, 2 * G_PI);
		cairo_fill(cr);
		cairo_restore(cr);
		cairo_arc(cr, rx, ry, 5.2, 0, 2 * G_PI);
		cairo_stroke(cr);
		cairo_arc(cr, rx, ry, 2.6, 0, 2 * G_PI);
		cairo_fill(cr);
	}
}

static const char *tb_names[] = {"Capture Entire Screen", "Capture Selected Window", "Capture Selected Portion",
				 "Record Entire Screen", "Record Selected Portion"};

static gboolean tb_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	gboolean glass = gdk_screen_is_composited(gtk_widget_get_screen(w));
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(cr, 0, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	/* Dark glass, as Catalina's: smoky, with a hairline inside its edge. */
	rounded(cr, .5, .5, tb.width - 1, TB_H - 1, 12);
	cairo_set_source_rgba(cr, .17, .17, .18, glass ? .86 : 1);
	cairo_fill_preserve(cr);
	cairo_set_source_rgba(cr, 0, 0, 0, .55);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	rounded(cr, 1.5, 1.5, tb.width - 3, TB_H - 3, 11);
	cairo_set_source_rgba(cr, 1, 1, 1, .10);
	cairo_stroke(cr);
	double mid = TB_H / 2.0;

	/* Close: a cross in a grey ring. */
	double cx = tb.close.x + tb.close.w / 2.0;
	cairo_arc(cr, cx, mid, 10, 0, 2 * G_PI);
	cairo_set_source_rgba(cr, 1, 1, 1, tb.hot == HOT_CLOSE ? .32 : .18);
	cairo_fill(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, .88);
	cairo_set_line_width(cr, 1.6);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_move_to(cr, cx - 3.8, mid - 3.8);
	cairo_line_to(cr, cx + 3.8, mid + 3.8);
	cairo_move_to(cr, cx + 3.8, mid - 3.8);
	cairo_line_to(cr, cx - 3.8, mid + 3.8);
	cairo_stroke(cr);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);

	/* Rules between the groups. */
	double rules[] = {tb.modes[0].x - 7, tb.modes[TB_REC_SCREEN].x - 8, tb.modes[TB_MODES - 1].x + 49};
	cairo_set_source_rgba(cr, 1, 1, 1, .16);
	for (int i = 0; i < 3; i++) {
		cairo_rectangle(cr, (int)rules[i], 13, 1, TB_H - 26);
		cairo_fill(cr);
	}
	for (int i = 0; i < TB_MODES; i++) {
		Span s = tb.modes[i];
		if (i == tb.mode || i == tb.hot) {
			rounded(cr, s.x, 7, s.w, TB_H - 14, 7);
			cairo_set_source_rgba(cr, 1, 1, 1, i == tb.mode ? .24 : .10);
			cairo_fill(cr);
		}
		cairo_set_source_rgba(cr, 1, 1, 1, .92);
		tb_glyph(cr, i, s.x + s.w / 2.0, mid);
	}
	if (tb.meter.w) {
		/* A microphone, and its level in eight steps rising beside it. */
		double mx = tb.meter.x + 4;
		cairo_set_source_rgba(cr, 1, 1, 1, .85);
		rounded(cr, mx, mid - 9, 5, 10, 2.5);
		cairo_fill(cr);
		cairo_set_line_width(cr, 1.2);
		cairo_arc(cr, mx + 2.5, mid - 2, 4.6, 0, G_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, mx + 2.5, mid + 2.6);
		cairo_line_to(cr, mx + 2.5, mid + 6);
		cairo_stroke(cr);
		int lit = (int)lround(tb.level * 8);
		for (int i = 0; i < 8; i++) {
			cairo_rectangle(cr, mx + 11, mid + 9 - i * 2.5 - 1.5, 6, 1.5);
			if (i < lit)
				cairo_set_source_rgba(cr, i >= 6 ? 1 : .35, i >= 6 ? .55 : .85, i >= 6 ? .2 : .4, 1);
			else
				cairo_set_source_rgba(cr, 1, 1, 1, .18);
			cairo_fill(cr);
		}
	}
	/* Options, with its arrow. */
	PangoLayout *l = tb_text(w, "Options", FALSE);
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	if (tb.hot == HOT_OPTIONS || (tb.menu && gtk_widget_get_visible(tb.menu))) {
		rounded(cr, tb.options.x, 11, tb.options.w, TB_H - 22, 6);
		cairo_set_source_rgba(cr, 1, 1, 1, .12);
		cairo_fill(cr);
	}
	cairo_set_source_rgba(cr, 1, 1, 1, .92);
	cairo_move_to(cr, tb.options.x + 9, mid - lh / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	double ax = tb.options.x + 9 + lw + 8;
	cairo_move_to(cr, ax - 3.5, mid - 1.5);
	cairo_line_to(cr, ax, mid + 2);
	cairo_line_to(cr, ax + 3.5, mid - 1.5);
	cairo_set_line_width(cr, 1.4);
	cairo_stroke(cr);
	/* The button. */
	rounded(cr, tb.action.x, 11, tb.action.w, TB_H - 22, 6);
	cairo_set_source_rgba(cr, 1, 1, 1, tb.down == HOT_ACTION ? .34 : tb.hot == HOT_ACTION ? .26 : .18);
	cairo_fill(cr);
	l = tb_text(w, tb_recording_mode() ? "Record" : "Capture", TRUE);
	pango_layout_get_pixel_size(l, &lw, &lh);
	cairo_set_source_rgb(cr, 1, 1, 1);
	cairo_move_to(cr, tb.action.x + (tb.action.w - lw) / 2.0, mid - lh / 2.0);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	return TRUE;
}

static int tb_hit(double x)
{
	if (x >= tb.close.x && x < tb.close.x + tb.close.w)
		return HOT_CLOSE;
	for (int i = 0; i < TB_MODES; i++)
		if (x >= tb.modes[i].x && x < tb.modes[i].x + tb.modes[i].w)
			return i;
	if (x >= tb.options.x && x < tb.options.x + tb.options.w)
		return HOT_OPTIONS;
	if (x >= tb.action.x && x < tb.action.x + tb.action.w)
		return HOT_ACTION;
	return HOT_NONE;
}

static void tb_place(void)
{
	tb_layout();
	gtk_widget_set_size_request(tb.win, tb.width, TB_H);
	gtk_window_resize(GTK_WINDOW(tb.win), tb.width, TB_H);
	int y = SH - DOCK_H - DOCK_UP - TB_H - 18;
	gtk_window_move(GTK_WINDOW(tb.win), MX + (SW - tb.width) / 2, MY + y);
	if (gtk_widget_get_realized(tb.win) && !gdk_screen_is_composited(gtk_widget_get_screen(tb.win)))
		cut(gtk_widget_get_window(tb.win), tb.width, TB_H, 12);
	gtk_widget_queue_draw(tb.win);
}

/* The toolbar above whatever else is up (the picking window). */
static void tb_raise(void)
{
	if (tb.win && gtk_widget_get_realized(tb.win))
		gdk_window_raise(gtk_widget_get_window(tb.win));
}

static void tb_set_mode(int mode)
{
	tb.mode = mode;
	cap.mode = mode;
	gboolean part = mode == TB_PORTION || mode == TB_REC_PORTION;
	if (mode == TB_WINDOW) {
		if (!pk.win)
			pick_open(PICK_WINDOW, FALSE, tb.frozen, TRUE);
		else
			pick_set_mode(PICK_WINDOW);
		pk.toolbar = TRUE;
	} else if (part) {
		if (!pk.win)
			pick_open(PICK_REGION, FALSE, tb.frozen, TRUE);
		else {
			pk.have = TRUE;
			GdkRectangle r = cap.remember && cap.last.width ? cap.last : (GdkRectangle){SW / 4, SH / 4, SW / 2, SH / 2};
			pk.ax = r.x; pk.ay = r.y; pk.bx = r.x + r.width; pk.by = r.y + r.height;
			pick_set_mode(PICK_REGION);
		}
		pk.recording = mode == TB_REC_PORTION;
	} else {
		pick_close();
		/* Without the picking window, the toolbar keeps the keyboard (Escape, Return), and
		 * the pointer, with a camera: a click anywhere else takes the screen (or starts
		 * recording it), as on Catalina. (Our own windows, the Dock, still get theirs.) */
		grab_release();
		if (!tb.camera)
			tb.camera = camera_cursor();
		grab_hold(tb.win, tb.camera, TRUE);
	}
	tb_meter_start();
	tb_place();
	tb_raise();
}

static void tb_close(void)
{
	tb_meter_stop();
	if (tb.menu)
		gtk_menu_popdown(GTK_MENU(tb.menu));
	if (pk.win && pk.toolbar)
		pick_close();
	if (tb.win) {
		grab_release();
		gtk_widget_destroy(tb.win);
	}
	tool_xid = None;
	tb.win = NULL;
	g_clear_pointer(&tb.frozen, cairo_surface_destroy);
	cap_save();
}

/* The toolbar's button: Capture or Record, in the mode chosen. */
static void tb_act(void)
{
	int mode = tb.mode, timer = cap.timer;
	GdkRectangle part = {0, 0, 0, 0};
	if (pk.win && pk.have) {
		pick_rect(&part);
		cap.last = part;
	}
	if (mode == TB_WINDOW) {
		if (pk.win && pk.hover >= 0)
			pick_finish_window(FALSE);
		return;                          /* a window is chosen by clicking it */
	}
	if (mode == TB_PORTION && timer <= 0) {
		/* The part as the picking window shows it: the screen held still. */
		pick_finish_region(FALSE);
		tb_close();
		return;
	}
	tb_close();
	if (mode == TB_SCREEN)
		after_timer(timer, shot_screen_now, GINT_TO_POINTER(FALSE));
	else if (mode == TB_PORTION)
		after_timer(timer, shot_part_now, g_memdup2(&part, sizeof part));   /* the part as it is then */
	else if (mode == TB_REC_SCREEN)
		rec_start((GdkRectangle){0, 0, SW, SH}, timer);
	else if (mode == TB_REC_PORTION)
		rec_start(part, timer);
}

/* Is a point on the screen on the toolbar? And where, in the toolbar's terms. */
static gboolean tb_at(double xr, double yr, double *tx, double *ty)
{
	if (!tb.win || !gtk_widget_get_realized(tb.win))
		return FALSE;
	int ox, oy;
	gdk_window_get_origin(gtk_widget_get_window(tb.win), &ox, &oy);
	*tx = xr - ox;
	*ty = yr - oy;
	return *tx >= 0 && *ty >= 0 && *tx < tb.width && *ty < TB_H;
}

static gboolean tb_inside(double x, double y) { return x >= 0 && y >= 0 && x < tb.width && y < TB_H; }

static gboolean tb_motion(GtkWidget *w, GdkEventMotion *e, gpointer u)
{
	(void)w; (void)u;
	int hot = tb_inside(e->x, e->y) ? tb_hit(e->x) : HOT_NONE;
	if (hot != tb.hot) {
		tb.hot = hot;
		gtk_widget_queue_draw(tb.win);
		gtk_widget_trigger_tooltip_query(tb.win);
	}
	return TRUE;
}

static gboolean tb_leave(GtkWidget *w, GdkEventCrossing *e, gpointer u)
{
	(void)w; (void)e; (void)u;
	tb.hot = HOT_NONE;
	gtk_widget_queue_draw(tb.win);
	return FALSE;
}

static gboolean tb_tooltip(GtkWidget *w, int x, int y, gboolean kb, GtkTooltip *t, gpointer u)
{
	(void)w; (void)y; (void)kb; (void)u;
	int hot = tb_hit(x);
	const char *say = hot >= 0 && hot < TB_MODES ? tb_names[hot] : hot == HOT_CLOSE ? "Close (Escape)" : NULL;
	if (!say)
		return FALSE;
	gtk_tooltip_set_text(t, say);
	return TRUE;
}

/* ---- Options ---- */

/* The menu took the pointer and keyboard; give them back to whoever had them. Once GTK
 * has finished closing the menu, whose own letting go would otherwise undo it. */
static gboolean tb_regrab(gpointer u)
{
	(void)u;
	if (pk.win)
		pick_grab();
	else if (tb.win)
		grab_hold(tb.win, tb.camera, TRUE);
	if (tb.win)
		gtk_widget_queue_draw(tb.win);
	return G_SOURCE_REMOVE;
}

static void tb_options_closed(GtkMenuShell *m, gpointer u)
{
	(void)m; (void)u;
	tb.menu_meter = NULL;
	if (!tb_recording_mode())
		tb_meter_stop();         /* (the toolbar's own shows only for recording) */
	g_idle_add(tb_regrab, NULL);
}

/* The level, in sixteen steps across the menu (green, then amber near the top). */
static gboolean draw_menu_meter(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	int W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	int lit = (int)lround(tb.level * 16);
	double step = (W - 2) / 16.0;
	for (int i = 0; i < 16; i++) {
		rounded(cr, 1 + i * step, (H - 8) / 2.0, step - 2, 8, 1.5);
		if (i < lit)
			cairo_set_source_rgb(cr, i >= 13 ? .96 : .2, i >= 13 ? .62 : .72, i >= 13 ? .15 : .35);
		else
			cairo_set_source_rgba(cr, 0, 0, 0, .12);
		cairo_fill(cr);
	}
	return TRUE;
}

static void on_save_to(GtkCheckMenuItem *m, gpointer where)
{
	if (gtk_check_menu_item_get_active(m))
		cap.save = GPOINTER_TO_INT(where);
}

static void on_other_location(GtkMenuItem *m, gpointer u)
{
	(void)m; (void)u;
	GtkWidget *d = gtk_file_chooser_dialog_new("Save Screenshots To", NULL, GTK_FILE_CHOOSER_ACTION_SELECT_FOLDER,
						   "Cancel", GTK_RESPONSE_CANCEL, "Choose", GTK_RESPONSE_ACCEPT, NULL);
	gtk_window_set_keep_above(GTK_WINDOW(d), TRUE);
	g_autofree char *now = cap_folder();
	gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), now);
	/* The toolbar's grab would keep the dialog from the keyboard. */
	grab_release();
	if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT) {
		g_free(cap.other);
		cap.other = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
		cap.save = SAVE_OTHER;
		cap_save();
	}
	gtk_widget_destroy(d);
	tb_options_closed(NULL, NULL);
	tb_raise();
}

static void on_timer(GtkCheckMenuItem *m, gpointer secs)
{
	if (gtk_check_menu_item_get_active(m))
		cap.timer = GPOINTER_TO_INT(secs);
}

static void on_mic(GtkCheckMenuItem *m, gpointer u)
{
	(void)u;
	if (!gtk_check_menu_item_get_active(m))
		return;
	g_free(cap.mic);
	cap.mic = g_strdup(g_object_get_data(G_OBJECT(m), "dev"));
	cap.mic_none = cap.mic == NULL;          /* (None, chosen) */
	tb_meter_start();
	tb_place();
}

static void on_cap_flag(GtkCheckMenuItem *m, gpointer field)
{
	*(gboolean *)field = gtk_check_menu_item_get_active(m);
}

static GtkWidget *menu_head(GtkWidget *menu, const char *label)
{
	GtkWidget *m = menu_add(menu, label, NULL, NULL);
	gtk_widget_set_sensitive(m, FALSE);
	return m;
}

static GtkWidget *menu_radio(GtkWidget *menu, GSList **group, const char *label, gboolean on, GCallback cb, gpointer data)
{
	GtkWidget *m = gtk_radio_menu_item_new_with_label(*group, label);
	*group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(m));
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(m), on);
	g_signal_connect(m, "toggled", cb, data);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), m);
	return m;
}

static void tb_options(void)
{
	if (tb.menu)
		gtk_widget_destroy(tb.menu);
	GtkWidget *menu = tb.menu = gtk_menu_new();
	g_signal_connect(menu, "deactivate", G_CALLBACK(tb_options_closed), NULL);
	g_signal_connect(menu, "destroy", G_CALLBACK(gtk_widget_destroyed), &tb.menu);
	GSList *g = NULL;
	menu_head(menu, "Save to");
	static const char *places[] = {"Desktop", "Documents", "Pictures", "Clipboard"};
	for (int i = 0; i < 4; i++) {
		GtkWidget *m = menu_radio(menu, &g, places[i], cap.save == i, G_CALLBACK(on_save_to), GINT_TO_POINTER(i));
		if (i == SAVE_CLIPBOARD && tb_recording_mode())
			gtk_widget_set_sensitive(m, FALSE);       /* a recording can't go there */
	}
	if (cap.other) {
		g_autofree char *base = g_path_get_basename(cap.other);
		menu_radio(menu, &g, base, cap.save == SAVE_OTHER, G_CALLBACK(on_save_to), GINT_TO_POINTER(SAVE_OTHER));
	}
	menu_add(menu, "Other Location…", G_CALLBACK(on_other_location), NULL);
	menu_line(menu);
	menu_head(menu, "Timer");
	g = NULL;
	menu_radio(menu, &g, "None", cap.timer == 0, G_CALLBACK(on_timer), GINT_TO_POINTER(0));
	menu_radio(menu, &g, "5 Seconds", cap.timer == 5, G_CALLBACK(on_timer), GINT_TO_POINTER(5));
	menu_radio(menu, &g, "10 Seconds", cap.timer == 10, G_CALLBACK(on_timer), GINT_TO_POINTER(10));
	menu_line(menu);
	menu_head(menu, "Microphone");
	g = NULL;
	g_autoptr(GPtrArray) mics = mics_now();
	const char *mic = cap_mic();
	gboolean known = FALSE;
	for (guint i = 0; i < mics->len; i++)
		known |= !g_strcmp0(((Mic *)mics->pdata[i])->dev, mic);
	menu_radio(menu, &g, "None", !mic || !known, G_CALLBACK(on_mic), NULL);
	for (guint i = 0; i < mics->len; i++) {
		Mic *m = mics->pdata[i];
		GtkWidget *it = menu_radio(menu, &g, m->name, !g_strcmp0(m->dev, mic), G_CALLBACK(on_mic), NULL);
		g_object_set_data_full(G_OBJECT(it), "dev", g_strdup(m->dev), g_free);
		if (!tb_recording_mode())
			gtk_widget_set_sensitive(it, FALSE);
	}
	if (mic && known) {
		/* What the microphone hears, live while the menu is open. */
		GtkWidget *row = gtk_menu_item_new(), *meter = gtk_drawing_area_new();
		gtk_widget_set_size_request(meter, 150, 14);
		g_signal_connect(meter, "draw", G_CALLBACK(draw_menu_meter), NULL);
		gtk_container_add(GTK_CONTAINER(row), meter);
		gtk_widget_set_sensitive(row, FALSE);
		gtk_menu_shell_append(GTK_MENU_SHELL(menu), row);
		tb.menu_meter = meter;
		g_signal_connect(meter, "destroy", G_CALLBACK(gtk_widget_destroyed), &tb.menu_meter);
	}
	menu_line(menu);
	menu_head(menu, "Options");
	menu_check(menu, "Show Floating Thumbnail", cap.thumbnail, G_CALLBACK(on_cap_flag), &cap.thumbnail);
	menu_check(menu, "Remember Last Selection", cap.remember, G_CALLBACK(on_cap_flag), &cap.remember);
	menu_check(menu, "Show Mouse Pointer", cap.pointer, G_CALLBACK(on_cap_flag), &cap.pointer);
	GtkWidget *clicks = menu_check(menu, "Show Mouse Clicks", cap.clicks, G_CALLBACK(on_cap_flag), &cap.clicks);
	gtk_widget_set_sensitive(clicks, tb_recording_mode());
	style_menu(menu);
	/* Radio items keep their marks (style_menu leaves no room for them otherwise). */
	gtk_menu_set_reserve_toggle_size(GTK_MENU(menu), TRUE);
	gtk_menu_attach_to_widget(GTK_MENU(menu), tb.win, NULL);
	GdkRectangle at = {tb.options.x, 0, tb.options.w, 4};
	gtk_menu_popup_at_rect(GTK_MENU(menu), gtk_widget_get_window(tb.win), &at, GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_SOUTH_WEST, NULL);
	if (tb.menu_meter)
		tb_meter_start();            /* the meter in the menu, live */
}

static gboolean tb_press(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 1)
		return TRUE;
	/* Outside it (the whole-screen modes hold the pointer): the screen itself, clicked. */
	int hot = tb_inside(e->x, e->y) ? tb_hit(e->x) : (tb.mode == TB_SCREEN || tb.mode == TB_REC_SCREEN) ? HOT_SCREEN : HOT_NONE;
	tb.down = hot;
	if (hot == HOT_OPTIONS)
		tb_options();
	gtk_widget_queue_draw(tb.win);
	return TRUE;
}

static gboolean tb_release(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)w; (void)u;
	int hot = tb_inside(e->x, e->y) ? tb_hit(e->x) : (tb.mode == TB_SCREEN || tb.mode == TB_REC_SCREEN) ? HOT_SCREEN : HOT_NONE;
	int was = tb.down;
	tb.down = HOT_NONE;
	if (e->button != 1 || hot != was) {
		gtk_widget_queue_draw(tb.win);
		return TRUE;
	}
	if (hot == HOT_CLOSE)
		tb_close();
	else if (hot >= 0 && hot < TB_MODES)
		tb_set_mode(hot);
	else if (hot == HOT_ACTION || hot == HOT_SCREEN)
		tb_act();                /* (the screen clicked: as the button, as Catalina does) */
	else
		gtk_widget_queue_draw(tb.win);
	return TRUE;
}

static gboolean tb_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w; (void)u;
	if (e->keyval == GDK_KEY_Escape)
		tb_close();
	else if (e->keyval == GDK_KEY_Return || e->keyval == GDK_KEY_KP_Enter)
		tb_act();
	return TRUE;
}

/* Command-Shift-5: the toolbar, at the bottom of the screen above the Dock. */
static void tb_open(void)
{
	if (tb.win) {
		tb_close();
		return;
	}
	pick_close();
	thumb_destroy();
	cap_load();
	/* The screen as it is now, before the toolbar is on it: what the picking shows. */
	tb.frozen = grab_screen(0, 0, SW, SH);
	tb.hot = tb.down = HOT_NONE;
	tb.win = gtk_window_new(GTK_WINDOW_POPUP);
	gtk_widget_set_app_paintable(tb.win, TRUE);
	GdkScreen *s = gtk_widget_get_screen(tb.win);
	if (gdk_screen_is_composited(s) && gdk_screen_get_rgba_visual(s))
		gtk_widget_set_visual(tb.win, gdk_screen_get_rgba_visual(s));
	gtk_widget_add_events(tb.win, GDK_POINTER_MOTION_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
					      GDK_LEAVE_NOTIFY_MASK | GDK_KEY_PRESS_MASK);
	gtk_widget_set_has_tooltip(tb.win, TRUE);
	g_signal_connect(tb.win, "draw", G_CALLBACK(tb_draw), NULL);
	g_signal_connect(tb.win, "motion-notify-event", G_CALLBACK(tb_motion), NULL);
	g_signal_connect(tb.win, "leave-notify-event", G_CALLBACK(tb_leave), NULL);
	g_signal_connect(tb.win, "button-press-event", G_CALLBACK(tb_press), NULL);
	g_signal_connect(tb.win, "button-release-event", G_CALLBACK(tb_release), NULL);
	g_signal_connect(tb.win, "key-press-event", G_CALLBACK(tb_key), NULL);
	g_signal_connect(tb.win, "query-tooltip", G_CALLBACK(tb_tooltip), NULL);
	tb.mode = cap.mode;
	gtk_widget_realize(tb.win);
	tool_xid = GDK_WINDOW_XID(gtk_widget_get_window(tb.win));
	tb_place();
	gtk_widget_show(tb.win);
	tb.opened_at = g_get_monotonic_time();
	tb_set_mode(tb.mode);
}

/* g4-shell --open record (Videos' New Screen Recording, as QuickTime Player's): the
 * toolbar with a recording chosen, the last one used or the whole screen. Not while
 * one is going on (its stop button is in the menu bar). */
static void tb_open_recording(void)
{
	if (rec.on)
		return;
	if (!tb.win)
		tb_open();
	if (tb.win && tb.mode != TB_REC_SCREEN && tb.mode != TB_REC_PORTION)
		tb_set_mode(TB_REC_SCREEN);
}

/* ----------------------------------------------------------- The keys -- */

static void pick_region_later(gpointer clip) { pick_open(PICK_REGION, GPOINTER_TO_INT(clip), NULL, FALSE); }

static void search_toggle(void);
static void launchpad_toggle(void);

/* X's auto-repeat: a key held down sends its press again and again (with no release in
 * between, as GDK asks of XKB). Only the first counts: on a slow G4, Command-Shift-5 or
 * Command-Space held a moment too long otherwise closed what it had just opened. */
static void desktop_key_up(XKeyEvent *k)
{
	if (k->keycode == held_key)
		held_key = 0;
}

static gboolean desktop_repeat(XKeyEvent *k)
{
	gint64 now = g_get_monotonic_time();
	gboolean again = k->keycode == held_key && now - held_at < 1500000;
	held_key = k->keycode;
	held_at = now;
	return again;
}

/* A key taken on the root window: ours? Then it's done here. */
static gboolean desktop_key(XKeyEvent *k)
{
	KeySym sym = XkbKeycodeToKeysym(dpy, k->keycode, 0, 0);
	unsigned int mods = k->state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask);
	gboolean ours = ((mods & ~ControlMask) == (Mod4Mask | ShiftMask) && (sym == XK_3 || sym == XK_4 || sym == XK_5)) ||
			(sym == XK_space && mods == Mod4Mask) || (sym == XK_Escape && mods == (Mod4Mask | ControlMask)) ||
			shortcut_run(sym, mods, FALSE);
	if (ours && desktop_repeat(k))
		return TRUE;             /* held: the same press, repeated */
	gboolean ctrl = (mods & ControlMask) != 0;
	unsigned int base = mods & ~ControlMask;
	if (base == (Mod4Mask | ShiftMask) && (sym == XK_3 || sym == XK_4 || sym == XK_5)) {
		cap_load();
		if (sym == XK_3) {
			pick_close();
			shot_screen(ctrl, 0);
		} else if (sym == XK_4) {
			if (tb.win)
				tb_close();
			gboolean showing = th.win != NULL;
			thumb_destroy();
			if (showing)       /* a moment for what was under the last picture to be drawn */
				after_timer(0, pick_region_later, GINT_TO_POINTER(ctrl));
			else
				pick_open(PICK_REGION, ctrl, NULL, FALSE);
		} else {
			tb_open();
		}
		return TRUE;
	}
	if (sym == XK_space && mods == Mod4Mask) {
		search_toggle();
		return TRUE;
	}
	if (shortcut_run(sym, mods, TRUE))
		return TRUE;
	if (sym == XK_Escape && mods == (Mod4Mask | ControlMask)) {
		rec_stop();
		return TRUE;
	}
	return FALSE;
}
