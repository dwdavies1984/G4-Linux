/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Printers & Scanners, after Mac OS X 10.15's: the printers on the left, with + and − under them; the one
 * chosen on the right, with its status, kind and place, and Open Print Queue…; under them the default
 * printer and paper size.
 *
 * Printing is CUPS's: the printers added here are its queues, and those it finds on the network (DNS-SD,
 * through Avahi) that print with no driver (IPP Everywhere, AirPrint, Mopria) are listed too, under the
 * added ones, as Nearby, each a click from being added. The print dialog (GTK's) shows the nearby ones
 * without their being added: CUPS makes them a queue for the time they're used.
 *
 *   + and −            g4-settings-helper printer-add NAME URI MODEL / printer-remove NAME (lpadmin, as root,
 *                      through pkexec: no password for an administrator at the Mac, as on the Mac; anyone else
 *                      is asked for one's)
 *   Default printer    this account's, in ~/.cups/lpoptions (CUPS's own place for it: no password)
 *   Default paper size /etc/papersize and each printer's own default (g4-settings-helper paper-size)
 *   Print queue        the printer's jobs: Delete and Hold or Resume one (your own, through CUPS), Pause or
 *                      Resume the printer (g4-settings-helper printer-pause / printer-resume)
 *
 * A module of its own (g4-settings-printers.so, printers-module.c loads it the first time the pane is
 * opened): CUPS's library and the TLS one it brings are loaded only by those who look at their printers.
 * What talks to CUPS runs in a thread, so a busy CUPS or a slow network never stops the window. */
#define _GNU_SOURCE
#include "settings.h"

#include <cups/adminutil.h>
#include <cups/cups.h>
#include <gmodule.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char *name;             /* the queue's name; NULL: found nearby, not added */
	char *info;             /* what it's called (the queue's description, or the printer's own name) */
	char *location, *model, *uri, *reasons, *message;
	int state;              /* IPP_PSTATE_IDLE, _PROCESSING, _STOPPED */
	int jobs;
	gboolean accepting;
	gboolean temporary;     /* a queue CUPS made for the time a nearby printer is used */
} Printer;

typedef struct {
	GPtrArray *printers;    /* Printer*: the added ones (by name), then those nearby */
	char *def;              /* this account's default printer, or NULL */
	gboolean running;       /* CUPS answered */
	gboolean nearby;        /* it looked on the network too (else those nearby are the last look's) */
} Scan;

static GtkWidget *list, *minus_btn, *detail_icon, *detail_name, *detail_status, *detail_kind, *detail_place,
	*queue_btn, *add_here_btn, *detail_box, *empty_note, *default_combo, *paper_combo, *service_note;
static Scan *last;
static char *chosen;            /* the row chosen: a queue's name, or a nearby printer's URI */
static guint timer;
static gboolean scanning, filling, busy;
static guint generation;        /* each look's number: an older look's answer, arriving late, is dropped */
static GCancellable *cancel;

static void printer_free(Printer *p)
{
	g_free(p->name);
	g_free(p->info);
	g_free(p->location);
	g_free(p->model);
	g_free(p->uri);
	g_free(p->reasons);
	g_free(p->message);
	g_free(p);
}

static void scan_free(Scan *s)
{
	if (!s)
		return;
	g_ptr_array_unref(s->printers);
	g_free(s->def);
	g_free(s);
}

static const char *key_of(Printer *p) { return p->name ? p->name : p->uri; }

/* ---- What a printer is doing, in words ---- */

static gboolean has_reason(Printer *p, const char *r)
{
	if (!p->reasons)
		return FALSE;
	g_auto(GStrv) v = g_strsplit(p->reasons, ",", -1);
	for (char **s = v; *s; s++)
		if (g_str_has_prefix(*s, r))
			return TRUE;
	return FALSE;
}

static char *status_words(Printer *p)
{
	if (!p->name)
		return g_strdup("Nearby: not added yet");
	static const struct { const char *reason, *words; } why[] = {
		{"media-jam", "Paper jam"}, {"media-empty", "Out of paper"}, {"media-needed", "Out of paper"},
		{"marker-supply-empty", "Out of ink or toner"}, {"toner-empty", "Out of toner"},
		{"door-open", "A door is open"}, {"cover-open", "The cover is open"},
		{"offline", "Not responding"}, {"connecting-to-device", "Connecting to the printer…"},
		{"timed-out", "Not responding"}, {"cups-missing-filter", "Can’t print this kind of document"},
		{"marker-supply-low", "Ink or toner is low"}, {"toner-low", "Toner is low"}, {"media-low", "Paper is low"},
	};
	const char *extra = NULL;
	for (guint i = 0; i < G_N_ELEMENTS(why) && !extra; i++)
		if (has_reason(p, why[i].reason))
			extra = why[i].words;
	const char *what = p->state == IPP_PSTATE_PROCESSING ? "Printing"
			 : p->state == IPP_PSTATE_STOPPED ? (has_reason(p, "paused") ? "Paused" : "Stopped") : "Idle";
	g_autofree char *jobs = p->jobs > 1 ? g_strdup_printf(", %d documents waiting", p->jobs)
			      : p->jobs == 1 && p->state != IPP_PSTATE_PROCESSING ? g_strdup(", 1 document waiting") : g_strdup("");
	if (extra)
		return g_strdup_printf("%s%s: %s", what, jobs, extra);
	return g_strdup_printf("%s%s", what, jobs);
}

/* ---- Asking CUPS (in a thread) ---- */

static const char *attr_text(ipp_t *r, const char *name)
{
	ipp_attribute_t *a = ippFindAttribute(r, name, IPP_TAG_ZERO);
	return a ? ippGetString(a, 0, NULL) : NULL;
}

