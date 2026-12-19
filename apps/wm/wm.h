/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-wm: G4 Linux's window manager. What the parts share.
 *
 * One frame window per program's window, a child of the root, holding the program's
 * window (reparented into it), the title bar (a child window of its own, painted from
 * a pixmap the X server keeps) and, beside the frame, an invisible "grip" window a few
 * pixels larger than the frame, just below it, for resizing from outside the edges as
 * on the Mac. Every managed window gets a frame, even those drawn without a title bar
 * (the menu bar and Dock, programs that draw their own): one way of doing everything. */
#ifndef G4_WM_H
#define G4_WM_H

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/Xresource.h>
#include <cairo.h>
#include <stdbool.h>
#include <sys/types.h>

#define WM_VERSION "1.0"

/* ---- The look ---- */
#define TITLE_H 26          /* the title bar, its top edge and the line under it included */
#define BORDER 1            /* the frame's edge, left, right and bottom */
#define RADIUS 10           /* of the top corners */
#define BTN_D 12            /* a traffic light's diameter */
#define BTN_X0 15           /* the first one's middle, from the frame's left edge */
#define BTN_PITCH 20        /* from one to the next */
#define GRIP 6              /* the resize margin outside a frame's edges */
#define GRIP_CORNER 18      /* how far along an edge a corner's handle reaches */
#define SNAP 12             /* edges this close snap together while moving */
#define DRAG_START 3        /* pixels the pointer moves before a click on a title bar drags */
#define DOUBLE_CLICK_MS 400
#define NDESKTOPS 4         /* workspaces at first; Mission Control may add or take away */
#define MAX_DESKTOPS 16     /* (the compositor's cube by hand has room for 16 sides) */
#define ALL_DESKTOPS 0xFFFFFFFFUL

/* ---- Layers, bottom to top ---- */
enum { L_DESKTOP, L_BELOW, L_NORMAL, L_ABOVE, L_DOCK, L_FULLSCREEN, L_REVEAL, L_COUNT };

/* ---- The traffic lights ---- */
enum { B_CLOSE, B_MIN, B_ZOOM, B_COUNT };

/* ---- Which edges a resize moves ---- */
enum { E_LEFT = 1, E_RIGHT = 2, E_TOP = 4, E_BOTTOM = 8 };

/* ---- Snapping: where a window goes (and, past SNAP_BR, what the keys ask) ---- */
enum { SNAP_NONE, SNAP_LEFT, SNAP_RIGHT, SNAP_FILL, SNAP_TL, SNAP_TR, SNAP_BL, SNAP_BR, SNAP_RESTORE, SNAP_CENTRE };

/* ---- Window types, as the manager treats them ---- */
enum { T_NORMAL, T_DIALOG, T_UTILITY, T_SPLASH, T_DOCK, T_DESKTOP, T_MENU, T_NOTIFICATION, T_TOOLBAR };

typedef struct { int l, r, t, b; } Extents;
typedef struct { int x, y, w, h; } Rect;

typedef struct Client Client;
struct Client {
	Window win;                 /* the program's window */
	Window frame, title, grip;  /* ours (title: None when undecorated) */
	Client *next;               /* in the order they were managed */

	/* Where it is: the frame's top left on the root, and the program window's size. */
	int x, y, w, h;
	int old_bw;                 /* its own border width, given back when let go */
	Extents ext;                /* what the frame adds around it */
	Extents csd;                /* _GTK_FRAME_EXTENTS: invisible shadow it draws itself */
	int depth;
	Visual *visual;
	Colormap cmap;
	Rect saved;                 /* its size before it was zoomed (maximised) */
	Rect saved_fs;              /* ...and before it went full screen */
	bool have_saved, have_saved_fs;

	/* WM_NORMAL_HINTS */
	int base_w, base_h, min_w, min_h, max_width, max_height, inc_w, inc_h;
	double min_aspect, max_aspect;
	int gravity;
	bool us_pos, p_pos;

	/* WM_HINTS, WM_PROTOCOLS */
	bool input, take_focus, can_delete, can_ping, can_sync, urgent;
	XID sync_counter;           /* _NET_WM_SYNC_REQUEST_COUNTER: it says when it has drawn */
	long long sync_value;
	Window group;
	Window transient_for;       /* None, the root (the whole group's), or a window */

