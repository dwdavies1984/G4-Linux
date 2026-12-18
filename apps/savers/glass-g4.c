/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Glass G4: the rainbow G4 as a thick slab of glass, turning slowly above a dark,
 * glossy floor. Studio lights slide across its faces as it turns; through it the
 * light behind is bent and tinted by the six stripes (green, yellow, orange, red,
 * purple, blue); its edges glow where light runs along the glass.
 *
 * The letters are G4 Linux's own (branding/art/g4shape.py): measured here as a
 * distance from their outline, cut into faces and sides once at the start (a few
 * thousand vertices), and kept on the graphics chip. Glass the 2003 way, without
 * shaders: two cube maps (the world round it, made here), looked up by the chip with
 * each face's bent normal (refraction) and its mirror direction (reflection), in four
 * passes, blended. The world behind is drawn first, opaque (coloured vertices), so the
 * screen is never cleared; and there's no depth buffer, the glass's sides drawn before
 * its faces instead.
 *
 *   glass-g4 --window 0xID   (the lock screen)       glass-g4 --test   (to try it)
 *
 * Its setting, in ~/.config/g4linux/lock:
 *   glass-g4.speed=1       how fast it turns: 0.25 to 4 */
#include "saver.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CELL .5f                /* the mesh's grain, in letter units (24 is its height) */
#define DEPTH 5.0f              /* how thick the glass is */
#define FLOOR -15.5f            /* where the floor is, below its middle */

/* The six stripes, top to bottom (g4shape.py's). */
static const unsigned char STRIPES[6][3] = {
	{97, 187, 70}, {253, 184, 39}, {245, 130, 31}, {224, 58, 62}, {150, 61, 151}, {0, 157, 220},
};

typedef struct {
	float x, y, z, nx, ny, nz, u, v;
} GVert;

static GVert *mesh;
static int mesh_n, caps_n;              /* the faces first, then the sides */
static unsigned vbo, fade_vbo, stripe_tex, world_cube, bent_cube, glow_tex;
static Batch backdrop;                  /* the world behind, as coloured vertices */
#define BACK_X 24
#define BACK_Y 18
static float *fade;                     /* the floor reflection's colour at each vertex */
static float aspect = 4.0f / 3, fovy = 30;

/* ---- The letters, as distances (g4shape.py's shapes; x right, y down, units) ---- */

static float box(float x, float y, float x0, float y0, float x1, float y1)
{
	float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2, hy = (y1 - y0) / 2;
	float dx = fabsf(x - cx) - hx, dy = fabsf(y - cy) - hy;
	float ox = fmaxf(dx, 0), oy = fmaxf(dy, 0);
	return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(dx, dy), 0);
}

static float round_box(float x, float y, float x0, float y0, float x1, float y1, float r)
{
	return box(x, y, x0 + r, y0 + r, x1 - r, y1 - r) - r;
}

static float letter_g(float x, float y)
{
	const float W = 19, H = 24, T = 4;
	float ring = fmaxf(round_box(x, y, 0, 0, W, H, 8.5f), -round_box(x, y, T, T, W - T, H - T, 4.5f));
	float mouth = box(x, y, W / 2, T + 2, W + 5, H / 2 + .5f);     /* the gap on the right */
	float bar = box(x, y, W / 2 + .5f, H / 2 + .5f, W, H / 2 + T);  /* the crossbar */
	return fminf(fmaxf(ring, -mouth), bar);
}