/* The queues: CUPS-Get-Printers, with what the pane shows (not the queues CUPS made for a while). */
static gboolean get_queues(GPtrArray *out)
{
	static const char *const want[] = {"printer-name", "printer-info", "printer-location", "printer-make-and-model",
		"printer-state", "printer-state-message", "printer-state-reasons", "device-uri",
		"printer-is-accepting-jobs", "queued-job-count", "printer-is-temporary"};
	ipp_t *req = ippNewRequest(IPP_OP_CUPS_GET_PRINTERS);
	ippAddStrings(req, IPP_TAG_OPERATION, IPP_TAG_KEYWORD, "requested-attributes", G_N_ELEMENTS(want), NULL, want);
	ipp_t *resp = cupsDoRequest(CUPS_HTTP_DEFAULT, req, "/");
	if (!resp)
		return cupsLastError() == IPP_STATUS_ERROR_NOT_FOUND;   /* (no printers at all: CUPS says "not found") */
	Printer *p = NULL;
	for (ipp_attribute_t *a = ippFirstAttribute(resp); a; a = ippNextAttribute(resp)) {
		const char *n = ippGetName(a);
		if (!n) {
			p = NULL;       /* (between printers) */
			continue;
		}
		if (!p) {
			p = g_new0(Printer, 1);
			p->state = IPP_PSTATE_IDLE;
			p->accepting = TRUE;
			g_ptr_array_add(out, p);
		}
		const char *v = ippGetValueTag(a) == IPP_TAG_NAME || ippGetValueTag(a) == IPP_TAG_TEXT ||
				ippGetValueTag(a) == IPP_TAG_URI || ippGetValueTag(a) == IPP_TAG_KEYWORD
				? ippGetString(a, 0, NULL) : NULL;
		if (!strcmp(n, "printer-name"))
			p->name = g_strdup(v);
		else if (!strcmp(n, "printer-info"))
			p->info = g_strdup(v);
		else if (!strcmp(n, "printer-location"))
			p->location = g_strdup(v);
		else if (!strcmp(n, "printer-make-and-model"))
			p->model = g_strdup(v);
		else if (!strcmp(n, "printer-state-message"))
			p->message = g_strdup(v);
		else if (!strcmp(n, "device-uri"))
			p->uri = g_strdup(v);
		else if (!strcmp(n, "printer-state"))
			p->state = ippGetInteger(a, 0);
		else if (!strcmp(n, "queued-job-count"))
			p->jobs = ippGetInteger(a, 0);
		else if (!strcmp(n, "printer-is-accepting-jobs"))
			p->accepting = ippGetBoolean(a, 0);
		else if (!strcmp(n, "printer-is-temporary"))
			p->temporary = ippGetBoolean(a, 0);
		else if (!strcmp(n, "printer-state-reasons")) {
			GString *g = g_string_new("");
			for (int i = 0; i < ippGetCount(a); i++)
				g_string_append_printf(g, "%s%s", i ? "," : "", ippGetString(a, i, NULL));
			p->reasons = g_string_free(g, FALSE);
		}
	}
	ippDelete(resp);
	for (guint i = out->len; i-- > 0;) {
		Printer *q = out->pdata[i];
		if (!q->name || q->temporary)
			g_ptr_array_remove_index(out, i);
	}
	return TRUE;
}

typedef struct {
	GPtrArray *out;
	GPtrArray *queues;
} Found;

/* Two addresses of one printer: the same, or both naming the same DNS-SD service. CUPS lists a printer it
 * finds as ipps://NAME._ipps._tcp.local/ (it finds it at _ipp._tcp and _ipps._tcp, and lists the secure
 * one); a queue added from it has that, or dnssd://NAME._ipp._tcp.local/?uuid=...: the same NAME. */
static gboolean same_printer(const char *a, const char *b)
{
	if (!a || !b)
		return FALSE;
	if (!strcmp(a, b))
		return TRUE;
	const char *ha = strstr(a, "://"), *hb = strstr(b, "://");
	const char *ea = strstr(a, "._ipp"), *eb = strstr(b, "._ipp");
	if (!ha || !hb || !ea || !eb || ea < ha || eb < hb)
		return FALSE;
	ha += 3;
	hb += 3;
	return ea - ha == eb - hb && ea > ha && !strncmp(ha, hb, (size_t)(ea - ha));
}

/* A printer found on the network (cupsEnumDests): kept unless it's one of the queues already. */
static int on_found(void *u, unsigned flags, cups_dest_t *d)
{
	Found *f = u;
	if (flags & CUPS_DEST_FLAGS_REMOVED)
		return 1;
	const char *uri = cupsGetOption("device-uri", d->num_options, d->options);
	if (!uri)
		return 1;
	for (guint i = 0; i < f->queues->len; i++) {
		Printer *q = f->queues->pdata[i];
		if (same_printer(q->uri, uri))
			return 1;
	}
	for (guint i = 0; i < f->out->len; i++)
		if (same_printer(((Printer *)f->out->pdata[i])->uri, uri))
			return 1;
	Printer *p = g_new0(Printer, 1);
	const char *info = cupsGetOption("printer-info", d->num_options, d->options);
	p->info = g_strdup(info && *info ? info : d->name);
	p->model = g_strdup(cupsGetOption("printer-make-and-model", d->num_options, d->options));
	p->location = g_strdup(cupsGetOption("printer-location", d->num_options, d->options));
	p->uri = g_strdup(uri);
	p->state = IPP_PSTATE_IDLE;
	g_ptr_array_add(f->out, p);
	return 1;
}

static int by_info(gconstpointer a, gconstpointer b)
{
	const Printer *x = *(Printer *const *)a, *y = *(Printer *const *)b;
	return g_utf8_collate(x->info ? x->info : x->name, y->info ? y->info : y->name);
}

static void scan_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	gboolean nearby = GPOINTER_TO_UINT(data) & 1;
	Scan *s = g_new0(Scan, 1);
	s->nearby = nearby;
	s->printers = g_ptr_array_new_with_free_func((GDestroyNotify)printer_free);
	s->running = get_queues(s->printers);
	g_ptr_array_sort(s->printers, by_info);
	cups_dest_t *def = s->running ? cupsGetNamedDest(CUPS_HTTP_DEFAULT, NULL, NULL) : NULL;
	if (def) {
		s->def = g_strdup(def->name);
		cupsFreeDests(1, def);
	}
	if (s->running && nearby && !g_cancellable_is_cancelled(c)) {
		g_autoptr(GPtrArray) found = g_ptr_array_new();
		Found f = {found, s->printers};
		int stop = 0;
		/* Two and a half seconds of listening: as long as a printer takes to answer. */
		cupsEnumDests(CUPS_DEST_FLAGS_NONE, 2500, &stop, CUPS_PRINTER_DISCOVERED, CUPS_PRINTER_DISCOVERED, on_found, &f);
		g_ptr_array_sort(found, by_info);
		for (guint i = 0; i < found->len; i++)
			g_ptr_array_add(s->printers, found->pdata[i]);
	}
	g_task_return_pointer(t, s, (GDestroyNotify)scan_free);
}

