/* SPDX-License-Identifier: GPL-2.0-or-later */
/* dri3test: does X export pixmaps' buffers over DRI3 (what zero-copy textures need)? */
#include <X11/Xlib.h>
#include <X11/Xlib-xcb.h>
#include <xcb/dri3.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(void) {
	Display *d = XOpenDisplay(0); if (!d) return 1;
	xcb_connection_t *c = XGetXCBConnection(d);
	xcb_dri3_query_version_reply_t *v = xcb_dri3_query_version_reply(c, xcb_dri3_query_version(c, 1, 2), NULL);
	printf("DRI3 version %u.%u\n", v ? v->major_version : 0, v ? v->minor_version : 0);
	int sizes[][3] = {{64, 64, 24}, {512, 400, 24}, {64, 64, 32}, {300, 200, 32}};
	for (int i = 0; i < 4; i++) {
		Pixmap pm = XCreatePixmap(d, DefaultRootWindow(d), sizes[i][0], sizes[i][1], sizes[i][2]);
		GC gc = XCreateGC(d, pm, 0, 0); XFillRectangle(d, pm, gc, 0, 0, sizes[i][0], sizes[i][1]); XSync(d, 0);
		xcb_generic_error_t *e = NULL;
		xcb_dri3_buffer_from_pixmap_reply_t *r = xcb_dri3_buffer_from_pixmap_reply(c, xcb_dri3_buffer_from_pixmap(c, pm), &e);
		if (!r) printf("%dx%d depth %d: refused (error %d)\n", sizes[i][0], sizes[i][1], sizes[i][2], e ? e->error_code : -1);
		else {
			int *fds = xcb_dri3_buffer_from_pixmap_reply_fds(c, r);
			printf("%dx%d depth %d: exported, fd %d, size %u, stride %u, bpp %u\n", sizes[i][0], sizes[i][1], sizes[i][2], fds[0], r->size, r->stride, r->bpp);
			close(fds[0]);
		}
		free(r); free(e);
	}
	/* A window's own pixmap, as the compositor names it, isn't testable without one: the root's. */
	return 0;
}
