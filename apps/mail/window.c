/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The mail window, laid out as Mail's in Mac OS X 10.15: a toolbar (Get Mail, New
 * Message; Archive; Delete and Junk; Reply, Reply All and Forward; Flag; Move to; the
 * search field), the favourites bar (Mailboxes, Inbox, Sent, Drafts), then three
 * columns: the mailboxes, the message list, and the message.
 *
 * The list is made to stay quick with tens of thousands of messages on a G4: its
 * model is just a row count and an array of message ids in order (one row per
 * conversation); a row's words are read from the cache only when it's drawn, a page
 * of 48 rows at a time, and only the last few thousand rows read are kept. The tree
 * view is in fixed-height mode, so it never measures rows it doesn't show. */
#include "mail.h"
#include "g4menu.h"
#include "g4glass.h"
#include "g4frame.h"

GtkWindow *main_window;
sqlite3 *ui_db;

/* ---- What the list shows ---- */

typedef struct {
	GArray *folders;         /* gint64 */
	char *name;              /* "Inbox" */
	int role;                /* the folders' role, for the favourites and the toolbar */
	gboolean flagged;        /* the Flagged smart mailbox */
	char *key;               /* to find its sidebar row again */
} View;

static View view;

typedef struct {
	gint64 id, thread;       /* the newest message of the conversation */
	int count, unread, flagged;
} Entry;

typedef struct {
	char *who, *subject, *preview, *date;
	int flags;
	gboolean attach;
} RowInfo;

#define PAGE 48
#define KEEP_PAGES 90

static GArray *order;            /* Entry */
static RowInfo **rows;           /* order->len pointers, NULL until read */
static GQueue pages = G_QUEUE_INIT;
static sqlite3_stmt *row_stmt;
static char *search_text;
static GHashTable *search_hits;  /* gint64 ids the servers found */
static guint search_serial;
static int sort_by;              /* 0 date, 1 from, 2 subject, 3 size */
static gboolean sort_up, only_unread, conversations = TRUE, sent_view;
static guint rebuild_source, side_source;

/* ---- The widgets ---- */

static GtkWidget *side_view, *side_box, *list_view, *list_col, *status_btn, *status_label, *search;
static GtkTreeStore *side_store;
static GtkWidget *b_archive, *b_delete, *b_junk, *b_reply, *b_reply_all, *b_forward, *b_flag, *b_move;
static GtkWidget *fav_inbox, *fav_sent, *fav_drafts, *fav_side, *sort_label, *filter_btn;
static GtkWidget *outer_pane, *inner_pane;
static Viewer *viewer;
static gboolean side_updating;

enum { S_KIND, S_ICON, S_NAME, S_COUNT, S_FOLDERS, S_ACCT, S_ROLE, S_KEY, S_N };
enum { K_HEAD, K_ITEM, K_ACCOUNT, K_GROUP };

static void list_rebuild(gboolean keep_selection);
static void update_toolbar(void);
static void menus_update(int selected);
static void side_rebuild(void);
static void update_title(void);
static void set_view(const char *folders, const char *name, int role, const char *key);

/* ======================================================================== */
/* The list's model: just rows                                              */
/* ======================================================================== */

typedef struct {
	GObject parent;
	int n, stamp;
} MsgModel;
typedef struct {
	GObjectClass parent_class;
} MsgModelClass;

static void msg_model_iface(GtkTreeModelIface *i);
G_DEFINE_TYPE_WITH_CODE(MsgModel, msg_model, G_TYPE_OBJECT, G_IMPLEMENT_INTERFACE(GTK_TYPE_TREE_MODEL, msg_model_iface))

static void msg_model_init(MsgModel *m) { m->stamp = g_random_int(); }
static void msg_model_class_init(MsgModelClass *c) { (void)c; }

static GtkTreeModelFlags mm_flags(GtkTreeModel *m) { (void)m; return GTK_TREE_MODEL_LIST_ONLY | GTK_TREE_MODEL_ITERS_PERSIST; }
static gint mm_n_columns(GtkTreeModel *m) { (void)m; return 1; }
static GType mm_column_type(GtkTreeModel *m, gint i) { (void)m; (void)i; return G_TYPE_INT; }

static gboolean mm_set(MsgModel *m, GtkTreeIter *it, int i)
{
	if (i < 0 || i >= m->n)
		return FALSE;
	it->stamp = m->stamp;
	it->user_data = GINT_TO_POINTER(i);
	return TRUE;
}

static gboolean mm_get_iter(GtkTreeModel *tm, GtkTreeIter *it, GtkTreePath *p)
{
	return gtk_tree_path_get_depth(p) == 1 && mm_set((MsgModel *)tm, it, gtk_tree_path_get_indices(p)[0]);
}

static GtkTreePath *mm_get_path(GtkTreeModel *tm, GtkTreeIter *it)
{
	(void)tm;
	return gtk_tree_path_new_from_indices(GPOINTER_TO_INT(it->user_data), -1);
}

static void mm_get_value(GtkTreeModel *tm, GtkTreeIter *it, gint col, GValue *v)
{
	(void)tm;
	(void)col;
	g_value_init(v, G_TYPE_INT);
	g_value_set_int(v, GPOINTER_TO_INT(it->user_data));
}

static gboolean mm_iter_next(GtkTreeModel *tm, GtkTreeIter *it)
{
	return mm_set((MsgModel *)tm, it, GPOINTER_TO_INT(it->user_data) + 1);
}

static gboolean mm_iter_children(GtkTreeModel *tm, GtkTreeIter *it, GtkTreeIter *parent)
{
	return !parent && mm_set((MsgModel *)tm, it, 0);
}

static gboolean mm_has_child(GtkTreeModel *tm, GtkTreeIter *it) { (void)tm; (void)it; return FALSE; }
static gint mm_n_children(GtkTreeModel *tm, GtkTreeIter *it) { return it ? 0 : ((MsgModel *)tm)->n; }

static gboolean mm_nth_child(GtkTreeModel *tm, GtkTreeIter *it, GtkTreeIter *parent, gint n)
{
	return !parent && mm_set((MsgModel *)tm, it, n);
}

static gboolean mm_parent(GtkTreeModel *tm, GtkTreeIter *it, GtkTreeIter *child) { (void)tm; (void)it; (void)child; return FALSE; }

static void msg_model_iface(GtkTreeModelIface *i)
{
	i->get_flags = mm_flags;
	i->get_n_columns = mm_n_columns;
	i->get_column_type = mm_column_type;
	i->get_iter = mm_get_iter;
	i->get_path = mm_get_path;
	i->get_value = mm_get_value;
	i->iter_next = mm_iter_next;
	i->iter_children = mm_iter_children;
	i->iter_has_child = mm_has_child;
	i->iter_n_children = mm_n_children;
	i->iter_nth_child = mm_nth_child;
	i->iter_parent = mm_parent;
}

/* ---- Rows' words, read a page at a time ---- */

static void row_free(RowInfo *r)
{
	if (!r)
		return;
	g_free(r->who);
	g_free(r->subject);
	g_free(r->preview);
	g_free(r->date);
	g_free(r);
}

static void rows_clear(void)
{
	for (guint i = 0; rows && order && i < order->len; i++)
		row_free(rows[i]);
	g_clear_pointer(&rows, g_free);
	g_queue_clear(&pages);
}

static RowInfo *read_row(gint64 id)
{
	if (!row_stmt)
		sqlite3_prepare_v2(ui_db, "SELECT from_name, from_addr, to_list, subject, preview, date, flags, attach FROM msgs WHERE id=?",
				   -1, &row_stmt, NULL);
	sqlite3_reset(row_stmt);
	sqlite3_bind_int64(row_stmt, 1, id);
	RowInfo *r = g_new0(RowInfo, 1);
	if (sqlite3_step(row_stmt) == SQLITE_ROW) {
		const char *fn = (const char *)sqlite3_column_text(row_stmt, 0);
		const char *fa = (const char *)sqlite3_column_text(row_stmt, 1);
		const char *to = (const char *)sqlite3_column_text(row_stmt, 2);
		if (sent_view && to) {
			/* in Sent and Drafts, who it's to */
			GPtrArray *l = addr_parse(to);
			GString *s = g_string_new(NULL);
			for (guint i = 0; i < l->len && i < 3; i++) {
				Addr *a = l->pdata[i];
				g_string_append_printf(s, "%s%s", s->len ? ", " : "", a->name ? a->name : a->addr);
			}
			if (l->len > 3)
				g_string_append(s, "…");
			r->who = g_string_free(s, FALSE);
			addr_list_free(l);
		} else {
			r->who = g_strdup(fn && *fn ? fn : fa ? fa : "");
		}
		const char *sub = (const char *)sqlite3_column_text(row_stmt, 3);
		r->subject = g_strdup(sub && *sub ? sub : "(No Subject)");
		r->preview = g_strdup((const char *)sqlite3_column_text(row_stmt, 4));
		r->date = fmt_list_date(sqlite3_column_int64(row_stmt, 5));
		r->flags = sqlite3_column_int(row_stmt, 6);
		r->attach = sqlite3_column_int(row_stmt, 7);
	} else {
		r->who = g_strdup("");
		r->subject = g_strdup("");
		r->date = g_strdup("");
		r->flags = F_SEEN;
	}
	/* done with it: a statement left mid-step keeps its read transaction open, and with
	 * it this connection's view of the cache, from before the workers' latest writes */
	sqlite3_reset(row_stmt);
	return r;
}

static RowInfo *row_info(int i)
{
	if (!order || i < 0 || (guint)i >= order->len)
		return NULL;
	if (!rows[i]) {
		int p = i / PAGE;
		for (int k = p * PAGE; k < (p + 1) * PAGE && (guint)k < order->len; k++)
			if (!rows[k])
				rows[k] = read_row(g_array_index(order, Entry, k).id);
		g_queue_push_tail(&pages, GINT_TO_POINTER(p));
		if (g_queue_get_length(&pages) > KEEP_PAGES) {
			int old = GPOINTER_TO_INT(g_queue_pop_head(&pages));
			if (old != p)
				for (int k = old * PAGE; k < (old + 1) * PAGE && (guint)k < order->len; k++)
					g_clear_pointer(&rows[k], row_free);
		}
	}
	return rows[i];
}

/* ======================================================================== */
/* Drawing a message row                                                    */
/* ======================================================================== */

typedef struct {
	GtkCellRenderer parent;
	int row;
} MsgCell;
typedef struct {
	GtkCellRendererClass parent_class;
} MsgCellClass;
G_DEFINE_TYPE(MsgCell, msg_cell, GTK_TYPE_CELL_RENDERER)

static PangoFontDescription *f_bold, *f_text, *f_small;

static int preview_lines(void)
{
	return setting_int("preview-lines", 2);
}

static int row_height(void)
{
	return 50 + 16 * preview_lines();
}

static void msg_cell_init(MsgCell *c) { (void)c; }

static void mc_preferred_height(GtkCellRenderer *c, GtkWidget *w, gint *min, gint *nat)
{
	(void)c;
	(void)w;
	if (min)
		*min = row_height();
	if (nat)
		*nat = row_height();
}

static void mc_preferred_width(GtkCellRenderer *c, GtkWidget *w, gint *min, gint *nat)
{
	(void)c;
	(void)w;
	if (min)
		*min = 120;
	if (nat)
		*nat = 300;
}

/* A colour of the theme's (g4_*: Light or Dark, and the accent), as 0xRRGGBB. */
static unsigned theme_rgb(GtkWidget *w, const char *name, unsigned fallback)
{
	GdkRGBA c;
	if (!gtk_style_context_lookup_color(gtk_widget_get_style_context(w), name, &c))
		return fallback;
	return ((unsigned)(c.red * 255 + .5) << 16) | ((unsigned)(c.green * 255 + .5) << 8) | (unsigned)(c.blue * 255 + .5);
}

static void set_rgb(cairo_t *cr, unsigned rgb, double a)
{
	cairo_set_source_rgba(cr, ((rgb >> 16) & 255) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, a);
}

static PangoLayout *text_layout(cairo_t *cr, const char *s, PangoFontDescription *f, int width, int lines)
{
	PangoLayout *l = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(l, f);
	pango_layout_set_text(l, s ? s : "", -1);
	pango_layout_set_width(l, MAX(width, 1) * PANGO_SCALE);
	pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	if (lines > 1) {
		pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
		pango_layout_set_height(l, -lines);
	}
	return l;
}

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
	cairo_close_path(cr);
}

