/* SPDX-License-Identifier: GPL-2.0-or-later */
/* saver.h: what G4 Linux's own screen savers share (saver.c does the work).
 *
 * Each saver is a program of its own (aurora.c, southern-cross.c, glass-g4.c,
 * photos.c) run by the lock screen as apps/lock/SAVERS.md says. It fills
 * in a SaverInfo and hands it to saver_main(), which does the rest: the window it's
 * given (or one of its own, to try it), OpenGL on it, thirty frames a second at
 * most in step with the screen, the costs with --debug, and a gentler version drawn
 * with cairo where there's no OpenGL worth the name.
 *
 * Written for OpenGL 1.3 with no shaders, as the GeForce FX Go5200 (NV34) and the
 * Radeon 9200 (r200) both have it: textures on two units, the texture combiners,
 * cube maps, additive blending, and vertex arrays (in a buffer on the chip where
 * there's ARB_vertex_buffer_object). Every vertex is floats only: on the big-endian
 * G4 that's the layout the GeForce reads straight from memory. Every texture goes in
 * as bytes (GL_UNSIGNED_BYTE), whose order is the same on any processor. */
#pragma once

#define GL_GLEXT_PROTOTYPES 1
#include <GL/gl.h>
#include <GL/glext.h>
#include <cairo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef GL_TEXTURE_RECTANGLE_ARB
#define GL_TEXTURE_RECTANGLE_ARB 0x84F5
#endif

#define FPS 30                  /* never more than this */

typedef struct {
	const char *name;       /* the program's name: "aurora" */
	const char *title;      /* what people call it: "Aurora" */
	bool depth;             /* wants a depth buffer */

	/* With OpenGL. start() is called once the context is current, with S filled in;
	 * false means it can't run on this chip (the gentle version then). resize() is
	 * called after start() and whenever the window's size changes; draw() for each
	 * frame, t seconds since the start and dt since the last frame (both already
	 * scaled by the speed setting). */
	bool (*start)(void);
	void (*resize)(int w, int h);
	void (*draw)(double t, double dt);

	/* Without (no driver, a software one, or --soft): either a picture painted once,
	 * a little larger than the screen, that drifts slowly as the drift saver does
	 * (soft_paint, given its size), or frames of its own (soft_frame, drawn into a
	 * picture that's then put on the screen; it says whether anything changed). */
	void (*soft_paint)(cairo_t *cr, int w, int h);
	bool (*soft_frame)(cairo_t *cr, int w, int h, double t);
	double soft_fps;        /* how often soft_frame is called */
} SaverInfo;

/* What saver.c found out, for the savers to read. */
struct saver_state {
	int w, h;               /* the drawing's size in pixels */
	int detail;             /* fixed at the start, for how much to make: 0 modest, 1 normal, 2 more */
	double speed;           /* G4_SAVER_SPEED, 0.25 to 4 */
	bool debug, profile;
	bool frames_mode;       /* --frames: a fixed step each frame (for tests) */
	bool vbo;               /* ARB_vertex_buffer_object */
	bool rect;              /* rectangle textures (ARB or NV_texture_rectangle) */
	bool cube;              /* cube maps (ARB_texture_cube_map, or OpenGL 1.3) */
	bool combine;           /* ARB_texture_env_combine (ADD_SIGNED and friends) */
	int units;              /* texture units */
	int max_tex;            /* the biggest texture's side */
	int max_rect;           /* the biggest rectangle texture's side */
	const char *renderer;   /* GL_RENDERER */
	int level;              /* how much to draw each frame, 0 to 3 (3: all of it). It starts at
				 * what this chip holds at thirty frames a second, steps down if it
				 * doesn't keep up, and up again when frames take well under the time */
	int copy_present;       /* show frames by copying (never page flips), every n refreshes */
	uint32_t seed;
};
extern struct saver_state S;

int saver_main(const SaverInfo *info, int argc, char **argv);

/* For tests (saverbench): make --test's own window full screen, or not; and the
 * swap interval (0: as fast as it goes). */
void saver_fullscreen(bool on);
void saver_swap_interval(int n);

/* A message on standard error (the session's log), with the saver's name first. */
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* A setting from the lock file (NAME.SETTING=value arrives as G4_SAVER_SETTING), or
 * def; numbers are kept between lo and hi. */
double setting_num(const char *key, double def, double lo, double hi);
const char *setting_str(const char *key);           /* NULL if not set */