	/* What kind of window, and how it's dressed */
	int type;
	bool csd_motif;             /* _MOTIF_WM_HINTS says: no decorations */
	int frame_style;            /* _G4_FRAME_STYLE: FS_USUAL, FS_UNIFIED, FS_DARK, FS_INTEGRATED */
	int row_h;                  /* integrated: the height of the program's top row (its toolbar's) */
	unsigned long frame_bg;     /* integrated: what is under the lights, 0xAARRGGBB (0: the toolbar's colour) */
	bool decorated;             /* has our title bar now */
	bool shaped;                /* the program gave its window a shape */

	/* _NET_WM_STATE and the like */
	bool max_v, max_h, fullscreen, minimised, above, below, modal;
	bool skip_taskbar, skip_pager, sticky, attention, focused;
	bool min_with_owner;        /* minimised because the window it belongs to was */
	int snap;                   /* SNAP_LEFT...SNAP_BR, or SNAP_NONE (zoomed is max_v/max_h) */
	int snap_step;              /* left or right: 0 a half, 1 a third, 2 two thirds; -1 its own */
	double sx0, sy0, sx1, sy1;  /* its region, as fractions of its screen's work area */
	unsigned long snap_serial;  /* larger: snapped more recently (the newest wins a tie) */
	bool squeeze_w, squeeze_h;  /* given less than its minimum (two that don't both fit) */
	unsigned long desktop;      /* 0..ndesktops-1, or ALL_DESKTOPS */
	bool visible;               /* shown: its frame is mapped, on the workspace shown */
	bool parked;                /* another workspace's, kept mapped for its picture (park_client) */
	bool desk_hidden;           /* hidden to show the desktop (show_desktop), shown again after */

	/* _NET_WM_STRUT(_PARTIAL): left right top bottom, then the ranges */
	long strut[12];
	bool has_strut;

	/* The screen changing size (xrandr; a game's mode switch): where it was at the size
	 * it was arranged at, given back when the screen is that size again, if no one has
	 * moved or resized it since (it is still where g4-wm last put it, `fit`). */
	struct { int sw, sh; Rect r; bool valid; } home;
	Rect fit;

	/* Focus stealing prevention */
	Window user_time_win;       /* where _NET_WM_USER_TIME is kept (often the window itself) */
	Time user_time;
	bool has_user_time;
	unsigned long focus_stamp;  /* larger: focused more recently */
	bool never_focused;

	pid_t pid;
	char *name;                 /* the title, UTF-8 */
	char *res_name, *res_class; /* WM_CLASS */
	cairo_surface_t *icon;      /* the proxy icon, 16 x 16, or NULL */

	/* The title bar's picture, and what it shows */
	Pixmap title_pm;
	int title_pm_w;
	unsigned title_key;         /* a summary of what was drawn, to skip redrawing it */
	int hover;                  /* the pointer is over the traffic lights */
	int pressed;                /* the light held down (B_*), or -1 */
	int pressed_in;             /* ...and the pointer still over it */

	unsigned title_gen;         /* goes up when its title or icon changes */
	bool name_dirty;            /* its title changed: to be read again */
	bool visible_name;          /* _NET_WM_VISIBLE_NAME set on it (its title shown otherwise) */
	bool user_time_stale;       /* _NET_WM_USER_TIME changed: read when wanted (user_time_fresh) */
	bool move_said;             /* dragged: _G4_MOVE_TO on its frame, ahead of the real move */
	bool gtk_counters;          /* two sync counters (GTK's): its window's background is None */
	int grip_cur;               /* the edges the grip's pointer shows now */
	int ax, ay, aw, ah;         /* the geometry last given to the X server */
	Extents aext;
	bool start_iconic;          /* WM_HINTS: start minimised */
	Client *s_owner;            /* worked out for each restack: */
	int s_layer;
	int s_mark;

	int ignore_unmap;           /* unmaps of the program's window that were ours */
	unsigned long serial;       /* the first request of ours about it: events from before
				     * are about an earlier window with the same id */
	Time ping_sent, ping_answer;
	double ping_mono;           /* when the last ping was sent (ms, monotonic) */
	char *app_key, *app_name, *app_icon;    /* its program, as the Dock sees it (apps.c) */
	Time close_asked;           /* when closing was last asked of it */
	bool managing;              /* still being set up */
};

