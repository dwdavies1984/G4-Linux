/* Files: G4 Linux's file browser. Shared types and functions.
 *
 * One GtkTreeStore per folder shown (a column per folder in the Columns view) holds
 * an Entry pointer per row; a Loader fills it from GIO and keeps it in step with the
 * disk. The views (Icons, List, Columns, Covers) only read those rows. Everything
 * that changes files goes through ops.c, which uses GIO only.
 */
#ifndef G4_FILES_H
#define G4_FILES_H

#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>

#define C_TEXT   0x1d1d1f
#define C_GREY   0x77777d
#define C_ACCENT 0x0a78f0
#define C_BG     0xf6f6f8

/* ---- Rows ---- */

enum { COL_ENTRY, N_COLS };
enum { SORT_NAME, SORT_DATE, SORT_SIZE, SORT_KIND };

typedef struct Loader Loader;
typedef struct Tex Tex;

typedef struct Entry {
	GtkTreeIter iter;      /* its row: GtkTreeStore iters persist */
	Loader *owner;
	GFile *file;
	GFileInfo *info;
	char *base;            /* the file's own name: the key among its siblings */
	char *name;            /* what is shown */
	char *key;             /* sorts names as people expect (file2 before file10) */
	char *fold;            /* case-folded name, for search */
	const char *type;      /* content type, interned */
	const char *kind;      /* "JPEG image", interned */
	GIcon *icon;
	GAppInfo *app;         /* a .desktop launcher's program */
	cairo_surface_t *thumb;/* a preview the size of the grid's icons */
	int thumb_size;
	GdkPixbuf *big;        /* a preview up to 256 pixels, for Covers */
	Tex *tex;              /* Covers' texture made from big */
	GList *lru;
	gint64 size, mtime;
	guint is_dir : 1, is_app : 1, is_link : 1, dummy : 1, sel : 1, can_thumb : 1,
	      thumb_asked : 1, big_asked : 1, exec : 1, hidden : 1;
} Entry;

extern Entry dummy_entry;     /* the "Loading…" child under a closed folder */

static inline Entry *row_entry(GtkTreeModel *m, GtkTreeIter *it)
{
	Entry *e = NULL;
	gtk_tree_model_get(m, it, COL_ENTRY, &e, -1);
	return e;
}

GtkTreeStore *store_new(int sort, GtkSortType order);
void store_set_sort(GtkTreeStore *s, int sort, GtkSortType order);

/* ---- Loader: a folder's contents into a store ---- */

typedef void (*LoaderFn)(Loader *l, gpointer data);

struct Loader {
	guint id;
	GFile *dir;
	GtkTreeStore *store;
	GtkTreeRowReference *parent;  /* NULL: the store's top level */
	GCancellable *cancel;
	GFileMonitor *monitor;
	GHashTable *entries;          /* base name -> Entry */
	GHashTable *kids;             /* base name -> Loader, for folders opened in List view */
	GPtrArray *batch;             /* GFileInfo while reading */
	gboolean loaded, busy, again, hidden, remote;
	guint refresh_id;
	GError *error;
	LoaderFn done, changed;
	gpointer data;
	gint64 started, took;
};

Loader *loader_new(GFile *dir, GtkTreeStore *store, GtkTreeIter *parent, gboolean hidden,
		   LoaderFn done, LoaderFn changed, gpointer data);
void loader_free(Loader *l);
Loader *loader_by_id(guint id);
Entry *loader_find(Loader *l, GFile *file);
void loader_refresh_soon(Loader *l);
void entry_free(Entry *e);
Entry *entry_new(GFile *dir, GFileInfo *info);

/* ---- Thumbnails ---- */

void thumbs_init(void);
gboolean thumbs_can(const char *type, GFile *file);
void thumbs_request(Entry *e, gboolean big, int px);
GdkPixbuf *thumbs_load_now(GFile *file, const char *type, gint64 mtime, int px); /* cache only */