/* ---- The list ---- */

static Printer *find(Scan *s, const char *key)
{
	for (guint i = 0; s && key && i < s->printers->len; i++)
		if (!g_strcmp0(key_of(s->printers->pdata[i]), key))
			return s->printers->pdata[i];
	return NULL;
}

static Printer *chosen_printer(void) { return find(last, chosen); }

static GtkWidget *printer_row(Printer *p)
{
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *icon = gtk_image_new_from_icon_name(p->name ? "printer" : "printer-network", GTK_ICON_SIZE_DND);
	gtk_image_set_pixel_size(GTK_IMAGE(icon), 32);
	if (!p->name)
		gtk_widget_set_opacity(icon, .6);
	gtk_box_pack_start(GTK_BOX(box), icon, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *name = gtk_label_new(p->info && *p->info ? p->info : p->name);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(name), 20);
	g_autofree char *st = status_words(p);
	GtkWidget *state = note_new(st);
	gtk_label_set_ellipsize(GTK_LABEL(state), PANGO_ELLIPSIZE_END);
	gtk_label_set_line_wrap(GTK_LABEL(state), FALSE);
	gtk_label_set_max_width_chars(GTK_LABEL(state), 22);
	gtk_box_pack_start(GTK_BOX(words), name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), state, FALSE, FALSE, 0);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(box), words, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data_full(G_OBJECT(row), "key", g_strdup(key_of(p)), g_free);
	return row;
}

static void show_detail(void)
{
	Printer *p = chosen_printer();
	gtk_widget_set_visible(detail_box, p != NULL);
	gtk_widget_set_visible(empty_note, p == NULL);
	gtk_widget_set_sensitive(minus_btn, p && p->name && !busy);
	if (!p) {
		gtk_label_set_text(GTK_LABEL(empty_note), !last ? "Looking for printers…"
			: !last->running ? "Printing isn’t running on this Mac (CUPS isn’t answering)."
			: "No printers yet. Printers on your network that need no driver appear here by themselves; "
			  "click + to add one by its address.");
		return;
	}
	gtk_image_set_from_icon_name(GTK_IMAGE(detail_icon), p->name ? "printer" : "printer-network", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(detail_icon), 64);
	gtk_label_set_text(GTK_LABEL(detail_name), p->info && *p->info ? p->info : p->name);
	g_autofree char *st = status_words(p);
	g_autofree char *full = p->message && *p->message && p->state != IPP_PSTATE_IDLE
		? g_strdup_printf("%s\n%s", st, p->message) : g_strdup(st);
	gtk_label_set_text(GTK_LABEL(detail_status), full);
	gtk_label_set_text(GTK_LABEL(detail_kind), p->model && *p->model ? p->model : "Driverless printer");
	gtk_label_set_text(GTK_LABEL(detail_place), p->location && *p->location ? p->location : "—");
	gtk_widget_set_visible(queue_btn, p->name != NULL);
	gtk_widget_set_visible(add_here_btn, p->name == NULL);
	gtk_widget_set_sensitive(add_here_btn, !busy);
}

static void fill_defaults(void)
{
	filling = TRUE;
	gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(default_combo));
	int active = -1, n = 0;
	for (guint i = 0; last && i < last->printers->len; i++) {
		Printer *p = last->printers->pdata[i];
		if (!p->name)
			continue;
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(default_combo), p->name, p->info && *p->info ? p->info : p->name);
		if (!g_strcmp0(p->name, last->def))
			active = n;
		n++;
	}
	if (!n)
		gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(default_combo), "", "None");
	gtk_combo_box_set_active(GTK_COMBO_BOX(default_combo), MAX(active, 0));
	gtk_widget_set_sensitive(default_combo, n > 0);
	filling = FALSE;
}

static Printer *printer_copy(Printer *p)
{
	Printer *c = g_memdup2(p, sizeof *p);
	c->name = g_strdup(p->name);
	c->info = g_strdup(p->info);
	c->location = g_strdup(p->location);
	c->model = g_strdup(p->model);
	c->uri = g_strdup(p->uri);
	c->reasons = g_strdup(p->reasons);
	c->message = g_strdup(p->message);
	return c;
}

static void fill(Scan *s)
{
	/* (a quick look, at the queues only: those nearby are still the last look's, less any now added) */
	for (guint i = 0; !s->nearby && last && i < last->printers->len; i++) {
		Printer *p = last->printers->pdata[i];
		gboolean added = FALSE;
		for (guint k = 0; !p->name && k < s->printers->len; k++)
			added |= same_printer(((Printer *)s->printers->pdata[k])->uri, p->uri);
		if (!p->name && !added)
			g_ptr_array_add(s->printers, printer_copy(p));
	}
	scan_free(last);
	last = s;
	filling = TRUE;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(list));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	GtkListBoxRow *pick = NULL;
	for (guint i = 0; i < s->printers->len; i++) {
		Printer *p = s->printers->pdata[i];
		GtkWidget *row = printer_row(p);
		gtk_container_add(GTK_CONTAINER(list), row);
		if (!g_strcmp0(key_of(p), chosen))
			pick = GTK_LIST_BOX_ROW(row);
	}
	if (!pick && s->printers->len) {
		pick = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0);
		g_free(chosen);
		chosen = g_strdup(key_of(s->printers->pdata[0]));
	}
	gtk_widget_show_all(list);
	gtk_list_box_select_row(GTK_LIST_BOX(list), pick);
	filling = FALSE;
	fill_defaults();
	show_detail();
	if (gtk_widget_get_visible(service_note) != !s->running) {
		gtk_widget_set_visible(service_note, !s->running);
		settings_fit();
	}
}