static void mc_render(GtkCellRenderer *cell, cairo_t *cr, GtkWidget *w, const GdkRectangle *bg, const GdkRectangle *area,
		      GtkCellRendererState state)
{
	(void)area;
	MsgCell *c = (MsgCell *)cell;
	RowInfo *r = row_info(c->row);
	if (!r || !order || c->row >= (int)order->len)
		return;
	Entry *e = &g_array_index(order, Entry, c->row);
	gboolean sel = (state & GTK_CELL_RENDERER_SELECTED) != 0;
	gboolean focus = sel && gtk_widget_has_focus(w) && gtk_window_is_active(GTK_WINDOW(gtk_widget_get_toplevel(w)));
	unsigned text = theme_rgb(w, "g4_text", 0x1d1d1f), grey = theme_rgb(w, "g4_text_secondary", 0x86868b),
		 blue = theme_rgb(w, "g4_accent", 0x0a78f0);
	if (sel) {
		set_rgb(cr, focus ? blue : theme_rgb(w, "g4_unfocused_selection", 0xdcdcdf), 1);
		cairo_rectangle(cr, bg->x, bg->y, bg->width, bg->height);
		cairo_fill(cr);
		if (focus)
			text = grey = 0xffffff;
	} else {
		set_rgb(cr, theme_rgb(w, "g4_separator", 0xe5e5ea), 1);
		cairo_rectangle(cr, bg->x + 22, bg->y + bg->height - 1, bg->width - 22, 1);
		cairo_fill(cr);
	}
	int x = bg->x + 22, y = bg->y + 8, wd = bg->width - 22 - 12;
	gboolean unread = e->unread > 0 || !(r->flags & F_SEEN);
	/* the gutter: unread, flagged, answered */
	if (unread) {
		set_rgb(cr, focus ? 0xffffff : blue, 1);
		cairo_arc(cr, bg->x + 11, y + 9, 4.5, 0, 2 * G_PI);
		cairo_fill(cr);
	} else if (r->flags & (F_ANSWERED | F_FORWARDED)) {
		GdkRGBA g = {((grey >> 16) & 255) / 255.0, ((grey >> 8) & 255) / 255.0, (grey & 255) / 255.0, 1};
		icon_draw(cr, r->flags & F_ANSWERED ? IC_REPLIED : IC_FORWARDED, bg->x + 5, y + 3, 12, &g);
	}
	if (e->flagged || (r->flags & F_FLAGGED)) {
		GdkRGBA o = {1, .58, 0, 1};
		if (focus)
			o = (GdkRGBA){1, 1, 1, 1};
		cairo_save(cr);
		icon_draw(cr, IC_FLAG, bg->x + 5, y + 21, 12, &o);
		cairo_restore(cr);
	}
	/* line 1: who, and at the right the date, the paperclip and the conversation's size */
	PangoLayout *dl = text_layout(cr, r->date, f_small, 200, 1);
	int dw, dh;
	pango_layout_get_pixel_size(dl, &dw, &dh);
	int right = x + wd;
	set_rgb(cr, grey, 1);
	cairo_move_to(cr, right - dw, y + 2);
	pango_cairo_show_layout(cr, dl);
	g_object_unref(dl);
	right -= dw + 6;
	if (r->attach) {
		GdkRGBA g = {((grey >> 16) & 255) / 255.0, ((grey >> 8) & 255) / 255.0, (grey & 255) / 255.0, 1};
		icon_draw(cr, IC_ATTACH, right - 13, y + 2, 13, &g);
		right -= 17;
	}
	if (e->count > 1) {
		char n[16];
		g_snprintf(n, sizeof n, "%d", e->count);
		PangoLayout *nl = text_layout(cr, n, f_small, 60, 1);
		int nw, nh;
		pango_layout_get_pixel_size(nl, &nw, &nh);
		double pw = nw + 10;
		rounded(cr, right - pw, y + 2, pw, 15, 4);
		set_rgb(cr, grey, .9);
		cairo_set_line_width(cr, 1);
		cairo_stroke(cr);
		cairo_move_to(cr, right - pw + 5, y + 2 + (15 - nh) / 2.0);
		pango_cairo_show_layout(cr, nl);
		g_object_unref(nl);
		right -= pw + 6;
	}
	PangoLayout *l = text_layout(cr, r->who, f_bold, right - x - 4, 1);
	set_rgb(cr, text, 1);
	cairo_move_to(cr, x, y);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	/* line 2: the subject */
	l = text_layout(cr, r->subject, f_text, wd, 1);
	cairo_move_to(cr, x, y + 18);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
	/* lines 3 and 4: the start of the message */
	int pl = preview_lines();
	if (pl > 0 && r->preview && *r->preview) {
		l = text_layout(cr, r->preview, f_small, wd, pl);
		set_rgb(cr, grey, 1);
		cairo_move_to(cr, x, y + 37);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
	}
}

static void msg_cell_class_init(MsgCellClass *k)
{
	GtkCellRendererClass *c = GTK_CELL_RENDERER_CLASS(k);
	c->render = mc_render;
	c->get_preferred_height = mc_preferred_height;
	c->get_preferred_width = mc_preferred_width;
	f_bold = pango_font_description_from_string("Inter Semi-Bold 10");
	pango_font_description_set_absolute_size(f_bold, 13.5 * PANGO_SCALE);
	f_text = pango_font_description_from_string("Inter 10");
	pango_font_description_set_absolute_size(f_text, 13 * PANGO_SCALE);
	f_small = pango_font_description_from_string("Inter 10");
	pango_font_description_set_absolute_size(f_small, 12 * PANGO_SCALE);
}

static void list_cell_data(GtkTreeViewColumn *col, GtkCellRenderer *cell, GtkTreeModel *m, GtkTreeIter *it, gpointer u)
{
	(void)col;
	(void)m;
	(void)u;
	((MsgCell *)cell)->row = GPOINTER_TO_INT(it->user_data);
}

/* ======================================================================== */
/* Drawing a sidebar row                                                    */
/* ======================================================================== */

typedef struct {
	GtkCellRenderer parent;
	int kind, icon, count;
	char *name, *acct;
} SideCell;
typedef struct {
	GtkCellRendererClass parent_class;
} SideCellClass;
G_DEFINE_TYPE(SideCell, side_cell, GTK_TYPE_CELL_RENDERER)

static void side_cell_init(SideCell *c) { (void)c; }

static void sc_preferred_height(GtkCellRenderer *c, GtkWidget *w, gint *min, gint *nat)
{
	(void)c;
	(void)w;
	if (min)
		*min = 26;
	if (nat)
		*nat = 26;
}

static void sc_preferred_width(GtkCellRenderer *c, GtkWidget *w, gint *min, gint *nat)
{
	(void)c;
	(void)w;
	if (min)
		*min = 80;
	if (nat)
		*nat = 160;
}

static void sc_render(GtkCellRenderer *cell, cairo_t *cr, GtkWidget *w, const GdkRectangle *bg, const GdkRectangle *area,
		      GtkCellRendererState state)
{
	SideCell *c = (SideCell *)cell;
	gboolean sel = (state & GTK_CELL_RENDERER_SELECTED) != 0 && c->kind == K_ITEM;
	gboolean focus = sel && gtk_widget_has_focus(w);
	unsigned text = theme_rgb(w, "g4_text", 0x1d1d1f), grey = theme_rgb(w, "g4_text_secondary", 0x86868b), ic = grey,
		 accent = theme_rgb(w, "g4_accent", 0x0a78f0);
	if (sel) {
		set_rgb(cr, focus ? accent : theme_rgb(w, "g4_sidebar_selection", 0xcfcfd2), 1);
		cairo_rectangle(cr, bg->x, bg->y, bg->width, bg->height);
		cairo_fill(cr);
		if (focus)
			text = ic = grey = 0xffffff;
	}
	if (c->kind != K_ITEM) {
		/* a heading: the section's or the account's name, small and grey */
		PangoFontDescription *h = pango_font_description_copy(f_bold);
		pango_font_description_set_absolute_size(h, 11.5 * PANGO_SCALE);
		PangoLayout *l = text_layout(cr, c->name, h, area->width - 24, 1);
		set_rgb(cr, grey, 1);
		cairo_move_to(cr, bg->x + 12, bg->y + 9);
		pango_cairo_show_layout(cr, l);
		g_object_unref(l);
		pango_font_description_free(h);
		Account *a = c->acct ? account_by_id(c->acct) : NULL;
		if (a && a->status) {
			GdkRGBA o = {1, .58, 0, 1};
			icon_draw(cr, IC_WARNING, bg->x + bg->width - 26, bg->y + 7, 14, &o);
		}
		return;
	}
	GdkRGBA icol = {((ic >> 16) & 255) / 255.0, ((ic >> 8) & 255) / 255.0, (ic & 255) / 255.0, 1};
	if (!focus && c->icon == IC_FLAG)
		icol = (GdkRGBA){1, .58, 0, 1};
	else if (!focus) {
		unsigned g = theme_rgb(w, "g4_glyph", 0x6b6b70);
		icol = (GdkRGBA){((g >> 16) & 255) / 255.0, ((g >> 8) & 255) / 255.0, (g & 255) / 255.0, 1};
	}
	icon_draw(cr, c->icon, area->x + 2, bg->y + 4, 18, &icol);
	int right = bg->x + bg->width - 10;
	if (c->count > 0) {
		char n[16];
		g_snprintf(n, sizeof n, "%d", c->count);
		PangoFontDescription *h = pango_font_description_copy(f_bold);
		pango_font_description_set_absolute_size(h, 11 * PANGO_SCALE);
		PangoLayout *nl = text_layout(cr, n, h, 80, 1);
		int nw, nh;
		pango_layout_get_pixel_size(nl, &nw, &nh);
		double pw = MAX(nw + 12, 20);
		rounded(cr, right - pw, bg->y + 5, pw, 16, 8);
		set_rgb(cr, focus ? 0xffffff : theme_rgb(w, "g4_text_tertiary", 0x9a9aa0), 1);
		cairo_fill(cr);
		set_rgb(cr, focus ? accent : 0xffffff, 1);
		cairo_move_to(cr, right - pw + (pw - nw) / 2, bg->y + 5 + (16 - nh) / 2.0);
		pango_cairo_show_layout(cr, nl);
		g_object_unref(nl);
		pango_font_description_free(h);
		right -= pw + 6;
	}
	PangoLayout *l = text_layout(cr, c->name, f_text, right - (area->x + 26), 1);
	set_rgb(cr, text, 1);
	cairo_move_to(cr, area->x + 26, bg->y + 5);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

static void side_cell_finalize(GObject *o)
{
	SideCell *c = (SideCell *)o;
	g_free(c->name);
	g_free(c->acct);
	G_OBJECT_CLASS(side_cell_parent_class)->finalize(o);
}

static void side_cell_class_init(SideCellClass *k)
{
	GtkCellRendererClass *c = GTK_CELL_RENDERER_CLASS(k);
	c->render = sc_render;
	c->get_preferred_height = sc_preferred_height;
	c->get_preferred_width = sc_preferred_width;
	G_OBJECT_CLASS(k)->finalize = side_cell_finalize;
}

static void side_cell_data(GtkTreeViewColumn *col, GtkCellRenderer *cell, GtkTreeModel *m, GtkTreeIter *it, gpointer u)
{
	(void)col;
	(void)u;
	SideCell *c = (SideCell *)cell;
	g_free(c->name);
	g_free(c->acct);
	gtk_tree_model_get(m, it, S_KIND, &c->kind, S_ICON, &c->icon, S_NAME, &c->name, S_COUNT, &c->count, S_ACCT, &c->acct, -1);
}

/* ======================================================================== */
/* The list: building its order                                            */
/* ======================================================================== */

static char *like_pattern(const char *s)
{
	GString *o = g_string_new("%");
	for (const char *p = s; *p; p++) {
		if (*p == '%' || *p == '_' || *p == '\\')
			g_string_append_c(o, '\\');
		g_string_append_c(o, *p);
	}
	g_string_append_c(o, '%');
	return g_string_free(o, FALSE);
}

static gint64 selected_id(void)
{
	GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	GList *l = gtk_tree_selection_get_selected_rows(s, NULL);
	gint64 id = 0;
	if (l) {
		int i = gtk_tree_path_get_indices(l->data)[0];
		if (order && (guint)i < order->len)
			id = g_array_index(order, Entry, i).id;
	}
	g_list_free_full(l, (GDestroyNotify)gtk_tree_path_free);
	return id;
}

static GArray *build_order(void)
{
	GArray *order = g_array_new(FALSE, FALSE, sizeof(Entry));
	if (!view.folders || !view.folders->len)
		return order;
	GString *q = g_string_new("SELECT id, thread, flags FROM msgs WHERE folder IN (");
	for (guint i = 0; i < view.folders->len; i++)
		g_string_append_printf(q, "%s%" G_GINT64_FORMAT, i ? "," : "", g_array_index(view.folders, gint64, i));
	g_string_append(q, ") AND (flags & 8) = 0");
	if (view.flagged)
		g_string_append(q, " AND (flags & 4) != 0");
	if (only_unread)
		g_string_append(q, " AND (flags & 1) = 0");
	gboolean searching = search_text && *search_text;
	if (searching) {
		g_string_append(q, " AND (subject LIKE ?1 ESCAPE '\\' OR from_name LIKE ?1 ESCAPE '\\' OR from_addr LIKE ?1 ESCAPE '\\'"
			       " OR to_list LIKE ?1 ESCAPE '\\' OR preview LIKE ?1 ESCAPE '\\'");
		if (search_hits && g_hash_table_size(search_hits)) {
			g_string_append(q, " OR id IN (");
			GHashTableIter it;
			gpointer k;
			g_hash_table_iter_init(&it, search_hits);
			gboolean first = TRUE;
			while (g_hash_table_iter_next(&it, &k, NULL)) {
				g_string_append_printf(q, "%s%" G_GINT64_FORMAT, first ? "" : ",", *(gint64 *)k);
				first = FALSE;
			}
			g_string_append_c(q, ')');
		}
		g_string_append_c(q, ')');
	}
	static const char *by[] = {"date", "lower(COALESCE(NULLIF(from_name,''), from_addr))", "lower(subject)", "size"};
	gboolean up = sort_by == 0 ? sort_up : !sort_up;
	g_string_append_printf(q, " ORDER BY %s %s, uid %s", by[sort_by], up ? "ASC" : "DESC", up ? "ASC" : "DESC");
	sqlite3_stmt *s = NULL;
	if (sqlite3_prepare_v2(ui_db, q->str, -1, &s, NULL) != SQLITE_OK) {
		g_printerr("g4-mail: list: %s\n", sqlite3_errmsg(ui_db));
		g_string_free(q, TRUE);
		return order;
	}
	char *pat = searching ? like_pattern(search_text) : NULL;
	if (pat)
		sqlite3_bind_text(s, 1, pat, -1, SQLITE_TRANSIENT);
	/* one row per conversation (when sorted by date and not searching): the newest */
	gboolean group = conversations && sort_by == 0 && !searching;
	GHashTable *seen = group ? g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL) : NULL;
	while (sqlite3_step(s) == SQLITE_ROW) {
		gint64 id = sqlite3_column_int64(s, 0), th = sqlite3_column_int64(s, 1);
		int fl = sqlite3_column_int(s, 2);
		if (group) {
			gpointer at = g_hash_table_lookup(seen, &th);
			if (at) {
				Entry *e = &g_array_index(order, Entry, GPOINTER_TO_INT(at) - 1);
				e->count++;
				e->unread += !(fl & F_SEEN);
				e->flagged += !!(fl & F_FLAGGED);
				continue;
			}
			gint64 *k = g_new(gint64, 1);
			*k = th;
			g_hash_table_insert(seen, k, GINT_TO_POINTER(order->len + 1));
		}
		Entry e = {id, th, 1, !(fl & F_SEEN), !!(fl & F_FLAGGED)};
		g_array_append_val(order, e);
	}
	sqlite3_finalize(s);
	if (seen)
		g_hash_table_unref(seen);
	g_free(pat);
	g_string_free(q, TRUE);
	return order;
}