/* ---- The state of the manager ---- */
extern Display *dpy;
extern int scr;
extern Window root, wmwin;
extern int sw, sh;                  /* the screen's size */
extern Client *clients;             /* in managing order */
extern Client **stack;              /* bottom to top, by when raised */
extern int nstack;
extern Client *active;              /* the focused window, or NULL */
extern unsigned long cur_desktop;
extern unsigned long ndesktops;     /* how many workspaces there are now (1..MAX_DESKTOPS) */
extern Time last_time;              /* the latest timestamp seen from the server */
extern Time last_user_time;         /* ...from a key or button */
extern int shape_event;
extern bool has_shape, has_xinerama, has_sync;
extern int sync_event;
extern unsigned numlock_mask;
extern bool debug_on;
extern XContext ctx_client;         /* any of our windows (or the program's) to its Client */
extern unsigned long focus_counter;
extern bool cycling;                /* Mod4+Tab held: focus doesn't count as a choice yet */

/* Things to do once the events waiting have been handled. */
extern bool dirty_stack, dirty_lists, dirty_workarea, dirty_titles;

/* ---- Atoms ---- */
enum {
	WM_PROTOCOLS, WM_DELETE_WINDOW, WM_TAKE_FOCUS, WM_STATE, WM_CHANGE_STATE, WM_CLIENT_LEADER,
	UTF8_STRING, MANAGER, MOTIF_WM_HINTS, GTK_FRAME_EXTENTS, G4_FRAME, G4_WM_TIME, G4_SNAP, G4_WM_SNAP, G4_ASSIST, G4_SWITCHER, G4_FORCE_QUIT, G4_APPEARANCE, G4_MOVE_TO, G4_FRAME_STYLE, G4_FRAME_BG,
	NET_SUPPORTED, NET_SUPPORTING_WM_CHECK, NET_WM_NAME, NET_WM_VISIBLE_NAME, NET_WM_ICON_NAME,
	NET_CLIENT_LIST, NET_CLIENT_LIST_STACKING, NET_NUMBER_OF_DESKTOPS, NET_DESKTOP_GEOMETRY,
	NET_DESKTOP_VIEWPORT, NET_CURRENT_DESKTOP, NET_DESKTOP_NAMES, NET_ACTIVE_WINDOW, NET_WORKAREA,
	NET_SHOWING_DESKTOP, NET_CLOSE_WINDOW, NET_MOVERESIZE_WINDOW, NET_WM_MOVERESIZE,
	NET_RESTACK_WINDOW, NET_REQUEST_FRAME_EXTENTS, NET_FRAME_EXTENTS, NET_WM_DESKTOP,
	NET_WM_WINDOW_TYPE, NET_WM_WINDOW_TYPE_DESKTOP, NET_WM_WINDOW_TYPE_DOCK,
	NET_WM_WINDOW_TYPE_TOOLBAR, NET_WM_WINDOW_TYPE_MENU, NET_WM_WINDOW_TYPE_UTILITY,
	NET_WM_WINDOW_TYPE_SPLASH, NET_WM_WINDOW_TYPE_DIALOG, NET_WM_WINDOW_TYPE_DROPDOWN_MENU,
	NET_WM_WINDOW_TYPE_POPUP_MENU, NET_WM_WINDOW_TYPE_TOOLTIP, NET_WM_WINDOW_TYPE_NOTIFICATION,
	NET_WM_WINDOW_TYPE_COMBO, NET_WM_WINDOW_TYPE_DND, NET_WM_WINDOW_TYPE_NORMAL,
	NET_WM_STATE, NET_WM_STATE_MODAL, NET_WM_STATE_STICKY, NET_WM_STATE_MAXIMIZED_VERT,
	NET_WM_STATE_MAXIMIZED_HORZ, NET_WM_STATE_SHADED, NET_WM_STATE_SKIP_TASKBAR,
	NET_WM_STATE_SKIP_PAGER, NET_WM_STATE_HIDDEN, NET_WM_STATE_FULLSCREEN, NET_WM_STATE_ABOVE,
	NET_WM_STATE_BELOW, NET_WM_STATE_DEMANDS_ATTENTION, NET_WM_STATE_FOCUSED,
	NET_WM_ALLOWED_ACTIONS, NET_WM_ACTION_MOVE, NET_WM_ACTION_RESIZE, NET_WM_ACTION_MINIMIZE,
	NET_WM_ACTION_MAXIMIZE_HORZ, NET_WM_ACTION_MAXIMIZE_VERT, NET_WM_ACTION_FULLSCREEN,
	NET_WM_ACTION_CHANGE_DESKTOP, NET_WM_ACTION_CLOSE, NET_WM_ACTION_ABOVE, NET_WM_ACTION_BELOW,
	NET_WM_STRUT, NET_WM_STRUT_PARTIAL, NET_WM_ICON_GEOMETRY, NET_WM_ICON, NET_WM_PID,
	NET_WM_USER_TIME, NET_WM_USER_TIME_WINDOW, NET_WM_PING, NET_WM_FULL_PLACEMENT,
	NET_WM_SYNC_REQUEST, NET_WM_SYNC_REQUEST_COUNTER,
	ATOM_COUNT
};
extern Atom atoms[ATOM_COUNT];
#define A(x) atoms[x]

