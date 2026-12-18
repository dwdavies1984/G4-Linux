/* SPDX-License-Identifier: GPL-2.0-or-later */
/* saverbench: what each kind of drawing the screen savers (apps/savers) do costs on
 * this graphics chip, so they can be built to fit a frame (33 ms at 30 a second).
 * Built with the savers' own saver.c, it runs like one of them:
 *
 *   saverbench --test --debug        (full screen on a 1024x768 Mac, as the lock screen is)
 *
 * In a window a little smaller than a 1024x768 screen (so nothing is page-flipped),
 * after a second and a half, it times each test with glFinish, a few times over, and
 * prints milliseconds for one pass over a whole 1024x768 screen (or for what the line
 * says), then ends. It also checks that copying the screen into a texture gives the
 * right colours back (big-endian GeForces have had surprises).
 *
 * Called flipbench, it times frames instead: in a window, then full screen with swap
 * intervals 2, 1 and 0, then full screen shown by copying (copy_present). */
#include "../../apps/savers/saver.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int W, H;
static bool flip_mode;
static double scale_to_full = 1;        /* this window's passes, as whole 1024x768 screens */
static unsigned t256, t1024a, t1024b, rect, cube, small512, small256, glowt;
static unsigned sprites_vbo, static_vbo, stream_vbo;
static int static_n;
static int frame;

static void ortho(void)
{
	glViewport(0, 0, W, H);
	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	glOrtho(0, 1, 0, 1, -1, 1);
	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
}

static void quad(float u1, float v1)
{
	glBegin(GL_QUADS);
	glTexCoord2f(0, 0), glVertex2f(0, 0);
	glTexCoord2f(u1, 0), glVertex2f(1, 0);
	glTexCoord2f(u1, v1), glVertex2f(1, 1);
	glTexCoord2f(0, v1), glVertex2f(0, 1);
	glEnd();
}

static void quad2(float u1, float v1)
{
	glBegin(GL_QUADS);
	glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, 0), glMultiTexCoord2fARB(GL_TEXTURE1_ARB, 0, 0), glVertex2f(0, 0);
	glMultiTexCoord2fARB(GL_TEXTURE0_ARB, u1, 0), glMultiTexCoord2fARB(GL_TEXTURE1_ARB, u1 * 1.7f, .3f), glVertex2f(1, 0);
	glMultiTexCoord2fARB(GL_TEXTURE0_ARB, u1, v1), glMultiTexCoord2fARB(GL_TEXTURE1_ARB, u1 * 1.7f, v1 * 1.7f), glVertex2f(1, 1);
	glMultiTexCoord2fARB(GL_TEXTURE0_ARB, 0, v1), glMultiTexCoord2fARB(GL_TEXTURE1_ARB, .2f, v1 * 1.7f), glVertex2f(0, 1);
	glEnd();
}

static void reset(void)
{
	for (int u = 3; u >= 0; u--) {
		glActiveTextureARB(GL_TEXTURE0_ARB + u);
		glDisable(GL_TEXTURE_2D);
		glDisable(GL_TEXTURE_RECTANGLE_ARB);
		glDisable(GL_TEXTURE_CUBE_MAP_ARB);
		glDisable(GL_TEXTURE_GEN_S);
		glDisable(GL_TEXTURE_GEN_T);
		glDisable(GL_TEXTURE_GEN_R);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	}
	glDisable(GL_BLEND);
	glDisable(GL_FOG);
	glDisable(GL_DEPTH_TEST);
	glColor4f(1, 1, 1, 1);
	ortho();
}

typedef void (*Test)(void);

static void time_it(const char *name, Test setup, Test draw, int reps, const char *unit)
{
	reset();
	if (setup)
		setup();
	draw();                 /* (once untimed: textures to the chip, programs made) */
	glFinish();
	double t0 = now();
	for (int i = 0; i < reps; i++)
		draw();
	glFinish();
	double ms = (now() - t0) * 1000 / reps;
	if (!unit || !*unit)
		ms *= scale_to_full;
	say("%-46s %6.2f ms%s", name, ms, unit ? unit : "");
}