static void on_scanned(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src;
	(void)u;
	gboolean current = GPOINTER_TO_UINT(g_task_get_task_data(G_TASK(res))) >> 1 == generation;
	Scan *s = g_task_propagate_pointer(G_TASK(res), NULL);
	if (current)
		scanning = FALSE;
	if (!s)
		return;
	if (!current) {
		scan_free(s);
		return;
	}
	if (!list || !gtk_widget_get_mapped(list)) {
		scan_free(s);
		return;
	}
	fill(s);
}

static void rescan(gboolean nearby)
{
	if (scanning || !list)
		return;
	scanning = TRUE;
	if (!cancel)
		cancel = g_cancellable_new();
	GTask *t = g_task_new(NULL, cancel, on_scanned, NULL);
	generation = (generation + 1) & 0xffffff;
	g_task_set_task_data(t, GUINT_TO_POINTER((guint)nearby | generation << 1), NULL);
	g_task_run_in_thread(t, scan_thread);
	g_object_unref(t);
}

/* Every few seconds while the pane is open: what the printers are doing, and who's nearby. */
static gboolean on_tick(gpointer u)
{
	(void)u;
	if (!list || !gtk_widget_get_mapped(list)) {
		timer = 0;
		return G_SOURCE_REMOVE;
	}
	rescan(TRUE);
	return G_SOURCE_CONTINUE;
}

static void on_row(GtkListBox *lb, GtkListBoxRow *row, gpointer u)
{
	(void)lb;
	(void)u;
	if (filling || !row)
		return;
	g_free(chosen);
	chosen = g_strdup(g_object_get_data(G_OBJECT(row), "key"));
	show_detail();
}

/* ---- Adding and removing (g4-settings-helper, through pkexec) ---- */

/* A queue's name from what a printer is called: letters, digits, - and _ ("HP LaserJet M110w" ->
 * "HP_LaserJet_M110w"), and not one already used. */
static char *queue_name(const char *info)
{
	GString *g = g_string_new("");
	for (const char *c = info ? info : ""; *c && g->len < 48; c++) {
		if (g_ascii_isalnum(*c) || *c == '-' || *c == '_')
			g_string_append_c(g, *c);
		else if ((*c == ' ' || *c == '.' || *c == '@' || *c == '(' || *c == ')') && g->len && g->str[g->len - 1] != '_')
			g_string_append_c(g, '_');
	}
	while (g->len && g->str[g->len - 1] == '_')
		g_string_truncate(g, g->len - 1);
	if (!g->len || !g_ascii_isalnum(g->str[0]))
		g_string_prepend(g, "Printer");
	char *base = g_string_free(g, FALSE), *name = g_strdup(base);
	for (int n = 2; find(last, name) && n < 100; n++) {
		g_free(name);
		name = g_strdup_printf("%s_%d", base, n);
	}
	g_free(base);
	return name;
}

static void on_helper_done(gboolean ok, const char *error, gpointer u)
{
	char *what = u;
	busy = FALSE;
	if (!ok && error)
		message(what, error);
	g_free(what);
	show_detail();
	scanning = FALSE;       /* (what a look under way found is already out of date) */
	rescan(FALSE);
}

static void add_printer(const char *info, const char *uri, const char *model)
{
	g_autofree char *name = queue_name(info);
	const char *args[] = {"printer-add", name, uri, model, NULL};
	busy = TRUE;
	show_detail();
	gtk_label_set_text(GTK_LABEL(detail_status), "Adding the printer: asking it what it can do…");
	g_autofree char *what = g_strdup_printf("“%s” couldn’t be added.", info);
	run_helper(args, NULL, on_helper_done, g_strdup(what));
	g_free(chosen);
	chosen = g_strdup(name);
}

static void on_add_here(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	Printer *p = chosen_printer();
	if (p && !p->name && !busy)
		add_printer(p->info, p->uri, "everywhere");
}

static void on_minus(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	Printer *p = chosen_printer();
	if (!p || !p->name || busy)
		return;
	g_autofree char *title = g_strdup_printf("Delete “%s”?", p->info && *p->info ? p->info : p->name);
	if (!confirm(title, "Its waiting documents are deleted with it. A printer on the network can be added again.",
		     "Delete Printer"))
		return;
	const char *args[] = {"printer-remove", p->name, NULL};
	busy = TRUE;
	g_autofree char *what = g_strdup_printf("“%s” couldn’t be deleted.", p->info && *p->info ? p->info : p->name);
	run_helper(args, NULL, on_helper_done, g_strdup(what));
	g_clear_pointer(&chosen, g_free);
}

/* The Add window: the printers nearby not added yet, those on USB, or one by its address. */
typedef struct {
	GtkWidget *dialog, *list, *address, *note;
	gboolean usb_done;      /* CUPS has said which USB printers it sees */
} AddWin;

static void usb_found(const char *dclass, const char *id, const char *info, const char *make_model,
		      const char *uri, const char *location, void *u)
{
	(void)dclass;
	(void)make_model;
	(void)location;
	GPtrArray *a = u;
	if (g_str_has_prefix(uri, "usb:")) {
		g_ptr_array_add(a, g_strdup(info && *info ? info : uri));
		g_ptr_array_add(a, g_strdup(uri));
		g_ptr_array_add(a, g_strdup(id ? id : ""));
	}
}

static void usb_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)data;
	(void)c;
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	/* (deprecated in CUPS 2.x's headers, with nothing in its place: lpinfo -v asks the same way) */
	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	cupsGetDevices(CUPS_HTTP_DEFAULT, 5, "usb", CUPS_EXCLUDE_NONE, usb_found, a);
	G_GNUC_END_IGNORE_DEPRECATIONS
	g_task_return_pointer(t, a, (GDestroyNotify)g_ptr_array_unref);
}

static void add_row(GtkWidget *lb, const char *icon, const char *title, const char *sub, const char *uri, const char *id)
{
	GtkWidget *row = gtk_list_box_row_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *img = gtk_image_new_from_icon_name(icon, GTK_ICON_SIZE_LARGE_TOOLBAR);
	gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *l = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_pack_start(GTK_BOX(words), l, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), note_new(sub), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), words, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(row), box);
	g_object_set_data_full(G_OBJECT(row), "uri", g_strdup(uri), g_free);
	g_object_set_data_full(G_OBJECT(row), "title", g_strdup(title), g_free);
	g_object_set_data_full(G_OBJECT(row), "id", g_strdup(id ? id : ""), g_free);
	gtk_widget_show_all(row);
	gtk_container_add(GTK_CONTAINER(lb), row);
}

