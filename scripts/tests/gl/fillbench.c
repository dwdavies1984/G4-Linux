/* SPDX-License-Identifier: GPL-2.0-or-later */
/* fillbench: what one full-screen (1024x768) pass costs on this GPU, by where its
 * pixels come from: nothing (plain fill), a texture made with glTexImage2D, a
 * window's pixmap bound through texture-from-pixmap (as the compositor does), and
 * a texture rendered into through an FBO (the compositor's kept screen).
 * Everything is drawn into an FBO, timed with glFinish, 60 passes each.
 * A source much slower than the others lives in slow memory (system memory
 * read over the bus, not VRAM).
 *   fillbench            (needs a running X; a compositor is fine but adds noise) */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <GL/glxext.h>
#include <X11/Xlib.h>
#include <X11/extensions/Xcomposite.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum { W = 1024, H = 768, N = 60 };

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static void quad(GLuint tex)
{
	if (tex) { glEnable(GL_TEXTURE_RECTANGLE_ARB); glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex); }
	glBegin(GL_QUADS);
	glTexCoord2f(0, 0); glVertex2f(0, 0);
	glTexCoord2f(W, 0); glVertex2f(W, 0);
	glTexCoord2f(W, H); glVertex2f(W, H);
	glTexCoord2f(0, H); glVertex2f(0, H);
	glEnd();
	if (tex) glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

static void run(const char *name, GLuint tex, int blend)
{
	if (blend) { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); }
	quad(tex); glFinish();               /* first use: any move into place happens here */
	double t0 = now();
	for (int i = 0; i < N; i++) quad(tex);
	glFinish();
	double ms = (now() - t0) * 1000 / N;
	glDisable(GL_BLEND);
	printf("%-34s %6.2f ms a pass  %6.0f Mpixels/s  %5.0f MB/s read\n", name, ms,
	       W * H / ms / 1000, tex ? W * H * 4.0 / ms / 1000 : 0);
}

static GLuint rect_tex(void)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	return t;
}

int main(void)
{
	Display *d = XOpenDisplay(0);
	if (!d) { fprintf(stderr, "fillbench: no display\n"); return 1; }
	Window root = DefaultRootWindow(d);

	/* A GL context on a small window; the work goes into FBOs. */
	int fa[] = {GLX_DOUBLEBUFFER, True, GLX_RED_SIZE, 1, GLX_GREEN_SIZE, 1, GLX_BLUE_SIZE, 1,
		    GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, None};
	int n;
	GLXFBConfig *fc = glXChooseFBConfig(d, 0, fa, &n);
	XVisualInfo *vi = glXGetVisualFromFBConfig(d, fc[0]);
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, root, vi->visual, AllocNone), .override_redirect = True};
	Window w = XCreateWindow(d, root, 0, 0, 64, 64, 0, vi->depth, InputOutput, vi->visual, CWColormap | CWOverrideRedirect, &swa);
	XMapWindow(d, w);
	XSync(d, 0);
	glXMakeCurrent(d, w, glXCreateNewContext(d, fc[0], GLX_RGBA_TYPE, NULL, True));
	printf("renderer %s\n", (const char *)glGetString(GL_RENDERER));

	/* The target: a 1024x768 texture through an FBO, like the kept screen. */
	GLuint target = rect_tex(), fbo;
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffersEXT(1, &fbo);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, target, 0);
	if (glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) { fprintf(stderr, "fillbench: FBO incomplete\n"); return 1; }
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();

	run("plain fill", 0, 0);

	/* A texture uploaded with glTexImage2D (the compositor's wallpaper). */
	unsigned *px = malloc(W * H * 4);
	for (int i = 0; i < W * H; i++) px[i] = 0xff000000u | (i * 2654435761u >> 8);
	GLuint up = rect_tex();
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, px);
	run("texture (glTexImage2D)", up, 0);
	run("texture (glTexImage2D), blended", up, 1);

	/* Another FBO's texture (rendered on the GPU). */
	GLuint other = rect_tex(), fbo2;
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffersEXT(1, &fbo2);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo2);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, other, 0);
	quad(up);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
	run("FBO texture (kept screen)", other, 0);

	/* A window's pixmap, filled by X, bound with texture-from-pixmap. */
	PFNGLXBINDTEXIMAGEEXTPROC bindf = (void *)glXGetProcAddress((const GLubyte *)"glXBindTexImageEXT");
	PFNGLXRELEASETEXIMAGEEXTPROC releasef = (void *)glXGetProcAddress((const GLubyte *)"glXReleaseTexImageEXT");
	XSetWindowAttributes a = {.override_redirect = True, .background_pixel = 0x336699};
	Window src = XCreateWindow(d, root, 0, 0, W, H, 0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect | CWBackPixel, &a);
	XCompositeRedirectWindow(d, src, CompositeRedirectManual);
	XMapWindow(d, src);
	XSync(d, 0);
	usleep(300000);
	GC gc = XCreateGC(d, src, 0, 0);
	for (int i = 0; i < 64; i++) { XSetForeground(d, gc, i * 0x030507); XFillRectangle(d, src, gc, 0, i * 12, W, 12); }
	XSync(d, 0);
	Pixmap pm = XCompositeNameWindowPixmap(d, src);
	GLXFBConfig *all = glXGetFBConfigs(d, 0, &n), fb = 0;
	for (int i = 0; i < n && !fb; i++) {
		XVisualInfo *v = glXGetVisualFromFBConfig(d, all[i]);
		if (!v) continue;
		int dep = v->depth, ok = 0, t = 0;
		XFree(v);
		glXGetFBConfigAttrib(d, all[i], GLX_BIND_TO_TEXTURE_RGB_EXT, &ok);
		glXGetFBConfigAttrib(d, all[i], GLX_BIND_TO_TEXTURE_TARGETS_EXT, &t);
		if (dep == 24 && ok && (t & GLX_TEXTURE_RECTANGLE_BIT_EXT)) fb = all[i];
	}
	if (!fb || !bindf) { printf("texture-from-pixmap: not available\n"); return 0; }
	int at[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_RECTANGLE_EXT, GLX_TEXTURE_FORMAT_EXT, GLX_TEXTURE_FORMAT_RGB_EXT, None};
	GLXPixmap gp = glXCreatePixmap(d, fb, pm, at);
	GLuint tp = rect_tex();
	bindf(d, gp, GLX_FRONT_LEFT_EXT, NULL);
	run("window pixmap (texture-from-pixmap)", tp, 0);
	/* As the compositor does it: bound and released around every frame. */
	double t0 = now();
	for (int i = 0; i < N; i++) {
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tp);
		releasef(d, gp, GLX_FRONT_LEFT_EXT);
		bindf(d, gp, GLX_FRONT_LEFT_EXT, NULL);
		quad(tp);
	}
	glFinish();
	printf("%-34s %6.2f ms a pass\n", "  ... rebound every pass", (now() - t0) * 1000 / N);
	return 0;
}