static float letter_4(float x, float y)
{
	const float W = 18, H = 24, T = 4;
	float stem = box(x, y, W - T - 2, 0, W - 2, H);
	float bar = box(x, y, 0, H - 9.5f, W - .5f, H - 9.5f + T);
	/* The diagonal from the top of the upright down to the bar's left end. */
	float ax = W - T - .5f, ay = .5f, bx = 1, by = H - 9.5f + T / 2;
	float vx = bx - ax, vy = by - ay;
	float t = clampf(((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy), 0, 1);
	float dx = x - (ax + t * vx), dy = y - (ay + t * vy);
	float diag = sqrtf(dx * dx + dy * dy) - T * .47f;
	diag = fmaxf(diag, fmaxf(y - (H - 9.5f + T), x - (W - 2)));
	/* (g4shape.py draws only inside the letter's box: its round ends are cut off.) */
	diag = fmaxf(diag, fmaxf(-y, -x));
	return fminf(fminf(stem, bar), diag);
}

/* The G4, centred, y up: negative inside. */
static float g4(float X, float Y)
{
	float x = X + 20.75f, y = 12 - Y;
	return fminf(letter_g(x, y), letter_4(x - 24, y));
}

/* ---- Cutting it into triangles ----
 *
 * The outline is found on a grid from the letters' distances (marching squares), its
 * pieces joined into loops and made simpler where they run straight; the faces are cut
 * from the loops ear by ear, and the sides stood along them. A few thousand vertices:
 * cut square by square, the faces alone were twenty-three thousand, and every vertex
 * is worked on four times a frame. */

typedef struct {
	float x, y;
} P2;

typedef struct {
	P2 *p;
	int n, cap;
} Loop;

static int mesh_cap;

static GVert *more(int n)
{
	if (mesh_n + n > mesh_cap) {
		int cap = (mesh_n + n) * 2;
		GVert *m = realloc(mesh, sizeof *m * cap);
		if (!m)
			return NULL;
		mesh = m;
		mesh_cap = cap;
	}
	GVert *p = mesh + mesh_n;
	mesh_n += n;
	return p;
}

static void loop_add(Loop *l, P2 p)
{
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 64;
		l->p = realloc(l->p, sizeof *l->p * l->cap);
	}
	l->p[l->n++] = p;
}

static float stripe_v(float Y) { return (12 - Y) / 24; }

static float cross2(P2 o, P2 a, P2 b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }

static float area(const Loop *l)
{
	float s = 0;
	for (int i = 0; i < l->n; i++) {
		P2 a = l->p[i], b = l->p[(i + 1) % l->n];
		s += a.x * b.y - b.x * a.y;
	}
	return s / 2;
}

/* Fewer points where the outline runs (nearly) straight. */
static void simplify(Loop *l, float eps)
{
	for (bool changed = true; changed && l->n > 3;) {
		changed = false;
		for (int i = 0; i < l->n && l->n > 3; i++) {
			P2 a = l->p[(i + l->n - 1) % l->n], c = l->p[(i + 1) % l->n], b = l->p[i];
			float dx = c.x - a.x, dy = c.y - a.y, len = sqrtf(dx * dx + dy * dy);
			if (len > 1e-6f && fabsf(cross2(a, c, b)) / len < eps) {
				memmove(l->p + i, l->p + i + 1, sizeof *l->p * (l->n - i - 1));
				l->n--;
				changed = true;
			}
		}
	}
}

static bool inside_loop(const Loop *l, P2 q)
{
	bool in = false;
	for (int i = 0, j = l->n - 1; i < l->n; j = i++) {
		P2 a = l->p[i], b = l->p[j];
		if ((a.y > q.y) != (b.y > q.y) && q.x < (b.x - a.x) * (q.y - a.y) / (b.y - a.y) + a.x)
			in = !in;
	}
	return in;
}

static bool segments_cross(P2 a, P2 b, P2 c, P2 d)
{
	float d1 = cross2(c, d, a), d2 = cross2(c, d, b), d3 = cross2(a, b, c), d4 = cross2(a, b, d);
	return ((d1 > 0) != (d2 > 0)) && ((d3 > 0) != (d4 > 0)) && d1 && d2 && d3 && d4;
}

/* A hole joined into the outline round it, by a cut from its rightmost point to a
 * point of the outline it can see: one loop, which ears can be cut from. */
static void join_hole(Loop *outer, const Loop *hole, Loop **all, int nall)
{
	int m = 0;
	for (int i = 1; i < hole->n; i++)
		if (hole->p[i].x > hole->p[m].x)
			m = i;
	P2 M = hole->p[m];
	int best = -1;
	float best_d = 1e30f;
	for (int i = 0; i < outer->n; i++) {
		P2 P = outer->p[i];
		float d = (P.x - M.x) * (P.x - M.x) + (P.y - M.y) * (P.y - M.y);
		if (d >= best_d)
			continue;
		bool seen = true;
		for (int k = 0; k < nall && seen; k++)
			for (int e = 0; e < all[k]->n && seen; e++)
				if (segments_cross(M, P, all[k]->p[e], all[k]->p[(e + 1) % all[k]->n]))
					seen = false;
		if (seen)
			best = i, best_d = d;
	}
	if (best < 0)
		return;
	Loop joined = {0};
	for (int i = 0; i <= best; i++)
		loop_add(&joined, outer->p[i]);
	for (int i = 0; i <= hole->n; i++)
		loop_add(&joined, hole->p[(m + i) % hole->n]);
	for (int i = best; i < outer->n; i++)
		loop_add(&joined, outer->p[i]);
	free(outer->p);
	*outer = joined;
}