static gboolean same_rows(GArray *a, GArray *b)
{
	if (!a || !b || a->len != b->len)
		return FALSE;
	for (guint i = 0; i < a->len; i++)
		if (g_array_index(a, Entry, i).id != g_array_index(b, Entry, i).id)
			return FALSE;
	return TRUE;
}

typedef struct {
	gint64 sel;
	double pos;
} Restore;

/* After a new model is laid out: back to where the list was, the selection in sight. */
static gboolean restore_scroll(gpointer u)
{
	Restore *r = u;
	GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(list_view));
	gtk_adjustment_set_value(adj, r->pos);
	for (guint i = 0; r->sel && order && i < order->len; i++)
		if (g_array_index(order, Entry, i).id == r->sel) {
			GdkRectangle cell, vis;
			GtkTreePath *p = gtk_tree_path_new_from_indices(i, -1);
			gtk_tree_view_get_background_area(GTK_TREE_VIEW(list_view), p, NULL, &cell);
			gtk_tree_view_get_visible_rect(GTK_TREE_VIEW(list_view), &vis);
			if (cell.y < 0 || cell.y + cell.height > vis.height)
				gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(list_view), p, NULL, FALSE, 0, 0);
			gtk_tree_path_free(p);
			break;
		}
	g_free(r);
	return G_SOURCE_REMOVE;
}

static void list_rebuild(gboolean keep)
{
	gint64 was = keep ? selected_id() : 0;
	GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(list_view));
	double pos = gtk_adjustment_get_value(adj);
	gint64 t0 = g_get_monotonic_time();
	GArray *fresh = build_order();
	if (keep && same_rows(order, fresh)) {
		/* the same messages in the same order (flags changed, say): just drawn again */
		rows_clear();
		g_array_unref(order);
		order = fresh;
		rows = g_new0(RowInfo *, order->len + 1);
		gtk_widget_queue_draw(list_view);
		update_toolbar();
		update_title();
		return;
	}
	if (order) {
		rows_clear();
		g_array_unref(order);
	}
	order = fresh;
	rows = g_new0(RowInfo *, order->len + 1);
	MsgModel *m = g_object_new(msg_model_get_type(), NULL);
	m->n = order ? order->len : 0;
	GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	g_signal_handlers_block_matched(sel, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, list_view);
	gtk_tree_view_set_model(GTK_TREE_VIEW(list_view), GTK_TREE_MODEL(m));
	g_object_unref(m);
	gboolean found = FALSE;
	if (was) {
		for (guint i = 0; i < order->len; i++)
			if (g_array_index(order, Entry, i).id == was) {
				GtkTreePath *p = gtk_tree_path_new_from_indices(i, -1);
				gtk_tree_selection_select_path(sel, p);
				gtk_tree_path_free(p);
				found = TRUE;
				break;
			}
	}
	g_signal_handlers_unblock_matched(sel, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, list_view);
	if (keep) {
		Restore *r = g_new0(Restore, 1);
		r->sel = found ? was : 0;
		r->pos = pos;
		g_idle_add_full(G_PRIORITY_HIGH_IDLE + 30, restore_scroll, r, NULL);
	}
	if (was && !found)
		viewer_show(viewer, 0, NULL);
	dbg("list: %u rows in %d ms", order ? order->len : 0, (int)((g_get_monotonic_time() - t0) / 1000));
	update_toolbar();
	update_title();
}

static gboolean rebuild_later(gpointer u)
{
	(void)u;
	rebuild_source = 0;
	list_rebuild(TRUE);
	return G_SOURCE_REMOVE;
}

static void schedule_rebuild(void)
{
	if (!rebuild_source)
		rebuild_source = g_timeout_add(350, rebuild_later, NULL);
}

static gboolean in_view(gint64 folder)
{
	for (guint i = 0; view.folders && i < view.folders->len; i++)
		if (g_array_index(view.folders, gint64, i) == folder)
			return TRUE;
	return FALSE;
}

/* ======================================================================== */
/* What's selected, and doing things to it                                 */
/* ======================================================================== */

/* The selected rows' messages: each conversation's, within the view's folders. */
static GArray *selected_messages(gboolean whole_threads)
{
	GArray *ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	GList *l = gtk_tree_selection_get_selected_rows(s, NULL);
	for (GList *p = l; p; p = p->next) {
		int i = gtk_tree_path_get_indices(p->data)[0];
		if (!order || (guint)i >= order->len)
			continue;
		Entry *e = &g_array_index(order, Entry, i);
		if (e->count > 1 && whole_threads) {
			GArray *t = store_thread(ui_db, e->thread, (gint64 *)view.folders->data, view.folders->len);
			g_array_append_vals(ids, t->data, t->len);
			g_array_unref(t);
		} else {
			g_array_append_val(ids, e->id);
		}
	}
	g_list_free_full(l, (GDestroyNotify)gtk_tree_path_free);
	return ids;
}

typedef struct {
	gint64 folder;
	GArray *uids, *ids;
} Group;

/* The messages grouped by folder. */
static GPtrArray *by_folder(GArray *ids)
{
	GPtrArray *out = g_ptr_array_new();
	for (guint i = 0; i < ids->len; i++) {
		Msg *m = store_msg(ui_db, g_array_index(ids, gint64, i));
		if (!m)
			continue;
		Group *g = NULL;
		for (guint k = 0; k < out->len && !g; k++)
			if (((Group *)out->pdata[k])->folder == m->folder)
				g = out->pdata[k];
		if (!g) {
			g = g_new0(Group, 1);
			g->folder = m->folder;
			g->uids = g_array_new(FALSE, FALSE, sizeof(guint32));
			g->ids = g_array_new(FALSE, FALSE, sizeof(gint64));
			g_ptr_array_add(out, g);
		}
		g_array_append_val(g->uids, m->uid);
		g_array_append_val(g->ids, m->id);
		msg_free(m);
	}
	return out;
}

static void groups_free(GPtrArray *gs)
{
	for (guint i = 0; i < gs->len; i++) {
		Group *g = gs->pdata[i];
		g_array_unref(g->uids);
		g_array_unref(g->ids);
		g_free(g);
	}
	g_ptr_array_free(gs, TRUE);
}

static Account *account_of_folder(gint64 folder, Folder **out)
{
	Folder *f = store_folder(ui_db, folder);
	Account *a = f ? account_by_id(f->account) : NULL;
	if (out)
		*out = f;
	else
		folder_free(f);
	return a;
}

static gboolean counts_later(gpointer u)
{
	(void)u;
	side_source = 0;
	window_update_counts();
	return G_SOURCE_REMOVE;
}

static void counts_changed(void)
{
	if (!side_source)
		side_source = g_timeout_add(300, counts_later, NULL);
}

/* Change flags here at once, and on the server behind. */
static void set_flags(GArray *ids, gboolean add, int flag)
{
	GPtrArray *gs = by_folder(ids);
	for (guint i = 0; i < gs->len; i++) {
		Group *g = gs->pdata[i];
		Account *a = account_of_folder(g->folder, NULL);
		store_begin(ui_db);
		for (guint k = 0; k < g->ids->len; k++) {
			Msg *m = store_msg(ui_db, g_array_index(g->ids, gint64, k));
			if (m)
				store_set_flags(ui_db, m->id, add ? (m->flags | flag) : (m->flags & ~flag));
			msg_free(m);
		}
		store_commit(ui_db);
		store_folder_recount(ui_db, g->folder);
		if (a)
			sync_set_flags(a, g->folder, g->uids, add, flag);
	}
	groups_free(gs);
	/* the rows' words and the conversations' counts */
	list_rebuild(TRUE);
	counts_changed();
}

/* Remove from here at once (the row after takes the selection), then move or delete on the server. */
static void take_away(GArray *ids, int dest_role, gboolean junk)
{
	if (!ids->len)
		return;
	GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	GList *l = gtk_tree_selection_get_selected_rows(s, NULL);
	int last = -1, first = G_MAXINT;
	for (GList *p = l; p; p = p->next) {
		int i = gtk_tree_path_get_indices(p->data)[0];
		last = MAX(last, i);
		first = MIN(first, i);
	}
	g_list_free_full(l, (GDestroyNotify)gtk_tree_path_free);
	gint64 next = 0;
	if (order && last + 1 < (int)order->len)
		next = g_array_index(order, Entry, last + 1).id;
	else if (order && first > 0 && first != G_MAXINT)
		next = g_array_index(order, Entry, first - 1).id;
	GPtrArray *gs = by_folder(ids);
	for (guint i = 0; i < gs->len; i++) {
		Group *g = gs->pdata[i];
		Folder *f = NULL;
		Account *a = account_of_folder(g->folder, &f);
		if (!a || !f) {
			folder_free(f);
			continue;
		}
		if (dest_role < 0) {
			sync_delete(a, g->folder, g->uids);
		} else {
			gint64 dest = store_folder_role(ui_db, a->id, dest_role);
			if (!dest || dest == g->folder) {
				folder_free(f);
				continue;
			}
			if (junk)
				sync_set_flags(a, g->folder, g->uids, TRUE, F_JUNK);
			sync_move(a, g->folder, g->uids, dest);
		}
		store_remove_uids(ui_db, g->folder, (guint32 *)g->uids->data, g->uids->len);
		store_folder_recount(ui_db, g->folder);
		folder_free(f);
	}
	groups_free(gs);
	list_rebuild(FALSE);
	if (next) {
		for (guint i = 0; i < order->len; i++)
			if (g_array_index(order, Entry, i).id == next) {
				GtkTreePath *p = gtk_tree_path_new_from_indices(i, -1);
				gtk_tree_view_set_cursor(GTK_TREE_VIEW(list_view), p, NULL, FALSE);
				gtk_tree_path_free(p);
				break;
			}
	} else {
		viewer_show(viewer, 0, NULL);
	}
	counts_changed();
}