/* ---- log.c ---- */
void log_open(void);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));      /* always kept */
void debug(const char *fmt, ...) __attribute__((format(printf, 1, 2)));    /* with --debug */

/* ---- ewmh.c ---- */
void atoms_init(void);
void ewmh_init(void);
void ewmh_quit(bool restarting);
void update_client_lists(void);
void set_net_state(Client *c);
void set_wm_state(Client *c, long state);
void set_frame_extents(Window w, Extents e);
void set_allowed_actions(Client *c);
void set_g4_frame(Client *c);
void set_desktop_prop(Client *c);
void set_active_prop(void);
void handle_client_message(XClientMessageEvent *e);
void read_net_state(Client *c);
void update_workarea(void);
void apply_state(Client *c, Atom state, int action);
long *get_cardinals(Window w, Atom prop, Atom type, unsigned long *n, long max);
Window get_window_prop(Window w, Atom prop);
bool get_long_prop(Window w, Atom prop, Atom type, long *out);
void send_protocol(Client *c, Atom proto, Time t);
Time server_time(void);

/* ---- client.c ---- */
void manage(Window w, bool adopting);
enum { U_WITHDRAWN, U_DESTROYED, U_EXITING };
void unmanage(Client *c, int how);
void unmanage_all(void);
Client *find_client(Window w);          /* by any of its windows */
Client *client_of(Window w);            /* by the program's window only */
void read_name(Client *c);
void read_class(Client *c);
void read_normal_hints(Client *c);
void read_wm_hints(Client *c);
void read_protocols(Client *c);
void read_type(Client *c);
void read_motif(Client *c);
/* _G4_FRAME_STYLE (UTF8_STRING, on the program's window): "unified", the title bar flat in the colour of the
 * program's toolbar below it, with no line between them; "dark", a dark bar with no title (a calculator's
 * display running up behind the lights); "integrated" (or "integrated:ROW"), no title bar at all: the program's
 * own sidebar and toolbar run to the top of the window, and only the lights are drawn, over its top-left corner,
 * in the middle of its first ROW pixels (52, the modern toolbar's, unless said), on the colour it gives in
 * _G4_FRAME_BG (CARDINAL 0xAARRGGBB, the colour of what is under them: its sidebar's) or its toolbar's; else the
 * usual bar. */
enum { FS_USUAL, FS_UNIFIED, FS_DARK, FS_INTEGRATED };
#define INTEGRATED_W 74     /* the lights' corner, integrated: wide enough for the three and their marks */
void read_frame_style(Client *c);
void read_frame_bg(Client *c);
int title_w(Client *c);
int title_h(Client *c);
void read_transient(Client *c);
void read_strut(Client *c);
void read_user_time(Client *c);
void user_time_fresh(Client *c);
void read_gtk_extents(Client *c);
void read_icon(Client *c);
cairo_surface_t *client_icon(Client *c, int size);
void property_changed(Client *c, Atom a, int state);
void configure_request(XConfigureRequestEvent *e);
void request_geometry(Client *c, unsigned mask, int x, int y, int w, int h, int gravity);
void move_resize(Client *c, int x, int y, int w, int h);
void send_configure(Client *c);
void constrain_size(Client *c, int *w, int *h, bool by_user);
void close_client(Client *c, Time t);
void minimise(Client *c);
void restore(Client *c);
void set_maximised(Client *c, bool v, bool h);
void set_fullscreen(Client *c, bool on);
void refit(Client *c);
bool wants_decoration(Client *c);
void update_decoration(Client *c);
void show_client(Client *c);
void hide_client(Client *c);
void park_client(Client *c);
void move_say(Client *c, int x, int y);
void move_catch_up(Client *c);
void move_said_done(Client *c);
void park_check(Client *c);
bool is_visible_here(Client *c);
bool resizable(Client *c);
Client *owner_of(Client *c);
bool focusable(Client *c);
void map_request(Window w);
void client_shape_changed(Client *c);