static void cap_triangle(P2 a, P2 b, P2 c)
{
	GVert *v = more(6);
	if (!v)
		return;
	P2 front[3] = {a, b, c}, back[3] = {a, c, b};
	for (int i = 0; i < 3; i++) {
		v[i] = (GVert){front[i].x, front[i].y, DEPTH / 2, 0, 0, 1, .5f, stripe_v(front[i].y)};
		v[3 + i] = (GVert){back[i].x, back[i].y, -DEPTH / 2, 0, 0, -1, .5f, stripe_v(back[i].y)};
	}
}

static bool in_triangle(P2 q, P2 a, P2 b, P2 c)
{
	return cross2(a, b, q) > 0 && cross2(b, c, q) > 0 && cross2(c, a, q) > 0;
}

/* The faces of one loop (anticlockwise, its holes joined in), an ear at a time. */
static void cut_ears(const Loop *l)
{
	int n = l->n, *next = malloc(sizeof(int) * n), *prev = malloc(sizeof(int) * n);
	if (!next || !prev) {
		free(next);
		free(prev);
		return;
	}
	for (int i = 0; i < n; i++)
		next[i] = (i + 1) % n, prev[i] = (i + n - 1) % n;
	int left = n, i = 0, tries = 0;
	while (left > 3) {
		int p = prev[i], q = next[i];
		P2 a = l->p[p], b = l->p[i], c = l->p[q];
		bool ear = cross2(a, b, c) > 0;
		for (int k = next[q]; ear && k != p; k = next[k]) {
			P2 x = l->p[k];
			/* (The cut's two ends appear twice: never in the way of themselves.) */
			if ((x.x == a.x && x.y == a.y) || (x.x == b.x && x.y == b.y) || (x.x == c.x && x.y == c.y))
				continue;
			if (in_triangle(x, a, b, c))
				ear = false;
		}
		if (ear || tries > left) {
			if (cross2(a, b, c) > 0)
				cap_triangle(a, b, c);
			next[p] = q;
			prev[q] = p;
			left--;
			tries = 0;
			i = q;
		} else {
			i = next[i];
			tries++;
		}
	}
	if (left == 3)
		cap_triangle(l->p[prev[i]], l->p[i], l->p[next[i]]);
	free(next);
	free(prev);
}

/* The sides along a loop: each edge a strip of glass, its normals leaning towards the
 * faces at front and back as a rounded edge's would; smooth round curves, sharp at
 * corners. */
static void sides(const Loop *l)
{
	int n = l->n;
	for (int i = 0; i < n; i++) {
		P2 p = l->p[i], q = l->p[(i + 1) % n];
		P2 before = l->p[(i + n - 1) % n], after = l->p[(i + 2) % n];
		/* Outward: to the right of the way round (inside is on the left). */
		float ex = q.x - p.x, ey = q.y - p.y, el = sqrtf(ex * ex + ey * ey);
		if (el < 1e-6f)
			continue;
		float nx = ey / el, ny = -ex / el;
		float ends[2][2];
		for (int k = 0; k < 2; k++) {
			P2 a = k ? q : before, b = k ? after : p;       /* the edge before, or after */
			float fx = b.x - a.x, fy = b.y - a.y, fl = sqrtf(fx * fx + fy * fy);
			float mx = fl > 1e-6f ? fy / fl : nx, my = fl > 1e-6f ? -fx / fl : ny;
			if (mx * nx + my * ny > .77f) {         /* under 40 degrees: one curve */
				float sx = mx + nx, sy = my + ny, sl = sqrtf(sx * sx + sy * sy);
				ends[k][0] = sx / sl, ends[k][1] = sy / sl;
			} else
				ends[k][0] = nx, ends[k][1] = ny;
		}
		GVert *v = more(8);
		if (!v)
			return;
		const float zs[3] = {DEPTH / 2, 0, -DEPTH / 2}, lean[3] = {.8f, 0, -.8f};
		GVert row[3][2];
		for (int r = 0; r < 3; r++)
			for (int k = 0; k < 2; k++) {
				P2 pt = k ? q : p;
				float ax = ends[k][0], ay = ends[k][1], az = lean[r], al = sqrtf(ax * ax + ay * ay + az * az);
				row[r][k] = (GVert){pt.x, pt.y, zs[r], ax / al, ay / al, az / al, .5f, stripe_v(pt.y)};
			}
		/* Two quads, front half and back half, wound to face outwards. */
		v[0] = row[0][1], v[1] = row[0][0], v[2] = row[1][0], v[3] = row[1][1];
		v[4] = row[1][1], v[5] = row[1][0], v[6] = row[2][0], v[7] = row[2][1];
	}
}