static void on_usb(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src;
	AddWin *aw = u;
	GPtrArray *a = g_task_propagate_pointer(G_TASK(res), NULL);
	if (a && aw->dialog) {
		for (guint i = 0; i + 2 < a->len; i += 3)
			add_row(aw->list, "printer", a->pdata[i], "USB", a->pdata[i + 1], a->pdata[i + 2]);
		gtk_label_set_text(GTK_LABEL(aw->note), "");
	}
	if (a)
		g_ptr_array_unref(a);
	aw->usb_done = TRUE;
	if (!aw->dialog)
		g_free(aw);
}

static void on_add_destroy(GtkWidget *w, AddWin *aw)
{
	(void)w;
	aw->dialog = NULL;
	if (aw->usb_done)
		g_free(aw);
}

/* A USB printer's driver: the best CUPS has for its device ID ("everywhere" can't ask a USB printer). */
static char *usb_model(const char *device_id)
{
	ipp_t *req = ippNewRequest(IPP_OP_CUPS_GET_PPDS);
	if (device_id && *device_id)
		ippAddString(req, IPP_TAG_OPERATION, IPP_TAG_TEXT, "ppd-device-id", NULL, device_id);
	ippAddInteger(req, IPP_TAG_OPERATION, IPP_TAG_INTEGER, "limit", 1);
	ippAddString(req, IPP_TAG_OPERATION, IPP_TAG_KEYWORD, "requested-attributes", NULL, "ppd-name");
	ipp_t *resp = cupsDoRequest(CUPS_HTTP_DEFAULT, req, "/");
	const char *n = resp ? attr_text(resp, "ppd-name") : NULL;
	char *out = n && device_id && *device_id ? g_strdup(n) : NULL;
	ippDelete(resp);
	return out;
}

static void on_add_response(GtkDialog *d, int response, AddWin *aw)
{
	if (response == GTK_RESPONSE_OK) {
		const char *addr = gtk_entry_get_text(GTK_ENTRY(aw->address));
		GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(aw->list));
		if (*addr) {
			/* An address: IPP Everywhere at its usual place. */
			g_autofree char *a = g_strstrip(g_strdup(addr));
			gboolean ok = *a && !strpbrk(a, " \"'\\<>`");
			if (!ok) {
				gtk_label_set_text(GTK_LABEL(aw->note), "That isn’t an address: try one like 192.168.1.20 or printer.local.");
				return;
			}
			g_autofree char *uri = strstr(a, "://") ? g_strdup(a) : g_strdup_printf("ipp://%s/ipp/print", a);
			add_printer(a, uri, "everywhere");
		} else if (row) {
			const char *uri = g_object_get_data(G_OBJECT(row), "uri"), *title = g_object_get_data(G_OBJECT(row), "title");
			if (g_str_has_prefix(uri, "usb:")) {
				g_autofree char *model = usb_model(g_object_get_data(G_OBJECT(row), "id"));
				if (!model) {
					gtk_label_set_text(GTK_LABEL(aw->note), "This printer needs a driver G4 Linux doesn’t have yet: "
							   "look for one in the App Store (Gutenprint, HP's printers, others).");
					return;
				}
				add_printer(title, uri, model);
			} else {
				add_printer(title, uri, "everywhere");
			}
		} else {
			return;
		}
	}
	gtk_widget_destroy(GTK_WIDGET(d));
}

static void on_plus(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	if (busy)
		return;
	AddWin *aw = g_new0(AddWin, 1);
	GtkWidget *d = gtk_dialog_new_with_buttons("Add a Printer", GTK_WINDOW(settings_window),
						   GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT | GTK_DIALOG_USE_HEADER_BAR,
						   "Cancel", GTK_RESPONSE_CANCEL, "Add", GTK_RESPONSE_OK, NULL);
	aw->dialog = d;
	gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
	GtkWidget *area = gtk_dialog_get_content_area(GTK_DIALOG(d));
	gtk_container_set_border_width(GTK_CONTAINER(area), 14);
	gtk_box_set_spacing(GTK_BOX(area), 8);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(scroll, 420, 200);
	aw->list = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(aw->list), "g4s-list");
	gtk_container_add(GTK_CONTAINER(scroll), aw->list);
	gtk_box_pack_start(GTK_BOX(area), scroll, TRUE, TRUE, 0);
	for (guint i = 0; last && i < last->printers->len; i++) {
		Printer *p = last->printers->pdata[i];
		if (!p->name)
			add_row(aw->list, "printer-network", p->info, p->model && *p->model ? p->model : "On the network, no driver needed",
				p->uri, NULL);
	}
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_box_pack_start(GTK_BOX(row), gtk_label_new("Or its address:"), FALSE, FALSE, 0);
	aw->address = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(aw->address), "192.168.1.20 or printer.local");
	gtk_entry_set_activates_default(GTK_ENTRY(aw->address), TRUE);
	gtk_box_pack_start(GTK_BOX(row), aw->address, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(area), row, FALSE, FALSE, 0);
	aw->note = note_new("Looking for printers on USB…");
	gtk_box_pack_start(GTK_BOX(area), aw->note, FALSE, FALSE, 0);
	g_signal_connect(d, "response", G_CALLBACK(on_add_response), aw);
	g_signal_connect(d, "destroy", G_CALLBACK(on_add_destroy), aw);
	gtk_widget_show_all(d);
	/* (USB: CUPS asks its usb backend, which takes a moment; the window doesn't wait) */
	GTask *t = g_task_new(NULL, NULL, on_usb, aw);
	g_task_run_in_thread(t, usb_thread);
	g_object_unref(t);
}

/* ---- Default printer (this account's) and paper size (the Mac's) ---- */

