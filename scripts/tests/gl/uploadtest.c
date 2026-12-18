/* SPDX-License-Identifier: GPL-2.0-or-later */
/* uploadtest: a texture uploaded in chunks from one reused buffer, as the compositor
 * reads the wallpaper (XShmGetImage into one shared image, glTexSubImage2D, the next
 * chunk into the same image). Each row says its own number (red = row & 255, green =
 * row >> 8, blue = 0x5a); after the upload it is drawn into an FBO and read back, and
 * any row holding another's number is reported. A driver that lets the GPU read the
 * staged data after it was reused fails here.
 *   uploadtest [CHUNK_ROWS=256] [ROUNDS=20] */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 1024, H = 768 };

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	int chunk = argc > 1 ? atoi(argv[1]) : 256, rounds = argc > 2 ? atoi(argv[2]) : 20;
	Display *d = XOpenDisplay(0);
	if (!d) { fprintf(stderr, "uploadtest: no display\n"); return 1; }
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

	GLuint target, fbo, tex;
	glGenTextures(1, &target);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, target);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGBA, W, H, 0, GL_BGRA, GL_UNSIGNED_BYTE, NULL);
	glGenFramebuffersEXT(1, &fbo);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, fbo);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_RECTANGLE_ARB, target, 0);
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, 0, H, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();

	/* As the compositor makes it: RGB8, uploaded as BGRA 8_8_8_8_REV words. */
	glGenTextures(1, &tex);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGB8, W, H, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);

	unsigned *buf = malloc((size_t)W * chunk * 4);     /* the one reused buffer */
	static unsigned char px[W * H * 4];
	int failed_rounds = 0;
	for (int r = 1; r <= rounds; r++) {
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, tex);
		for (int top = 0; top < H; top += chunk) {
			int rows = H - top < chunk ? H - top : chunk;
			for (int y = 0; y < rows; y++)
				for (int x = 0; x < W; x++) {
					int row = top + y;
					buf[y * W + x] = 0xff000000u | (unsigned)(row & 255) << 16 | (unsigned)(row >> 8) << 8 | 0x5a;
				}
			glPixelStorei(GL_UNPACK_ROW_LENGTH, W);
			glTexSubImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, 0, top, W, rows, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, buf);
		}
		/* Scribble over the buffer, as the next XShmGetImage would. */
		memset(buf, 0xee, (size_t)W * chunk * 4);
		glEnable(GL_TEXTURE_RECTANGLE_ARB);
		glBegin(GL_QUADS);
		glTexCoord2f(0, 0); glVertex2f(0, 0);
		glTexCoord2f(W, 0); glVertex2f(W, 0);
		glTexCoord2f(W, H); glVertex2f(W, H);
		glTexCoord2f(0, H); glVertex2f(0, H);
		glEnd();
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		glFinish();
		glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, px);
		int bad = 0, shown = 0;
		for (int y = 0; y < H; y++) {
			unsigned char *p = px + (y * W + 13) * 4;
			int held = p[0] | p[1] << 8;
			if (held != y || p[2] != 0x5a) {
				bad++;
				if (shown++ < 4 && failed_rounds < 2) printf("   round %d: row %d holds %s %d\n", r, y, p[2] == 0x5a ? "row" : "other data, red", p[2] == 0x5a ? held : p[0]);
			}
		}
		if (bad) { failed_rounds++; printf("round %d: %d rows wrong\n", r, bad); }
	}
	printf("%s (%d of %d rounds wrong, chunks of %d rows)\n", failed_rounds ? "FAILED" : "OK", failed_rounds, rounds, chunk);
	return failed_rounds ? 2 : 0;
}