/* ---- Toolbar and keys ---- */

static void act_get_mail(void)
{
	for (guint i = 0; i < accounts->len; i++)
		sync_get_mail(accounts->pdata[i]);
}

static void act_compose(void)
{
	compose_new(window_current_account(), NULL, NULL);
}

static void act_delete(void)
{
	GArray *ids = selected_messages(TRUE);
	take_away(ids, -1, FALSE);
	g_array_unref(ids);
}

static void act_archive(void)
{
	GArray *ids = selected_messages(TRUE);
	take_away(ids, ROLE_ARCHIVE, FALSE);
	g_array_unref(ids);
}

static void act_junk(void)
{
	GArray *ids = selected_messages(TRUE);
	/* in Junk, the button says Not Junk: back to the Inbox */
	if (view.role == ROLE_JUNK)
		take_away(ids, ROLE_INBOX, FALSE);
	else
		take_away(ids, ROLE_JUNK, TRUE);
	g_array_unref(ids);
}

static void reply(ComposeKind k)
{
	gint64 id = viewer_msg(viewer);
	Message *m = viewer_message(viewer);
	if (!id || !m) {
		gdk_display_beep(gdk_display_get_default());
		return;
	}
	compose_from(k, id, m);
}

static void act_reply(void) { reply(C_REPLY); }
static void act_reply_all(void) { reply(C_REPLY_ALL); }
static void act_forward(void) { reply(C_FORWARD); }
static void act_print(void) { if (viewer) viewer_print(viewer, main_window); }

static gboolean all_have(GArray *ids, int flag)
{
	for (guint i = 0; i < ids->len; i++) {
		Msg *m = store_msg(ui_db, g_array_index(ids, gint64, i));
		gboolean has = m && (m->flags & flag);
		msg_free(m);
		if (!has)
			return FALSE;
	}
	return ids->len > 0;
}

static void act_flag(void)
{
	GArray *ids = selected_messages(FALSE);
	set_flags(ids, !all_have(ids, F_FLAGGED), F_FLAGGED);
	g_array_unref(ids);
}

static void act_toggle_read(void)
{
	GArray *ids = selected_messages(TRUE);
	set_flags(ids, !all_have(ids, F_SEEN), F_SEEN);
	g_array_unref(ids);
}

static void on_move_to(GtkMenuItem *mi, gpointer u)
{
	(void)u;
	gint64 dest = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(mi), "folder"));
	GArray *ids = selected_messages(TRUE);
	GPtrArray *gs = by_folder(ids);
	Folder *df = store_folder(ui_db, dest);
	for (guint i = 0; df && i < gs->len; i++) {
		Group *g = gs->pdata[i];
		Folder *f = NULL;
		Account *a = account_of_folder(g->folder, &f);
		/* (moving between accounts isn't something IMAP does in one step) */
		if (a && f && !strcmp(f->account, df->account) && g->folder != dest) {
			sync_move(a, g->folder, g->uids, dest);
			store_remove_uids(ui_db, g->folder, (guint32 *)g->uids->data, g->uids->len);
			store_folder_recount(ui_db, g->folder);
		}
		folder_free(f);
	}
	folder_free(df);
	groups_free(gs);
	g_array_unref(ids);
	list_rebuild(TRUE);
	counts_changed();
}

static GtkWidget *move_menu(void)
{
	GtkWidget *menu = gtk_menu_new();
	gtk_style_context_add_class(gtk_widget_get_style_context(menu), "g4mail");
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		GPtrArray *fs = store_folders(ui_db, a->id);
		if (accounts->len > 1) {
			GtkWidget *h = gtk_menu_item_new_with_label(a->desc);
			gtk_widget_set_sensitive(h, FALSE);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), h);
		}
		for (guint k = 0; k < fs->len; k++) {
			Folder *f = fs->pdata[k];
			if (f->flags & FOLDER_NOSELECT)
				continue;
			char *label = mutf7_decode(f->path);
			if (f->role == ROLE_INBOX) {
				g_free(label);
				label = g_strdup("Inbox");
			}
			GtkWidget *it = gtk_menu_item_new_with_label(label);
			g_free(label);
			g_object_set_data(G_OBJECT(it), "folder", GSIZE_TO_POINTER((gsize)f->id));
			gtk_widget_set_sensitive(it, !in_view(f->id));
			g_signal_connect(it, "activate", G_CALLBACK(on_move_to), NULL);
			gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
		}
		g_ptr_array_free(fs, TRUE);
	}
	gtk_widget_show_all(menu);
	return menu;
}

static void on_move_button(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *m = move_menu();
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void update_toolbar(void)
{
	GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	int n = gtk_tree_selection_count_selected_rows(s);
	gboolean one = n == 1, any = n > 0;
	gtk_widget_set_sensitive(b_delete, any);
	gtk_widget_set_sensitive(b_junk, any);
	gtk_widget_set_sensitive(b_flag, any);
	gtk_widget_set_sensitive(b_move, any);
	gtk_widget_set_sensitive(b_archive, any && view.role != ROLE_ARCHIVE);
	gtk_widget_set_sensitive(b_reply, one);
	gtk_widget_set_sensitive(b_reply_all, one);
	gtk_widget_set_sensitive(b_forward, one);
	gtk_widget_set_tooltip_text(b_junk, view.role == ROLE_JUNK ? "Not Junk" : "Move to Junk");
	menus_update(n);
}

/* ---- The list's events ---- */

static void on_list_selection(GtkTreeSelection *s, gpointer u)
{
	(void)u;
	update_toolbar();
	if (gtk_tree_selection_count_selected_rows(s) != 1) {
		if (!gtk_tree_selection_count_selected_rows(s))
			viewer_show(viewer, 0, NULL);
		return;
	}
	GList *l = gtk_tree_selection_get_selected_rows(s, NULL);
	int i = gtk_tree_path_get_indices(l->data)[0];
	g_list_free_full(l, (GDestroyNotify)gtk_tree_path_free);
	if (!order || (guint)i >= order->len)
		return;
	Entry *e = &g_array_index(order, Entry, i);
	GArray *thread = NULL;
	if (e->count > 1) {
		/* the conversation, with your replies from Sent too */
		GArray *fs = g_array_new(FALSE, FALSE, sizeof(gint64));
		g_array_append_vals(fs, view.folders->data, view.folders->len);
		for (guint k = 0; k < accounts->len; k++) {
			gint64 sent = store_folder_role(ui_db, ((Account *)accounts->pdata[k])->id, ROLE_SENT);
			if (sent && !in_view(sent))
				g_array_append_val(fs, sent);
		}
		thread = store_thread(ui_db, e->thread, (gint64 *)fs->data, fs->len);
		g_array_unref(fs);
	}
	viewer_show(viewer, e->id, thread);
	if (thread)
		g_array_unref(thread);
	/* read now (the whole conversation, as the Mac does): here, and on the server */
	RowInfo *r = row_info(i);
	if (r && (!(r->flags & F_SEEN) || e->unread > 0)) {
		GArray *all = e->count > 1 ? store_thread(ui_db, e->thread, (gint64 *)view.folders->data, view.folders->len)
					   : g_array_new(FALSE, FALSE, sizeof(gint64));
		if (e->count <= 1)
			g_array_append_val(all, e->id);
		GArray *unread = g_array_new(FALSE, FALSE, sizeof(gint64));
		for (guint k = 0; k < all->len; k++) {
			Msg *m = store_msg(ui_db, g_array_index(all, gint64, k));
			if (m && !(m->flags & F_SEEN)) {
				g_array_append_val(unread, m->id);
				store_set_flags(ui_db, m->id, m->flags | F_SEEN);
			}
			msg_free(m);
		}
		GPtrArray *gs = by_folder(unread);
		for (guint k = 0; k < gs->len; k++) {
			Group *g = gs->pdata[k];
			Account *a = account_of_folder(g->folder, NULL);
			store_folder_recount(ui_db, g->folder);
			if (a)
				sync_set_flags(a, g->folder, g->uids, TRUE, F_SEEN);
		}
		groups_free(gs);
		g_array_unref(unread);
		g_array_unref(all);
		r->flags |= F_SEEN;
		e->unread = 0;
		gtk_widget_queue_draw(list_view);
		counts_changed();
	}
}

static gboolean on_list_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)w;
	(void)u;
	if ((e->keyval == GDK_KEY_Delete || e->keyval == GDK_KEY_BackSpace) && !(e->state & gtk_accelerator_get_default_mod_mask())) {
		act_delete();
		return TRUE;
	}
	return FALSE;
}

static GtkWidget *mi(GtkWidget *menu, const char *label, void (*fn)(void))
{
	GtkWidget *it = gtk_menu_item_new_with_label(label);
	g_signal_connect_swapped(it, "activate", G_CALLBACK(fn), NULL);
	gtk_menu_shell_append(GTK_MENU_SHELL(menu), it);
	return it;
}

static gboolean on_list_button(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	if (e->type != GDK_BUTTON_PRESS || e->button != 3)
		return FALSE;
	GtkTreePath *p = NULL;
	if (gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)e->x, (int)e->y, &p, NULL, NULL, NULL)) {
		GtkTreeSelection *s = gtk_tree_view_get_selection(GTK_TREE_VIEW(w));
		if (!gtk_tree_selection_path_is_selected(s, p))
			gtk_tree_view_set_cursor(GTK_TREE_VIEW(w), p, NULL, FALSE);
		gtk_tree_path_free(p);
	}
	GtkWidget *m = gtk_menu_new();
	GArray *ids = selected_messages(TRUE);
	gboolean read = all_have(ids, F_SEEN), flagged = all_have(ids, F_FLAGGED);
	g_array_unref(ids);
	mi(m, "Reply", act_reply);
	mi(m, "Reply All", act_reply_all);
	mi(m, "Forward", act_forward);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	mi(m, read ? "Mark as Unread" : "Mark as Read", act_toggle_read);
	mi(m, flagged ? "Remove Flag" : "Flag", act_flag);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	GtkWidget *mv = gtk_menu_item_new_with_label("Move to");
	gtk_menu_item_set_submenu(GTK_MENU_ITEM(mv), move_menu());
	gtk_menu_shell_append(GTK_MENU_SHELL(m), mv);
	mi(m, "Archive", act_archive);
	mi(m, view.role == ROLE_JUNK ? "Not Junk" : "Move to Junk", act_junk);
	mi(m, "Delete", act_delete);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_pointer(GTK_MENU(m), (GdkEvent *)e);
	return TRUE;
}

/* ---- Search ---- */

static void on_search(GtkSearchEntry *e, gpointer u)
{
	(void)u;
	g_free(search_text);
	search_text = g_strdup(gtk_entry_get_text(GTK_ENTRY(e)));
	g_strstrip(search_text);
	if (search_hits)
		g_hash_table_remove_all(search_hits);
	search_serial++;
	list_rebuild(FALSE);
	/* the servers look through the messages' text too */
	if (strlen(search_text) >= 3)
		for (guint i = 0; view.folders && i < view.folders->len; i++) {
			gint64 f = g_array_index(view.folders, gint64, i);
			Account *a = account_of_folder(f, NULL);
			if (a)
				sync_search(a, f, search_text, search_serial);
		}
}

/* ======================================================================== */
/* The sidebar                                                              */
/* ======================================================================== */

static const char *role_name(int role)
{
	switch (role) {
	case ROLE_INBOX: return "Inbox";
	case ROLE_DRAFTS: return "Drafts";
	case ROLE_SENT: return "Sent";
	case ROLE_JUNK: return "Junk";
	case ROLE_TRASH: return "Trash";
	case ROLE_ARCHIVE: return "Archive";
	case ROLE_ALL: return "All Mail";
	case ROLE_FLAGGED: return "Starred";
	default: return "";
	}
}

static int folder_count(Folder *f)
{
	/* Drafts count what's there; the rest what's unread (not Sent, Trash or Junk) */
	if (f->role == ROLE_DRAFTS)
		return f->total;
	if (f->role == ROLE_SENT || f->role == ROLE_TRASH || f->role == ROLE_ALL || f->role == ROLE_ARCHIVE)
		return 0;
	return f->unseen;
}

static char *ids_string(GArray *ids)
{
	GString *s = g_string_new(NULL);
	for (guint i = 0; i < ids->len; i++)
		g_string_append_printf(s, "%s%" G_GINT64_FORMAT, i ? "," : "", g_array_index(ids, gint64, i));
	return g_string_free(s, FALSE);
}

