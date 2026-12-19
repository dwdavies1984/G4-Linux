/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Files: G4 Linux's file browser. Shared types and functions.
 *
 * One GtkTreeStore per folder shown (a column per folder in the Columns view) holds
 * an Entry pointer per row; a Loader fills it from GIO and keeps it in step with the
 * disk. Recents and the tags are places too: their Loader fills the store from a
 * search (search.c) instead of one folder. The views (Icons, List, Columns, Gallery,
 * Cover Flow) only read those rows. Everything that changes files goes through ops.c,
 * which uses GIO (and jpegtran, for turning a JPEG without losing any of it).
 *
 * A window holds tabs; each tab is a Win with its own toolbar, sidebar and views, and
 * the window shows the chosen one (window.c).
 */
#ifndef G4_FILES_H
#define G4_FILES_H

#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <gio/gdesktopappinfo.h>

/* Drawing colours, from the theme (Light or Dark, and the accent): theme_colours_update()
 * (main.c) reads them again when the theme changes. */
extern unsigned c_text, c_grey, c_window, c_accent, c_content, c_row_alt, c_separator, c_unfocused;
void theme_colours_update(void);
#define C_TEXT   c_text
#define C_GREY   c_grey
#define C_ACCENT c_accent
#define C_CONTENT c_content
#define C_ROW_ALT c_row_alt
#define C_SEPARATOR c_separator
#define C_UNFOCUSED c_unfocused
#define C_BG     c_window

/* ---- Rows ---- */

enum { COL_ENTRY, N_COLS };
enum { SORT_NAME, SORT_DATE, SORT_SIZE, SORT_KIND };
/* Group By: items in sections (Icons, List), the sections in this order. */
enum { GROUP_NONE, GROUP_NAME, GROUP_KIND, GROUP_DATE, GROUP_SIZE, GROUP_TAGS, N_GROUPS };
/* What sort of thing an item is, for Group By Kind (in this order). */
enum { CAT_FOLDER, CAT_APP, CAT_DOCUMENT, CAT_PDF, CAT_TEXT, CAT_PICTURE, CAT_MUSIC, CAT_MOVIE, CAT_SPREADSHEET,
       CAT_PRESENTATION, CAT_ARCHIVE, CAT_OTHER, N_CATS };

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
	GdkPixbuf *big;        /* a preview up to 256 pixels, for Covers, Gallery and the preview pane */
	Tex *tex;              /* Covers' texture made from big */
	GList *lru;
	gint64 size, mtime;
	char *date_text;       /* the list's Date Modified, as last shown: for mtime date_for, on day date_day */
	gint64 date_for;
	int date_day;
	char *size_text;       /* the list's Size, for size size_for */
	gint64 size_for;
	int thumb_px;          /* the size the small preview was last asked for */
	guint8 tags;           /* its colour tags, a bit each (TAG_OTHER: a tag of another name) */
	guint8 cat;            /* CAT_... */
	guint is_dir : 1, is_app : 1, is_link : 1, dummy : 1, sel : 1, can_thumb : 1,
	      thumb_asked : 1, big_asked : 1, exec : 1, hidden : 1, thumb_plain : 1, header : 1;
} Entry;

extern Entry dummy_entry;     /* the "Loading…" child under a closed folder */

static inline Entry *row_entry(GtkTreeModel *m, GtkTreeIter *it)
{
	Entry *e = NULL;
	gtk_tree_model_get(m, it, COL_ENTRY, &e, -1);
	return e;
}

GtkTreeStore *store_new(int sort, GtkSortType order, int group);
void store_set_sort(GtkTreeStore *s, int sort, GtkSortType order);
void store_set_group(GtkTreeStore *s, int group);
int group_rank(const Entry *e, int group);           /* sections in order: smaller first */
const char *group_title(const Entry *e, int group);  /* "Today", "Folders", "Red"... */

/* ---- Loader: a folder's contents into a store ---- */

typedef void (*LoaderFn)(Loader *l, gpointer data);

