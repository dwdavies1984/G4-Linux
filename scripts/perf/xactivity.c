/* SPDX-License-Identifier: GPL-2.0-or-later */
/* xactivity: who keeps the X server busy while the desktop is idle (the performance
 * pass, scripts/perf). For SECONDS (10) it counts
 *   - each X client's requests, by kind, through the RECORD extension, and
 *   - the drawing into each window, through the Damage extension,
 *   - the properties that change on each window and the root (as the window manager
 *     and the Dock follow them),
 * then names each client by a window of its (its _NET_WM_PID and WM_CLASS), or by the
 * selection it owns (the compositor's _NET_WM_CM_S0, the window manager's WM_S0).
 *
 *   xactivity [SECONDS]
 *
 * RECORD copies every request to this program while it listens, so the X server works a
 * little harder for those seconds; it listens only for the time asked. */
#define _GNU_SOURCE
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/record.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>

#define MAX_CLIENTS 128
#define MAX_WINS 256
#define ID_MASK 0xffe00000UL          /* a client's resource IDs share these bits (its id_base) */

typedef struct {
	unsigned long base;
	unsigned long requests;
	unsigned long by_op[256];
} Client;

typedef struct {
	Window w;
	Damage damage;
	unsigned long events;
} Win;

typedef struct {
	Window w;
	Atom atom;
	unsigned long n;
} Prop;

#define MAX_PROPS 256
static Prop props[MAX_PROPS];
static int nprops;

static void count_prop(Window w, Atom a)
{
	for (int i = 0; i < nprops; i++)
		if (props[i].w == w && props[i].atom == a) {
			props[i].n++;
			return;
		}
	if (nprops < MAX_PROPS)
		props[nprops++] = (Prop){w, a, 1};
}

static Client clients[MAX_CLIENTS];
static int nclients;
static Win wins[MAX_WINS];
static int nwins;
static char *ext_names[256];
static Display *dpy;