static void add_row(GtkTreeIter *it, GtkTreeIter *parent, int kind, int icon, const char *name, int count, const char *folders,
		    const char *acct, int role, const char *key)
{
	gtk_tree_store_append(side_store, it, parent);
	gtk_tree_store_set(side_store, it, S_KIND, kind, S_ICON, icon, S_NAME, name, S_COUNT, count, S_FOLDERS, folders,
			   S_ACCT, acct, S_ROLE, role, S_KEY, key, -1);
}

static int flagged_count(void)
{
	sqlite3_stmt *s = NULL;
	sqlite3_prepare_v2(ui_db, "SELECT COUNT(*) FROM msgs WHERE (flags & 12) = 4", -1, &s, NULL);
	int n = sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int(s, 0) : 0;
	sqlite3_finalize(s);
	return n;
}

static gboolean find_key(GtkTreeModel *m, GtkTreeIter *parent, const char *key, GtkTreeIter *out)
{
	GtkTreeIter it;
	if (!gtk_tree_model_iter_children(m, &it, parent))
		return FALSE;
	do {
		char *k = NULL;
		gtk_tree_model_get(m, &it, S_KEY, &k, -1);
		gboolean same = k && !g_strcmp0(k, key);
		g_free(k);
		if (same) {
			*out = it;
			return TRUE;
		}
		if (find_key(m, &it, key, out))
			return TRUE;
	} while (gtk_tree_model_iter_next(m, &it));
	return FALSE;
}

static void side_rebuild(void)
{
	side_updating = TRUE;
	char *keep = g_strdup(view.key);
	gtk_tree_store_clear(side_store);
	GPtrArray *all = store_folders(ui_db, NULL);
	GtkTreeIter head, it, child;
	add_row(&head, NULL, K_HEAD, 0, "Mailboxes", 0, NULL, NULL, 0, NULL);
	int enabled = 0;
	for (guint i = 0; i < accounts->len; i++)
		enabled += ((Account *)accounts->pdata[i])->enabled;
	static const int ROLES[] = {ROLE_INBOX, ROLE_DRAFTS, ROLE_SENT, ROLE_JUNK, ROLE_TRASH, ROLE_ARCHIVE};
	for (gsize r = 0; r < G_N_ELEMENTS(ROLES); r++) {
		GArray *ids = g_array_new(FALSE, FALSE, sizeof(gint64));
		int count = 0;
		for (guint i = 0; i < all->len; i++) {
			Folder *f = all->pdata[i];
			Account *a = account_by_id(f->account);
			if (f->role == ROLES[r] && a && a->enabled) {
				g_array_append_val(ids, f->id);
				count += folder_count(f);
			}
		}
		if (ids->len || (ROLES[r] == ROLE_INBOX && enabled)) {
			char *fs = ids_string(ids), *key = g_strdup_printf("role:%d", ROLES[r]);
			add_row(&it, NULL, K_ITEM, role_icon(ROLES[r]), role_name(ROLES[r]), count, fs, NULL, ROLES[r], key);
			g_free(key);
			g_free(fs);
			/* with more than one account, each under the whole */
			if (enabled > 1 && ids->len > 1) {
				for (guint i = 0; i < all->len; i++) {
					Folder *f = all->pdata[i];
					Account *a = account_by_id(f->account);
					if (f->role != ROLES[r] || !a || !a->enabled)
						continue;
					char id[32], key2[48];
					g_snprintf(id, sizeof id, "%" G_GINT64_FORMAT, f->id);
					g_snprintf(key2, sizeof key2, "folder:%s", id);
					add_row(&child, &it, K_ITEM, role_icon(ROLES[r]), a->desc, folder_count(f), id, a->id, ROLES[r], key2);
				}
			}
		}
		g_array_unref(ids);
	}
	int fl = flagged_count();
	if (fl)
		add_row(&it, NULL, K_ITEM, IC_FLAG, "Flagged", fl, "*", NULL, ROLE_FLAGGED, "flagged");
	/* each account's other mailboxes, as their folders nest */
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		if (!a->enabled)
			continue;
		add_row(&head, NULL, K_ACCOUNT, 0, a->desc, 0, NULL, a->id, 0, NULL);
		GHashTable *parents = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)gtk_tree_iter_free);
		for (guint k = 0; k < all->len; k++) {
			Folder *f = all->pdata[k];
			if (strcmp(f->account, a->id) || (f->role && f->role != ROLE_ALL && f->role != ROLE_FLAGGED))
				continue;
			GtkTreeIter *parent = NULL;
			if (f->delim && strrchr(f->path, f->delim)) {
				char *pp = g_strndup(f->path, strrchr(f->path, f->delim) - f->path);
				parent = g_hash_table_lookup(parents, pp);
				g_free(pp);
			}
			char id[32], key[48];
			g_snprintf(id, sizeof id, "%" G_GINT64_FORMAT, f->id);
			g_snprintf(key, sizeof key, "folder:%s", id);
			const char *nm = f->role == ROLE_ALL || f->role == ROLE_FLAGGED ? role_name(f->role) : f->name;
			add_row(&it, parent, f->flags & FOLDER_NOSELECT ? K_GROUP : K_ITEM, role_icon(f->role), nm, folder_count(f),
				f->flags & FOLDER_NOSELECT ? NULL : id, a->id, f->role, key);
			g_hash_table_insert(parents, g_strdup(f->path), gtk_tree_iter_copy(&it));
		}
		g_hash_table_unref(parents);
	}
	g_ptr_array_free(all, TRUE);
	gtk_tree_view_expand_all(GTK_TREE_VIEW(side_view));
	/* the same row as before, chosen again */
	GtkTreeIter found;
	GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(side_view));
	char *now = NULL, *name = NULL;
	int role = 0;
	if (keep && find_key(GTK_TREE_MODEL(side_store), NULL, keep, &found)) {
		gtk_tree_selection_select_iter(sel, &found);
		gtk_tree_model_get(GTK_TREE_MODEL(side_store), &found, S_FOLDERS, &now, S_NAME, &name, S_ROLE, &role, -1);
	}
	side_updating = FALSE;
	/* the same row, but its folders changed (the account's mailboxes arrived): show them */
	if (now && view.folders && !view.flagged) {
		char *was = ids_string(view.folders);
		if (strcmp(was, now)) {
			char *title = g_strdup(view.name ? view.name : name);
			set_view(now, title, role, keep);
			g_free(title);
		}
		g_free(was);
	}
	g_free(now);
	g_free(name);
	g_free(keep);
}

static void set_view(const char *folders, const char *name, int role, const char *key)
{
	if (view.folders)
		g_array_unref(view.folders);
	view.folders = g_array_new(FALSE, FALSE, sizeof(gint64));
	view.flagged = folders && !strcmp(folders, "*");
	if (view.flagged) {
		GPtrArray *all = store_folders(ui_db, NULL);
		for (guint i = 0; i < all->len; i++) {
			Folder *f = all->pdata[i];
			if (f->role != ROLE_TRASH && f->role != ROLE_JUNK && f->role != ROLE_ALL)
				g_array_append_val(view.folders, f->id);
		}
		g_ptr_array_free(all, TRUE);
	} else if (folders) {
		gchar **v = g_strsplit(folders, ",", -1);
		for (int i = 0; v[i]; i++) {
			gint64 id = g_ascii_strtoll(v[i], NULL, 10);
			if (id)
				g_array_append_val(view.folders, id);
		}
		g_strfreev(v);
	}
	g_free(view.name);
	view.name = g_strdup(name);
	view.role = role;
	g_free(view.key);
	view.key = g_strdup(key);
	sent_view = role == ROLE_SENT || role == ROLE_DRAFTS;
	set_setting_str("view", key ? key : "");
	/* each account's worker looks at what's shown */
	for (guint i = 0; i < view.folders->len && !view.flagged; i++) {
		gint64 f = g_array_index(view.folders, gint64, i);
		Account *a = account_of_folder(f, NULL);
		if (a)
			sync_open_folder(a, f);
	}
	if (search_hits)
		g_hash_table_remove_all(search_hits);
	/* a search was in the mailbox we left */
	if (search_text && *search_text) {
		g_signal_handlers_block_by_func(search, on_search, NULL);
		gtk_entry_set_text(GTK_ENTRY(search), "");
		g_signal_handlers_unblock_by_func(search, on_search, NULL);
		g_clear_pointer(&search_text, g_free);
	}
	list_rebuild(FALSE);
	GtkAdjustment *adj = gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(list_view));
	gtk_adjustment_set_value(adj, 0);
	viewer_show(viewer, 0, NULL);
	/* the favourites bar shows where we are */
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fav_inbox), key && !strcmp(key, "role:1"));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fav_sent), key && !strcmp(key, "role:3"));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fav_drafts), key && !strcmp(key, "role:2"));
}

static void on_side_selection(GtkTreeSelection *s, gpointer u)
{
	(void)u;
	if (side_updating)
		return;
	GtkTreeModel *m;
	GtkTreeIter it;
	if (!gtk_tree_selection_get_selected(s, &m, &it))
		return;
	char *folders = NULL, *name = NULL, *key = NULL;
	int role = 0, kind = 0;
	gtk_tree_model_get(m, &it, S_FOLDERS, &folders, S_NAME, &name, S_ROLE, &role, S_KEY, &key, S_KIND, &kind, -1);
	if (kind == K_ITEM && folders && (!view.key || g_strcmp0(view.key, key))) {
		/* (a per-account Inbox is named for its account: the title says "Inbox — Account") */
		GtkTreeIter parent;
		char *title = NULL;
		if (gtk_tree_model_iter_parent(m, &parent, &it) && role) {
			title = g_strdup_printf("%s — %s", role_name(role), name);
		}
		set_view(folders, title ? title : name, role, key);
		g_free(title);
	}
	g_free(folders);
	g_free(name);
	g_free(key);
}

static gboolean side_selectable(GtkTreeSelection *s, GtkTreeModel *m, GtkTreePath *p, gboolean cur, gpointer u)
{
	(void)s;
	(void)cur;
	(void)u;
	GtkTreeIter it;
	int kind = K_HEAD;
	if (gtk_tree_model_get_iter(m, &it, p))
		gtk_tree_model_get(m, &it, S_KIND, &kind, -1);
	return kind == K_ITEM;
}

static gboolean on_side_button(GtkWidget *w, GdkEventButton *e, gpointer u)
{
	(void)u;
	GtkTreePath *p = NULL;
	if (e->type != GDK_BUTTON_PRESS || !gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(w), (int)e->x, (int)e->y, &p, NULL, NULL, NULL))
		return FALSE;
	GtkTreeIter it;
	int kind = 0;
	char *acct = NULL;
	gtk_tree_model_get_iter(GTK_TREE_MODEL(side_store), &it, p);
	gtk_tree_model_get(GTK_TREE_MODEL(side_store), &it, S_KIND, &kind, S_ACCT, &acct, -1);
	gtk_tree_path_free(p);
	Account *a = acct ? account_by_id(acct) : NULL;
	g_free(acct);
	/* an account's heading: its connection, and any problem */
	if (kind == K_ACCOUNT && a && e->button == 1) {
		account_info_sheet(main_window, a);
		return TRUE;
	}
	return FALSE;
}

static void select_key(const char *key)
{
	GtkTreeIter it;
	if (find_key(GTK_TREE_MODEL(side_store), NULL, key, &it))
		gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(side_view)), &it);
}

static void on_fav(GtkToggleButton *b, gpointer key)
{
	if (side_updating)
		return;
	if (!gtk_toggle_button_get_active(b)) {
		/* stays pressed while it's where we are */
		if (view.key && !strcmp(view.key, key)) {
			g_signal_handlers_block_by_func(b, on_fav, key);
			gtk_toggle_button_set_active(b, TRUE);
			g_signal_handlers_unblock_by_func(b, on_fav, key);
		}
		return;
	}
	select_key(key);
}

static void on_toggle_sidebar(void)
{
	gboolean show = !gtk_widget_get_visible(side_box);
	gtk_widget_set_visible(side_box, show);
	set_setting_bool("show-mailboxes", show);
	menus_update(-1);
}

/* ---- Counts: the sidebar's, the favourites', the title's, the Dock's ---- */

static void update_title(void)
{
	if (!main_window)
		return;
	int total = 0, unseen = 0;
	for (guint i = 0; view.folders && i < view.folders->len && !view.flagged; i++) {
		Folder *f = store_folder(ui_db, g_array_index(view.folders, gint64, i));
		if (f) {
			total += f->total;
			unseen += f->unseen;
		}
		folder_free(f);
	}
	if (view.flagged)
		total = order ? (int)order->len : 0;
	char *t;
	char *nt = g_strdup_printf("%'d", total);
	if (!view.name)
		t = g_strdup(APP_NAME);
	else if (unseen && view.role != ROLE_SENT && view.role != ROLE_DRAFTS)
		t = g_strdup_printf("%s (%s message%s, %d unread)", view.name, nt, total == 1 ? "" : "s", unseen);
	else
		t = g_strdup_printf("%s (%s message%s)", view.name, nt, total == 1 ? "" : "s");
	gtk_window_set_title(main_window, t);
	g_free(t);
	g_free(nt);
}