/* ---- Misc helpers (main.c) ---- */

extern gboolean have_mutool;
extern gboolean debug_fps;
cairo_surface_t *icon_surface(GIcon *icon, int size);
GdkPixbuf *icon_pixbuf(GIcon *icon, int size);
GIcon *icon_for_names(const char *first, ...) G_GNUC_NULL_TERMINATED;
char *format_date(gint64 t);
char *format_size_long(guint64 n);
const char *kind_for_type(const char *type);
void set_rgb(cairo_t *cr, guint32 c, double a);
void rounded(cairo_t *cr, double x, double y, double w, double h, double r);
GtkWidget *glyph_new(const char *name, int size);
void menu_destroy_later(GtkWidget *menu);   /* window.c: for "deactivate" on popup menus */
GtkWidget *label_new(const char *text, const char *cls, float xalign);
void add_class(GtkWidget *w, const char *cls);
char *file_display_path(GFile *f);
char *file_display_name(GFile *f);
gboolean file_is_trash(GFile *f);
GIcon *file_place_icon(GFile *f, gboolean is_dir);
const char *temp_dir(void);
void show_error(GtkWindow *parent, const char *primary, const char *secondary);

/* ---- Windows ---- */

typedef enum { VIEW_ICONS, VIEW_LIST, VIEW_COLUMNS, VIEW_COVERS } ViewMode;

typedef struct Grid Grid;
typedef struct Columns Columns;
typedef struct Covers Covers;
typedef struct QuickView QuickView;

typedef struct Win {
	GtkWidget *window, *stack, *search, *status, *status_label, *pathbar, *side_list;
	GtkWidget *back_btn, *fwd_btn, *view_btn[4], *size_scale;
	GtkWidget *list, *list_sw;
	Grid *grid;
	Columns *columns;
	Covers *covers;
	QuickView *qv;
	GFile *location;
	Loader *loader;
	GtkTreeStore *store;
	GtkTreeModel *model;          /* the store, or a filter of it while searching */
	char *search_fold;
	ViewMode mode;
	GList *back, *fwd;            /* GFile */
	int sort;
	GtkSortType order;
	int icon_size;
	gboolean show_hidden, updating_sidebar, closing;
	guint64 free_space;
	gboolean have_free;
	GCancellable *nav_cancel, *fs_cancel;
	GList *select_after;          /* GFile: select these once they show */
	gboolean rename_after;        /* ...and rename the first */
	gboolean quickview_after;
	guint status_id;
	char *typeahead;
	gint64 typeahead_time;
	GtkTreeViewColumn *name_col;
	GtkCellRenderer *name_cell;
	gboolean list_defer;          /* a click on a selected row waits for release */
	GtkTreePath *list_defer_path;
	/* Narrow windows: the toolbar folds what doesn't fit into », the search field
	 * becomes a button, the sidebar hides itself (window.c, "Narrow windows"). */
	GtkWidget *side, *tool_nav, *tool_views, *tool_qv, *tool_act, *search_btn, *more_btn, *pathbar_sw;
	int side_pref, tb_width, page_width;
	gboolean search_open;
	guint fold_id, layout_id;
} Win;

extern GtkApplication *app;
extern GList *windows;

Win *win_new(GFile *location, ViewMode mode);
void win_go(Win *w, GFile *location, gboolean history, GFile *select);
void win_reload(Win *w);
void win_set_mode(Win *w, ViewMode mode);
void win_selection_changed(Win *w);
GList *win_selected(Win *w);                  /* Entry*, not owned */
GList *win_selected_files(Win *w);            /* GFile, owned */
GFile *win_target_dir(Win *w);                /* not owned */
void win_select_files(Win *w, GList *files, gboolean scroll);
void win_open(Win *w, GList *entries, gboolean new_window);
void win_rename(Win *w);
void win_popup_menu(Win *w, GdkEvent *ev, gboolean on_items);
gboolean win_key(Win *w, GdkEventKey *e);
void win_after_op(GFile *dir, GList *created, gboolean rename);
void win_update_status(Win *w);
Win *win_for_widget(GtkWidget *w);
void list_columns_add(Win *w, GtkTreeView *tv, gboolean expanders);
void list_attach_dnd(Win *w, GtkWidget *tv);
gboolean list_button_press(GtkWidget *tv, GdkEventButton *e, Win *w);
gboolean list_button_release(GtkWidget *tv, GdkEventButton *e, Win *w);