static void make_mesh(void)
{
	const float x0 = -22.5f, y0 = -13.5f;
	const int nx = (int)(45 / CELL) + 1, ny = (int)(27 / CELL) + 1;
	float *d = malloc(sizeof *d * nx * ny);
	int *from_edge = malloc(sizeof(int) * 2 * nx * ny);
	int nseg = 0, segcap = 4096, *seg_to = malloc(sizeof(int) * segcap);
	P2 *seg_p = malloc(sizeof(P2) * segcap);
	if (!d || !from_edge || !seg_to || !seg_p)
		goto out;
	for (int j = 0; j < ny; j++)
		for (int i = 0; i < nx; i++)
			d[j * nx + i] = g4(x0 + i * CELL, y0 + j * CELL);
	for (int k = 0; k < 2 * nx * ny; k++)
		from_edge[k] = -1;
	/* Each square's piece of outline: from where it leaves the inside to where it comes
	 * back in, inside on its left. A crossing is named by its edge of the grid, and
	 * worked out from the same end of it whichever square asks, so pieces meet. */
	for (int j = 0; j < ny - 1; j++)
		for (int i = 0; i < nx - 1; i++) {
			int ci[4] = {i, i + 1, i + 1, i}, cj[4] = {j, j, j + 1, j + 1};
			int edge[4] = {2 * (j * nx + i), 2 * (j * nx + i + 1) + 1, 2 * ((j + 1) * nx + i), 2 * (j * nx + i) + 1};
			float val[4];
			bool in[4];
			int inside = 0;
			for (int k = 0; k < 4; k++) {
				val[k] = d[cj[k] * nx + ci[k]];
				in[k] = val[k] < 0;
				inside += in[k];
			}
			if (!inside || inside == 4)
				continue;
			P2 at[4];
			for (int k = 0; k < 4; k++) {
				int m = (k + 1) & 3;
				if (in[k] == in[m])
					continue;
				int a = k, b = m;
				if (cj[b] < cj[a] || (cj[b] == cj[a] && ci[b] < ci[a]))
					a = m, b = k;
				float t = val[a] / (val[a] - val[b]);
				at[k].x = x0 + (ci[a] + (ci[b] - ci[a]) * t) * CELL;
				at[k].y = y0 + (cj[a] + (cj[b] - cj[a]) * t) * CELL;
			}
			/* (Two opposite corners inside: joined if the middle is inside too.) */
			bool saddle = inside == 2 && in[0] == in[2];
			bool joined = (val[0] + val[1] + val[2] + val[3]) < 0;
			for (int k = 0; k < 4; k++) {
				if (!(in[k] && !in[(k + 1) & 3]))
					continue;
				int m;
				if (saddle)
					m = joined ? (k + 1) & 3 : (k + 3) & 3;
				else
					for (m = (k + 1) & 3; in[m] == in[(m + 1) & 3]; m = (m + 1) & 3)
						;
				if (nseg == segcap) {
					segcap *= 2;
					seg_to = realloc(seg_to, sizeof(int) * segcap);
					seg_p = realloc(seg_p, sizeof(P2) * segcap);
					if (!seg_to || !seg_p)
						goto out;
				}
				from_edge[edge[k]] = nseg;
				seg_to[nseg] = edge[m];
				seg_p[nseg] = at[k];
				nseg++;
			}
		}
	/* Pieces into loops. */
	bool *used = calloc(nseg, 1);
	Loop loops[16] = {{0}};
	int nloops = 0;
	for (int s0 = 0; used && s0 < nseg && nloops < 16; s0++) {
		if (used[s0])
			continue;
		Loop *l = &loops[nloops++];
		for (int s = s0; s >= 0 && !used[s]; s = from_edge[seg_to[s]]) {
			used[s] = true;
			loop_add(l, seg_p[s]);
		}
	}
	free(used);
	for (int i = 0; i < nloops; i++)
		simplify(&loops[i], .008f);
	/* The sides; then the faces: outlines (anticlockwise) with their holes joined in. */
	Loop *all[16];
	for (int i = 0; i < nloops; i++)
		all[i] = &loops[i];
	Loop faces[16] = {{0}};
	int nfaces = 0;
	for (int i = 0; i < nloops; i++)
		if (area(&loops[i]) > 0) {
			Loop *f = &faces[nfaces++];
			for (int k = 0; k < loops[i].n; k++)
				loop_add(f, loops[i].p[k]);
			for (int h = 0; h < nloops; h++)
				if (area(&loops[h]) < 0 && inside_loop(&loops[i], loops[h].p[0]))
					join_hole(f, &loops[h], all, nloops);
		}
	for (int i = 0; i < nfaces; i++) {
		cut_ears(&faces[i]);
		free(faces[i].p);
	}
	caps_n = mesh_n;
	for (int i = 0; i < nloops; i++) {
		sides(&loops[i]);
		free(loops[i].p);
	}
out:
	free(d);
	free(from_edge);
	free(seg_to);
	free(seg_p);
}