static void update_favourites(void)
{
	int drafts = 0;
	for (guint i = 0; i < accounts->len; i++) {
		gint64 d = store_folder_role(ui_db, ((Account *)accounts->pdata[i])->id, ROLE_DRAFTS);
		Folder *f = d ? store_folder(ui_db, d) : NULL;
		if (f)
			drafts += f->total;
		folder_free(f);
	}
	char *t = drafts ? g_strdup_printf("Drafts (%d)", drafts) : g_strdup("Drafts");
	gtk_button_set_label(GTK_BUTTON(fav_drafts), t);
	g_free(t);
}

void window_update_counts(void)
{
	if (!main_window)
		return;
	/* the sidebar's numbers, in place, so its selection and scrolling stay put */
	side_rebuild();
	update_favourites();
	update_title();
	char *b = setting_str("badge", "inbox");
	int unread = 0;
	if (g_strcmp0(b, "none")) {
		for (guint i = 0; i < accounts->len; i++) {
			gint64 in = store_folder_role(ui_db, ((Account *)accounts->pdata[i])->id, ROLE_INBOX);
			if (in)
				unread += store_unseen(ui_db, &in, 1);
		}
	}
	g_free(b);
	notify_badge(unread);
}

/* ======================================================================== */
/* Events from the workers                                                  */
/* ======================================================================== */

static GHashTable *cert_shown;   /* account ids with a certificate sheet up */

static void set_status(void)
{
	/* the first account with something to say */
	const char *text = NULL;
	gboolean problem = FALSE;
	for (guint i = 0; i < accounts->len && !text; i++) {
		Account *a = accounts->pdata[i];
		if (a->status) {
			text = a->status;
			problem = TRUE;
		}
	}
	gtk_label_set_text(GTK_LABEL(status_label), text ? text : "");
	gtk_widget_set_visible(status_btn, text != NULL);
	(void)problem;
}

void ui_event(Event *e)
{
	Account *a = e->acct ? account_by_id(e->acct) : NULL;
	switch (e->kind) {
	case EV_STATUS:
		if (a && e->text && !g_str_has_prefix(e->text, "Connecting")) {
			g_free(a->status);
			a->status = g_strdup(e->text);
		}
		set_status();
		break;
	case EV_ONLINE:
		if (a) {
			g_clear_pointer(&a->status, g_free);
			g_free(a->tls_summary);
			a->tls_summary = g_strdup(e->text);
		}
		set_status();
		gtk_widget_queue_draw(side_view);
		break;
	case EV_ERROR:
		if (a) {
			g_free(a->status);
			a->status = g_strdup(e->text);
			if (e->code == MAIL_ERR_AUTH || e->code == MAIL_ERR_NO_PASSWORD || e->code == MAIL_ERR_SIGNIN)
				password_sheet(main_window, a, e->text);
		}
		set_status();
		gtk_widget_queue_draw(side_view);
		break;
	case EV_CERT:
		if (a) {
			g_free(a->status);
			a->status = g_strdup(e->text);
			if (!cert_shown)
				cert_shown = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
			if (e->cert && !g_hash_table_contains(cert_shown, a->id)) {
				g_hash_table_add(cert_shown, g_strdup(a->id));
				cert_sheet(main_window, a, e->cert);
			}
		}
		set_status();
		break;
	case EV_FOLDERS:
		side_rebuild();
		update_favourites();
		/* the first time: show the Inbox */
		if (!view.key) {
			char *v = setting_str("view", "role:1");
			select_key(*v ? v : "role:1");
			if (!view.key)
				select_key("role:1");
			g_free(v);
		}
		break;
	case EV_FOLDER_CHANGED:
		if (in_view(e->folder) || view.flagged)
			schedule_rebuild();
		counts_changed();
		break;
	case EV_BODY:
		viewer_body_arrived(viewer, e->msg, e->bytes, e->text);
		break;
	case EV_NEW_MAIL:
		notify_new_mail(a, e->ids);
		break;
	case EV_SEARCH:
		if ((guint)e->code == search_serial && e->ids && e->ids->len) {
			if (!search_hits)
				search_hits = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
			for (guint i = 0; i < e->ids->len; i++) {
				gint64 *k = g_new(gint64, 1);
				*k = g_array_index(e->ids, gint64, i);
				g_hash_table_add(search_hits, k);
			}
			schedule_rebuild();
		}
		break;
	case EV_DONE:
		break;
	}
}

void window_cert_closed(const char *acct)
{
	if (cert_shown && acct)
		g_hash_table_remove(cert_shown, acct);
}

void window_select_message(gint64 msg)
{
	Msg *m = store_msg(ui_db, msg);
	if (!m)
		return;
	/* new mail is in an Inbox: show the Inboxes if it isn't in view */
	if (!in_view(m->folder) || view.flagged)
		select_key("role:1");
	if (search_text && *search_text)
		gtk_entry_set_text(GTK_ENTRY(search), "");
	list_rebuild(FALSE);
	for (guint i = 0; order && i < order->len; i++) {
		Entry *e = &g_array_index(order, Entry, i);
		if (e->id == msg || (e->count > 1 && e->thread == m->thread)) {
			GtkTreePath *p = gtk_tree_path_new_from_indices(i, -1);
			gtk_tree_view_set_cursor(GTK_TREE_VIEW(list_view), p, NULL, FALSE);
			gtk_tree_view_scroll_to_cell(GTK_TREE_VIEW(list_view), p, NULL, TRUE, .3, 0);
			gtk_tree_path_free(p);
			break;
		}
	}
	msg_free(m);
}

void window_folders_changed(const char *acct)
{
	(void)acct;
	side_rebuild();
}

void window_accounts_changed(void)
{
	side_rebuild();
	update_favourites();
	update_title();
	if (!view.key && accounts->len)
		select_key("role:1");
}

void window_show_status(Account *a)
{
	(void)a;
	set_status();
	gtk_widget_queue_draw(side_view);
}

void window_refresh_list(void)
{
	/* (a new preview length changes the rows' height: measured again) */
	GtkTreeViewColumn *c = gtk_tree_view_get_column(GTK_TREE_VIEW(list_view), 0);
	if (c)
		gtk_tree_view_column_queue_resize(c);
	list_rebuild(TRUE);
	gtk_widget_queue_draw(side_view);
	viewer_restyle(viewer);
}

Account *window_current_account(void)
{
	for (guint i = 0; view.folders && i < view.folders->len; i++) {
		Account *a = account_of_folder(g_array_index(view.folders, gint64, i), NULL);
		if (a && view.folders->len == 1)
			return a;
	}
	char *id = setting_str("default-account", "");
	Account *a = account_by_id(id);
	g_free(id);
	return a ? a : accounts->len ? accounts->pdata[0] : NULL;
}

gint64 window_current_folder(void)
{
	return view.folders && view.folders->len == 1 ? g_array_index(view.folders, gint64, 0) : 0;
}

/* ======================================================================== */
/* Building the window                                                      */
/* ======================================================================== */

static void add_class(GtkWidget *w, const char *c)
{
	gtk_style_context_add_class(gtk_widget_get_style_context(w), c);
}

/* A new message's window: no title row, its lights in the toolbar's (g4frame.h), and glass menus. */
void window_dress_compose(GtkWindow *w, GtkWidget *toolbar)
{
	g4_glass_attach(w, NULL);
	g4_frame_integrate(w, toolbar, 38);
}

/* The title and the toolbar as one band, as the Mac's Mail (g4-wm's frame style "unified"). */
static void frame_unified(GtkWidget *w, gpointer u)
{
	(void)u;
	gdk_property_change(gtk_widget_get_window(w), gdk_atom_intern_static_string("_G4_FRAME_STYLE"),
			    gdk_atom_intern_static_string("UTF8_STRING"), 8, GDK_PROP_MODE_REPLACE, (const guchar *)"unified", 7);
}

static GtkWidget *tb(GtkWidget *box, IconId icon, const char *tip, void (*fn)(void))
{
	GtkWidget *b = icon_button(icon, tip);
	gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
	if (fn)
		g_signal_connect_swapped(b, "clicked", G_CALLBACK(fn), NULL);
	gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
	return b;
}

static GtkWidget *linked(GtkWidget *bar)
{
	GtkWidget *l = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	add_class(l, "linked");
	gtk_widget_set_valign(l, GTK_ALIGN_CENTER);
	gtk_box_pack_start(GTK_BOX(bar), l, FALSE, FALSE, 0);
	return l;
}

static void sort_set(int v);

static void on_sort(GtkMenuItem *m, gpointer u)
{
	if (gtk_check_menu_item_get_active(GTK_CHECK_MENU_ITEM(m)))
		sort_set(GPOINTER_TO_INT(u));
}

/* By: 0 Date, 1 From, 2 Subject, 3 Size; 10 descending, 11 ascending */
static void sort_set(int v)
{
	if (v >= 10)
		sort_up = v == 11;
	else
		sort_by = v;
	static const char *names[] = {"Sort by Date", "Sort by From", "Sort by Subject", "Sort by Size"};
	gtk_label_set_text(GTK_LABEL(sort_label), names[sort_by]);
	set_setting_int("sort-by", sort_by);
	set_setting_bool("sort-up", sort_up);
	list_rebuild(TRUE);
	menus_update(-1);
}

static void on_sort_button(GtkButton *b, gpointer u)
{
	(void)u;
	GtkWidget *m = gtk_menu_new();
	GSList *g1 = NULL, *g2 = NULL;
	static const char *names[] = {"Date", "From", "Subject", "Size"};
	for (int i = 0; i < 4; i++) {
		GtkWidget *it = gtk_radio_menu_item_new_with_label(g1, names[i]);
		g1 = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(it));
		gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(it), sort_by == i);
		g_signal_connect(it, "toggled", G_CALLBACK(on_sort), GINT_TO_POINTER(i));
		gtk_menu_shell_append(GTK_MENU_SHELL(m), it);
	}
	gtk_menu_shell_append(GTK_MENU_SHELL(m), gtk_separator_menu_item_new());
	const char *up = sort_by == 0 ? "Oldest First" : "Ascending", *down = sort_by == 0 ? "Newest First" : "Descending";
	GtkWidget *a = gtk_radio_menu_item_new_with_label(NULL, down);
	g2 = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(a));
	GtkWidget *c = gtk_radio_menu_item_new_with_label(g2, up);
	gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(sort_up ? c : a), TRUE);
	g_signal_connect(a, "toggled", G_CALLBACK(on_sort), GINT_TO_POINTER(10));
	g_signal_connect(c, "toggled", G_CALLBACK(on_sort), GINT_TO_POINTER(11));
	gtk_menu_shell_append(GTK_MENU_SHELL(m), a);
	gtk_menu_shell_append(GTK_MENU_SHELL(m), c);
	gtk_widget_show_all(m);
	gtk_menu_popup_at_widget(GTK_MENU(m), GTK_WIDGET(b), GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

static void on_filter(GtkToggleButton *b, gpointer u)
{
	(void)u;
	only_unread = gtk_toggle_button_get_active(b);
	gtk_widget_set_tooltip_text(GTK_WIDGET(b), only_unread ? "Showing unread messages only" : "Show unread messages only");
	gtk_label_set_text(GTK_LABEL(sort_label), only_unread ? "Filtered by: Unread" :
			   sort_by == 0 ? "Sort by Date" : sort_by == 1 ? "Sort by From" : sort_by == 2 ? "Sort by Subject" : "Sort by Size");
	list_rebuild(TRUE);
}

static void act_add_account(void) { setup_account_sheet(main_window); }
static void act_prefs(void) { prefs_show(0); }

static void act_mark_all_read(void)
{
	GArray *ids = g_array_new(FALSE, FALSE, sizeof(gint64));
	for (guint i = 0; order && i < order->len; i++) {
		Entry *e = &g_array_index(order, Entry, i);
		if (e->unread) {
			GArray *t = e->count > 1 ? store_thread(ui_db, e->thread, (gint64 *)view.folders->data, view.folders->len) : NULL;
			if (t) {
				g_array_append_vals(ids, t->data, t->len);
				g_array_unref(t);
			} else {
				g_array_append_val(ids, e->id);
			}
		}
	}
	set_flags(ids, TRUE, F_SEEN);
	g_array_unref(ids);
}

static void act_conversations(void)
{
	conversations = !conversations;
	set_setting_bool("conversations", conversations);
	list_rebuild(TRUE);
	menus_update(-1);
}

static void on_status_clicked(GtkButton *b, gpointer u)
{
	(void)b;
	(void)u;
	for (guint i = 0; i < accounts->len; i++) {
		Account *a = accounts->pdata[i];
		if (a->status) {
			account_info_sheet(main_window, a);
			return;
		}
	}
}

/* ---- The menu bar's menus (g4menu.h): Mail's own (app.*), and the viewer window's (win.*) ---- */

#define ACTION(name, fn) \
	static void a_##name(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; fn(); }
ACTION(compose, act_compose)
ACTION(get_mail, act_get_mail)
ACTION(prefs, act_prefs)
ACTION(add_account, act_add_account)
ACTION(reply, act_reply)
ACTION(reply_all, act_reply_all)
ACTION(forward, act_forward)
ACTION(print, act_print)
ACTION(junk, act_junk)
ACTION(archive, act_archive)
ACTION(toggle_read, act_toggle_read)
ACTION(flag, act_flag)
ACTION(delete, act_delete)
ACTION(mark_all_read, act_mark_all_read)

static void a_quit(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; g_application_quit(G_APPLICATION(app)); }
static void a_close(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; if (main_window) gtk_widget_destroy(GTK_WIDGET(main_window)); }
static void a_search(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; gtk_widget_grab_focus(search); }
static void a_go(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; select_key(g_variant_get_string(v, NULL)); }
static void a_sort(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)u; sort_set(g_variant_get_int32(v)); }
static void a_conversations(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; act_conversations(); }
static void a_sidebar(GSimpleAction *a, GVariant *v, gpointer u) { (void)a; (void)v; (void)u; on_toggle_sidebar(); }