/* ---- The tests ---- */

static __attribute__((unused)) void d_clear(void) { glClear(GL_COLOR_BUFFER_BIT); }
static void d_clear_depth(void) { glClear(GL_DEPTH_BUFFER_BIT); }
static void d_quad(void) { quad(1, 1); }
static __attribute__((unused)) void s_add(void) { glEnable(GL_BLEND); glBlendFunc(GL_ONE, GL_ONE); glColor4f(.01f, .01f, .01f, 1); }
static void s_t256(void) { glEnable(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, t256); }
static __attribute__((unused)) void s_t256_add(void) { s_t256(); glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE); glColor4f(.02f, .02f, .02f, .5f); }
static void d_magnified(void) { quad(1, .75f); }
static __attribute__((unused)) void s_t1024(void)
{
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, t1024a);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}
static __attribute__((unused)) void d_one_to_one(void) { quad((float)W / 1024, (float)H / 1024); }
static __attribute__((unused)) void s_rect(void)
{
	glEnable(GL_TEXTURE_RECTANGLE_ARB);
	glBindTexture(GL_TEXTURE_RECTANGLE_ARB, rect);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}
static __attribute__((unused)) void d_rect(void) { quad(W, H); }
static __attribute__((unused)) void d_rect_min(void) { quad(W * 1.25f, H * 1.25f); }
static __attribute__((unused)) void s_xfade(void)
{
	/* Two pictures mixed in one pass: unit 0 the old, unit 1 the new, by a constant. */
	s_t1024();
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, t1024b);
	GLfloat c[4] = {1, 1, 1, .5f};
	glTexEnvfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, c);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_INTERPOLATE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_TEXTURE);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_PREVIOUS_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE2_RGB_ARB, GL_CONSTANT_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND2_RGB_ARB, GL_SRC_ALPHA);
	glActiveTextureARB(GL_TEXTURE0_ARB);
}
static __attribute__((unused)) void d_xfade(void) { quad2((float)W / 1024, (float)H / 1024); }
static __attribute__((unused)) void d_two_pass(void)
{
	s_rect();
	glDisable(GL_BLEND);
	glColor4f(1, 1, 1, 1);
	quad(W, H);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 1, 1, .5f);
	quad(W * .9f, H * .9f);
}
static __attribute__((unused)) void s_sea(void)
{
	/* Water, as a colour plus two layers of ripples (ADD_SIGNED). */
	s_t256();
	glColor4f(.2f, .4f, .7f, 1);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PRIMARY_COLOR_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, t256);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PREVIOUS_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
	glActiveTextureARB(GL_TEXTURE0_ARB);
}
static void s_sea1(void)
{
	s_t256();
	glColor4f(.2f, .4f, .7f, 1);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PRIMARY_COLOR_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
}
static __attribute__((unused)) void s_sea_fog(void)
{
	s_sea();
	glEnable(GL_FOG);
	glFogi(GL_FOG_MODE, GL_LINEAR);
	glFogf(GL_FOG_START, -1);
	glFogf(GL_FOG_END, 1);
}
static __attribute__((unused)) void s_cube(void)
{
	glEnable(GL_TEXTURE_CUBE_MAP_ARB);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, cube);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}