/* ---- frame.c ---- */
void frame_init(void);
void frame_create(Client *c);
void frame_destroy(Client *c);
void frame_decorate(Client *c);
int frame_width(Client *c);
int frame_height(Client *c);
void frame_layout(Client *c);           /* after a size or decoration change */
void frame_redraw(Client *c);           /* the title bar, if what it shows changed */
void frame_shape(Client *c);
void frame_set_focus_look(Client *c);
int button_at(Client *c, int x, int y);  /* B_* under a point in the title bar, or -1 */
bool in_button_group(Client *c, int x, int y);
bool button_enabled(Client *c, int b);
Extents decor_extents(Client *c);
void frame_update_grip(Client *c);
int frame_radius(Client *c);
void frame_update_corners(Client *c);

/* ---- stack.c (stacking and focus) ---- */
int layer_of(Client *c);
void stack_add(Client *c);
void stack_remove(Client *c);
void raise_client(Client *c);
void lower_client(Client *c);
void restack(void);
int stacking_order(Client ***out);
void focus_client(Client *c, Time t);
void focus_fallback(Client *gone, Time t);
Client *next_focus(Client *gone);
void stack_below_active(Client *c);
void set_active(Client *c);
void grab_buttons(Client *c, bool focused);
void activate(Client *c, Time t, bool from_pager);
bool focus_allowed(Client *c);

/* ---- desk.c ---- */
void switch_desktop(unsigned long d, Time t);
void show_desktop(bool on);
void send_to_desktop(Client *c, unsigned long d);
void set_desktop_count(unsigned long n, Time t);
void set_cardinals(Window w, Atom prop, Atom type, const long *v, int n);
void desktops_publish(void);
bool snap_fits(Client *c);
void desk_note_focus(Client *c);

/* ---- place.c ---- */
void monitors_init(void);
Rect monitor_at(int x, int y);
int monitor_list(Rect **out);
Rect monitor_of(Client *c);
Rect workarea_of(Rect mon);
Rect frame_rect(Client *c);
void place(Client *c);
void clamp_to_workarea(Client *c);
void fit_to_screen(Client *c);

/* ---- input.c ---- */
void keys_grab(void);
void handle_key(XKeyEvent *e);
void handle_key_release(XKeyEvent *e);
void handle_button(XButtonEvent *e);
void handle_button_release(XButtonEvent *e);
void handle_motion(XMotionEvent *e);
void handle_crossing(XCrossingEvent *e);
void start_drag(Client *c, int edges, bool move, int x_root, int y_root, unsigned button);
void start_keyboard_drag(Client *c, bool move);
void end_drag(bool cancel);
void drag_forget(Client *c);
bool dragging(void);
long drag_wait_ms(void);
void drag_timer(void);
void drag_sync_alarm(XEvent *e);
Client *drag_client(void);
void cycle_forget(Client *c);

/* ---- reveal.c ---- */
void reveal_init(void);
extern bool census_on;               /* counting what wakes g4-wm (SIGUSR1: log.c) */
void census_event(XEvent *e);
void census_wake(int why);           /* 0 X, 1 a timer, 2 a signal */
void census_toggle(void);
extern bool compositing;             /* a compositor holds _NET_WM_CM_S (desk.c) */
void desk_init(void);
bool desk_selection_event(XEvent *e);
bool reveal_cursor_event(XEvent *e);
bool reveal_over_fullscreen(Client *c);
void reveal_update(void);
bool reveal_enter(XCrossingEvent *e);
long reveal_wait_ms(void);
void reveal_timer(void);