static void on_default(GtkComboBox *c, gpointer u)
{
	(void)u;
	const char *name = gtk_combo_box_get_active_id(c);
	if (filling || !name || !*name)
		return;
	cups_dest_t *dests = NULL;
	int n = cupsGetDests2(CUPS_HTTP_DEFAULT, &dests);
	for (int i = 0; i < n; i++)
		dests[i].is_default = !dests[i].instance && !strcmp(dests[i].name, name);
	if (n && cupsSetDests2(CUPS_HTTP_DEFAULT, n, dests) != 0)
		message("The default printer couldn’t be set.", cupsLastErrorString());
	cupsFreeDests(n, dests);
	if (last) {
		g_free(last->def);
		last->def = g_strdup(name);
	}
}

static const char *const papers[] = {"a4", "letter", "legal", "a5", "a3", "b5", "tabloid", NULL};
static const char *const paper_names[] = {"A4", "US Letter", "US Legal", "A5", "A3", "B5", "Tabloid", NULL};

static int paper_now(void)
{
	g_autofree char *f = sys_path("/etc/papersize"), *text = NULL;
	if (g_file_get_contents(f, &text, NULL, NULL)) {
		g_strstrip(text);
		for (int i = 0; papers[i]; i++)
			if (!g_ascii_strcasecmp(text, papers[i]))
				return i;
	}
	return 0;
}

static void on_paper_done(gboolean ok, const char *error, gpointer u)
{
	(void)u;
	if (!ok && error)
		message("The paper size couldn’t be changed.", error);
	filling = TRUE;
	gtk_combo_box_set_active(GTK_COMBO_BOX(paper_combo), paper_now());
	filling = FALSE;
}

static void on_paper(GtkComboBox *c, gpointer u)
{
	(void)u;
	int i = gtk_combo_box_get_active(c);
	if (filling || i < 0 || i == paper_now())
		return;
	const char *args[] = {"paper-size", papers[i], NULL};
	run_helper(args, NULL, on_paper_done, NULL);
}

/* ---- The print queue ---- */

typedef struct {
	GtkWidget *win, *list, *pause, *cancel_btn, *hold, *state;
	char *printer;
	guint timer;
	gboolean paused, asking;
} Queue;

typedef struct {
	int n;
	cups_job_t *jobs;
	int state;
	char *reasons;
} QueueScan;

static void queue_scan_free(QueueScan *q)
{
	cupsFreeJobs(q->n, q->jobs);
	g_free(q->reasons);
	g_free(q);
}

static void queue_thread(GTask *t, gpointer src, gpointer data, GCancellable *c)
{
	(void)src;
	(void)c;
	const char *printer = data;
	QueueScan *q = g_new0(QueueScan, 1);
	q->n = cupsGetJobs2(CUPS_HTTP_DEFAULT, &q->jobs, printer, 0, CUPS_WHICHJOBS_ACTIVE);
	if (q->n < 0)
		q->n = 0;
	cups_dest_t *d = cupsGetNamedDest(CUPS_HTTP_DEFAULT, printer, NULL);
	if (d) {
		const char *s = cupsGetOption("printer-state", d->num_options, d->options);
		q->state = s ? atoi(s) : IPP_PSTATE_IDLE;
		q->reasons = g_strdup(cupsGetOption("printer-state-reasons", d->num_options, d->options));
		cupsFreeDests(1, d);
	}
	g_task_return_pointer(t, q, (GDestroyNotify)queue_scan_free);
}

static void queue_buttons(Queue *qw)
{
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(qw->list));
	gtk_widget_set_sensitive(qw->cancel_btn, row != NULL);
	gtk_widget_set_sensitive(qw->hold, row != NULL);
	if (row)
		gtk_button_set_label(GTK_BUTTON(qw->hold),
				     GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "held")) ? "Resume" : "Hold");
}

static void on_queue(GObject *src, GAsyncResult *res, gpointer u)
{
	(void)src;
	Queue *qw = u;
	qw->asking = FALSE;
	QueueScan *q = g_task_propagate_pointer(G_TASK(res), NULL);
	if (!q)
		return;
	if (!qw->win) {
		queue_scan_free(q);
		g_free(qw->printer);
		g_free(qw);
		return;
	}
	GtkListBoxRow *sel = gtk_list_box_get_selected_row(GTK_LIST_BOX(qw->list));
	int keep = sel ? GPOINTER_TO_INT(g_object_get_data(G_OBJECT(sel), "job")) : 0;
	GList *kids = gtk_container_get_children(GTK_CONTAINER(qw->list));
	for (GList *l = kids; l; l = l->next)
		gtk_widget_destroy(l->data);
	g_list_free(kids);
	for (int i = 0; i < q->n; i++) {
		cups_job_t *j = &q->jobs[i];
		GtkWidget *row = gtk_list_box_row_new();
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		GtkWidget *t = gtk_label_new(j->title && *j->title ? j->title : "Untitled");
		gtk_label_set_xalign(GTK_LABEL(t), 0);
		gtk_label_set_ellipsize(GTK_LABEL(t), PANGO_ELLIPSIZE_MIDDLE);
		const char *what = j->state == IPP_JSTATE_PROCESSING ? "Printing" : j->state == IPP_JSTATE_HELD ? "On hold"
				 : j->state == IPP_JSTATE_STOPPED ? "Stopped" : "Waiting";
		g_autofree char *size = g_format_size((guint64)j->size * 1024);
		g_autofree char *sub = g_strdup_printf("%s · %s · %s", what, j->user ? j->user : "", size);
		gtk_box_pack_start(GTK_BOX(box), t, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(box), note_new(sub), FALSE, FALSE, 0);
		gtk_container_add(GTK_CONTAINER(row), box);
		g_object_set_data(G_OBJECT(row), "job", GINT_TO_POINTER(j->id));
		g_object_set_data(G_OBJECT(row), "held", GINT_TO_POINTER(j->state == IPP_JSTATE_HELD));
		gtk_widget_show_all(row);
		gtk_container_add(GTK_CONTAINER(qw->list), row);
		if (j->id == keep)
			gtk_list_box_select_row(GTK_LIST_BOX(qw->list), GTK_LIST_BOX_ROW(row));
	}
	qw->paused = q->state == IPP_PSTATE_STOPPED;
	gtk_button_set_label(GTK_BUTTON(qw->pause), qw->paused ? "Resume Printer" : "Pause Printer");
	gtk_label_set_text(GTK_LABEL(qw->state), q->n ? (qw->paused ? "Paused" : q->state == IPP_PSTATE_PROCESSING ? "Printing"
								       : "Waiting")
						   : qw->paused ? "Paused: nothing waiting" : "Nothing waiting to print");
	queue_buttons(qw);
	queue_scan_free(q);
}