/* ---- The world round it, as cube maps ---- */

static float soft_rect(float a, float b, float a0, float a1, float b0, float b1, float soft)
{
	return smooth((a - a0) / soft) * smooth((a1 - a) / soft) * smooth((b - b0) / soft) * smooth((b1 - b) / soft);
}

/* The colour of the world looking along d: a dark studio, a glow behind the glass, a
 * band of coloured light low behind it, and soft boxes of light behind the eye and
 * overhead, for it to reflect. */
static void world(const float d[3], float out[3])
{
	float y = d[1];
	float up = fmaxf(y, 0);
	out[0] = .018f + .03f * up;
	out[1] = .022f + .036f * up;
	out[2] = .04f + .07f * up;
	if (y < 0)
		for (int k = 0; k < 3; k++)
			out[k] *= fmaxf(.3f, 1 + y * 2.5f);
	if (d[2] < 0) {
		/* Behind the glass, as seen through it: a soft light. */
		float x = d[0] / -d[2], yy = d[1] / -d[2];
		float glow = expf(-(x * x * 9 + (yy - .05f) * (yy - .05f) * 16));
		out[0] += .09f * glow;
		out[1] += .12f * glow;
		out[2] += .22f * glow;
	}
	/* Soft boxes behind the eye: a big one up and to the left, a tall strip to the
	 * right, and a narrow one just off centre whose reflection sweeps across the
	 * faces as the glass turns; and a long one overhead. */
	if (d[2] > 0) {
		float x = d[0] / d[2], yy = d[1] / d[2];
		float a = soft_rect(x, yy, -1.6f, -.3f, -.1f, .9f, .12f) * 1.3f;
		float b = soft_rect(x, yy, .7f, 1.05f, -.8f, .8f, .08f) * .9f;
		float c = soft_rect(x, yy, .12f, .3f, -.7f, .7f, .06f) * .55f;
		float sheen = .16f * expf(-(x * x + (yy - .45f) * (yy - .45f)) * 1.4f);
		for (int k = 0; k < 3; k++)
			out[k] += a * (k == 2 ? 1 : .96f) + b * (k == 0 ? 1 : .94f) + c + sheen;
	}
	if (y > 0) {
		float x = d[0] / y, z = d[2] / y;
		float c = soft_rect(x, z, -1.2f, 1.2f, -.35f, .1f, .15f) * .8f;
		for (int k = 0; k < 3; k++)
			out[k] += c;
	}
}

/* Each face's direction for texel (s, t), as OpenGL's cube maps lay them out. */
static void face_dir(int face, float s, float t, float d[3])
{
	float sc = s * 2 - 1, tc = t * 2 - 1;
	switch (face) {
	case 0: d[0] = 1, d[1] = -tc, d[2] = -sc; break;      /* +x */
	case 1: d[0] = -1, d[1] = -tc, d[2] = sc; break;      /* -x */
	case 2: d[0] = sc, d[1] = 1, d[2] = tc; break;        /* +y */
	case 3: d[0] = sc, d[1] = -1, d[2] = -tc; break;      /* -y */
	case 4: d[0] = sc, d[1] = -tc, d[2] = 1; break;       /* +z */
	default: d[0] = -sc, d[1] = -tc, d[2] = -1; break;    /* -z */
	}
	float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	for (int k = 0; k < 3; k++)
		d[k] /= l;
}

/* A cube map of the world; bent: brighter and blurrier, for the light that comes
 * through the glass. */