double now(void);                                   /* seconds, monotonic */

/* For --debug: a saver calls this in draw() once its own work for the frame (moving
 * things, making vertices) is done and only OpenGL's is left, so the costs can say
 * how much was which. */
void cost_mark(void);

/* For --profile: what the chip took for what's been drawn since the last call (it
 * waits for the chip, so it's for finding costs, never for normal use). */
void cost_part(const char *name);

/* ---- Numbers ---- */

/* 1/sqrt(x), quickly (a G4 has no square root instruction): near enough for lighting. */
static inline float inv_sqrt(float x)
{
	union { float f; uint32_t i; } u = {x};
	u.i = 0x5f375a86u - (u.i >> 1);
	return u.f * (1.5f - .5f * x * u.f * u.f);
}

static inline float clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline float mixf(float a, float b, float t) { return a + (b - a) * t; }
static inline float smooth(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }

uint32_t rnd(void);                     /* xorshift, from S.seed */
float frand(void);                      /* 0 to 1 */
float srand1(void);                     /* -1 to 1 */

/* Smooth noise, -1 to 1. noise2() repeats every `period` (0: never). */
float noise1(float x);
float noise2(float x, float y, int period);
float noise3(float x, float y, float z);
float fbm2(float x, float y, int octaves, int period);  /* noise2 in octaves, about -1 to 1 */

/* ---- Vertices ---- */

/* One vertex: where, the texture's place, and the colour. Floats only (see above). */
typedef struct {
	float x, y, z;
	float u, v;
	float r, g, b, a;
} Vert;

/* Vertices made on the processor each frame, sent to the chip once and drawn in
 * parts (or made once and kept: batch_send_static). */
typedef struct {
	Vert *v;
	int n, cap;
	unsigned vbo;
	bool keep;
} Batch;

void batch_init(Batch *b, int cap);
static inline Vert *batch_add(Batch *b, int n)
{
	if (b->n + n > b->cap)
		return 0;
	Vert *p = b->v + b->n;
	b->n += n;
	return p;
}
void batch_send(Batch *b);              /* this frame's vertices, to the chip */
void batch_send_static(Batch *b);       /* once: kept on the chip, the copy here freed */
/* Point the vertex arrays at it: texture coordinates on the first `units` units. */
void batch_bind(const Batch *b, int units);
void batch_unbind(int units);
static inline void batch_clear(Batch *b) { b->n = 0; }

/* A sprite (four corners, for GL_QUADS) at p, facing along the axes rx and ux
 * (unit vectors: right and up), half its size wide, in one colour. */
static inline void sprite(Vert *q, float x, float y, float z, const float rx[3], const float ux[3],
			  float half, float r, float g, float b, float a)
{
	float ax = (rx[0] + ux[0]) * half, ay = (rx[1] + ux[1]) * half, az = (rx[2] + ux[2]) * half;
	float bx = (rx[0] - ux[0]) * half, by = (rx[1] - ux[1]) * half, bz = (rx[2] - ux[2]) * half;
	q[0] = (Vert){x - ax, y - ay, z - az, 0, 0, r, g, b, a};
	q[1] = (Vert){x + bx, y + by, z + bz, 1, 0, r, g, b, a};
	q[2] = (Vert){x + ax, y + ay, z + az, 1, 1, r, g, b, a};
	q[3] = (Vert){x - bx, y - by, z - bz, 0, 1, r, g, b, a};
}
extern const float AXIS_X[3], AXIS_Y[3];  /* (1,0,0) and (0,1,0): a sprite facing the eye */

/* ---- Textures ---- */

enum { TEX_REPEAT = 1, TEX_MIPMAP = 2, TEX_NEAREST = 4 };
/* A texture from bytes: format GL_ALPHA, GL_LUMINANCE, GL_LUMINANCE_ALPHA, GL_RGB or
 * GL_RGBA, rows bottom first, w and h powers of two. */
unsigned tex_make(int w, int h, GLenum format, const unsigned char *px, int flags);
/* A round soft glow, size x size, as alpha: bright in the middle, fading out.
 * sharp: 1 a soft Gaussian; higher, a brighter core. */
unsigned tex_glow(int size, float sharp);

/* ---- The view ---- */

void perspective(double fovy_deg, double aspect, double znear, double zfar);

/* Colours: a palette of n stops (r, g, b each), looked up at 0 to 1 (round). */
void palette(const float (*stops)[3], int n, float t, float out[3]);