/* ---- Icons view: a grid drawn here, fast with thousands of items ---- */

Grid *grid_new(Win *w);
GtkWidget *grid_widget(Grid *g);
void grid_set_model(Grid *g, GtkTreeModel *m);
void grid_set_icon_size(Grid *g, int size);
GList *grid_selected(Grid *g);
void grid_select(Grid *g, GList *files, gboolean scroll);
void grid_select_all(Grid *g);
void grid_rename(Grid *g);
void grid_focus(Grid *g);
void grid_free(Grid *g);

/* ---- Columns view ---- */

Columns *columns_new(Win *w);
GtkWidget *columns_widget(Columns *c);
void columns_set_root(Columns *c, GtkTreeModel *model, GFile *root);
GList *columns_selected(Columns *c);
GFile *columns_dir(Columns *c);
void columns_select(Columns *c, GList *files);
void columns_select_all(Columns *c);
void columns_rename(Columns *c);
void columns_focus(Columns *c);
gboolean columns_key(Columns *c, GdkEventKey *e);
void columns_reload(Columns *c);
GFile *columns_path_file(Columns *c);
Loader *columns_loader_for(Columns *c, GFile *dir);
void win_try_select_after(Win *w);

/* ---- Covers view ---- */

Covers *covers_new(Win *w);
GtkWidget *covers_widget(Covers *c);
void covers_set_model(Covers *c, GtkTreeModel *m);
GtkTreeView *covers_list(Covers *c);
gboolean covers_key(Covers *c, GdkEventKey *e);
void covers_demo(Covers *c, int seconds);
void covers_entry_freed(Entry *e);
void covers_free(Covers *c);

/* ---- Quick View and Get Info ---- */

void quickview_toggle(Win *w);
void quickview_close(Win *w);
void quickview_update(Win *w);
gboolean quickview_open(Win *w);
void info_show(GtkWindow *parent, GFile *file);

/* ---- Operations: everything that changes files, through GIO only ---- */

typedef enum { OP_COPY, OP_MOVE, OP_DUPLICATE, OP_TRASH, OP_EMPTY_TRASH, OP_PUT_BACK } OpKind;

void ops_run(GtkWindow *parent, OpKind kind, GList *sources, GFile *dest);
void ops_new_folder(Win *w);
void ops_rename(GtkWindow *parent, GFile *file, const char *new_name);
void ops_empty_trash(GtkWindow *parent);
void ops_copy_clipboard(GList *files);
void ops_paste(Win *w);
gboolean ops_can_paste(void);
void ops_eject_mount(GtkWindow *parent, GMount *m);
gboolean ops_same_fs(GFile *a, GFile *b);

/* Drag and drop: text/uri-list, Finder's rules for move and copy. */
extern const GtkTargetEntry uri_targets[];
extern const int n_uri_targets;
void drop_setup(GtkWidget *w, GFile *(*dest)(GtkWidget *, int, int, gpointer),
		void (*highlight)(GtkWidget *, int, int, gboolean, gpointer), gpointer data);
GdkDragAction dnd_action(GtkWidget *w, GdkDragContext *ctx, GFile *dest, GList *sources);
void dnd_drop(GtkWindow *parent, GtkSelectionData *data, GFile *dest, GdkDragAction action);
GList *dnd_files(GtkSelectionData *data);
void dnd_set_uris(GtkSelectionData *data, GList *files);
extern GList *dnd_own;   /* what this program is dragging now */

#endif
