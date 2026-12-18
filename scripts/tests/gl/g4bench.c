/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4bench: quick OpenGL 1.5 numbers for the G4's GPUs. Each test runs 4 s, no vsync. */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/times.h>
#include <time.h>
#include <unistd.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static double cpu(void) { struct tms t; times(&t); return (double)(t.tms_utime + t.tms_stime) / sysconf(_SC_CLK_TCK); }

static Display *d; static Window w; static int W = 800, H = 600;
static float *verts; static GLuint tex, vbo;
static unsigned *pix;

static void tri_immediate(void) {
	glBegin(GL_TRIANGLES);
	for (int i = 0; i < 2000; i++) { float x = (i % 50) * 16, y = (i / 50) * 15;
		glColor3f(1, i % 7 / 7.f, .5f); glVertex2f(x, y); glVertex2f(x + 14, y); glVertex2f(x + 7, y + 13); }
	glEnd();
}
static void tri_arrays(void) {
	glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, 0, verts);
	glDrawArrays(GL_TRIANGLES, 0, 60000); glDisableClientState(GL_VERTEX_ARRAY);
}
static void tri_vbo(void) {
	glBindBuffer(GL_ARRAY_BUFFER, vbo); glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, 0, 0);
	glDrawArrays(GL_TRIANGLES, 0, 60000); glDisableClientState(GL_VERTEX_ARRAY); glBindBuffer(GL_ARRAY_BUFFER, 0);
}
static void fill(void) {   /* 4 textured, blended full-window quads: compositor-like */
	glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, tex); glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	for (int k = 0; k < 4; k++) { glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(W, 0);
		glTexCoord2f(1, 1); glVertex2f(W, H); glTexCoord2f(0, 1); glVertex2f(0, H); glEnd(); }
	glDisable(GL_BLEND); glDisable(GL_TEXTURE_2D);
}
static void upload(void) { /* a 512x512 window's worth of pixels into a texture, then draw it */
	glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, tex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, 512, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pix);
	glBegin(GL_QUADS); glTexCoord2f(0, 0); glVertex2f(0, 0); glTexCoord2f(1, 0); glVertex2f(512, 0);
	glTexCoord2f(1, 1); glVertex2f(512, 512); glTexCoord2f(0, 1); glVertex2f(0, 512); glEnd(); glDisable(GL_TEXTURE_2D);
}

static void run(const char *name, void (*f)(void), double per, const char *unit) {
	int frames = 0; double t0 = now(), c0 = cpu();
	while (now() - t0 < 4) { glClear(GL_COLOR_BUFFER_BIT); f(); glXSwapBuffers(d, w); frames++; }
	glFinish();
	double t = now() - t0, c = cpu() - c0;
	printf("%-28s %7.1f fps", name, frames / t);
	if (per) printf("  %8.2f %s", frames * per / t, unit);
	printf("   cpu %3.0f%%\n", 100 * c / t); fflush(stdout);
}

int main(int argc, char **argv) {
	d = XOpenDisplay(NULL); if (!d) return 1;
	int a[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_RED_SIZE, 1, None};
	XVisualInfo *vi = glXChooseVisual(d, 0, a);
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, RootWindow(d, 0), vi->visual, AllocNone)};
	w = XCreateWindow(d, RootWindow(d, 0), 0, 0, W, H, 0, vi->depth, InputOutput, vi->visual, CWColormap, &swa);
	XMapWindow(d, w); XSync(d, 0);
	GLXContext c = glXCreateContext(d, vi, NULL, True); glXMakeCurrent(d, w, c);
	void (*si)(int) = (void (*)(int))glXGetProcAddress((const GLubyte *)"glXSwapIntervalMESA"); if (si) si(0);
	printf("%s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
	glViewport(0, 0, W, H); glMatrixMode(GL_PROJECTION); glOrtho(0, W, H, 0, -1, 1); glMatrixMode(GL_MODELVIEW);
	verts = malloc(60000 * 2 * sizeof(float));
	for (int i = 0; i < 20000; i++) { float x = (i % 200) * 4, y = (i / 200) * 6;
		float *v = verts + i * 6; v[0] = x; v[1] = y; v[2] = x + 3; v[3] = y; v[4] = x + 1.5f; v[5] = y + 5; }
	glGenBuffers(1, &vbo); glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, 60000 * 2 * sizeof(float), verts, GL_STATIC_DRAW); glBindBuffer(GL_ARRAY_BUFFER, 0);
	pix = malloc(512 * 512 * 4); for (int i = 0; i < 512 * 512; i++) pix[i] = 0xff000000u | (i * 2654435761u >> 8);
	glGenTextures(1, &tex); glBindTexture(GL_TEXTURE_2D, tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 512, 512, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, pix);
	const char *only = argc > 1 ? argv[1] : "";
	{	/* Correctness: a red quad from a VBO (positions) and colour floats from an
		 * array, read back. Wrong byte order puts it elsewhere or in other colours. */
		float q[8] = {100, 100, 300, 100, 300, 300, 100, 300}, col[16];
		for (int i = 0; i < 4; i++) { col[i * 4] = 1; col[i * 4 + 1] = 0.5f; col[i * 4 + 2] = 0; col[i * 4 + 3] = 1; }
		GLuint b; glGenBuffers(1, &b); glBindBuffer(GL_ARRAY_BUFFER, b);
		glBufferData(GL_ARRAY_BUFFER, sizeof q, q, GL_STATIC_DRAW);
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
		glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, 0, 0);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		glEnableClientState(GL_COLOR_ARRAY); glColorPointer(4, GL_FLOAT, 0, col);
		glDrawArrays(GL_QUADS, 0, 4);
		glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_VERTEX_ARRAY);
		glFinish();
		unsigned char in[4] = {0}, out[4] = {0};
		glReadPixels(200, H - 200, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, in);
		glReadPixels(400, H - 400, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, out);
		int ok = in[0] > 240 && in[1] > 100 && in[1] < 160 && in[2] < 15 && out[0] < 15 && out[1] < 15;
		printf("correctness: inside %d,%d,%d  outside %d,%d,%d  -> %s\n", in[0], in[1], in[2], out[0], out[1], out[2], ok ? "OK" : "WRONG");
		glColor3f(1, 1, 1);
	}
	if (!*only || strstr(only, "imm")) run("triangles, immediate (2k)", tri_immediate, 2, "k tri/s");
	if (!*only || strstr(only, "arr")) run("triangles, arrays (20k)", tri_arrays, 20, "k tri/s");
	if (!*only || strstr(only, "vbo")) run("triangles, VBO (20k)", tri_vbo, 20, "k tri/s");
	if (!*only || strstr(only, "fill")) run("fill, 4 blended quads", fill, 4.0 * W * H / 1e6, "Mpix/s");
	if (!*only || strstr(only, "up")) run("texture upload 512x512", upload, 1.0, "MB/s");
	return 0;
}