static int ignore_errors(Display *d, XErrorEvent *e)
{
	(void)d;
	(void)e;
	return 0;
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static const char *core_name(int op)
{
	static const char *names[] = {
		[1] = "CreateWindow", [2] = "ChangeWindowAttributes", [3] = "GetWindowAttributes", [4] = "DestroyWindow",
		[8] = "MapWindow", [10] = "UnmapWindow", [12] = "ConfigureWindow", [14] = "GetGeometry", [15] = "QueryTree",
		[16] = "InternAtom", [18] = "ChangeProperty", [19] = "DeleteProperty", [20] = "GetProperty",
		[23] = "GetSelectionOwner", [25] = "SendEvent", [38] = "QueryPointer", [40] = "TranslateCoords",
		[43] = "GetInputFocus", [45] = "OpenFont", [53] = "CreatePixmap", [54] = "FreePixmap", [55] = "CreateGC",
		[56] = "ChangeGC", [59] = "SetClipRectangles", [60] = "FreeGC", [61] = "ClearArea", [62] = "CopyArea",
		[66] = "PolySegment", [69] = "FillPoly", [70] = "PolyFillRectangle", [72] = "PutImage", [73] = "GetImage",
		[84] = "AllocColor", [93] = "CreateCursor", [98] = "QueryExtension", [104] = "Bell", [127] = "NoOperation",
	};
	return op > 0 && op < (int)(sizeof names / sizeof names[0]) && names[op] ? names[op] : NULL;
}

static void op_name(int op, char *out, size_t n)
{
	const char *c = op < 128 ? core_name(op) : ext_names[op];
	if (c)
		snprintf(out, n, "%s", c);
	else
		snprintf(out, n, "%s %d", op < 128 ? "core" : "extension", op);
}

static Client *client_for(unsigned long base)
{
	for (int i = 0; i < nclients; i++)
		if (clients[i].base == base)
			return &clients[i];
	if (nclients >= MAX_CLIENTS)
		return NULL;
	Client *c = &clients[nclients++];
	memset(c, 0, sizeof *c);
	c->base = base;
	return c;
}

static void on_record(XPointer priv, XRecordInterceptData *d)
{
	(void)priv;
	if (d->category == XRecordFromClient && d->data_len > 0) {
		Client *c = client_for(d->id_base & ID_MASK);
		if (c) {
			c->requests++;
			c->by_op[d->data[0]]++;
		}
	}
	XRecordFreeData(d);
}

/* A window's program: its _NET_WM_PID's name, and WM_CLASS. */
static void describe_window(Window w, char *out, size_t n)
{
	Atom type;
	int format;
	unsigned long nitems, after;
	unsigned char *data = NULL;
	long pid = -1;
	if (XGetWindowProperty(dpy, w, XInternAtom(dpy, "_NET_WM_PID", False), 0, 1, False, XA_CARDINAL, &type, &format,
			       &nitems, &after, &data) == Success && data && nitems == 1)
		pid = (long)*(unsigned long *)data;
	if (data)
		XFree(data);
	char comm[64] = "";
	if (pid > 0) {
		char path[64];
		snprintf(path, sizeof path, "/proc/%ld/comm", pid);
		FILE *f = fopen(path, "r");
		if (f) {
			if (fgets(comm, sizeof comm, f))
				comm[strcspn(comm, "\n")] = 0;
			fclose(f);
		}
	}
	XClassHint h = {0};
	char cls[64] = "";
	if (XGetClassHint(dpy, w, &h)) {
		snprintf(cls, sizeof cls, "%s", h.res_class ? h.res_class : "");
		XFree(h.res_name);
		XFree(h.res_class);
	}
	char *name = NULL;
	XFetchName(dpy, w, &name);
	if (pid > 0)
		snprintf(out, n, "%s (pid %ld, %s%s%s)", comm[0] ? comm : "?", pid, cls, name ? ": " : "", name ? name : "");
	else
		snprintf(out, n, "%s%s%s", cls[0] ? cls : "no name", name ? ": " : "", name ? name : "");
	if (name)
		XFree(name);
}

/* Some window of the client whose IDs start at BASE, to name it by. */
static int name_client(unsigned long base, char *out, size_t n)
{
	const char *sels[] = {"_NET_WM_CM_S0", "WM_S0", "_NET_SYSTEM_TRAY_S0"};
	for (unsigned i = 0; i < sizeof sels / sizeof sels[0]; i++) {
		Window o = XGetSelectionOwner(dpy, XInternAtom(dpy, sels[i], False));
		if (o && (o & ID_MASK) == base) {
			char d[200];
			describe_window(o, d, sizeof d);
			snprintf(out, n, "owner of %s: %s", sels[i], d);
			return 1;
		}
	}
	/* Its windows: the root's children, and theirs (clients inside the window manager's frames). */
	Window root = DefaultRootWindow(dpy), r, p, *kids = NULL;
	unsigned nk = 0;
	if (!XQueryTree(dpy, root, &r, &p, &kids, &nk))
		return 0;
	int found = 0;
	for (unsigned i = 0; i < nk && !found; i++) {
		Window *g = NULL;
		unsigned ng = 0;
		Window cand[64];
		int nc = 0;
		cand[nc++] = kids[i];
		if (XQueryTree(dpy, kids[i], &r, &p, &g, &ng)) {
			for (unsigned j = 0; j < ng && nc < 64; j++)
				cand[nc++] = g[j];
			if (g)
				XFree(g);
		}
		for (int k = 0; k < nc && !found; k++) {
			if ((cand[k] & ID_MASK) != base)
				continue;
			describe_window(cand[k], out, n);
			found = 1;
		}
	}
	if (kids)
		XFree(kids);
	return found;
}

static void watch_windows(int dmg_event)
{
	(void)dmg_event;
	Atom type;
	int format;
	unsigned long n, after;
	unsigned char *data = NULL;
	Window root = DefaultRootWindow(dpy);
	if (XGetWindowProperty(dpy, root, XInternAtom(dpy, "_NET_CLIENT_LIST", False), 0, 1024, False, XA_WINDOW, &type,
			       &format, &n, &after, &data) != Success || !data)
		return;
	Window *list = (Window *)data;
	for (unsigned long i = 0; i < n && nwins < MAX_WINS; i++) {
		wins[nwins].w = list[i];
		wins[nwins].damage = XDamageCreate(dpy, list[i], XDamageReportNonEmpty);
		XSelectInput(dpy, list[i], PropertyChangeMask);
		wins[nwins].events = 0;
		nwins++;
	}
	XFree(data);
	XSelectInput(dpy, root, PropertyChangeMask);
}

static int by_requests(const void *a, const void *b)
{
	const Client *x = a, *y = b;
	return x->requests < y->requests ? 1 : x->requests > y->requests ? -1 : 0;
}

int main(int argc, char **argv)
{
	double secs = argc > 1 ? atof(argv[1]) : 10;
	dpy = XOpenDisplay(NULL);
	Display *rec = XOpenDisplay(NULL);
	if (!dpy || !rec) {
		fprintf(stderr, "xactivity: can't open the display\n");
		return 1;
	}
	XSetErrorHandler(ignore_errors);
	int major, minor, dmg_ev, dmg_err;
	if (!XRecordQueryVersion(dpy, &major, &minor)) {
		fprintf(stderr, "xactivity: the X server has no RECORD extension\n");
		return 1;
	}
	if (!XDamageQueryExtension(dpy, &dmg_ev, &dmg_err)) {
		fprintf(stderr, "xactivity: the X server has no Damage extension\n");
		return 1;
	}
	int next;
	char **exts = XListExtensions(dpy, &next);
	for (int i = 0; i < next; i++) {
		int op, ev, er;
		if (XQueryExtension(dpy, exts[i], &op, &ev, &er) && op >= 128 && op < 256)
			ext_names[op] = strdup(exts[i]);
	}
	XFreeExtensionList(exts);

	XRecordRange *range = XRecordAllocRange();
	range->core_requests.first = 1;
	range->core_requests.last = 127;
	range->ext_requests.ext_major.first = 128;
	range->ext_requests.ext_major.last = 255;
	range->ext_requests.ext_minor.first = 0;
	range->ext_requests.ext_minor.last = 65535;
	XRecordClientSpec all = XRecordAllClients;
	XRecordContext ctx = XRecordCreateContext(dpy, 0, &all, 1, &range, 1);
	XSync(dpy, False);
	watch_windows(dmg_ev);
	XSync(dpy, False);
	if (!XRecordEnableContextAsync(rec, ctx, on_record, NULL)) {
		fprintf(stderr, "xactivity: RECORD wouldn't start\n");
		return 1;
	}
	/* Its own two connections, to leave out. */
	unsigned long own = XAllocID(dpy) & ID_MASK, own2 = XAllocID(rec) & ID_MASK;
	double t0 = now();
	while (now() - t0 < secs) {
		XRecordProcessReplies(rec);
		while (XPending(dpy)) {
			XEvent e;
			XNextEvent(dpy, &e);
			if (e.type == PropertyNotify) {
				count_prop(e.xproperty.window, e.xproperty.atom);
			} else if (e.type == dmg_ev + XDamageNotify) {
				XDamageNotifyEvent *d = (XDamageNotifyEvent *)&e;
				XDamageSubtract(dpy, d->damage, None, None);
				for (int i = 0; i < nwins; i++)
					if (wins[i].damage == d->damage)
						wins[i].events++;
			}
		}
		fd_set r;
		FD_ZERO(&r);
		FD_SET(ConnectionNumber(rec), &r);
		FD_SET(ConnectionNumber(dpy), &r);
		int fd = ConnectionNumber(rec) > ConnectionNumber(dpy) ? ConnectionNumber(rec) : ConnectionNumber(dpy);
		struct timeval tv = {0, 200000};
		select(fd + 1, &r, NULL, NULL, &tv);
	}
	XRecordDisableContext(dpy, ctx);
	XRecordFreeContext(dpy, ctx);
	XSync(dpy, False);
	XRecordProcessReplies(rec);

	printf("X requests over %.0f s, by client (this program's own left out):\n", secs);
	qsort(clients, nclients, sizeof clients[0], by_requests);
	for (int i = 0; i < nclients; i++) {
		Client *c = &clients[i];
		if (c->base == own || c->base == own2 || !c->requests)
			continue;
		char who[256] = "a client with no windows";
		name_client(c->base, who, sizeof who);
		printf("%7.1f/s  %s [0x%08lx]\n", c->requests / secs, who, c->base);
		/* Its three commonest requests. */
		for (int k = 0; k < 3; k++) {
			int best = -1;
			for (int op = 0; op < 256; op++)
				if (c->by_op[op] && (best < 0 || c->by_op[op] > c->by_op[best]))
					best = op;
			if (best < 0)
				break;
			char nm[64];
			op_name(best, nm, sizeof nm);
			printf("             %6.1f/s %s\n", c->by_op[best] / secs, nm);
			c->by_op[best] = 0;
		}
	}
	printf("Drawing into windows over %.0f s (Damage reports):\n", secs);
	for (int i = 0; i < nwins; i++) {
		if (!wins[i].events)
			continue;
		char who[256];
		describe_window(wins[i].w, who, sizeof who);
		printf("%7.1f/s  %s\n", wins[i].events / secs, who);
	}
	printf("Properties changed over %.0f s:\n", secs);
	for (int i = 0; i < nprops; i++) {
		char who[256] = "the root window";
		if (props[i].w != DefaultRootWindow(dpy))
			describe_window(props[i].w, who, sizeof who);
		char *an = XGetAtomName(dpy, props[i].atom);
		printf("%7.1f/s  %s on %s\n", props[i].n / secs, an ? an : "?", who);
		if (an)
			XFree(an);
	}
	return 0;
}