static unsigned make_cube(int size, bool bent)
{
	GLuint t;
	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, t);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_CUBE_MAP_ARB, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	unsigned char *px = malloc((size_t)size * size * 3);
	if (!px)
		return t;
	for (int face = 0; face < 6; face++) {
		for (int y = 0; y < size; y++)
			for (int x = 0; x < size; x++) {
				float d[3], c[3];
				face_dir(face, (x + .5f) / size, (y + .5f) / size, d);
				world(d, c);
				if (bent)
					for (int k = 0; k < 3; k++)
						c[k] = .6f + c[k] * 2.4f;
				for (int k = 0; k < 3; k++)
					px[(y * size + x) * 3 + k] = (unsigned char)lrintf(clampf(c[k], 0, 1) * 255);
			}
		glTexImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X_ARB + face, 0, GL_RGB, size, size, 0, GL_RGB, GL_UNSIGNED_BYTE, px);
	}
	free(px);
	return t;
}

static bool start(void)
{
	if (!S.cube || S.units < 2 || !S.combine)
		return false;
	make_mesh();
	if (!mesh_n)
		return false;
	if (S.debug)
		say("the glass: %d vertices (%d in its faces, %d in its sides), kept on the chip", mesh_n, caps_n,
		    mesh_n - caps_n);
	if (S.vbo) {
		glGenBuffersARB(1, &vbo);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, vbo);
		glBufferDataARB(GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)mesh_n * sizeof(GVert), mesh, GL_STATIC_DRAW_ARB);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
	}
	/* The stripes, top to bottom, each a little lighter at its top, as glass is. */
	unsigned char st[256][4][3];
	for (int y = 0; y < 256; y++) {
		float f = (y + .5f) / 256 * 6;
		int s = (int)f;
		float within = f - s, gloss = 1.12f - .22f * within;
		for (int x = 0; x < 4; x++)
			for (int k = 0; k < 3; k++)
				st[y][x][k] = (unsigned char)lrintf(clampf(STRIPES[s][k] * gloss, 0, 255));
	}
	glGenTextures(1, &stripe_tex);
	glBindTexture(GL_TEXTURE_2D, stripe_tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	/* (rows run top to bottom here: v = 0 is the top stripe, green) */
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 4, 256, 0, GL_RGB, GL_UNSIGNED_BYTE, st);
	/* The floor's reflection, fading with height: a colour for each vertex (so it needs
	 * only one texture). */
	fade = malloc(sizeof(float) * 4 * mesh_n);
	if (!fade)
		return false;
	for (int i = 0; i < mesh_n; i++) {
		float h = clampf((mesh[i].y + 12) / 24, 0, 1), k = .5f * (1 - h) * (1 - h) * (1 - h);
		float c = i < caps_n ? .32f : .45f;
		fade[i * 4] = fade[i * 4 + 1] = fade[i * 4 + 2] = c;
		fade[i * 4 + 3] = k;
	}
	if (S.vbo) {
		glGenBuffersARB(1, &fade_vbo);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, fade_vbo);
		glBufferDataARB(GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)mesh_n * 4 * sizeof(float), fade, GL_STATIC_DRAW_ARB);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
	}
	/* The world behind, for the screen: smooth, so coloured vertices (a grid of the
	 * lines of sight) draw it more cheaply than the cube map would. */
	batch_init(&backdrop, BACK_Y * (BACK_X + 1) * 2);
	world_cube = make_cube(S.detail ? 128 : 64, false);
	bent_cube = make_cube(32, true);
	glow_tex = tex_glow(64, .5f);
	glDisable(GL_LIGHTING);
	glShadeModel(GL_SMOOTH);
	glEnable(GL_NORMALIZE);
	glDepthFunc(GL_LEQUAL);
	glClearColor(0, 0, 0, 1);
	return true;
}

static void resize(int w, int h)
{
	glViewport(0, 0, w, h);
	aspect = (float)w / (h ? h : 1);
	fovy = aspect < 1.5f ? 30 : 27;
	/* The backdrop's grid for this shape of screen. */
	batch_clear(&backdrop);
	float ty = tanf(fovy * (float)M_PI / 360), tx = ty * aspect, z = 300;
	for (int j = 0; j < BACK_Y; j++) {
		Vert *v = batch_add(&backdrop, (BACK_X + 1) * 2);
		if (!v)
			break;
		for (int i = 0; i <= BACK_X; i++)
			for (int k = 0; k < 2; k++) {
				float dx = ((float)i / BACK_X * 2 - 1) * tx, dy = ((float)(j + k) / BACK_Y * 2 - 1) * ty;
				float d[3] = {dx, dy, -1}, c[3];
				float l = sqrtf(dx * dx + dy * dy + 1);
				for (int m = 0; m < 3; m++)
					d[m] /= l;
				world(d, c);
				*v++ = (Vert){dx * z, dy * z, -z, 0, 0, c[0], c[1], c[2], 1};
			}
	}
	batch_send_static(&backdrop);
}

