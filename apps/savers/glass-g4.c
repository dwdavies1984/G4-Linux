/* Glass G4: the rainbow G4 as a thick slab of glass, turning slowly above a dark,
 * glossy floor. Studio lights slide across its faces as it turns; through it the
 * light behind is bent and tinted by the six stripes (green, yellow, orange, red,
 * purple, blue); its edges glow where light runs along the glass.
 *
 * The letters are G4 Linux's own (branding/art/g4shape.py): measured here as a
 * distance from their outline, cut into faces and sides once at the start, and kept
 * on the graphics chip. Glass the 2003 way, without shaders: two cube maps (the
 * world round it, made here), looked up by the chip with each face's bent normal
 * (refraction) and its mirror direction (reflection), in four passes, blended.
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
static unsigned vbo, stripe_tex, fade_tex, world_cube, bent_cube, glow_tex;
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

static void g4_normal(float X, float Y, float n[2])
{
	const float e = .04f;
	n[0] = g4(X + e, Y) - g4(X - e, Y);
	n[1] = g4(X, Y + e) - g4(X, Y - e);
	float l = sqrtf(n[0] * n[0] + n[1] * n[1]);
	if (l < 1e-6f)
		n[0] = 1, n[1] = 0;
	else
		n[0] /= l, n[1] /= l;
}

/* ---- Cutting it into triangles ---- */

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

static float stripe_v(float Y) { return (12 - Y) / 24; }

static void cap_triangle(const float a[2], const float b[2], const float c[2])
{
	GVert *v = more(6);
	if (!v)
		return;
	const float *front[3] = {a, b, c}, *back[3] = {a, c, b};
	for (int i = 0; i < 3; i++) {
		v[i] = (GVert){front[i][0], front[i][1], DEPTH / 2, 0, 0, 1, .5f, stripe_v(front[i][1])};
		v[3 + i] = (GVert){back[i][0], back[i][1], -DEPTH / 2, 0, 0, -1, .5f, stripe_v(back[i][1])};
	}
}

/* A side: the strip of glass along an edge from p to q (inside on the left), its
 * normals leaning towards the faces at front and back, as a rounded edge would. */
static void side(const float p[2], const float q[2])
{
	GVert *v = more(8);
	if (!v)
		return;
	float np[2], nq[2];
	g4_normal(p[0], p[1], np);
	g4_normal(q[0], q[1], nq);
	const float zs[3] = {DEPTH / 2, 0, -DEPTH / 2}, lean[3] = {.8f, 0, -.8f};
	GVert row[3][2];
	for (int r = 0; r < 3; r++)
		for (int k = 0; k < 2; k++) {
			const float *pt = k ? q : p, *n = k ? nq : np;
			float nx = n[0], ny = n[1], nz = lean[r], l = sqrtf(nx * nx + ny * ny + nz * nz);
			row[r][k] = (GVert){pt[0], pt[1], zs[r], nx / l, ny / l, nz / l, .5f, stripe_v(pt[1])};
		}
	/* Two quads, front half and back half, wound to face outwards. */
	v[0] = row[0][1], v[1] = row[0][0], v[2] = row[1][0], v[3] = row[1][1];
	v[4] = row[1][1], v[5] = row[1][0], v[6] = row[2][0], v[7] = row[2][1];
}