static __attribute__((unused)) void d_cube(void)
{
	glBegin(GL_QUADS);
	glTexCoord3f(-.4f, -.3f, -1), glVertex2f(0, 0);
	glTexCoord3f(.4f, -.3f, -1), glVertex2f(1, 0);
	glTexCoord3f(.4f, .3f, -1), glVertex2f(1, 1);
	glTexCoord3f(-.4f, .3f, -1), glVertex2f(0, 1);
	glEnd();
}
static __attribute__((unused)) void d_grid(void)
{
	/* A gradient as coloured vertices, 16 x 12: no texture at all. */
	for (int j = 0; j < 12; j++) {
		glBegin(GL_QUAD_STRIP);
		for (int i = 0; i <= 16; i++)
			for (int k = 0; k < 2; k++) {
				float x = i / 16.0f, y = (j + k) / 12.0f;
				glColor3f(.05f + .1f * x, .06f + .1f * y, .1f + .2f * x * y);
				glVertex2f(x, y);
			}
		glEnd();
	}
}
static __attribute__((unused)) void d_copy512(void)
{
	glBindTexture(GL_TEXTURE_2D, small512);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 512, 384);
}
static void d_copy256(void)
{
	glBindTexture(GL_TEXTURE_2D, small256);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 256, 192);
}
static __attribute__((unused)) void s_up512(void)
{
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, small512);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}
static __attribute__((unused)) void d_up512(void) { quad(1, .75f); }
static __attribute__((unused)) void s_up256(void)
{
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, small256);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
}
static __attribute__((unused)) void d_up256_band(void)
{
	glBegin(GL_QUADS);
	glTexCoord2f(0, .375f), glVertex2f(0, .5f);
	glTexCoord2f(1, .375f), glVertex2f(1, .5f);
	glTexCoord2f(1, .75f), glVertex2f(1, 1);
	glTexCoord2f(0, .75f), glVertex2f(0, 1);
	glEnd();
}

/* 1000 sprites, 24 pixels square, from a buffer sent each time. */
#define NSPR 1000
static float spr[NSPR * 4 * 9];
static void make_sprites(void)
{
	for (int i = 0; i < NSPR; i++) {
		float x = frand(), y = frand(), h = 12.0f / W, v = 12.0f / H;
		float c[4][2] = {{-h, -v}, {h, -v}, {h, v}, {-h, v}}, uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
		for (int k = 0; k < 4; k++) {
			float *o = spr + (i * 4 + k) * 9;
			o[0] = x + c[k][0], o[1] = y + c[k][1], o[2] = 0, o[3] = uv[k][0], o[4] = uv[k][1];
			o[5] = .3f, o[6] = .8f, o[7] = .5f, o[8] = .4f;
		}
	}
}
static __attribute__((unused)) void s_sprites(void)
{
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, glowt);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
}
static __attribute__((unused)) void d_sprites(void)
{
	const char *base = NULL;
	if (S.vbo) {
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, sprites_vbo);
		glBufferDataARB(GL_ARRAY_BUFFER_ARB, sizeof spr, spr, GL_STREAM_DRAW_ARB);
	} else
		base = (const char *)spr;
	glVertexPointer(3, GL_FLOAT, 36, base);
	glTexCoordPointer(2, GL_FLOAT, 36, base + 12);
	glColorPointer(4, GL_FLOAT, 36, base + 20);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glDrawArrays(GL_QUADS, 0, NSPR * 4);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	if (S.vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

/* Sending vertices: 256 KB each time, drawn as one tiny triangle. */
static float upload[256 * 1024 / 4];
static __attribute__((unused)) void d_upload(void)
{
	if (!S.vbo)
		return;
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, stream_vbo);
	glBufferDataARB(GL_ARRAY_BUFFER_ARB, sizeof upload, upload, GL_STREAM_DRAW_ARB);
	glVertexPointer(3, GL_FLOAT, 36, NULL);
	glEnableClientState(GL_VERTEX_ARRAY);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glDisableClientState(GL_VERTEX_ARRAY);
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

/* Vertices with nothing to fill: 27,000 of them (Glass G4's old mesh), each a third
 * of a triangle smaller than a pixel. */
static __attribute__((unused)) void s_texgen(void)
{
	glEnable(GL_TEXTURE_CUBE_MAP_ARB);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, cube);
	glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP_ARB);
	glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP_ARB);
	glTexGeni(GL_R, GL_TEXTURE_GEN_MODE, GL_REFLECTION_MAP_ARB);
	glEnable(GL_TEXTURE_GEN_S);
	glEnable(GL_TEXTURE_GEN_T);
	glEnable(GL_TEXTURE_GEN_R);
}
static __attribute__((unused)) void d_vertices(void)
{
	const char *base = NULL;
	if (S.vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, static_vbo);
	else
		base = (const char *)upload;
	glVertexPointer(3, GL_FLOAT, 24, base);
	glNormalPointer(GL_FLOAT, 24, base + 12);
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_NORMAL_ARRAY);
	glDrawArrays(GL_TRIANGLES, 0, static_n);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	if (S.vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}