static void bind_mesh(void)
{
	const char *base = vbo ? NULL : (const char *)mesh;
	if (vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, vbo);
	glVertexPointer(3, GL_FLOAT, sizeof(GVert), base + offsetof(GVert, x));
	glNormalPointer(GL_FLOAT, sizeof(GVert), base + offsetof(GVert, nx));
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	glTexCoordPointer(2, GL_FLOAT, sizeof(GVert), base + offsetof(GVert, u));
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_NORMAL_ARRAY);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	if (vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

/* The two parts, sides and faces, each in a colour of its own (NULL: the colours
 * already given, one for each vertex). There's no depth buffer (on the GeForce FX it
 * costs more than all the rest): the sides go first and the faces over them, which
 * is right for an extruded shape seen from the front, as this always is. */
static void draw_mesh(const float caps[4], const float sides[4])
{
	if (sides)
		glColor4fv(sides);
	glDrawArrays(GL_QUADS, caps_n, mesh_n - caps_n);
	if (caps)
		glColor4fv(caps);
	glDrawArrays(GL_TRIANGLES, 0, caps_n);
}

/* Unit 1: a cube map looked up along each vertex's normal (bent: the light through
 * the glass) or its mirror direction (the reflection). */
static void cube_unit(GLenum unit, unsigned tex, GLint mode, bool bend)
{
	glActiveTextureARB(unit);
	glEnable(GL_TEXTURE_CUBE_MAP_ARB);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, tex);
	glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, mode);
	glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, mode);
	glTexGeni(GL_R, GL_TEXTURE_GEN_MODE, mode);
	glEnable(GL_TEXTURE_GEN_S);
	glEnable(GL_TEXTURE_GEN_T);
	glEnable(GL_TEXTURE_GEN_R);
	glMatrixMode(GL_TEXTURE);
	glLoadIdentity();
	if (bend) {
		/* Through the glass: straight on (-z), turned aside by the face's slope. A
		 * texture matrix makes the eye-space normal (nx, ny, nz) into the direction
		 * (k nx, k ny, -1). */
		const float k = .55f;
		GLfloat m[16] = {k, 0, 0, 0, 0, k, 0, 0, 0, 0, 0, 0, 0, 0, -1, 1};
		glLoadMatrixf(m);
	}
	glMatrixMode(GL_MODELVIEW);
}

static void cube_unit_off(GLenum unit)
{
	glActiveTextureARB(unit);
	glDisable(GL_TEXTURE_GEN_S);
	glDisable(GL_TEXTURE_GEN_T);
	glDisable(GL_TEXTURE_GEN_R);
	glDisable(GL_TEXTURE_CUBE_MAP_ARB);
	glMatrixMode(GL_TEXTURE);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glActiveTextureARB(GL_TEXTURE0_ARB);
}

static void place(double t, bool mirrored)
{
	float yaw = 40 * sinf((float)t * 2 * (float)M_PI / 28) + 9 * sinf((float)t * 2 * (float)M_PI / 67 + 1);
	float pitch = 9 + 4 * sinf((float)t * 2 * (float)M_PI / 41);
	float bob = .5f * sinf((float)t * 2 * (float)M_PI / 19);
	glLoadIdentity();
	glTranslatef(0, 3.5f, -90);
	glRotatef(6, 1, 0, 0);                  /* (looking down at it a little) */
	if (mirrored) {
		glTranslatef(0, FLOOR * 2, 0);
		glScalef(1, -1, 1);
	}
	glTranslatef(0, bob, 0);
	glRotatef(pitch * .35f, 1, 0, 0);
	glRotatef(yaw, 0, 1, 0);
}

