/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4gltest: fixed OpenGL scenes, each read back and written as a PPM, to compare one
 * Mesa build against another pixel for pixel (no animation, nothing random).
 *   g4gltest OUTDIR      writes OUTDIR/<scene>.ppm
 * Scenes cover what G4 Linux's nv30 patches touch: display lists with lighting (like
 * glxgears), static VBOs, immediate mode with byte colours, client arrays, indexed
 * draws from a buffer at an offset, and blended textures. */
#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 256
#define H 256
static Display *d;
static Window win;
static const char *outdir;

static void dump(const char *name)
{
	static unsigned char px[W * H * 3];
	glFinish();
	glReadBuffer(GL_BACK);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, W, H, GL_RGB, GL_UNSIGNED_BYTE, px);
	char path[512];
	snprintf(path, sizeof path, "%s/%s.ppm", outdir, name);
	FILE *f = fopen(path, "wb");
	if (!f) { perror(path); return; }
	fprintf(f, "P6\n%d %d\n255\n", W, H);
	for (int y = H - 1; y >= 0; y--) fwrite(px + y * W * 3, 1, W * 3, f);   /* top row first */
	fclose(f);
	glXSwapBuffers(d, win);
	printf("%s\n", name);
	fflush(stdout);
}

/* A toothed wheel, drawn as glxgears draws its gears: faces as quad strips with flat
 * normals, teeth, inner and outer walls. (Written for this test.) */
static void wheel(float inner, float outer, float width, int teeth, float depth)
{
	float r0 = inner, r1 = outer - depth / 2, r2 = outer + depth / 2, da = 2 * M_PI / teeth / 4;
	glShadeModel(GL_FLAT);
	glNormal3f(0, 0, 1);
	for (int side = 0; side < 2; side++) {
		float z = side ? -width / 2 : width / 2;
		glNormal3f(0, 0, side ? -1 : 1);
		glBegin(GL_QUAD_STRIP);
		for (int i = 0; i <= teeth; i++) {
			float a = i * 2 * M_PI / teeth;
			glVertex3f(r0 * cosf(a), r0 * sinf(a), z);
			glVertex3f(r1 * cosf(a), r1 * sinf(a), z);
			if (i < teeth) {
				glVertex3f(r0 * cosf(a), r0 * sinf(a), z);
				glVertex3f(r1 * cosf(a + 3 * da), r1 * sinf(a + 3 * da), z);
			}
		}
		glEnd();
		glBegin(GL_QUADS);
		for (int i = 0; i < teeth; i++) {
			float a = i * 2 * M_PI / teeth;
			glVertex3f(r1 * cosf(a), r1 * sinf(a), z);
			glVertex3f(r2 * cosf(a + da), r2 * sinf(a + da), z);
			glVertex3f(r2 * cosf(a + 2 * da), r2 * sinf(a + 2 * da), z);
			glVertex3f(r1 * cosf(a + 3 * da), r1 * sinf(a + 3 * da), z);
		}
		glEnd();
	}
	glBegin(GL_QUAD_STRIP);       /* outer wall, normals per facet */
	for (int i = 0; i < teeth; i++) {
		float a = i * 2 * M_PI / teeth;
		float pts[4][2] = {{r1 * cosf(a), r1 * sinf(a)}, {r2 * cosf(a + da), r2 * sinf(a + da)},
				   {r2 * cosf(a + 2 * da), r2 * sinf(a + 2 * da)}, {r1 * cosf(a + 3 * da), r1 * sinf(a + 3 * da)}};
		for (int k = 0; k < 4; k++) {
			float nx = pts[(k + 1) % 4][1] - pts[k][1], ny = -(pts[(k + 1) % 4][0] - pts[k][0]);
			glNormal3f(nx, ny, 0);
			glVertex3f(pts[k][0], pts[k][1], width / 2);
			glVertex3f(pts[k][0], pts[k][1], -width / 2);
		}
	}
	glVertex3f(r1, 0, width / 2);
	glVertex3f(r1, 0, -width / 2);
	glEnd();
	glShadeModel(GL_SMOOTH);
	glBegin(GL_QUAD_STRIP);       /* inner wall */
	for (int i = 0; i <= teeth; i++) {
		float a = i * 2 * M_PI / teeth;
		glNormal3f(-cosf(a), -sinf(a), 0);
		glVertex3f(r0 * cosf(a), r0 * sinf(a), -width / 2);
		glVertex3f(r0 * cosf(a), r0 * sinf(a), width / 2);
	}
	glEnd();
}