static void s_env_add(void)
{
	s_t256();
	glColor4f(.2f, .3f, .5f, 1);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
}
static void s_mod_fog(void)
{
	s_t256();
	glEnable(GL_FOG);
	glFogi(GL_FOG_MODE, GL_LINEAR);
	glFogf(GL_FOG_START, -1);
	glFogf(GL_FOG_END, 1);
}
static void s_two_mod(void)
{
	s_t256();
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, t256);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glActiveTextureARB(GL_TEXTURE0_ARB);
}
static void s_two_mod_blend(void)
{
	s_two_mod();
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 1, 1, .5f);
}
static void s_mod_over(void)
{
	s_t256();
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glColor4f(1, 1, 1, .5f);
}
static void s_alpha_add(void)
{
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, glowt);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glColor4f(.1f, .2f, .1f, .5f);
}
static void s_depth_quad(void)
{
	glEnable(GL_DEPTH_TEST);
	glDepthFunc(GL_ALWAYS);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
}
static void d_depth_quad(void)
{
	glBegin(GL_QUADS);
	glVertex3f(0, 0, .99f), glVertex3f(1, 0, .99f), glVertex3f(1, 1, .99f), glVertex3f(0, 1, .99f);
	glEnd();
}
static void d_scissored_depth_clear(void)
{
	glEnable(GL_SCISSOR_TEST);
	glScissor(0, 0, W / 2, H / 2);
	glClear(GL_DEPTH_BUFFER_BIT);
	glDisable(GL_SCISSOR_TEST);
}
static unsigned rgba256;
static void d_copy_rgba(void)
{
	glBindTexture(GL_TEXTURE_2D, rgba256);
	glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 256, 192);
}

/* Does copying the screen into a texture give back the right colours? */
static void check_one(const char *what, void (*copy)(void), unsigned tex)
{
	reset();
	glViewport(0, 0, 64, 64);
	static const float cols[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 1}};
	for (int q = 0; q < 4; q++) {
		float x = q & 1 ? .5f : 0, y = q & 2 ? .5f : 0;
		glColor3fv(cols[q]);
		glBegin(GL_QUADS);
		glVertex2f(x, y), glVertex2f(x + .5f, y), glVertex2f(x + .5f, y + .5f), glVertex2f(x, y + .5f);
		glEnd();
	}
	int ox = 0;
	if (copy) {
		glReadBuffer(GL_BACK);
		copy();
		glViewport(128, 0, 64, 64);
		glEnable(GL_TEXTURE_2D);
		glBindTexture(GL_TEXTURE_2D, tex);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
		glBegin(GL_QUADS);
		glTexCoord2f(0, 0), glVertex2f(0, 0);
		glTexCoord2f(.25f, 0), glVertex2f(1, 0);
		glTexCoord2f(.25f, .25f), glVertex2f(1, 1);
		glTexCoord2f(0, .25f), glVertex2f(0, 1);
		glEnd();
		ox = 128;
	}
	glFinish();
	unsigned char px[4][3];
	static const int at[4][2] = {{16, 16}, {48, 16}, {16, 48}, {48, 48}};
	bool ok = true;
	for (int q = 0; q < 4; q++) {
		glReadPixels(ox + at[q][0], at[q][1], 1, 1, GL_RGB, GL_UNSIGNED_BYTE, px[q]);
		for (int c = 0; c < 3; c++)
			if (abs(px[q][c] - (int)(cols[q][c] * 255)) > 8)
				ok = false;
	}
	say("%s: %s (red %d,%d,%d green %d,%d,%d blue %d,%d,%d white %d,%d,%d)", what, ok ? "right" : "WRONG",
	    px[0][0], px[0][1], px[0][2], px[1][0], px[1][1], px[1][2], px[2][0], px[2][1], px[2][2], px[3][0],
	    px[3][1], px[3][2]);
}