static void draw(double t, double dt)
{
	(void)dt;
	cost_mark();
	perspective(fovy, aspect, 20, 400);

	/* The world behind: opaque, the first thing drawn (so no clearing). */
	glLoadIdentity();
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	glDisable(GL_TEXTURE_2D);
	batch_bind(&backdrop, 0);
	for (int j = 0; j < BACK_Y; j++)
		glDrawArrays(GL_QUAD_STRIP, j * (BACK_X + 1) * 2, (BACK_X + 1) * 2);
	batch_unbind(0);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	cost_part("the world behind");

	bind_mesh();
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, stripe_tex);
	glEnable(GL_BLEND);
	glEnable(GL_CULL_FACE);

	/* Its reflection in the floor: the stripes, faint, fading with height (at the
	 * top two levels). */
	if (S.level >= 2) {
		place(t, true);
		glFrontFace(GL_CW);
		glCullFace(GL_BACK);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		if (fade_vbo)
			glBindBufferARB(GL_ARRAY_BUFFER_ARB, fade_vbo);
		glColorPointer(4, GL_FLOAT, 0, fade_vbo ? NULL : fade);
		if (fade_vbo)
			glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
		glEnableClientState(GL_COLOR_ARRAY);
		draw_mesh(NULL, NULL);
		glDisableClientState(GL_COLOR_ARRAY);
		glFrontFace(GL_CCW);
		cost_part("floor reflection");
	}

	/* The glass: its far faces first (the stripes, darker), through which the near
	 * ones are seen (the stripes' colour times the light bent through them). */
	place(t, false);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	if (S.level >= 1) {
		glCullFace(GL_FRONT);
		draw_mesh((float[4]){.55f, .55f, .6f, .62f}, (float[4]){.72f, .72f, .72f, .8f});
		cost_part("far faces");
	}
	cube_unit(GL_TEXTURE1_ARB, bent_cube, GL_NORMAL_MAP_ARB, true);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	glCullFace(GL_BACK);
	draw_mesh((float[4]){1, 1, 1, .52f}, (float[4]){1, 1, 1, .85f});
	cube_unit_off(GL_TEXTURE1_ARB);
	cost_part("near faces");

	/* The studio's lights, mirrored in its near faces: added. */
	glDisable(GL_TEXTURE_2D);
	cube_unit(GL_TEXTURE0_ARB, world_cube, GL_REFLECTION_MAP_ARB, false);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glBlendFunc(GL_ONE, GL_ONE);
	draw_mesh((float[4]){.75f, .75f, .75f, 1}, (float[4]){.55f, .55f, .55f, 1});
	cube_unit_off(GL_TEXTURE0_ARB);
	cost_part("highlights");

	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
	glDisable(GL_CULL_FACE);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
}

/* ---- Without OpenGL: the G4, flat, in its stripes, with its reflection ---- */

static void soft_paint(cairo_t *cr, int w, int h)
{
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(p, 0, .07, .09, .16);
	cairo_pattern_add_color_stop_rgb(p, .62, .045, .05, .08);
	cairo_pattern_add_color_stop_rgb(p, 1, .01, .01, .015);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
	cairo_surface_t *s = cairo_get_target(cr);
	cairo_surface_flush(s);
	uint32_t *px = (uint32_t *)cairo_image_surface_get_data(s);
	int stride = cairo_image_surface_get_stride(s) / 4;
	float scale = w * .55f / 43, cx = w / 2.0f, cy = h * .42f, floor_y = cy + 15.5f * scale;
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) {
			float X = (x + .5f - cx) / scale, Y = (cy - (y + .5f)) / scale, a = 1;
			if (y + .5f > floor_y) {
				/* Below the floor's edge: the reflection, fading. */
				Y = 2 * FLOOR - Y;
				a = .3f * powf(clampf(1 - (Y + 12) / 24, 0, 1), 3);
			}
			if (Y < -12.5f || Y > 12.5f || X < -22 || X > 22)
				continue;
			float d = g4(X, Y), cover = clampf(.5f - d * scale, 0, 1) * a;
			if (cover <= 0)
				continue;
			float f = clampf((12 - Y) / 24, 0, .9999f) * 6;
			int k = (int)f;
			float gloss = 1.12f - .22f * (f - k);
			uint32_t o = px[y * stride + x];
			uint32_t out = 0;
			for (int c = 0; c < 3; c++) {
				float src = clampf(STRIPES[k][c] * gloss, 0, 255);
				float dst = (o >> (16 - 8 * c)) & 255;
				out |= (uint32_t)lrintf(dst + (src - dst) * cover) << (16 - 8 * c);
			}
			px[y * stride + x] = out;
		}
	cairo_surface_mark_dirty(s);
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "glass-g4",
		.title = "Glass G4",
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_paint = soft_paint,
	};
	return saver_main(&info, argc, argv);
}