static void make_mesh(void)
{
	const float x0 = -22.5f, y0 = -13.5f;
	const int nx = (int)(45 / CELL) + 1, ny = (int)(27 / CELL) + 1;
	float *d = malloc(sizeof *d * nx * ny);
	if (!d)
		return;
	for (int j = 0; j < ny; j++)
		for (int i = 0; i < nx; i++)
			d[j * nx + i] = g4(x0 + i * CELL, y0 + j * CELL);
	/* Where an edge of the grid crosses the outline: always worked out from the same
	 * end, so the two squares that share it agree exactly. */
#define AT(i, j) d[(j) * nx + (i)]
#define PT(i, j, out) ((out)[0] = x0 + (i) * CELL, (out)[1] = y0 + (j) * CELL)
	/* Pass 1: the faces, square by square; then the sides, from the same crossings. */
	for (int pass = 0; pass < 2; pass++) {
		for (int j = 0; j < ny - 1; j++)
			for (int i = 0; i < nx - 1; i++) {
				int ci[4] = {i, i + 1, i + 1, i}, cj[4] = {j, j, j + 1, j + 1};
				float val[4], poly[8][2];
				bool in[4];
				int n = 0, inside = 0;
				for (int k = 0; k < 4; k++) {
					val[k] = AT(ci[k], cj[k]);
					in[k] = val[k] < 0;
					inside += in[k];
				}
				if (!inside)
					continue;
				int cross_at[4];
				for (int k = 0; k < 4; k++) {
					int m = (k + 1) & 3;
					if (in[k])
						PT(ci[k], cj[k], poly[n]), n++;
					cross_at[k] = -1;
					if (in[k] != in[m]) {
						/* From the lower-numbered grid point of the two. */
						int a = k, b = m;
						if (cj[b] < cj[a] || (cj[b] == cj[a] && ci[b] < ci[a]))
							a = m, b = k;
						float t = val[a] / (val[a] - val[b]);
						float pa[2], pb[2];
						PT(ci[a], cj[a], pa);
						PT(ci[b], cj[b], pb);
						poly[n][0] = pa[0] + (pb[0] - pa[0]) * t;
						poly[n][1] = pa[1] + (pb[1] - pa[1]) * t;
						cross_at[k] = n++;
					}
				}
				bool saddle = inside == 2 && in[0] == in[2];
				float mid = (val[0] + val[1] + val[2] + val[3]) / 4;
				if (pass == 0) {
					if (saddle && mid >= 0) {
						/* Two separate corners inside: a triangle each. */
						for (int k = 0; k < 4; k++)
							if (in[k]) {
								int before = cross_at[(k + 3) & 3], after = cross_at[k];
								float c[2];
								PT(ci[k], cj[k], c);
								cap_triangle(c, poly[after], poly[before]);
							}
					} else {
						for (int k = 1; k + 1 < n; k++)
							cap_triangle(poly[0], poly[k], poly[k + 1]);
					}
				} else {
					/* The outline's pieces in this square: each runs from where it
					 * leaves the inside (edge k) to where it comes back in (edge m),
					 * inside on its left. */
					for (int k = 0; k < 4; k++) {
						if (!(in[k] && !in[(k + 1) & 3]))
							continue;
						int m;
						if (saddle)
							m = mid >= 0 ? (k + 1) & 3 : (k + 3) & 3;
						else
							for (m = (k + 1) & 3; cross_at[m] < 0; m = (m + 1) & 3)
								;
						side(poly[cross_at[k]], poly[cross_at[m]]);
					}
				}
			}
		if (pass == 0)
			caps_n = mesh_n;
	}
	free(d);
#undef AT
#undef PT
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
	/* The floor's reflection fades with height. */
	unsigned char fade[64];
	for (int i = 0; i < 64; i++) {
		float f = i / 63.0f;
		fade[i] = (unsigned char)lrintf(255 * .5f * (1 - f) * (1 - f) * (1 - f));
	}
	fade_tex = tex_make(64, 1, GL_ALPHA, fade, 0);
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

/* The two parts, faces and sides, each in a colour of its own. */
static void draw_mesh(const float caps[4], const float sides[4])
{
	glColor4fv(caps);
	glDrawArrays(GL_TRIANGLES, 0, caps_n);
	glColor4fv(sides);
	glDrawArrays(GL_QUADS, caps_n, mesh_n - caps_n);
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
	glDepthMask(GL_TRUE);
	glClear(GL_DEPTH_BUFFER_BIT);
	perspective(fovy, aspect, 20, 400);

	/* The world behind: the cube map, looked up along each corner's line of sight. */
	glLoadIdentity();
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	glEnable(GL_TEXTURE_CUBE_MAP_ARB);
	glBindTexture(GL_TEXTURE_CUBE_MAP_ARB, world_cube);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
	{
		float ty = tanf(fovy * (float)M_PI / 360), tx = ty * aspect, z = 300;
		glBegin(GL_QUADS);
		static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
		for (int k = 0; k < 4; k++) {
			float dx = corners[k][0] * tx, dy = corners[k][1] * ty;
			glTexCoord3f(dx, dy, -1);
			glVertex3f(dx * z, dy * z, -z);
		}
		glEnd();
	}
	glDisable(GL_TEXTURE_CUBE_MAP_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	bind_mesh();
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, stripe_tex);
	glEnable(GL_BLEND);
	glEnable(GL_CULL_FACE);

	/* Its reflection in the floor: the stripes, faint, fading with height. (Left out
	 * if the chip can't keep up.) */
	if (S.strain < 1) {
		place(t, true);
		glFrontFace(GL_CW);
		glCullFace(GL_BACK);
		glActiveTextureARB(GL_TEXTURE1_ARB);
		glEnable(GL_TEXTURE_2D);
		glBindTexture(GL_TEXTURE_2D, fade_tex);
		glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
		GLfloat plane[4] = {0, 1.0f / 24, 0, .5f};      /* 0 at its foot, 1 at its top */
		glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
		glTexGenfv(GL_S, GL_OBJECT_PLANE, plane);
		glEnable(GL_TEXTURE_GEN_S);
		glActiveTextureARB(GL_TEXTURE0_ARB);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		draw_mesh((float[4]){.32f, .32f, .32f, 1}, (float[4]){.45f, .45f, .45f, 1});
		glActiveTextureARB(GL_TEXTURE1_ARB);
		glDisable(GL_TEXTURE_GEN_S);
		glDisable(GL_TEXTURE_2D);
		glActiveTextureARB(GL_TEXTURE0_ARB);
		glFrontFace(GL_CCW);
	}

	/* The glass: its far faces first, through which the near ones are seen; each the
	 * stripes' colour times the light bent through it. */
	place(t, false);
	glEnable(GL_DEPTH_TEST);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	cube_unit(GL_TEXTURE1_ARB, bent_cube, GL_NORMAL_MAP_ARB, true);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	if (S.strain < 2) {
		glCullFace(GL_FRONT);
		draw_mesh((float[4]){.62f, .62f, .66f, .62f}, (float[4]){.8f, .8f, .8f, .8f});
	}
	glCullFace(GL_BACK);
	draw_mesh((float[4]){1, 1, 1, .52f}, (float[4]){1, 1, 1, .85f});
	cube_unit_off(GL_TEXTURE1_ARB);

	/* The studio's lights, mirrored in its near faces: added. */
	glDisable(GL_TEXTURE_2D);
	glDepthMask(GL_FALSE);
	cube_unit(GL_TEXTURE0_ARB, world_cube, GL_REFLECTION_MAP_ARB, false);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glBlendFunc(GL_ONE, GL_ONE);
	draw_mesh((float[4]){.75f, .75f, .75f, 1}, (float[4]){.55f, .55f, .55f, 1});
	cube_unit_off(GL_TEXTURE0_ARB);
	glDepthMask(GL_TRUE);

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
		.depth = true,
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_paint = soft_paint,
	};
	return saver_main(&info, argc, argv);
}
