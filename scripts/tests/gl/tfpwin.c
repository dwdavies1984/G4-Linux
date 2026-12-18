/* SPDX-License-Identifier: GPL-2.0-or-later */
/* tfpwin: a redirected window (so its pixmap is X's GPU backing pixmap), filled by X,
 * read through GLX_EXT_texture_from_pixmap, pixel by pixel. */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xcomposite.h>
#include <stdio.h>
#include <unistd.h>
int main(void) {
	Display *d = XOpenDisplay(0); if (!d) return 1;
	Window root = DefaultRootWindow(d);
	/* The window to read: 128 x 128, redirected, four coloured quarters drawn by X. */
	XSetWindowAttributes a = {.override_redirect = True, .background_pixel = 0};
	Window src = XCreateWindow(d, root, 300, 300, 128, 128, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel, &a);
	XCompositeRedirectWindow(d, src, CompositeRedirectAutomatic);
	XMapWindow(d, src); XSync(d, 0); usleep(200000);
	GC gc = XCreateGC(d, src, 0, 0);
	unsigned long q[4] = {0xff0000, 0x00ff00, 0x0000ff, 0xffff00};
	for (int i = 0; i < 4; i++) { XSetForeground(d, gc, q[i]); XFillRectangle(d, src, gc, (i % 2) * 64, (i / 2) * 64, 64, 64); }
	XSync(d, 0); usleep(200000);
	Pixmap pm = XCompositeNameWindowPixmap(d, src);
	/* GL window to draw into */
	int fa[] = {GLX_DOUBLEBUFFER, True, GLX_RED_SIZE, 1, GLX_GREEN_SIZE, 1, GLX_BLUE_SIZE, 1, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, None};
	int n; GLXFBConfig *fc = glXChooseFBConfig(d, 0, fa, &n);
	XVisualInfo *vi = glXGetVisualFromFBConfig(d, fc[0]);
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, root, vi->visual, AllocNone)};
	Window w = XCreateWindow(d, root, 0, 0, 128, 128, 0, vi->depth, InputOutput, vi->visual, CWColormap, &swa);
	XMapWindow(d, w); XSync(d, 0);
	glXMakeCurrent(d, w, glXCreateNewContext(d, fc[0], GLX_RGBA_TYPE, NULL, True));
	PFNGLXBINDTEXIMAGEEXTPROC bindf = (void *)glXGetProcAddress((const GLubyte *)"glXBindTexImageEXT");
	/* fbconfig for depth 24 binding as rect */
	GLXFBConfig *all = glXGetFBConfigs(d, 0, &n), fb = 0;
	for (int i = 0; i < n && !fb; i++) { XVisualInfo *v = glXGetVisualFromFBConfig(d, all[i]); if (!v) continue; int dep = v->depth, ok = 0, t = 0; XFree(v);
		glXGetFBConfigAttrib(d, all[i], GLX_BIND_TO_TEXTURE_RGB_EXT, &ok); glXGetFBConfigAttrib(d, all[i], GLX_BIND_TO_TEXTURE_TARGETS_EXT, &t);
		if (dep == 24 && ok && (t & GLX_TEXTURE_RECTANGLE_BIT_EXT)) fb = all[i]; }
	int at[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT, GLX_TEXTURE_FORMAT_EXT, GLX_TEXTURE_FORMAT_RGB_EXT, None};
	GLXPixmap gp = glXCreatePixmap(d, fb, pm, at);
	GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
	bindf(d, gp, GLX_FRONT_LEFT_EXT, NULL);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glViewport(0, 0, 128, 128); glMatrixMode(GL_PROJECTION); glOrtho(0, 128, 128, 0, -1, 1);
	glClearColor(0.5, 0.5, 0.5, 1); glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_TEXTURE_RECTANGLE_ARB); glBegin(GL_QUADS);
	glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(128, 0); glVertex2f(128, 0);
	glTexCoord2f(128, 128); glVertex2f(128, 128); glTexCoord2f(0, 128); glVertex2f(0, 128); glEnd();
	glFinish();
	const char *name[4] = {"top-left red", "top-right green", "bottom-left blue", "bottom-right yellow"};
	for (int i = 0; i < 4; i++) { unsigned char c[4]; int x = (i % 2) * 64 + 32, y = (i / 2) * 64 + 32;
		glReadPixels(x, 127 - y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c); printf("%-20s got %02x %02x %02x\n", name[i], c[0], c[1], c[2]); }
	return 0;
}
