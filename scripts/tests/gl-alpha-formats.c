/* gl-alpha-formats: which texture formats with transparency draw correctly here?
 * For each format a 2x1 texture (one see-through texel, one solid) is drawn blended
 * over red, then read back. Prints OK or WRONG per format. Built for finding the
 * big-endian texture bugs in Mesa's GeForce FX (nv30) driver.
 *   cc -O2 -o gl-alpha-formats gl-alpha-formats.c -lGL -lX11 */
#include <GL/gl.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <string.h>

static int test(const char *name, GLenum ifmt, GLenum fmt, GLenum type, const void *texels, const unsigned char want[2][3])
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexImage2D(GL_TEXTURE_2D, 0, ifmt, 2, 1, 0, fmt, type, texels);
	glClearColor(1, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 1, 1, 1);
	glBegin(GL_QUADS);
	glTexCoord2f(0, 0); glVertex2f(-1, -1);
	glTexCoord2f(1, 0); glVertex2f(1, -1);
	glTexCoord2f(1, 1); glVertex2f(1, 1);
	glTexCoord2f(0, 1); glVertex2f(-1, 1);
	glEnd();
	glFinish();
	unsigned char px[2][4];
	glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[0]);   /* left half: texel 0 */
	glReadPixels(48, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[1]);   /* right half: texel 1 */
	int ok = 1;
	for (int i = 0; i < 2; i++)
		for (int c = 0; c < 3; c++)
			if (px[i][c] > want[i][c] + 24 || px[i][c] + 24 < want[i][c])
				ok = 0;
	printf("%-28s %s   got (%3d,%3d,%3d) (%3d,%3d,%3d)  want (%3d,%3d,%3d) (%3d,%3d,%3d)\n", name, ok ? "OK   " : "WRONG",
	       px[0][0], px[0][1], px[0][2], px[1][0], px[1][1], px[1][2], want[0][0], want[0][1], want[0][2], want[1][0],
	       want[1][1], want[1][2]);
	glDeleteTextures(1, &t);
	return ok;
}

int main(void)
{
	Display *d = XOpenDisplay(NULL);
	if (!d) { fprintf(stderr, "no display\n"); return 1; }
	int attr[] = {GLX_RGBA, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, GLX_ALPHA_SIZE, 8, GLX_DOUBLEBUFFER, None};
	XVisualInfo *vi = glXChooseVisual(d, DefaultScreen(d), attr);
	if (!vi) { fprintf(stderr, "no visual\n"); return 1; }
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, RootWindow(d, vi->screen), vi->visual, AllocNone)};
	Window w = XCreateWindow(d, RootWindow(d, vi->screen), 0, 0, 64, 32, 0, vi->depth, InputOutput, vi->visual, CWColormap, &swa);
	XMapWindow(d, w);
	XSync(d, False);
	GLXContext ctx = glXCreateContext(d, vi, NULL, True);
	glXMakeCurrent(d, w, ctx);
	glViewport(0, 0, 64, 32);
	printf("renderer: %s / %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	/* texel 0: white, see-through (alpha 0) -> red shows; texel 1: white, solid -> white */
	static const unsigned char want[2][3] = {{255, 0, 0}, {255, 255, 255}};
	const unsigned char rgba[] = {255, 255, 255, 0, 255, 255, 255, 255};
	const unsigned char la[] = {255, 0, 255, 255};
	const unsigned char a[] = {0, 255};
	const unsigned char bgra[] = {255, 255, 255, 0, 255, 255, 255, 255};
	const unsigned short rgba4[] = {0xfff0, 0xffff};
	const unsigned short rgba5551[] = {0xfffe, 0xffff};
	const unsigned int rgba8888[] = {0xffffff00u, 0xffffffffu};
	int bad = 0;
	bad += !test("RGBA  RGBA/UBYTE", GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, rgba, want);
	bad += !test("RGBA8 RGBA/UBYTE", GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, rgba, want);
	bad += !test("LUMINANCE_ALPHA", GL_LUMINANCE_ALPHA, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, la, want);
	bad += !test("LUMINANCE8_ALPHA8", GL_LUMINANCE8_ALPHA8, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, la, want);
	bad += !test("ALPHA (white colour)", GL_ALPHA, GL_ALPHA, GL_UNSIGNED_BYTE, a, want);
	bad += !test("ALPHA8", GL_ALPHA8, GL_ALPHA, GL_UNSIGNED_BYTE, a, want);
	bad += !test("INTENSITY (from LUM)", GL_INTENSITY, GL_LUMINANCE, GL_UNSIGNED_BYTE, a, (const unsigned char[2][3]){{255, 0, 0}, {255, 255, 255}});
	bad += !test("RGBA  BGRA/UBYTE", GL_RGBA, GL_BGRA, GL_UNSIGNED_BYTE, bgra, want);
	bad += !test("RGBA  RGBA/UINT_8_8_8_8", GL_RGBA, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, rgba8888, want);
	bad += !test("RGBA4 RGBA/USHORT_4_4_4_4", GL_RGBA4, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, rgba4, want);
	bad += !test("RGB5_A1 RGBA/USHORT_5551", GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, rgba5551, want);
	printf("%d wrong\n", bad);
	return 0;
}