static void lit_view(void)
{
	static const float pos[4] = {5, 5, 10, 0};
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glFrustum(-1, 1, -1, 1, 5, 60);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity(); glTranslatef(0, 0, -40);
	glLightfv(GL_LIGHT0, GL_POSITION, pos);
	glEnable(GL_CULL_FACE); glEnable(GL_LIGHTING); glEnable(GL_LIGHT0); glEnable(GL_DEPTH_TEST); glEnable(GL_NORMALIZE);
	glRotatef(20, 1, 0, 0); glRotatef(30, 0, 1, 0);
}

static void unlit_2d(void)
{
	glDisable(GL_LIGHTING); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION); glLoadIdentity(); glOrtho(0, W, H, 0, -1, 1);
	glMatrixMode(GL_MODELVIEW); glLoadIdentity();
}

int main(int argc, char **argv)
{
	outdir = argc > 1 ? argv[1] : ".";
	d = XOpenDisplay(0);
	if (!d) return 1;
	int fa[] = {GLX_DOUBLEBUFFER, True, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, GLX_DEPTH_SIZE, 16,
		    GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, None};
	int n = 0;
	GLXFBConfig *fc = glXChooseFBConfig(d, 0, fa, &n);
	if (!n) return 2;
	XVisualInfo *vi = glXGetVisualFromFBConfig(d, fc[0]);
	XSetWindowAttributes swa = {.colormap = XCreateColormap(d, DefaultRootWindow(d), vi->visual, AllocNone), .override_redirect = True};
	win = XCreateWindow(d, DefaultRootWindow(d), 600, 40, W, H, 0, vi->depth, InputOutput, vi->visual, CWColormap | CWOverrideRedirect, &swa);
	XMapRaised(d, win);
	XSync(d, 0);
	glXMakeCurrent(d, win, glXCreateNewContext(d, fc[0], GLX_RGBA_TYPE, NULL, True));
	fprintf(stderr, "%s\n", glGetString(GL_RENDERER));

	/* 1. gears from display lists, lit (glxgears' way) */
	static const float red[4] = {0.8f, 0.1f, 0, 1}, green[4] = {0, 0.8f, 0.2f, 1}, blue[4] = {0.2f, 0.2f, 1, 1};
	lit_view();
	GLuint list = glGenLists(3);
	glNewList(list, GL_COMPILE); glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, red); wheel(1, 4, 1, 20, 0.7f); glEndList();
	glNewList(list + 1, GL_COMPILE); glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, green); wheel(0.5f, 2, 2, 10, 0.7f); glEndList();
	glNewList(list + 2, GL_COMPILE); glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, blue); wheel(1.3f, 2, 0.5f, 10, 0.7f); glEndList();
	for (int frame = 0; frame < 3; frame++) {      /* the same frame thrice: the last must still be right */
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glPushMatrix(); glTranslatef(-3, -2, 0); glRotatef(15, 0, 0, 1); glCallList(list); glPopMatrix();
		glPushMatrix(); glTranslatef(3.1f, -2, 0); glRotatef(-37, 0, 0, 1); glCallList(list + 1); glPopMatrix();
		glPushMatrix(); glTranslatef(-3.1f, 4.2f, 0); glRotatef(-25, 0, 0, 1); glCallList(list + 2); glPopMatrix();
		if (frame == 2) dump("gears-lists"); else glXSwapBuffers(d, win);
	}

	/* 2. lit geometry from a static VBO (positions and normals interleaved) */
	{
		int seg = 48;
		float *v = malloc(sizeof(float) * 6 * 2 * (seg + 1)), *p = v;
		for (int i = 0; i <= seg; i++) {
			float a = i * 2 * M_PI / seg;
			for (int k = 0; k < 2; k++) {
				*p++ = 6 * cosf(a); *p++ = 6 * sinf(a); *p++ = k ? -2 : 2;
				*p++ = cosf(a); *p++ = sinf(a); *p++ = 0;
			}
		}
		GLuint b; glGenBuffers(1, &b); glBindBuffer(GL_ARRAY_BUFFER, b);
		glBufferData(GL_ARRAY_BUFFER, sizeof(float) * 6 * 2 * (seg + 1), v, GL_STATIC_DRAW);
		lit_view();
		glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
		glDisable(GL_CULL_FACE);
		glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, green);
		glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_NORMAL_ARRAY);
		glVertexPointer(3, GL_FLOAT, 24, (void *)0); glNormalPointer(GL_FLOAT, 24, (void *)12);
		glDrawArrays(GL_QUAD_STRIP, 0, 2 * (seg + 1));
		/* the same buffer from a later vertex: a draw that starts inside it */
		glPushMatrix(); glScalef(0.5f, 0.5f, 0.5f);
		glDrawArrays(GL_QUAD_STRIP, 2 * (seg / 2), 2 * (seg / 2) + 2);
		glPopMatrix();
		glDisableClientState(GL_VERTEX_ARRAY); glDisableClientState(GL_NORMAL_ARRAY);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
		dump("vbo-lit");
		free(v);
	}

	/* 3. immediate mode, byte colours */
	unlit_2d();
	glClearColor(0.1f, 0.1f, 0.1f, 1); glClear(GL_COLOR_BUFFER_BIT);
	glBegin(GL_TRIANGLES);
	for (int i = 0; i < 64; i++) {
		float x = (i % 8) * 32, y = (i / 8) * 32;
		glColor4ub(i * 4, 255 - i * 4, (i * 37) & 255, 255); glVertex2f(x + 2, y + 2);
		glColor4ub(255, i * 4, 0, 255); glVertex2f(x + 30, y + 4);
		glColor4ub(0, 64, 255 - i * 3, 255); glVertex2f(x + 10, y + 30);
	}
	glEnd();
	dump("immediate-ubyte");

	/* 4. client arrays: float positions, ubyte and float colours */
	{
		static float pos[64 * 6];
		static unsigned char col[64 * 3 * 4];
		for (int i = 0; i < 64; i++) {
			float x = (i % 8) * 32, y = (i / 8) * 32;
			float t[6] = {x + 16, y + 2, x + 30, y + 30, x + 2, y + 26};
			memcpy(pos + i * 6, t, sizeof t);
			for (int k = 0; k < 3; k++) {
				unsigned char *c = col + (i * 3 + k) * 4;
				c[0] = (i * 4 + k * 60) & 255; c[1] = (k * 120) & 255; c[2] = 255 - i * 3; c[3] = 255;
			}
		}
		glClear(GL_COLOR_BUFFER_BIT);
		glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(2, GL_FLOAT, 0, pos); glColorPointer(4, GL_UNSIGNED_BYTE, 0, col);
		glDrawArrays(GL_TRIANGLES, 0, 64 * 3);
		glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_VERTEX_ARRAY);
		dump("arrays-ubyte");
	}

	/* 5. indexed: positions and colours (floats) in one static VBO, ushort indices in
	 * another, drawn from an offset into each */
	{
		float v[25 * 5];
		for (int j = 0; j < 5; j++) for (int i = 0; i < 5; i++) {
			float *q = v + (j * 5 + i) * 5;
			q[0] = 20 + i * 54; q[1] = 20 + j * 54; q[2] = i / 4.0f; q[3] = j / 4.0f; q[4] = 0.5f;
		}
		unsigned short idx[2 + 16 * 6];
		idx[0] = idx[1] = 0;     /* padding: the draw starts 4 bytes in */
		int k = 2;
		for (int j = 0; j < 4; j++) for (int i = 0; i < 4; i++) {
			unsigned short a = j * 5 + i;
			unsigned short t[6] = {a, a + 1, a + 6, a, a + 6, a + 5};
			memcpy(idx + k, t, sizeof t); k += 6;
		}
		GLuint vb, ib; glGenBuffers(1, &vb); glGenBuffers(1, &ib);
		glBindBuffer(GL_ARRAY_BUFFER, vb); glBufferData(GL_ARRAY_BUFFER, sizeof v, v, GL_STATIC_DRAW);
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib); glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof idx, idx, GL_STATIC_DRAW);
		glClear(GL_COLOR_BUFFER_BIT);
		glEnableClientState(GL_VERTEX_ARRAY); glEnableClientState(GL_COLOR_ARRAY);
		glVertexPointer(2, GL_FLOAT, 20, (void *)0); glColorPointer(3, GL_FLOAT, 20, (void *)8);
		glDrawElements(GL_TRIANGLES, 16 * 6, GL_UNSIGNED_SHORT, (void *)4);
		glDisableClientState(GL_COLOR_ARRAY); glDisableClientState(GL_VERTEX_ARRAY);
		glBindBuffer(GL_ARRAY_BUFFER, 0); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
		dump("indexed-offset");
	}

	/* 6. textures: an RGBA texture uploaded BGRA/8888_REV (as the compositor does),
	 * blended over a gradient */
	{
		static unsigned int tex[64 * 64];
		for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++)
			tex[y * 64 + x] = (unsigned)((x * 4) << 16 | (y * 4) << 8 | ((x ^ y) & 8 ? 0xff : 0x20)) | (((x + y) * 2) & 255u) << 24;
		GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 64, 64, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, tex);
		glClear(GL_COLOR_BUFFER_BIT);
		glBegin(GL_QUADS);
		glColor3f(0.2f, 0.4f, 0.8f); glVertex2f(0, 0); glVertex2f(W, 0);
		glColor3f(0.9f, 0.7f, 0.1f); glVertex2f(W, H); glVertex2f(0, H);
		glEnd();
		glColor4f(1, 1, 1, 1);
		glEnable(GL_TEXTURE_2D); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glBegin(GL_QUADS);
		glTexCoord2f(0, 0); glVertex2f(32, 32); glTexCoord2f(1, 0); glVertex2f(224, 32);
		glTexCoord2f(1, 1); glVertex2f(224, 224); glTexCoord2f(0, 1); glVertex2f(32, 224);
		glEnd();
		glDisable(GL_BLEND); glDisable(GL_TEXTURE_2D);
		dump("texture-blend");
	}
	/* 7-11: narrowing GPU vertex fetch down: one thing changed at a time from a plain
	 * VBO of 2D positions drawn as triangles from vertex 0 (known good). */
	{
		unlit_2d();
		float pos2[6 * 16], pos3[9 * 16], inter[6 * 5 * 16], col[9 * 16];
		for (int i = 0; i < 16; i++) {
			float x = (i % 4) * 64, y = (i / 4) * 64;
			float t[6] = {x + 32, y + 4, x + 60, y + 60, x + 4, y + 56};
			for (int k = 0; k < 3; k++) {
				pos2[i * 6 + k * 2] = t[k * 2]; pos2[i * 6 + k * 2 + 1] = t[k * 2 + 1];
				pos3[i * 9 + k * 3] = t[k * 2]; pos3[i * 9 + k * 3 + 1] = t[k * 2 + 1]; pos3[i * 9 + k * 3 + 2] = 0;
				float c[3] = {(i % 4) / 3.0f, (i / 4) / 3.0f, k / 2.0f};
				memcpy(col + i * 9 + k * 3, c, sizeof c);
				float *q = inter + (i * 3 + k) * 5;
				q[0] = t[k * 2]; q[1] = t[k * 2 + 1]; q[2] = c[0]; q[3] = c[1]; q[4] = c[2];
			}
		}
		GLuint b[4]; glGenBuffers(4, b);
		glBindBuffer(GL_ARRAY_BUFFER, b[0]); glBufferData(GL_ARRAY_BUFFER, sizeof pos3, pos3, GL_STATIC_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, b[1]); glBufferData(GL_ARRAY_BUFFER, sizeof inter, inter, GL_STATIC_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, b[2]); glBufferData(GL_ARRAY_BUFFER, sizeof pos2, pos2, GL_STATIC_DRAW);
		glBindBuffer(GL_ARRAY_BUFFER, b[3]); glBufferData(GL_ARRAY_BUFFER, sizeof col, col, GL_STATIC_DRAW);
		glEnableClientState(GL_VERTEX_ARRAY);

		glClear(GL_COLOR_BUFFER_BIT); glColor3f(1, 0.5f, 0);
		glBindBuffer(GL_ARRAY_BUFFER, b[2]); glVertexPointer(2, GL_FLOAT, 0, 0);
		glDrawArrays(GL_TRIANGLES, 0, 48); dump("n0-pos2");

		glClear(GL_COLOR_BUFFER_BIT);
		glBindBuffer(GL_ARRAY_BUFFER, b[0]); glVertexPointer(3, GL_FLOAT, 0, 0);
		glDrawArrays(GL_TRIANGLES, 0, 48); dump("n1-pos3");

		glClear(GL_COLOR_BUFFER_BIT);
		glEnableClientState(GL_COLOR_ARRAY);
		glBindBuffer(GL_ARRAY_BUFFER, b[1]); glVertexPointer(2, GL_FLOAT, 20, 0); glColorPointer(3, GL_FLOAT, 20, (void *)8);
		glDrawArrays(GL_TRIANGLES, 0, 48); dump("n2-interleaved");

		glClear(GL_COLOR_BUFFER_BIT);
		glDrawArrays(GL_TRIANGLES, 24, 24); dump("n3-interleaved-start24");

		glClear(GL_COLOR_BUFFER_BIT);
		glBindBuffer(GL_ARRAY_BUFFER, b[2]); glVertexPointer(2, GL_FLOAT, 0, 0);
		glBindBuffer(GL_ARRAY_BUFFER, b[3]); glColorPointer(3, GL_FLOAT, 0, 0);
		glDrawArrays(GL_TRIANGLES, 0, 48); dump("n4-two-buffers");
		glDisableClientState(GL_COLOR_ARRAY);

		glClear(GL_COLOR_BUFFER_BIT); glColor3f(0.3f, 0.9f, 0.3f);
		glBindBuffer(GL_ARRAY_BUFFER, b[2]); glVertexPointer(2, GL_FLOAT, 0, 0);
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 12); dump("n5-strip");
		glDisableClientState(GL_VERTEX_ARRAY);
		glBindBuffer(GL_ARRAY_BUFFER, 0);
	}
	return 0;
}
