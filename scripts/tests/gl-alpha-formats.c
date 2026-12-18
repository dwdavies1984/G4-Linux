/* SPDX-License-Identifier: GPL-2.0-or-later */
/* gl-alpha-formats: which texture formats with transparency draw correctly here?
 * For each format a 2x1 texture (one see-through texel, one solid) is drawn blended
 * over red, then read back. Prints OK or WRONG per format. Built for finding the
 * big-endian texture bugs in Mesa's GeForce FX (nv30) driver.
 *   cc -O2 -o gl-alpha-formats gl-alpha-formats.c -lGL -lX11 */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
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
	/* More ways pictures reach the chip, each drawn over red and read back. */
	static const unsigned char solid[2][3] = {{255, 255, 255}, {255, 255, 255}};
	const unsigned char rgb[] = {255, 255, 255, 255, 255, 255};
	const unsigned short rgb565[] = {0xffff, 0xffff};
	const unsigned int argb_rev[] = {0x00ffffffu, 0xffffffffu};   /* BGRA/UINT_8_8_8_8_REV: A in the top byte */
	const unsigned char lum[] = {255, 255};
	glDisable(GL_BLEND);
	bad += !test("RGB  RGB/UBYTE", GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, rgb, solid);
	bad += !test("RGB5 RGB/USHORT_5_6_5", GL_RGB5, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, rgb565, solid);
	bad += !test("LUMINANCE", GL_LUMINANCE, GL_LUMINANCE, GL_UNSIGNED_BYTE, lum, solid);
	glEnable(GL_BLEND);
	bad += !test("RGBA BGRA/UINT_8_8_8_8_REV", GL_RGBA, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, argb_rev, want);

	/* A texture updated in part (glTexSubImage2D), luminance-alpha and RGBA. */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		const unsigned char z[8] = {0};
		glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, 2, 1, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, z);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, la);
		glClear(GL_COLOR_BUFFER_BIT);
		glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(1, 0); glVertex2f(1, -1);
		glTexCoord2f(1, 1); glVertex2f(1, 1); glTexCoord2f(0, 1); glVertex2f(-1, 1); glEnd(); glFinish();
		unsigned char a0[4], a1[4];
		glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a0); glReadPixels(48, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a1);
		int ok = a0[0] > 200 && a0[1] < 50 && a1[1] > 200;
		printf("%-28s %s   got (%3d,%3d,%3d) (%3d,%3d,%3d)\n", "LUM_ALPHA via TexSubImage", ok ? "OK   " : "WRONG", a0[0], a0[1], a0[2], a1[0], a1[1], a1[2]);
		bad += !ok; glDeleteTextures(1, &t);
	}
	/* Vertex colours as unsigned bytes: green left, blue right. */
	{
		glDisable(GL_TEXTURE_2D); glDisable(GL_BLEND);
		static const float v[] = {-1, -1, 0, -1, 0, 1, -1, 1, 0, -1, 1, -1, 1, 1, 0, 1};
		static const unsigned char c[] = {0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255,
						  0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255};
		glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, v); glColorPointer(4, GL_UNSIGNED_BYTE, 0, c);
		glClear(GL_COLOR_BUFFER_BIT); glDrawArrays(GL_QUADS, 0, 8); glFinish();
		glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_VERTEX_ARRAY);
		unsigned char a0[4], a1[4];
		glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a0); glReadPixels(48, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a1);
		int ok = a0[1] > 200 && a0[0] < 50 && a0[2] < 50 && a1[2] > 200 && a1[0] < 50 && a1[1] < 50;
		printf("%-28s %s   got (%3d,%3d,%3d) (%3d,%3d,%3d)\n", "vertex colours UBYTE", ok ? "OK   " : "WRONG", a0[0], a0[1], a0[2], a1[0], a1[1], a1[2]);
		bad += !ok; glColor4f(1, 1, 1, 1);
	}
	/* The screen copied into a texture (glCopyTexImage2D), then drawn back. */
	{
		glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT); glFinish();
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 0, 0, 32, 32, 0);
		glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glEnable(GL_TEXTURE_2D);
		glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(1, 0); glVertex2f(1, -1);
		glTexCoord2f(1, 1); glVertex2f(1, 1); glTexCoord2f(0, 1); glVertex2f(-1, 1); glEnd(); glFinish();
		unsigned char a0[4]; glReadPixels(16, 16, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a0);
		int ok = a0[2] > 200 && a0[0] < 50;
		printf("%-28s %s   got (%3d,%3d,%3d) want blue\n", "CopyTexImage (screen)", ok ? "OK   " : "WRONG", a0[0], a0[1], a0[2]);
		bad += !ok; glDeleteTextures(1, &t); glDisable(GL_TEXTURE_2D);
	}
	/* glDrawPixels RGBA, and glReadPixels as BGRA. */
	{
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
		unsigned char px[16 * 16 * 4];
		for (int i = 0; i < 16 * 16; i++) { px[4 * i] = 10; px[4 * i + 1] = 200; px[4 * i + 2] = 60; px[4 * i + 3] = 255; }
		glWindowPos2i(8, 8); glDrawPixels(16, 16, GL_RGBA, GL_UNSIGNED_BYTE, px); glFinish();
		unsigned char a0[4], b0[4];
		glReadPixels(12, 12, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a0); glReadPixels(12, 12, 1, 1, GL_BGRA, GL_UNSIGNED_BYTE, b0);
		int ok = a0[0] < 30 && a0[1] > 180 && a0[2] > 40 && a0[2] < 80;
		printf("%-28s %s   got (%3d,%3d,%3d)\n", "DrawPixels RGBA", ok ? "OK   " : "WRONG", a0[0], a0[1], a0[2]);
		bad += !ok;
		ok = b0[2] < 30 && b0[1] > 180 && b0[0] > 40 && b0[0] < 80;
		printf("%-28s %s   got (%3d,%3d,%3d)\n", "ReadPixels BGRA", ok ? "OK   " : "WRONG", b0[0], b0[1], b0[2]);
		bad += !ok;
	}
	/* Mipmaps made by the driver: a 4x4 white texture drawn small. */
	{
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
		unsigned char w4[64]; memset(w4, 255, sizeof w4);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, w4);
		glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT); glEnable(GL_TEXTURE_2D); glDisable(GL_BLEND);
		glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(1, 0); glVertex2f(-0.9f, -1);
		glTexCoord2f(1, 1); glVertex2f(-0.9f, -0.8f); glTexCoord2f(0, 1); glVertex2f(-1, -0.8f); glEnd(); glFinish();
		unsigned char a0[4]; glReadPixels(1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, a0);
		int ok = a0[1] > 200 && a0[2] > 200;
		printf("%-28s %s   got (%3d,%3d,%3d) want white\n", "GENERATE_MIPMAP", ok ? "OK   " : "WRONG", a0[0], a0[1], a0[2]);
		bad += !ok; glDeleteTextures(1, &t);
	}
	/* Colour order: an orange texel (255,128,0) in every format, drawn solid. */
	{
		glDisable(GL_BLEND);
		static const unsigned char orange[2][3] = {{255, 128, 0}, {255, 128, 0}};
		const unsigned char o_rgba[] = {255, 128, 0, 255, 255, 128, 0, 255};
		const unsigned char o_bgra[] = {0, 128, 255, 255, 0, 128, 255, 255};
		const unsigned char o_rgb[] = {255, 128, 0, 255, 128, 0};
		const unsigned short o_565[] = {(31 << 11) | (32 << 5) | 0, (31 << 11) | (32 << 5) | 0};
		const unsigned short o_4444[] = {0xf80f, 0xf80f};
		const unsigned short o_5551[] = {(31 << 11) | (16 << 6) | (0 << 1) | 1, (31 << 11) | (16 << 6) | 1};
		const unsigned int o_8888[] = {0xff8000ffu, 0xff8000ffu};
		const unsigned int o_8888r[] = {0xffff8000u, 0xffff8000u};   /* BGRA, _REV: A R G B from the top */
		bad += !test("orange RGBA/UBYTE", GL_RGBA, GL_RGBA, GL_UNSIGNED_BYTE, o_rgba, orange);
		bad += !test("orange BGRA/UBYTE", GL_RGBA, GL_BGRA, GL_UNSIGNED_BYTE, o_bgra, orange);
		bad += !test("orange RGB/UBYTE", GL_RGB, GL_RGB, GL_UNSIGNED_BYTE, o_rgb, orange);
		bad += !test("orange RGB/565", GL_RGB5, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, o_565, orange);
		bad += !test("orange RGBA/4444", GL_RGBA4, GL_RGBA, GL_UNSIGNED_SHORT_4_4_4_4, o_4444, orange);
		bad += !test("orange RGBA/5551", GL_RGB5_A1, GL_RGBA, GL_UNSIGNED_SHORT_5_5_5_1, o_5551, orange);
		bad += !test("orange RGBA/UINT_8888", GL_RGBA, GL_RGBA, GL_UNSIGNED_INT_8_8_8_8, o_8888, orange);
		bad += !test("orange BGRA/UINT_8888_REV", GL_RGBA, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, o_8888r, orange);
	}
	printf("%d wrong\n", bad);
	return 0;
}