static void check_copy(void)
{
	check_one("reading the screen back", NULL, 0);
	check_one("copying the screen into an RGB texture", d_copy256, small256);
	check_one("copying the screen into an RGBA texture", d_copy_rgba, rgba256);
}

static unsigned make2d(int w, int h, int seed, bool mip)
{
	unsigned char *p = malloc((size_t)w * h * 4);
	for (int i = 0; i < w * h; i++) {
		int x = i % w, y = i / w;
		p[i * 4] = (unsigned char)(x * 7 + seed);
		p[i * 4 + 1] = (unsigned char)(y * 5 + seed * 3);
		p[i * 4 + 2] = (unsigned char)((x ^ y) + seed);
		p[i * 4 + 3] = 255;
	}
	unsigned t = tex_make(w, h, GL_RGBA, p, (mip ? TEX_MIPMAP : 0) | TEX_REPEAT);
	free(p);
	return t;
}

static bool start(void)
{
	t256 = make2d(256, 256, 1, true);
	t1024a = make2d(1024, 1024, 2, false);
	t1024b = make2d(1024, 1024, 3, false);
	glowt = tex_glow(32, 1);
	unsigned char *p = calloc(1, 512 * 512 * 4);
	small512 = tex_make(512, 512, GL_RGB, p, 0);
	small256 = tex_make(256, 256, GL_RGB, p, 0);
	rgba256 = tex_make(256, 256, GL_RGBA, p, 0);
	free(p);
	if (S.rect) {
		unsigned char *r = malloc(1280 * 960 * 4);
		for (int i = 0; i < 1280 * 960 * 4; i++)
			r[i] = (unsigned char)(i * 13);
		glGenTextures(1, &rect);
		glBindTexture(GL_TEXTURE_RECTANGLE_ARB, rect);
		glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_RECTANGLE_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexImage2D(GL_TEXTURE_RECTANGLE_ARB, 0, GL_RGB8, 1280, 960, 0, GL_BGRA, GL_UNSIGNED_INT_8_8_8_8_REV, r);
		free(r);
	}
	glGenTextures(1, &cube);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, cube);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	unsigned char *c = malloc(128 * 128 * 3);
	for (int f = 0; f < 6; f++) {
		for (int i = 0; i < 128 * 128 * 3; i++)
			c[i] = (unsigned char)(i * (f + 3));
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB + f, 0, GL_RGB, 128, 128, 0, GL_RGB, GL_UNSIGNED_BYTE, c);
	}
	free(c);
	make_sprites();
	/* 27,000 vertices of sub-pixel triangles near the middle, with normals. */
	static_n = 27000;
	float *v = malloc(sizeof(float) * 6 * static_n);
	for (int i = 0; i < static_n; i++) {
		float *o = v + i * 6;
		o[0] = .5f + (i % 3) * .0002f, o[1] = .5f + (i % 3 == 1) * .0002f, o[2] = 0;
		o[3] = sinf(i * .1f), o[4] = cosf(i * .13f), o[5] = .5f;
	}
	if (S.vbo) {
		glGenBuffersARB(1, &static_vbo);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, static_vbo);
		glBufferDataARB(GL_ARRAY_BUFFER_ARB, sizeof(float) * 6 * static_n, v, GL_STATIC_DRAW_ARB);
		glGenBuffersARB(1, &sprites_vbo);
		glGenBuffersARB(1, &stream_vbo);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
	}
	free(v);
	return true;
}

static void resize(int w, int h)
{
	W = w;
	H = h;
	scale_to_full = 1024.0 * 768 / ((double)w * h);
}

/* ---- flipbench: how long frames take to show, in a window and full screen ---- */

static struct {
	const char *name;
	double from, to;        /* seconds after the start it's measured over */
} phases[] = {
	{"in a window (composited), interval 2", .5, 2.5},
	{"full screen, interval 2", 3.7, 5.7},
	{"full screen, interval 1", 5.9, 7.4},
	{"full screen, interval 0", 7.6, 9.1},
	{"full screen, shown by copying, every 2nd refresh", 9.3, 11.3},
};
#define NPHASES ((int)(sizeof phases / sizeof *phases))
static double started, last_frame, sum[NPHASES], most[NPHASES], finish_sum[NPHASES];
static int count[NPHASES], phase_now = -1;