static void queue_refresh(Queue *qw)
{
	if (qw->asking || !qw->win)
		return;
	qw->asking = TRUE;
	GTask *t = g_task_new(NULL, NULL, on_queue, qw);
	g_task_set_task_data(t, g_strdup(qw->printer), g_free);
	g_task_run_in_thread(t, queue_thread);
	g_object_unref(t);
}

static gboolean on_queue_tick(gpointer u)
{
	Queue *qw = u;
	if (!qw->win)
		return G_SOURCE_REMOVE;
	queue_refresh(qw);
	return G_SOURCE_CONTINUE;
}

static void on_queue_done(gboolean ok, const char *error, gpointer u)
{
	Queue *qw = u;
	if (!ok && error)
		message("The printer couldn’t be paused or resumed.", error);
	if (qw->win)
		queue_refresh(qw);
}

static void on_pause(GtkButton *b, Queue *qw)
{
	(void)b;
	const char *args[] = {qw->paused ? "printer-resume" : "printer-pause", qw->printer, NULL};
	run_helper(args, NULL, on_queue_done, qw);
}

static void on_job_cancel(GtkButton *b, Queue *qw)
{
	(void)b;
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(qw->list));
	if (!row)
		return;
	int id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "job"));
	if (cupsCancelJob2(CUPS_HTTP_DEFAULT, qw->printer, id, 0) != IPP_STATUS_OK)
		message("The document couldn’t be deleted.", cupsLastErrorString());
	queue_refresh(qw);
}

static void on_job_hold(GtkButton *b, Queue *qw)
{
	(void)b;
	GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(qw->list));
	if (!row)
		return;
	int id = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "job"));
	gboolean held = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "held"));
	ipp_t *req = ippNewRequest(held ? IPP_OP_RELEASE_JOB : IPP_OP_HOLD_JOB);
	g_autofree char *uri = g_strdup_printf("ipp://localhost/jobs/%d", id);
	ippAddString(req, IPP_TAG_OPERATION, IPP_TAG_URI, "job-uri", NULL, uri);
	ippAddString(req, IPP_TAG_OPERATION, IPP_TAG_NAME, "requesting-user-name", NULL, cupsUser());
	ippDelete(cupsDoRequest(CUPS_HTTP_DEFAULT, req, "/jobs/"));
	if (cupsLastError() > IPP_STATUS_OK_CONFLICTING)
		message("The document couldn’t be held or resumed.", cupsLastErrorString());
	queue_refresh(qw);
}

static void on_queue_row(GtkListBox *lb, GtkListBoxRow *row, Queue *qw)
{
	(void)lb;
	(void)row;
	queue_buttons(qw);
}

static void on_queue_destroy(GtkWidget *w, Queue *qw)
{
	(void)w;
	qw->win = NULL;
	if (qw->timer)
		g_source_remove(qw->timer);
	if (!qw->asking) {
		g_free(qw->printer);
		g_free(qw);
	}
}

static void open_queue(const char *printer, const char *title)
{
	Queue *qw = g_new0(Queue, 1);
	qw->printer = g_strdup(printer);
	qw->win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_transient_for(GTK_WINDOW(qw->win), GTK_WINDOW(settings_window));
	gtk_window_set_title(GTK_WINDOW(qw->win), title);
	gtk_window_set_default_size(GTK_WINDOW(qw->win), 440, 300);
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_container_set_border_width(GTK_CONTAINER(box), 12);
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	GtkWidget *icon = gtk_image_new_from_icon_name("printer", GTK_ICON_SIZE_DIALOG);
	gtk_box_pack_start(GTK_BOX(top), icon, FALSE, FALSE, 0);
	GtkWidget *words = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	GtkWidget *name = gtk_label_new(title);
	gtk_label_set_xalign(GTK_LABEL(name), 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(name), "g4s-big");
	qw->state = note_new("");
	gtk_box_pack_start(GTK_BOX(words), name, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(words), qw->state, FALSE, FALSE, 0);
	gtk_widget_set_valign(words, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(top), words, TRUE, TRUE, 0);
	qw->pause = gtk_button_new_with_label("Pause Printer");
	gtk_widget_set_valign(qw->pause, GTK_ALIGN_CENTER);
	g_signal_connect(qw->pause, "clicked", G_CALLBACK(on_pause), qw);
	gtk_box_pack_end(GTK_BOX(top), qw->pause, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 0);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	qw->list = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(qw->list), "g4s-list");
	g_signal_connect(qw->list, "row-selected", G_CALLBACK(on_queue_row), qw);
	gtk_container_add(GTK_CONTAINER(scroll), qw->list);
	gtk_box_pack_start(GTK_BOX(box), scroll, TRUE, TRUE, 0);
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	qw->cancel_btn = gtk_button_new_with_label("Delete");
	qw->hold = gtk_button_new_with_label("Hold");
	g_signal_connect(qw->cancel_btn, "clicked", G_CALLBACK(on_job_cancel), qw);
	g_signal_connect(qw->hold, "clicked", G_CALLBACK(on_job_hold), qw);
	gtk_box_pack_start(GTK_BOX(bar), qw->cancel_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(bar), qw->hold, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(box), bar, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(qw->win), box);
	g_signal_connect(qw->win, "destroy", G_CALLBACK(on_queue_destroy), qw);
	gtk_widget_show_all(qw->win);
	queue_buttons(qw);
	queue_refresh(qw);
	qw->timer = g_timeout_add_seconds(2, on_queue_tick, qw);
}

static void on_open_queue(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	Printer *p = chosen_printer();
	if (p && p->name)
		open_queue(p->name, p->info && *p->info ? p->info : p->name);
}

/* ---- The pane ---- */

