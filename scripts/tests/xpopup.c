/* SPDX-License-Identifier: GPL-2.0-or-later */
/* xpopup: a plain window over everything (override-redirect, as a menu or a tooltip is),
 * for a while; for the compositor's tests.   xpopup X Y W H SECONDS */
#include <X11/Xlib.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv)
{
	if (argc < 6) return 2;
	Display *d = XOpenDisplay(NULL);
	if (!d) return 1;
	int s = DefaultScreen(d);
	XSetWindowAttributes a = {.background_pixel = 0xc04040, .override_redirect = True};
	Window w = XCreateWindow(d, RootWindow(d, s), atoi(argv[1]), atoi(argv[2]), (unsigned)atoi(argv[3]), (unsigned)atoi(argv[4]),
				 0, CopyFromParent, InputOutput, CopyFromParent, CWBackPixel | CWOverrideRedirect, &a);
	XMapRaised(d, w);
	XSync(d, False);
	usleep((useconds_t)(atof(argv[5]) * 1e6));
	XDestroyWindow(d, w);
	XSync(d, False);
	return 0;
}