static void flip_draw(void)
{
	double t = now();
	if (!started)
		started = t;
	double since = t - started;
	/* Moves along: full screen at 2.5 s, then the other ways of showing frames. */
	static int step;
	if (step == 0 && since > 2.5)
		saver_fullscreen(true), step++;
	if (step == 1 && since > 5.8)
		saver_swap_interval(1), step++;
	if (step == 2 && since > 7.5)
		saver_swap_interval(0), step++;
	if (step == 3 && since > 9.2)
		S.copy_present = 2, step++;
	int p = -1;
	for (int i = 0; i < NPHASES; i++)
		if (since >= phases[i].from && since < phases[i].to)
			p = i;
	if (p >= 0 && p == phase_now && last_frame) {
		double d = t - last_frame;
		sum[p] += d;
		count[p]++;
		if (d > most[p])
			most[p] = d;
	}
	phase_now = p;
	last_frame = t;
	reset();
	glClearColor(.1f, .1f, .2f, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	glColor3f(1, .6f, .2f);
	float x = (float)fmod(since * .3, 1);
	glBegin(GL_QUADS);
	glVertex2f(x, .3f), glVertex2f(x + .1f, .3f), glVertex2f(x + .1f, .7f), glVertex2f(x, .7f);
	glEnd();
	double f0 = now();
	glFinish();
	if (p >= 0)
		finish_sum[p] += now() - f0;
	if (since > 11.5) {
		for (int i = 0; i < NPHASES; i++)
			if (count[i])
				say("%-48s %5.1f fps: %6.1f ms a frame (most %6.1f), %6.1f of it in glFinish", phases[i].name,
				    count[i] / sum[i], sum[i] / count[i] * 1e3, most[i] * 1e3, finish_sum[i] / count[i] * 1e3);
			else
				say("%-48s no frames", phases[i].name);
		exit(0);
	}
}

static void draw(double t, double dt)
{
	(void)t;
	(void)dt;
	if (flip_mode) {
		flip_draw();
		return;
	}
	reset();
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	if (++frame < 45)
		return;
	say("%dx%d on %s; times are for one pass over the whole screen unless it says", W, H, S.renderer);
	check_copy();
	time_it("plain colour", NULL, d_quad, 8, "");
	time_it("texture, MODULATE", s_t256, d_magnified, 8, "");
	time_it("texture, ADD (classic mode)", s_env_add, d_magnified, 8, "");
	time_it("texture, ADD_SIGNED (combine)", s_sea1, d_magnified, 8, "");
	time_it("texture, MODULATE, fog", s_mod_fog, d_magnified, 8, "");
	time_it("two textures, MODULATE both", s_two_mod, d_magnified, 8, "");
	time_it("two textures, MODULATE both, blended over", s_two_mod_blend, d_magnified, 8, "");
	time_it("texture, MODULATE, blended over", s_mod_over, d_magnified, 8, "");
	time_it("alpha texture 32 (a glow), added", s_alpha_add, d_magnified, 8, "");
	time_it("depth only: a quad, colour writes off", s_depth_quad, d_depth_quad, 8, "");
	time_it("clear the depth of a quarter (scissored)", NULL, d_scissored_depth_clear, 8, " each");
	time_it("clear the depth buffer", NULL, d_clear_depth, 8, "");
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	exit(0);
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "saverbench",
		.title = "Saver bench",
		.depth = true,
		.start = start,
		.resize = resize,
		.draw = draw,
	};
	/* A window short of a 1024x768 screen, so the compositor shows it (no page flips). */
	const char *me = strrchr(argv[0], '/');
	flip_mode = strstr(me ? me + 1 : argv[0], "flip") != NULL;
	char *args[argc + 3];
	for (int i = 0; i < argc; i++)
		args[i] = argv[i];
	args[argc] = "--size";
	args[argc + 1] = "1000x700";
	args[argc + 2] = NULL;
	return saver_main(&info, argc + 2, args);
}
