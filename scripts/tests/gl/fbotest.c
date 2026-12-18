/* SPDX-License-Identifier: GPL-2.0-or-later */
/* fbotest: does an FBO-attached texture keep what was drawn into it across frames?
 * Draw it all red, then for several frames draw only a scissored corner green and
 * show it in the window; read a pixel outside the corner each time. */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef GL_TEXTURE_RECTANGLE_ARB
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#endif
static Display *d; static Window w; static int W = 256, H = 256;

static void quad(float u, float v) {
	glBegin(GL_QUADS);
	glTexCoord2f(0, 0); glVertex2f(-1, -1); glTexCoord2f(u, 0); glVertex2f(1, -1);
	glTexCoord2f(u, v); glVertex2f(1, 1); glTexCoord2f(0, v); glVertex2f(-1, 1);
	glEnd();
}

static void test(GLenum target, GLenum ifmt, int swapbetween, const char *name) {
	GLuint t, f;
	glGenTextures(1, &t); glBindTexture(target, t);
	glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(target, 0, ifmt, W, H, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
	glGenFramebuffersEXT(1, &f); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, target, t, 0);
	GLenum st = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER_EXT);
	if (st != GL_FRAMEBUFFER_COMPLETE_EXT) { printf("%-28s incomplete (%x)\n", name, st); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0); return; }
	glViewport(0, 0, W, H);
	glClearColor(1, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);      /* all red */
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
	float u = target == GL_TEXTURE_RECTANGLE_ARB ? W : 1, v = target == GL_TEXTURE_RECTANGLE_ARB ? H : 1;
	printf("%-28s", name);
	for (int frame = 0; frame < 4; frame++) {
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
		glEnable(GL_SCISSOR_TEST); glScissor(0, 0, 32, 32);
		glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);   /* only a corner green */
		glDisable(GL_SCISSOR_TEST);
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
		glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
		glEnable(target); glBindTexture(target, t); quad(u, v); glDisable(target);
		glFinish();
		unsigned char out[4], in[4];
		glReadBuffer(GL_BACK);
		glReadPixels(200, 200, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
		glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, in);
		printf("  [%s/%s]", out[0] > 200 && out[1] < 50 ? "red" : out[2] > 200 ? "BLUE" : "?", in[1] > 200 ? "green" : "?");
		if (swapbetween) glXSwapBuffers(d, w);
	}
	printf("\n");
	glDeleteFramebuffersEXT(1, &f); glDeleteTextures(1, &t);
}

/* Clear the FBO blue, draw a red texture over all of it, show it; read the middle. */
static void test_draw(GLenum target, const char *name) {
	GLuint t, f, src;
	unsigned px[64 * 64]; for (int i = 0; i < 64 * 64; i++) px[i] = 0xffff0000u;   /* ARGB red */
	glGenTextures(1, &src); glBindTexture(GL_TEXTURE_RECTANGLE_ARB, src);
	glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGB8, 64, 64, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, px);
	glGenTextures(1, &t); glBindTexture(target, t);
	glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexImage2D(target, 0, GL_RGB8, W, H, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, NULL);
	glGenFramebuffersEXT(1, &f); glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, target, t, 0);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
	float u = target == GL_TEXTURE_RECTANGLE_ARB ? W : 1, v = target == GL_TEXTURE_RECTANGLE_ARB ? H : 1;
	printf("%-28s", name);
	for (int frame = 0; frame < 5; frame++) {
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, f);
		glClearColor(0, 0, 1, 1); glClear(GL_COLOR_BUFFER_BIT);
		glEnable(GL_TEXTURE_RECTANGLE_ARB); glBindTexture(GL_TEXTURE_RECTANGLE_ARB, src); quad(64, 64); glDisable(GL_TEXTURE_RECTANGLE_ARB);
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, 0);
		glClearColor(0, 1, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
		glEnable(target); glBindTexture(target, t); quad(u, v); glDisable(target);
		glFinish();
		unsigned char c[4]; glReadBuffer(GL_BACK); glReadPixels(128, 128, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, c);
		printf("  [%s]", c[0] > 200 && c[1] < 50 && c[2] < 50 ? "red" : c[2] > 200 && c[0] < 50 ? "BLUE" : c[1] > 200 ? "GREEN" : "?");
		glXSwapBuffers(d, w);
	}
	printf("\n");
}

int main(void) {
	d = XOpenDisplay(0); if (!d) return 1;
	int a[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 1, None}; XVisualInfo *vi = glXChooseVisual(d, 0, a);
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, DefaultRootWindow(d), vi->visual, AllocNone)};
	w = XCreateWindow(d, DefaultRootWindow(d), 0, 0, W, H, 0, vi->depth, InputOutput, vi->visual, CWColormap, &swa);
	XMapWindow(d, w); XSync(d, 0);
	glXMakeCurrent(d, w, glXCreateContext(d, vi, 0, True));
	printf("outside the corner should stay red; the corner green\n");
	test(GL_TEXTURE_RECTANGLE_ARB, GL_RGB8, 0, "rect RGB8");
	test(GL_TEXTURE_RECTANGLE_ARB, GL_RGBA8, 0, "rect RGBA8");
	test(GL_TEXTURE_2D, GL_RGB8, 0, "2D RGB8");
	test(GL_TEXTURE_2D, GL_RGBA8, 0, "2D RGBA8");
	test(GL_TEXTURE_RECTANGLE_ARB, GL_RGB8, 1, "rect RGB8, swapping");
	test(GL_TEXTURE_2D, GL_RGBA8, 1, "2D RGBA8, swapping");
	printf("drawing a red texture into the FBO (want red each frame)\n");
	test_draw(GL_TEXTURE_RECTANGLE_ARB, "into rect FBO");
	test_draw(GL_TEXTURE_2D, "into 2D FBO");
	return 0;
}