static const GActionEntry app_actions[] = {
	{"new-message", a_compose, NULL, NULL, NULL, {0}}, {"get-mail", a_get_mail, NULL, NULL, NULL, {0}},
	{"preferences", a_prefs, NULL, NULL, NULL, {0}}, {"add-account", a_add_account, NULL, NULL, NULL, {0}},
	{"quit", a_quit, NULL, NULL, NULL, {0}},
};

/* (the viewer's: a new message's window has none of these, so they're dimmed there) */
static const GActionEntry win_actions[] = {
	{"close", a_close, NULL, NULL, NULL, {0}}, {"delete", a_delete, NULL, NULL, NULL, {0}},
	{"search", a_search, NULL, NULL, NULL, {0}},
	{"sort", NULL, "i", "0", a_sort, {0}}, {"order", NULL, "i", "10", a_sort, {0}}, {"conversations", NULL, NULL, "true", a_conversations, {0}},
	{"mailboxes", NULL, NULL, "true", a_sidebar, {0}},
	{"mark-all-read", a_mark_all_read, NULL, NULL, NULL, {0}}, {"go", a_go, "s", NULL, NULL, {0}},
	{"reply", a_reply, NULL, NULL, NULL, {0}}, {"reply-all", a_reply_all, NULL, NULL, NULL, {0}},
	{"forward", a_forward, NULL, NULL, NULL, {0}}, {"junk", a_junk, NULL, NULL, NULL, {0}},
	{"print", a_print, NULL, NULL, NULL, {0}},
	{"archive", a_archive, NULL, NULL, NULL, {0}}, {"read", a_toggle_read, NULL, NULL, NULL, {0}},
	{"flag", a_flag, NULL, NULL, NULL, {0}},
};

static const G4Menu menu[] = {
	{"Mail", NULL, NULL},
	{"Preferences…", "app.preferences", "<Primary>comma"}, {"-", NULL, NULL},
	{"Hide Mail", "app.hide", "<Primary>h"}, {"-", NULL, NULL}, {"Quit Mail", "app.quit", "<Primary>q"},
	{"File", NULL, NULL},
	{"New Message", "app.new-message", "<Primary>n"}, {"-", NULL, NULL},
	{"Close Window", "win.close", "<Primary>w"}, {"Save", "win.save-draft", "<Primary>s"}, {"-", NULL, NULL},
	{"Attach Files…", "win.attach", "<Primary><Shift>a"}, {"-", NULL, NULL},
	{"Add Account…", "app.add-account", NULL}, {"-", NULL, NULL},
	{"Print…", "win.print", "<Primary>p"},
	{"Edit", NULL, NULL},
	{"Cut", "app.cut", "<Primary>x"}, {"Copy", "app.copy", "<Primary>c"}, {"Paste", "app.paste", "<Primary>v"},
	{"Delete", "win.delete", NULL}, {"Select All", "app.select-all", "<Primary>a"}, {"-", NULL, NULL},
	{"Mailbox Search", "win.search", "<Primary><Alt>f"},
	{"View", NULL, NULL},
	{"{Sort By", NULL, NULL},
	{"Date", "win.sort(0)", NULL}, {"From", "win.sort(1)", NULL}, {"Subject", "win.sort(2)", NULL},
	{"Size", "win.sort(3)", NULL}, {"-", NULL, NULL},
	{"Descending", "win.order(10)", NULL}, {"Ascending", "win.order(11)", NULL},
	{"}", NULL, NULL},
	{"Organise by Conversation", "win.conversations", NULL}, {"-", NULL, NULL},
	{"Show Mailbox List", "win.mailboxes", "<Primary><Shift>m"},
	{"Mailbox", NULL, NULL},
	{"Get All New Mail", "app.get-mail", "<Primary><Shift>n"}, {"-", NULL, NULL},
	{"Mark All as Read", "win.mark-all-read", NULL}, {"-", NULL, NULL},
	{"{Go To", NULL, NULL},
	{"Inbox", "win.go::role:1", "<Primary>1"}, {"Sent", "win.go::role:3", "<Primary>2"},
	{"Drafts", "win.go::role:2", "<Primary>3"},
	{"}", NULL, NULL},
	{"Message", NULL, NULL},
	{"Send", "win.send", "<Primary><Shift>d"}, {"-", NULL, NULL},
	{"Reply", "win.reply", "<Primary>r"}, {"Reply All", "win.reply-all", "<Primary><Shift>r"},
	{"Forward", "win.forward", "<Primary><Shift>f"}, {"-", NULL, NULL},
	{"=", "move", NULL}, {"-", NULL, NULL}, {"=", "mark", NULL},
};

/* A part's items, their labels as Mail is now (a label that changes is a new item): N of LABEL, ACTION, KEY */
static void menu_part_items(const char *part, int n, const char *const items[][3])
{
	GMenu *m = g4_menu_part(app, part);
	if (!m)
		return;
	GString *now = g_string_new(NULL);
	for (int i = 0; i < n; i++)
		g_string_append_printf(now, "%s\n", items[i][0]);
	if (!g_strcmp0(g_object_get_data(G_OBJECT(m), "labels"), now->str)) {
		g_string_free(now, TRUE);
		return;
	}
	g_menu_remove_all(m);
	for (int i = 0; i < n; i++) {
		GMenuItem *it = g_menu_item_new(items[i][0], items[i][1]);
		g_menu_item_set_attribute(it, "accel", "s", items[i][2]);
		g_menu_append_item(m, it);
		g_object_unref(it);
	}
	g_object_set_data_full(G_OBJECT(m), "labels", g_string_free(now, FALSE), g_free);
}

static void set_enabled(const char *name, gboolean on)
{
	GAction *a = main_window ? g_action_map_lookup_action(G_ACTION_MAP(main_window), name) : NULL;
	if (a)
		g_simple_action_set_enabled(G_SIMPLE_ACTION(a), on);
}

static void set_state(const char *name, GVariant *v)
{
	GAction *a = main_window ? g_action_map_lookup_action(G_ACTION_MAP(main_window), name) : NULL;
	if (a)
		g_simple_action_set_state(G_SIMPLE_ACTION(a), v);
	else
		g_variant_unref(g_variant_ref_sink(v));
}

/* The menus as the viewer is: what's chosen (SELECTED messages; -1: as before), the ticks, the labels
 * (Mark as Read or Unread, Flag or Remove Flag, as the right-click menu says it, for up to 50 messages) */
static void menus_update(int selected)
{
	static int n;
	if (!main_window)
		return;
	if (selected >= 0)
		n = selected;
	set_state("sort", g_variant_new_int32(sort_by));
	set_state("order", g_variant_new_int32(sort_up ? 11 : 10));
	set_state("conversations", g_variant_new_boolean(conversations));
	set_state("mailboxes", g_variant_new_boolean(side_box && gtk_widget_get_visible(side_box)));
	gboolean one = n == 1, any = n > 0;
	set_enabled("delete", any);
	set_enabled("junk", any);
	set_enabled("flag", any);
	set_enabled("read", any);
	set_enabled("archive", any && view.role != ROLE_ARCHIVE);
	set_enabled("reply", one);
	set_enabled("reply-all", one);
	set_enabled("forward", one);
	set_enabled("mark-all-read", order && order->len);
	const char *const move[][3] = {
		{"Archive", "win.archive", "<Primary><Alt>a"},
		{view.role == ROLE_JUNK ? "Not Junk" : "Move to Junk", "win.junk", "<Primary><Shift>j"},
	};
	menu_part_items("move", 2, move);
	if (selected < 0 || n > 50)
		return;
	GArray *ids = any ? selected_messages(TRUE) : NULL;
	gboolean read = ids && all_have(ids, F_SEEN), flagged = ids && all_have(ids, F_FLAGGED);
	if (ids)
		g_array_unref(ids);
	const char *const mark[][3] = {
		{read ? "Mark as Unread" : "Mark as Read", "win.read", "<Primary><Shift>u"},
		{flagged ? "Remove Flag" : "Flag", "win.flag", "<Primary><Shift>l"},
	};
	menu_part_items("mark", 2, mark);
}

/* (once: the menu bar's model is Mail's, for all its windows) */
void window_menus_install(void)
{
	g_action_map_add_action_entries(G_ACTION_MAP(app), app_actions, G_N_ELEMENTS(app_actions), NULL);
	g4_menus_set(app, menu, G_N_ELEMENTS(menu));
	static const char *keys[][2] = {{"win.archive", "<Primary><Alt>a"}, {"win.junk", "<Primary><Shift>j"},
					{"win.read", "<Primary><Shift>u"}, {"win.flag", "<Primary><Shift>l"}};
	for (guint i = 0; i < G_N_ELEMENTS(keys); i++)   /* (the parts' items' keys: theirs, as the table's are) */
		g4_menu_key(app, keys[i][0], keys[i][1], "");
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	guint mods = e->state & gtk_accelerator_get_default_mod_mask();
	guint k = gdk_keyval_to_lower(e->keyval);
	GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(w));
	gboolean typing = focus && GTK_IS_EDITABLE(focus);
	if (mods == GDK_CONTROL_MASK) {
		switch (k) {
		case GDK_KEY_n: act_compose(); return TRUE;
		case GDK_KEY_r: act_reply(); return TRUE;
		case GDK_KEY_f: gtk_widget_grab_focus(search); return TRUE;
		case GDK_KEY_comma: prefs_show(0); return TRUE;
		case GDK_KEY_w: gtk_widget_destroy(w); return TRUE;
		case GDK_KEY_q: g_application_quit(G_APPLICATION(app)); return TRUE;
		case GDK_KEY_1: select_key("role:1"); return TRUE;
		case GDK_KEY_2: select_key("role:3"); return TRUE;
		case GDK_KEY_3: select_key("role:2"); return TRUE;
		default: break;
		}
	} else if (mods == (GDK_CONTROL_MASK | GDK_SHIFT_MASK)) {
		switch (k) {
		case GDK_KEY_r: act_reply_all(); return TRUE;
		case GDK_KEY_f: act_forward(); return TRUE;
		case GDK_KEY_n: act_get_mail(); return TRUE;
		case GDK_KEY_u: act_toggle_read(); return TRUE;
		case GDK_KEY_l: act_flag(); return TRUE;
		case GDK_KEY_j: act_junk(); return TRUE;
		case GDK_KEY_m: on_toggle_sidebar(); return TRUE;
		default: break;
		}
	} else if (mods == (GDK_CONTROL_MASK | GDK_MOD1_MASK)) {
		if (k == GDK_KEY_a) {
			act_archive();
			return TRUE;
		}
		if (k == GDK_KEY_f) {
			gtk_widget_grab_focus(search);
			return TRUE;
		}
	} else if (!mods && e->keyval == GDK_KEY_Escape && typing && focus == search) {
		gtk_entry_set_text(GTK_ENTRY(search), "");
		gtk_widget_grab_focus(list_view);
		return TRUE;
	}
	return FALSE;
}

static void on_destroy(GtkWidget *w, gpointer u)
{
	(void)u;
	int ww, hh;
	gtk_window_get_size(GTK_WINDOW(w), &ww, &hh);
	set_setting_int("width", ww);
	set_setting_int("height", hh);
	set_setting_int("sidebar-width", gtk_paned_get_position(GTK_PANED(outer_pane)));
	set_setting_int("list-width", gtk_paned_get_position(GTK_PANED(inner_pane)));
	main_window = NULL;
}