struct Loader {
	guint id;
	GFile *dir;
	GtkTreeStore *store;
	GtkTreeRowReference *parent;  /* NULL: the store's top level */
	GCancellable *cancel;
	GFileMonitor *monitor;
	GHashTable *entries;          /* base name (a search's: the path) -> Entry */
	GHashTable *kids;             /* base name -> Loader, for folders opened in List view */
	GPtrArray *batch;             /* GFileInfo while reading */
	gboolean loaded, busy, again, hidden, remote, virt;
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
void loader_search_done(guint id, GPtrArray *infos, GError *err);  /* search.c's results */
const char *loader_attrs(gboolean remote);
void entry_free(Entry *e);
Entry *entry_new(GFile *dir, GFileInfo *info);
void entries_set_tags(GFile *file, guint8 tags);    /* every row showing it, at once */

/* ---- Searches: Recents and the tags, places made of files from all over home ---- */

#define RECENTS_URI "g4-recents:///"
#define TAG_URI "g4-tag:///"
gboolean file_is_virtual(GFile *f);
int virtual_tag(GFile *f);                  /* which tag a tag's place is, or -1 */
GFile *virtual_place(int tag);              /* -1: Recents */
void search_start(Loader *l);
void search_forget(Loader *l);
void search_tags_changed(GList *files, guint8 *tags);  /* a tag index kept up to date */

/* ---- Tags: the Mac's seven colours, in the user.xdg.tags extended attribute ---- */

#define N_TAGS 7
#define TAG_OTHER 0x80
#define TAGS_ATTR "xattr::xdg.tags"
extern const char *const tag_names[N_TAGS];
extern const guint32 tag_colours[N_TAGS];
int tag_index(const char *name);                    /* one of the seven, or -1 */
guint8 tags_from_string(const char *escaped);       /* GIO's \xNN-escaped value */
char **tags_split(const char *escaped);             /* every tag's name */
char *tags_join(char **names);                      /* the value to store, escaped for GIO */
guint8 tags_of_info(GFileInfo *i);
double tags_dots_width(guint8 tags, double r);
void tags_draw_dots(cairo_t *cr, guint8 tags, double x, double cy, double r, guint32 ring);
GdkPixbuf *tags_dots_pixbuf(guint8 tags);           /* for the lists' rows, cached */
typedef struct Win Win;
GtkWidget *tags_menu_item(Win *w);                  /* the context menu's row of colours */
void tags_popover(GtkWidget *relative_to, Win *w, GList *files);
GtkWidget *tags_editor(Win *w, GList *files);       /* Get Info's and the preview's row */

/* ---- Thumbnails ---- */

void thumbs_init(void);
gboolean thumbs_can(const char *type, GFile *file);
void thumbs_request(Entry *e, gboolean big, int px);
void thumbs_request_plain(Entry *e, int px);        /* without the frame, for Gallery's strip */
GdkPixbuf *thumbs_load_now(GFile *file, const char *type, gint64 mtime, int px); /* cache only */

/* ---- What's in a file: a picture's size, a song's or film's length ---- */

gboolean media_dimensions(const char *path, const char *type, int *w, int *h);
gint64 media_duration_ms(const char *path, const char *type);    /* -1: not known; in a thread */
gboolean media_is_timed(const char *type);

/* ---- The other programs: Markup (Pictures), Share > Mail, Compress (apps.c) ---- */

extern gboolean have_pictures, have_mail, have_archive;
void apps_init(void);
void apps_refresh(void);              /* installed or removed since? (at most every 3 s) */
void win_apps_changed(void);          /* window.c: Share shown or hidden in every toolbar */
gboolean markup_can(Entry *e);
void markup_open(GtkWindow *parent, GFile *file);
gboolean pictures_opens(Entry *e);
void pictures_open(GtkWindow *parent, GFile *file);
gboolean share_can(GList *entries);
void share_mail(GtkWindow *parent, GList *entries);
GtkWidget *share_menu(Win *w, GList *entries);
gboolean compress_can(Win *w, GList *entries);
char *compress_label(GList *entries);
void compress_items(Win *w, GList *entries);

/* ---- Misc helpers (main.c) ---- */

extern gboolean have_mutool, have_jpegtran;
extern gboolean debug_fps;
extern gint64 g4_t_start;      /* when the program started, for --fps */
cairo_surface_t *icon_surface(GIcon *icon, int size);
cairo_surface_t *surface_from_pixbuf(GdkPixbuf *pb);  /* premultiplied, for painting often */
int kind_category(const char *type, gboolean is_dir, gboolean is_app);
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

/* The four view buttons' views first (Cmd-1 to Cmd-4); Cover Flow is in the View menu. */
typedef enum { VIEW_ICONS, VIEW_LIST, VIEW_COLUMNS, VIEW_GALLERY, VIEW_COVERS, N_VIEWS } ViewMode;

typedef struct Grid Grid;
typedef struct Columns Columns;
typedef struct Covers Covers;
typedef struct Gallery Gallery;
typedef struct Preview Preview;
typedef struct QuickView QuickView;
typedef struct Frame Frame;
typedef struct Desktop Desktop;

struct Win {
	Desktop *desk;                /* the desktop's own Win (desktop.c): no views, not in windows */
	Frame *frame;                 /* the window it is a tab of */
	GtkWidget *window, *page, *tabbar, *stack, *search, *status, *status_label, *pathbar, *side_list;
	GtkWidget *back_btn, *fwd_btn, *view_btn[4], *size_scale, *group_btn, *tags_btn;
	GtkWidget *list, *list_sw, *preview_box;
	char *title;
	Grid *grid;
	Columns *columns;
	Covers *covers;
	Gallery *gallery;
	Preview *preview;             /* the pane at the right (View > Show Preview) */
	gboolean show_preview[N_VIEWS];
	int group;
	GtkListStore *grouped;        /* the List view's rows with each group's title, while grouping */
	GPtrArray *group_heads;       /* the title rows' Entries */
	guint grouped_id;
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
	GtkWidget *side, *tool_nav, *tool_views, *tool_group, *tool_act, *tool_share, *tool_tags, *search_btn, *more_btn, *pathbar_sw;
	int side_pref, tb_width, page_width;
	gboolean pane_fitted;
	GtkTreeModel *grouped_src;    /* what the List view's grouped rows follow */
	gulong grouped_sig[4];
	GArray *grouped_map;
	gboolean search_open;
	guint fold_id, layout_id;
	/* The Icons view's look (View Options): */
	int spacing, text_px;
	gboolean label_right, previews;
};

extern GtkApplication *app;
extern GList *windows;            /* every tab of every window */

Win *win_new(GFile *location, ViewMode mode);
GFile *files_place(const char *place);   /* Go's: "recents", "documents", "desktop", "downloads", "home", "computer", "applications", "trash" */
Win *win_new_tab(Win *from, GFile *location, gboolean show);
void win_present(Win *w);
gboolean win_is_shown(Win *w);    /* the chosen tab of its window */
void win_open_in_tab(Win *w, GList *entries);
void win_rename_dialog(Win *w, Entry *e);
void win_go(Win *w, GFile *location, gboolean history, GFile *select);
void win_reload(Win *w);
void win_set_mode(Win *w, ViewMode mode);
void files_menus_install(void);          /* the menu bar's menus (window.c) */
void win_selection_changed(Win *w);
GList *win_selected(Win *w);                  /* Entry*, not owned */
GList *win_selected_files(Win *w);            /* GFile, owned */
GFile *win_target_dir(Win *w);                /* not owned */
void win_select_files(Win *w, GList *files, gboolean scroll);
void win_open(Win *w, GList *entries, gboolean new_window);
void win_rename(Win *w);
void win_popup_menu(Win *w, GdkEvent *ev, gboolean on_items);
void win_action(Win *w, const char *action);  /* what a menu item does ("open", "trash", "info"…) */
char *disk_root_name(void);                   /* the startup disk's name ("G4 Linux HD") */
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
void grid_regroup(Grid *g);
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

/* ---- Gallery view: one item large, a strip of the rest along the bottom ---- */

Gallery *gallery_new(Win *w);
GtkWidget *gallery_widget(Gallery *g);
void gallery_set_model(Gallery *g, GtkTreeModel *m);
GList *gallery_selected(Gallery *g);
void gallery_select(Gallery *g, GList *files, gboolean scroll);
void gallery_select_all(Gallery *g);
void gallery_focus(Gallery *g);
gboolean gallery_key(Gallery *g, GdkEventKey *e);
void gallery_free(Gallery *g);
Preview *gallery_pane(Gallery *g);         /* its own preview pane, at its right */
void gallery_show_pane(Gallery *g, gboolean on);

/* ---- The preview pane: an item's picture, information, tags and quick actions ---- */

Preview *preview_new(Win *w, gboolean big_picture);
GtkWidget *preview_widget(Preview *p);
void preview_show(Preview *p, GList *entries);     /* Entry*, not owned; NULL: nothing */
void preview_refresh(Preview *p);                  /* the same item, read again */
void preview_free(Preview *p);

/* ---- Covers view ---- */

Covers *covers_new(Win *w);
GtkWidget *covers_widget(Covers *c);
void covers_set_model(Covers *c, GtkTreeModel *m);
GtkTreeView *covers_list(Covers *c);
gboolean covers_key(Covers *c, GdkEventKey *e);
void covers_demo(Covers *c, int seconds);
void covers_entry_freed(Entry *e);
void covers_free(Covers *c);

/* ---- Columns' preview column ---- */

void columns_show_preview(Columns *c, gboolean on);

/* ---- Quick View and Get Info ---- */

void quickview_toggle(Win *w);
void quickview_close(Win *w);
void quickview_update(Win *w);
void quickview_file_changed(Win *w);   /* the file shown may have changed on disk */
gboolean quickview_open(Win *w);
void info_show(GtkWindow *parent, GFile *file);

/* ---- The desktop: ~/Desktop and the disks, drawn by the session's Files (desktop.c) ---- */

void desktop_start(void);
void desktop_stop(void);
Win *desk_win(void);                          /* its Win, or NULL */
GList *desk_selected(Desktop *d);             /* Entry*, not owned */
void desk_select_files(Desktop *d, GList *files);
void desk_select_all(Desktop *d);
void desk_rename(Desktop *d);
gboolean desk_key(Desktop *d, GdkEventKey *e);
void desk_after_op(GFile *dir, GList *created, gboolean rename);
void desk_tags(Desktop *d);
void desk_action(Desktop *d, const char *what);  /* the empty desktop's menu: "stacks", "sort-name"… */
gboolean desk_is_volume(Entry *e);
gboolean desk_uses_stacks(Desktop *d);
const char *desk_sort_by(Desktop *d);           /* "none", "grid", "name"… */

/* ---- Finder Preferences and View Options (prefs.c) ---- */

enum {
	SIDE_RECENTS = 1 << 0, SIDE_APPS = 1 << 1, SIDE_DESKTOP = 1 << 2, SIDE_DOCUMENTS = 1 << 3, SIDE_DOWNLOADS = 1 << 4,
	SIDE_HOME = 1 << 5, SIDE_MUSIC = 1 << 6, SIDE_PICTURES = 1 << 7, SIDE_VIDEOS = 1 << 8, SIDE_HD = 1 << 9,
	SIDE_EXTERNAL = 1 << 10, SIDE_DISCS = 1 << 11, SIDE_SERVERS = 1 << 12, SIDE_TRASH = 1 << 13, SIDE_TAGS = 1 << 14
};

typedef struct {
	char *new_window;             /* "home", "recents", "computer", "desktop", "documents", "downloads", or a path */
	gboolean tabs;                /* Command-double-click opens a folder in a tab (else a window) */
	guint8 tags_side, tags_menu;  /* the colours in the sidebar, in the menus: a bit each */
	guint32 side;                 /* SIDE_*: what the sidebar shows */
	gboolean show_ext, warn_ext, warn_trash, purge_trash, folders_top, folders_top_desk;
	int icon_size, spacing, text_px;     /* the Icons view's defaults */
	gboolean label_right, previews;
	gboolean path_bar, status_bar;       /* View > Show Path Bar, Show Status Bar (hidden at first, as Finder's) */
} Prefs;
extern Prefs prefs;

typedef struct {
	int icon, spacing, text_px;
	gboolean label_right, previews;
} ViewLook;

void prefs_load(void);
void prefs_save(void);
void prefs_show(GtkWindow *parent, int page);
void prefs_purge_trash(void);
GFile *prefs_new_window_location(void);
char *prefs_rename_name(GtkWindow *parent, GFile *file, const char *typed);  /* NULL: not renamed */
int entry_label_len(Entry *e);              /* its name shown: without a hidden extension */
char *entry_label(Entry *e);

/* celltext.c: the list's text cells, drawn from a cache of finished layouts */
GtkCellRenderer *cached_text_new(void);
void cached_text_set(GtkCellRenderer *r, const char *text);
void view_options_show(Win *w);
void view_options_forget(Win *w);
void win_prefs_changed(gboolean sidebar, gboolean views);   /* window.c: every window again */
void win_get_look(Win *w, ViewLook *l, int *sort);
void win_set_look(Win *w, ViewLook *l);
void win_set_sort(Win *w, int sort);
void win_open_cmd(Win *w, GList *entries);  /* Command-double-click: a tab or a window (Preferences) */
void desk_prefs_changed(void);              /* desktop.c */
void desk_get_look(Desktop *d, ViewLook *l, int *sort);
void desk_set_look(Desktop *d, ViewLook *l);
enum { MOUNT_SKIP, MOUNT_HARD, MOUNT_EXTERNAL, MOUNT_DISC, MOUNT_SERVER };
int mount_class(GMount *m);                 /* desktop.c: what sort of disk it is */
void grid_set_look(Grid *g, int spacing, int text_px, gboolean label_right, gboolean previews);

/* ---- Operations: everything that changes files, through GIO only ---- */

typedef enum { OP_COPY, OP_MOVE, OP_DUPLICATE, OP_TRASH, OP_EMPTY_TRASH, OP_PUT_BACK } OpKind;

/* The classic Mac's AppleDouble companion: "._NAME" beside NAME holds NAME's resource
 * fork and Finder details (type, creator), as macOS and Archive Utility write them on
 * disks without forks. Never shown (loader.c); carried with its file by every
 * operation here, as the Finder does. */
static inline gboolean name_is_appledouble(const char *n)
{
	return n && n[0] == '.' && n[1] == '_' && n[2];
}
GFile *appledouble_of(GFile *f);           /* the "._" file beside F, if there is one */
typedef struct {
	char type[5], creator[5];           /* four Mac OS Roman characters each */
	guint16 flags;                      /* the Finder's */
	guint64 rsrc;                       /* the resource fork's size */
} MacInfo;
gboolean appledouble_read(GFile *f, MacInfo *mi);   /* F's details, from its companion */
GFile *ops_trash_item_from(const char *orig, GCancellable *cancel);   /* in trash:///, from ORIG */
extern gboolean ops_test_mode;             /* g4-files --op: printing, not dialogs */
void ops_test_answer(const char *answer);  /* keep, replace or stop when a name is taken */

void ops_run(GtkWindow *parent, OpKind kind, GList *sources, GFile *dest);
void ops_new_folder(Win *w);
void ops_rename(GtkWindow *parent, GFile *file, const char *new_name);
void ops_empty_trash(GtkWindow *parent);
void ops_copy_clipboard(GList *files);
void ops_paste(Win *w);
gboolean ops_can_paste(void);
void ops_eject_mount(GtkWindow *parent, GMount *m);
gboolean ops_same_fs(GFile *a, GFile *b);
void ops_set_tag(GtkWindow *parent, GList *files, int tag, gboolean on);
gboolean ops_can_rotate(Entry *e);
void ops_rotate_left(GtkWindow *parent, GList *entries);   /* Entry* */
void ops_tag_drop(GtkWindow *parent, GList *files, GFile *tag_place);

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