static GtkWidget *detail_row(GtkWidget *grid, int y, const char *caption)
{
	GtkWidget *c = gtk_label_new(caption);
	gtk_label_set_xalign(GTK_LABEL(c), 1);
	gtk_style_context_add_class(gtk_widget_get_style_context(c), "g4s-caption");
	gtk_widget_set_valign(c, GTK_ALIGN_START);
	GtkWidget *v = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(v), 0);
	gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(v), 30);
	gtk_label_set_selectable(GTK_LABEL(v), FALSE);
	gtk_grid_attach(GTK_GRID(grid), c, 0, y, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, y, 1, 1);
	return v;
}

G_MODULE_EXPORT void printers_module_shown(void)
{
	filling = TRUE;
	gtk_combo_box_set_active(GTK_COMBO_BOX(paper_combo), paper_now());
	filling = FALSE;
	rescan(TRUE);
	if (!timer)
		timer = g_timeout_add_seconds(6, on_tick, NULL);
}

G_MODULE_EXPORT void printers_module_hidden(void)
{
	if (timer) {
		g_source_remove(timer);
		timer = 0;
	}
}

G_MODULE_EXPORT GtkWidget *printers_module_build(void)
{
	GtkWidget *page = page_new();
	GtkWidget *g = group_new(page, NULL);
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);

	/* The printers, + and − under them */
	GtkWidget *left = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(scroll, 220, 250);
	list = gtk_list_box_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(list), "g4s-list");
	g_signal_connect(list, "row-selected", G_CALLBACK(on_row), NULL);
	g_signal_connect(list, "destroy", G_CALLBACK(gtk_widget_destroyed), &list);
	gtk_container_add(GTK_CONTAINER(scroll), list);
	gtk_box_pack_start(GTK_BOX(left), scroll, TRUE, TRUE, 0);
	GtkWidget *pm = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_style_context_add_class(gtk_widget_get_style_context(pm), "linked");
	GtkWidget *plus = gtk_button_new_with_label("+");
	gtk_widget_set_tooltip_text(plus, "Add a printer");
	minus_btn = gtk_button_new_with_label("−");
	gtk_widget_set_tooltip_text(minus_btn, "Delete the printer");
	g_signal_connect(plus, "clicked", G_CALLBACK(on_plus), NULL);
	g_signal_connect(minus_btn, "clicked", G_CALLBACK(on_minus), NULL);
	gtk_box_pack_start(GTK_BOX(pm), plus, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(pm), minus_btn, FALSE, FALSE, 0);
	gtk_widget_set_margin_top(pm, 4);
	gtk_box_pack_start(GTK_BOX(left), pm, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), left, FALSE, FALSE, 0);

	/* The one chosen */
	GtkWidget *right = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	empty_note = note_new("Looking for printers…");
	gtk_widget_set_valign(empty_note, GTK_ALIGN_CENTER);
	gtk_widget_set_no_show_all(empty_note, TRUE);
	gtk_box_pack_start(GTK_BOX(right), empty_note, TRUE, TRUE, 0);
	detail_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
	detail_icon = gtk_image_new_from_icon_name("printer", GTK_ICON_SIZE_DIALOG);
	gtk_image_set_pixel_size(GTK_IMAGE(detail_icon), 64);
	gtk_box_pack_start(GTK_BOX(head), detail_icon, FALSE, FALSE, 0);
	GtkWidget *hv = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
	detail_name = gtk_label_new("");
	gtk_label_set_xalign(GTK_LABEL(detail_name), 0);
	gtk_label_set_line_wrap(GTK_LABEL(detail_name), TRUE);
	gtk_style_context_add_class(gtk_widget_get_style_context(detail_name), "g4s-big");
	gtk_box_pack_start(GTK_BOX(hv), detail_name, FALSE, FALSE, 0);
	queue_btn = gtk_button_new_with_label("Open Print Queue…");
	gtk_widget_set_halign(queue_btn, GTK_ALIGN_START);
	g_signal_connect(queue_btn, "clicked", G_CALLBACK(on_open_queue), NULL);
	gtk_box_pack_start(GTK_BOX(hv), queue_btn, FALSE, FALSE, 0);
	add_here_btn = gtk_button_new_with_label("Add Printer");
	gtk_style_context_add_class(gtk_widget_get_style_context(add_here_btn), "suggested-action");
	gtk_widget_set_halign(add_here_btn, GTK_ALIGN_START);
	g_signal_connect(add_here_btn, "clicked", G_CALLBACK(on_add_here), NULL);
	gtk_box_pack_start(GTK_BOX(hv), add_here_btn, FALSE, FALSE, 0);
	gtk_widget_set_valign(hv, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(head), hv, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(detail_box), head, FALSE, FALSE, 0);
	GtkWidget *grid = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
	gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
	detail_place = detail_row(grid, 0, "Location:");
	detail_kind = detail_row(grid, 1, "Kind:");
	detail_status = detail_row(grid, 2, "Status:");
	gtk_box_pack_start(GTK_BOX(detail_box), grid, FALSE, FALSE, 0);
	/* (its parts shown now, and it shown or hidden by show_detail: no_show_all after show_all, which
	 * does nothing to a widget that has it) */
	gtk_widget_show_all(detail_box);
	gtk_widget_set_no_show_all(detail_box, TRUE);
	gtk_box_pack_start(GTK_BOX(right), detail_box, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(row), right, TRUE, TRUE, 0);
	group_add(g, row);

	g = group_new(page, NULL);
	default_combo = gtk_combo_box_text_new();
	g_signal_connect(default_combo, "changed", G_CALLBACK(on_default), NULL);
	group_row(g, "Default printer", default_combo);
	paper_combo = combo_new((const char *const *)paper_names, paper_now(), G_CALLBACK(on_paper), NULL);
	group_row(g, "Default paper size", paper_combo);
	row_note(page, "Printers on your network that need no driver (AirPrint, IPP Everywhere, Mopria) are listed by "
		       "themselves, and every program can print to them. Older printers' drivers are in the App Store.");
	service_note = row_note(page, "Printing (CUPS) isn’t running. Restarting the Mac starts it; so does "
				      "sudo rc-service cupsd start in Terminal.");
	gtk_widget_set_no_show_all(service_note, TRUE);
	show_detail();
	printers_module_shown();
	return page;
}