static void on_focus_change(GtkWidget *w, GdkEvent *e, gpointer u)
{
	(void)w;
	(void)e;
	(void)u;
	/* selections are blue only in the column that has the keyboard */
	gtk_widget_queue_draw(list_view);
	gtk_widget_queue_draw(side_view);
}

GtkWindow *window_new(void)
{
	ui_db = store_open();
	sort_by = CLAMP(setting_int("sort-by", 0), 0, 3);
	sort_up = setting_bool("sort-up", FALSE);
	conversations = setting_bool("conversations", TRUE);

	GtkWidget *win = gtk_application_window_new(app);
	main_window = GTK_WINDOW(win);
	g_action_map_add_action_entries(G_ACTION_MAP(win), win_actions, G_N_ELEMENTS(win_actions), NULL);
	add_class(win, "g4mail");
	gtk_window_set_title(main_window, APP_NAME);
	gtk_window_set_default_size(main_window, setting_int("width", 990), setting_int("height", 610));
	g_signal_connect(win, "destroy", G_CALLBACK(on_destroy), NULL);
	g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);

	GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_container_add(GTK_CONTAINER(win), vbox);

	/* the toolbar, under the title as one band (g4-wm's "unified"), as the Mac's */
	GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	add_class(bar, "g4-toolbar");
	gtk_box_pack_start(GTK_BOX(vbox), bar, FALSE, FALSE, 0);
	tb(bar, IC_GET_MAIL, "Get Mail", act_get_mail);
	tb(bar, IC_COMPOSE, "New Message", act_compose);
	GtkWidget *gap = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_set_size_request(gap, 18, -1);
	gtk_box_pack_start(GTK_BOX(bar), gap, FALSE, FALSE, 0);
	b_archive = tb(bar, IC_ARCHIVE, "Archive", act_archive);
	GtkWidget *l = linked(bar);
	b_delete = tb(l, IC_TRASH, "Delete", act_delete);
	b_junk = tb(l, IC_JUNK, "Move to Junk", act_junk);
	l = linked(bar);
	b_reply = tb(l, IC_REPLY, "Reply", act_reply);
	b_reply_all = tb(l, IC_REPLY_ALL, "Reply All", act_reply_all);
	b_forward = tb(l, IC_FORWARD, "Forward", act_forward);
	b_flag = tb(bar, IC_FLAG, "Flag", act_flag);
	b_move = gtk_button_new();
	GtkWidget *mvbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(mvbox), icon_widget(IC_MOVE, 18), FALSE, FALSE, 0);
	GtkWidget *mvl = gtk_label_new("Move to…");
	gtk_box_pack_start(GTK_BOX(mvbox), mvl, FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(b_move), mvbox);
	gtk_widget_set_can_focus(b_move, FALSE);
	gtk_widget_set_valign(b_move, GTK_ALIGN_CENTER);
	g_signal_connect(b_move, "clicked", G_CALLBACK(on_move_button), NULL);
	gtk_box_pack_start(GTK_BOX(bar), b_move, FALSE, FALSE, 0);
	search = gtk_search_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(search), "Search");
	gtk_widget_set_size_request(search, 180, -1);
	gtk_widget_set_valign(search, GTK_ALIGN_CENTER);
	g_signal_connect(search, "search-changed", G_CALLBACK(on_search), NULL);
	gtk_box_pack_end(GTK_BOX(bar), search, TRUE, TRUE, 0);
	gtk_widget_set_margin_start(search, 10);

	/* the favourites bar */
	GtkWidget *fav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	add_class(fav, "favbar");
	gtk_box_pack_start(GTK_BOX(vbox), fav, FALSE, FALSE, 0);
	fav_side = gtk_button_new();
	GtkWidget *fb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_box_pack_start(GTK_BOX(fb), icon_widget(IC_SIDEBAR, 18), FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(fb), gtk_label_new("Mailboxes"), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(fav_side), fb);
	gtk_widget_set_can_focus(fav_side, FALSE);
	g_signal_connect_swapped(fav_side, "clicked", G_CALLBACK(on_toggle_sidebar), NULL);
	gtk_box_pack_start(GTK_BOX(fav), fav_side, FALSE, FALSE, 0);
	fav_inbox = gtk_toggle_button_new_with_label("Inbox");
	fav_sent = gtk_toggle_button_new_with_label("Sent");
	fav_drafts = gtk_toggle_button_new_with_label("Drafts");
	GtkWidget *favs[] = {fav_inbox, fav_sent, fav_drafts};
	const char *keys[] = {"role:1", "role:3", "role:2"};
	for (int i = 0; i < 3; i++) {
		gtk_widget_set_can_focus(favs[i], FALSE);
		g_signal_connect(favs[i], "toggled", G_CALLBACK(on_fav), (gpointer)keys[i]);
		gtk_box_pack_start(GTK_BOX(fav), favs[i], FALSE, FALSE, 0);
	}
	/* (Add Account, Mark All as Read, Organise by Conversation and Preferences are the menu bar's) */

	/* three columns */
	outer_pane = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_box_pack_start(GTK_BOX(vbox), outer_pane, TRUE, TRUE, 0);
	side_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(side_box, "g4-sidebar");      /* (the one widget that paints it: glass may frost it) */
	gtk_paned_pack1(GTK_PANED(outer_pane), side_box, FALSE, FALSE);
	side_store = gtk_tree_store_new(S_N, G_TYPE_INT, G_TYPE_INT, G_TYPE_STRING, G_TYPE_INT, G_TYPE_STRING, G_TYPE_STRING,
					G_TYPE_INT, G_TYPE_STRING);
	side_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(side_store));
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(side_view), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(side_view), FALSE);
	gtk_tree_view_set_show_expanders(GTK_TREE_VIEW(side_view), TRUE);
	gtk_tree_view_set_level_indentation(GTK_TREE_VIEW(side_view), 0);
	GtkTreeViewColumn *col = gtk_tree_view_column_new();
	GtkCellRenderer *sc = g_object_new(side_cell_get_type(), NULL);
	gtk_tree_view_column_pack_start(col, sc, TRUE);
	gtk_tree_view_column_set_cell_data_func(col, sc, side_cell_data, NULL, NULL);
	gtk_tree_view_append_column(GTK_TREE_VIEW(side_view), col);
	GtkTreeSelection *ss = gtk_tree_view_get_selection(GTK_TREE_VIEW(side_view));
	gtk_tree_selection_set_select_function(ss, side_selectable, NULL, NULL);
	g_signal_connect(ss, "changed", G_CALLBACK(on_side_selection), NULL);
	g_signal_connect(side_view, "button-press-event", G_CALLBACK(on_side_button), NULL);
	g_signal_connect(side_view, "focus-in-event", G_CALLBACK(on_focus_change), NULL);
	g_signal_connect(side_view, "focus-out-event", G_CALLBACK(on_focus_change), NULL);
	GtkWidget *sscroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sscroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(sscroll), side_view);
	gtk_box_pack_start(GTK_BOX(side_box), sscroll, TRUE, TRUE, 0);
	status_btn = gtk_button_new();
	gtk_button_set_relief(GTK_BUTTON(status_btn), GTK_RELIEF_NONE);
	GtkWidget *sb = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	GtkWidget *warn = icon_widget(IC_WARNING, 14);
	gtk_box_pack_start(GTK_BOX(sb), warn, FALSE, FALSE, 0);
	status_label = gtk_label_new("");
	gtk_label_set_ellipsize(GTK_LABEL(status_label), PANGO_ELLIPSIZE_END);
	gtk_label_set_xalign(GTK_LABEL(status_label), 0);
	add_class(status_label, "status");
	gtk_box_pack_start(GTK_BOX(sb), status_label, TRUE, TRUE, 0);
	gtk_container_add(GTK_CONTAINER(status_btn), sb);
	g_signal_connect(status_btn, "clicked", G_CALLBACK(on_status_clicked), NULL);
	gtk_box_pack_end(GTK_BOX(side_box), status_btn, FALSE, FALSE, 0);

	inner_pane = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
	gtk_paned_pack2(GTK_PANED(outer_pane), inner_pane, TRUE, FALSE);
	list_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	add_class(list_col, "listcol");
	gtk_paned_pack1(GTK_PANED(inner_pane), list_col, FALSE, FALSE);
	GtkWidget *sortbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	add_class(sortbar, "sortbar");
	GtkWidget *sortb = gtk_button_new();
	GtkWidget *sbx = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	sort_label = gtk_label_new(sort_by == 0 ? "Sort by Date" : sort_by == 1 ? "Sort by From" : sort_by == 2 ? "Sort by Subject" : "Sort by Size");
	gtk_box_pack_start(GTK_BOX(sbx), sort_label, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(sbx), icon_widget(IC_CHEVRON, 10), FALSE, FALSE, 0);
	gtk_container_add(GTK_CONTAINER(sortb), sbx);
	gtk_widget_set_can_focus(sortb, FALSE);
	g_signal_connect(sortb, "clicked", G_CALLBACK(on_sort_button), NULL);
	gtk_box_pack_start(GTK_BOX(sortbar), sortb, FALSE, FALSE, 0);
	filter_btn = gtk_toggle_button_new();
	gtk_container_add(GTK_CONTAINER(filter_btn), icon_widget(IC_FILTER, 16));
	gtk_widget_set_tooltip_text(filter_btn, "Show unread messages only");
	gtk_widget_set_can_focus(filter_btn, FALSE);
	g_signal_connect(filter_btn, "toggled", G_CALLBACK(on_filter), NULL);
	gtk_box_pack_end(GTK_BOX(sortbar), filter_btn, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(list_col), sortbar, FALSE, FALSE, 0);

	list_view = gtk_tree_view_new();
	gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(list_view), FALSE);
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(list_view), FALSE);
	gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(list_view), TRUE);
	GtkTreeViewColumn *lc = gtk_tree_view_column_new();
	gtk_tree_view_column_set_sizing(lc, GTK_TREE_VIEW_COLUMN_FIXED);
	gtk_tree_view_column_set_expand(lc, TRUE);
	GtkCellRenderer *mc = g_object_new(msg_cell_get_type(), NULL);
	gtk_tree_view_column_pack_start(lc, mc, TRUE);
	gtk_tree_view_column_set_cell_data_func(lc, mc, list_cell_data, NULL, NULL);
	gtk_tree_view_append_column(GTK_TREE_VIEW(list_view), lc);
	GtkTreeSelection *ls = gtk_tree_view_get_selection(GTK_TREE_VIEW(list_view));
	gtk_tree_selection_set_mode(ls, GTK_SELECTION_MULTIPLE);
	g_signal_connect(ls, "changed", G_CALLBACK(on_list_selection), list_view);
	g_signal_connect(list_view, "key-press-event", G_CALLBACK(on_list_key), NULL);
	g_signal_connect(list_view, "button-press-event", G_CALLBACK(on_list_button), NULL);
	g_signal_connect(list_view, "focus-in-event", G_CALLBACK(on_focus_change), NULL);
	g_signal_connect(list_view, "focus-out-event", G_CALLBACK(on_focus_change), NULL);
	GtkWidget *lscroll = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(lscroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_container_add(GTK_CONTAINER(lscroll), list_view);
	gtk_box_pack_start(GTK_BOX(list_col), lscroll, TRUE, TRUE, 0);

	viewer = viewer_new();
	gtk_paned_pack2(GTK_PANED(inner_pane), viewer_widget(viewer), TRUE, FALSE);
	gtk_paned_set_position(GTK_PANED(outer_pane), setting_int("sidebar-width", 190));
	gtk_paned_set_position(GTK_PANED(inner_pane), setting_int("list-width", 330));
	g_signal_connect(win, "focus-in-event", G_CALLBACK(on_focus_change), NULL);
	g_signal_connect(win, "focus-out-event", G_CALLBACK(on_focus_change), NULL);
	g_signal_connect_after(win, "realize", G_CALLBACK(frame_unified), NULL);
	g4_glass_attach(main_window, side_box);

	gtk_widget_show_all(win);
	gtk_widget_set_visible(side_box, setting_bool("show-mailboxes", TRUE));
	gtk_widget_hide(status_btn);
	list_rebuild(FALSE);
	side_rebuild();
	update_favourites();
	/* where we were last time (or the Inbox) */
	char *v = setting_str("view", "role:1");
	select_key(*v ? v : "role:1");
	g_free(v);
	if (!view.key)
		select_key("role:1");
	update_toolbar();
	gtk_widget_grab_focus(list_view);
	if (!accounts->len)
		g_idle_add_once((GSourceOnceFunc)setup_account_sheet, main_window);
	return main_window;
}