/* ---- look.c: Light or Dark, and the accent ---- */
typedef struct {
	bool dark;
	unsigned accent, accent_light;
	/* Frames */
	unsigned edge_on, edge_off, bar_top_on, bar_low_on, bar_off, line_on, line_off, text_on, text_off;
	unsigned btn_off, btn_off_rim;
	double bar_shine_on, bar_shine_off;       /* the 1-px highlight along the bar's top */
	unsigned toolbar, bar_dark;               /* a unified bar (the theme's g4_toolbar); a dark one */
	/* Windows of g4-wm's own (Force Quit) */
	unsigned window, content, text, text_secondary, text_disabled, list_edge, control, control_edge;
	unsigned sheet, sheet_edge;
	double sheet_dim;
	/* The switcher's panel */
	unsigned panel, panel_opaque, panel_opaque_edge, panel_text;
	double panel_alpha, panel_edge_alpha, panel_shine;
	/* Snap Assist's cards */
	unsigned card, card_edge, card_lit, card_glyph, card_text;
} Look;
extern Look look;
void look_init(void);
void look_changed(void);
unsigned mix(unsigned a, unsigned b, double t);
unsigned long screen_pixel(unsigned c);
unsigned shade(unsigned c, double k);
void rgb(cairo_t *cr, unsigned c);
void rgba(cairo_t *cr, unsigned c, double a);
void frame_restyle(Client *c);
void frame_client_background(Client *c);
void switcher_restyle(void);
void fq_restyle(void);
void assist_restyle(void);
void snap_restyle(void);

/* ---- apps.c ---- */
void apps_refresh(void);
const char *app_key(Client *c);
const char *app_name(Client *c);
void app_forget(Client *c);
bool app_window(Client *c);
cairo_surface_t *app_icon(Client *c, int size);
void apps_note_new(void);
void apps_warm(void);
void apps_start(void);
bool compositor_on(void);
bool app_protected(Client *c);

/* ---- switcher.c ---- */
int switcher_icon_size(void);
void switcher_prepare(void);
void switcher_prepare_font(void);
bool switcher_on(void);
void switcher_start(int dir, Time t);
void switcher_key(XKeyEvent *e);
void switcher_release(XKeyEvent *e);
bool switcher_event(XEvent *e);
void switcher_forget(Client *c);
void switcher_raise(void);
void app_bring_forward(const char *key, Time t);
void app_hide(Client *c);

/* ---- forcequit.c ---- */
bool fq_is_own(Window w);
void ping_client(Client *c, Time t);
void fq_open(Time t);
void fq_close(void);
bool fq_event(XEvent *e);
void fq_watch_close(Client *c);
long fq_wait_ms(void);
void fq_timer(void);
void fq_ping_answered(Client *c);
void fq_forget(Client *c);
void fq_changed(void);

/* ---- input.c (the keys) ---- */
bool mod4_held(void);
bool is_mod4_key(KeyCode k);

/* ---- assist.c ---- */
bool assist_shown(void);
void assist_hide(void);
void assist_offer(Client *snapped, int target, Rect mon);
bool assist_event(XEvent *e);
void assist_forget(Client *c);
void handle_key(XKeyEvent *e);

/* ---- snap.c ---- */
bool snappable(Client *c);
void snap_set(Client *c, int snap);
void snap_to(Client *c, int target, int step);
void snap_to_on(Client *c, int target, int step, Rect mon);
void snap_refit(Client *c, bool glide);
void snap_forget(Client *c);
void snap_restore(Client *c);
void snap_unsnap_at(Client *c, int px, int py);
void snap_key(Client *c, int action);
int snap_target_at(int x, int y, Rect *mon);
Rect snap_target_frame(Client *c, int target, Rect mon);
void snap_preview_show(Client *c, Rect r);
void snap_preview_hide(void);
void snap_preview_forget(Client *c);
Window snap_preview_below(Client **c);
long snap_wait_ms(void);
void snap_timer(void);
void snap_expose(XExposeEvent *e);
bool split_begin(Client *c, int edges);
void split_motion(int dx, int dy);
bool split_active(void);
void split_end(void);
void split_forget(Client *c);
void seams_update(void);
bool seam_press(XButtonEvent *e);
void seams_forget(Client *c);
void snap_save(Client *c);
void snap_load(Client *c);

/* ---- main.c ---- */
extern Cursor cur_normal, cur_move, cur_resize[16], cur_col, cur_row;

/* A CARDINAL from a client message or property: Xlib gives 32-bit items as longs,
 * sign-extended on 64-bit machines (0xFFFFFFFF comes as -1). */
#define CARD32(v) ((unsigned long)(v) & 0xFFFFFFFFUL)

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))

#endif
