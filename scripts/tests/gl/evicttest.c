/* SPDX-License-Identifier: GPL-2.0-or-later */
/* evicttest: does a texture survive being pushed out of VRAM and back?
 * A 1024x768 texture whose every row says its own number (red = row & 255, green =
 * row >> 8, blue = 0x5a) is drawn and read back; then K other textures of the same
 * size are drawn, more than VRAM holds, so the kernel moves it out; then it is drawn
 * and read back again. Any row that comes back holding another row's number is
 * reported, as "screen row -> the row it holds".
 *   evicttest [K=14] [ROUNDS=6] */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 1024, H = 768 };

static GLuint make_tex(const unsigned *px)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	/* (Bytes in B, G, R, A order: GL_UNSIGNED_INT_8_8_8_8_REV crashes Mesa's nv30 on
	 * big-endian, a bug of its own.) */
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, px);
	return t;
}

static void draw(GLuint t)
{
	glEnable(GL_TEXTURE_RECTANGLE_ARB);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, t);
	glBegin(GL_QUADS);
	glTexCoord2f(0, 0); glVertex2f(0, 0);
	glTexCoord2f(W, 0); glVertex2f(W, 0);
	glTexCoord2f(W, H); glVertex2f(W, H);
	glTexCoord2f(0, H); glVertex2f(0, H);
	glEnd();
	glDisable(GL_TEXTURE_RECTANGLE_ARB);
}

/* Read the FBO back; count rows that don't hold their own number. */
static int check(const char *when)
{
	static unsigned char px[W * H * 4];
	glFinish();
	if (getenv("EVICT_TRACE")) fprintf(stderr, "[reading %s]\n", when);
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
	int bad = 0, shown = 0;
	for (int y = 0; y < H; y++) {
		int rowbad = 0, held = -1;
		for (int x = 0; x < W; x += 7) {
			unsigned char *p = px + (y * W + x) * 4;
			int r = p[0] | p[1] << 8;
			if (r != y || p[2] != 0x5a) { rowbad = 1; held = p[2] == 0x5a ? r : -2; break; }
		}
		if (rowbad) {
			bad++;
			if (shown++ < 6) printf("   %s: row %d holds %s%d\n", when, y, held == -2 ? "something else, " : "row ", held == -2 ? -1 : held);
		}
	}
	printf("%s: %d of %d rows wrong\n", when, bad, H);
	return bad;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int K = argc > 1 ? atoi(argv[1]) : 14, rounds = argc > 2 ? atoi(argv[2]) : 6;
	Display *d = XOpenDisplay(0);
	if (!d) { fprintf(stderr, "evicttest: no display\n"); return 1; }
	Window root = DefaultRootWindow(d);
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

	if (getenv("EVICT_TRACE")) fprintf(stderr, "[%s]\n", "context");
	GLuint target, fbo;
	glGenTextures(1, &target);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, target);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffersEXT(1, &fbo);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, target, 0);
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	if (!getenv("EVICT_NOCLEAR")) { glClear(GL_COLOR_BUFFER_BIT); glFinish(); }

	/* The texture under test: each row its own number (ARGB words). */
	unsigned *px = malloc(W * H * 4);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			unsigned char *b = (unsigned char *)&px[y * W + x];
			b[0] = 0x5a; b[1] = y >> 8; b[2] = y & 255; b[3] = 255;     /* B G R A */
		}
	if (getenv("EVICT_TRACE")) fprintf(stderr, "[%s]\n", "fbo ready");
	GLuint test = make_tex(px);
	if (getenv("EVICT_TRACE")) fprintf(stderr, "[%s]\n", "texture made");
	draw(test);
	int fails = check("at first") ? 1 : 0;

	/* The others: K textures of noise, drawn so they take VRAM. */
	GLuint *other = calloc(K, sizeof *other);
	for (int i = 0; i < W * H; i++) px[i] = 0xff000000u | (i * 2654435761u >> 8);
	for (int r = 1; r <= rounds; r++) {
		for (int i = 0; i < K; i++) {
			if (!other[i]) other[i] = make_tex(px);
			draw(other[i]);
		}
		glFinish();
		draw(test);
		char when[32];
		snprintf(when, sizeof when, "after round %d", r);
		if (check(when)) fails++;
	}
	printf("%s\n", fails ? "FAILED: the texture changed while out of VRAM" : "OK: it came back unchanged every time");
	return fails ? 2 : 0;
}
