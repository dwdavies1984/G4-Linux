/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Southern Cross: a slow flight through the stars, along the Milky Way, until the
 * Southern Cross comes into view, with the Pointers beside it and the Coalsack's
 * dark cloud at its foot. The sky is the real one: the bright stars where they are
 * (their right ascension and declination), the Milky Way laid along the galaxy's
 * plane, the Coalsack, the Carina Nebula and the two Magellanic Clouds in their
 * places. Near stars stream past as it flies; every star twinkles.
 *
 * For the graphics chip: the far sky never changes, so it's sent once and kept there
 * (a band of texture for the Milky Way, a few thousand tiny sprites for the stars);
 * each frame is just the camera turning. The sky round the band is drawn too, black,
 * so the screen is never cleared. The twinkling is a texture of slow flicker
 * on a second unit, slid along a little each frame: no work here at all. Only the
 * near stars, a few hundred, are moved each frame.
 *
 *   southern-cross --window 0xID   (the lock screen)
 *   southern-cross --test          (to try it)
 *
 * Its setting, in ~/.config/g4linux/lock:
 *   southern-cross.speed=1      how fast it flies and turns: 0.25 to 4 */
#include "saver.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SKY 800.0f              /* how far the far sky is drawn */
#define NEAR_BOX 240.0f         /* the near stars fill a box this size round the eye */
#define MAX_FAR 4200
#define MAX_NEAR 420
#define MW_W 1024
#define MW_H 256
#define MW_B 42.0f              /* the Milky Way's band: this many degrees either side */
#define BAND_L 96               /* its strip: this many steps round */
#define BAND_B 12               /* and this many across */
#define BAND_ROWS (BAND_B + 5)  /* its rows, with two more each side out to the poles */

/* A star's corner: where, its picture (u v), its place on the twinkle texture (s t). */
typedef struct {
	float x, y, z, u, v, s, t, r, g, b, a;
} StarVert;

typedef struct {
	StarVert *v;
	int n, cap;
	unsigned vbo;
} Stars;

static Stars far, glows, near_v, band;
static int far_n, spikes_at, spikes_n, clouds_at, clouds_n;
static unsigned star_tex, glow_tex, spike_tex, twinkle_tex, mw_tex;
static float aspect = 4.0f / 3;
static float cam[3];                    /* where the eye is, for the near stars */
static float near_p[MAX_NEAR][3], near_c[MAX_NEAR][4], near_tw[MAX_NEAR][2];
static int near_count;
static float view_r[3], view_u[3], view_f[3], fov = 55;

/* ---- The sky's geometry ---- */

/* Equatorial (J2000) to galactic coordinates: g = T e. */
static const float T[3][3] = {
	{-0.0548755604f, -0.8734370902f, -0.4838350155f},
	{0.4941094279f, -0.4448296300f, 0.7469822445f},
	{-0.8676661490f, -0.1980763734f, 0.4559837762f},
};

static void radec(float ra_hours, float dec_deg, float out[3])
{
	float a = ra_hours * 15 * (float)M_PI / 180, d = dec_deg * (float)M_PI / 180;
	out[0] = cosf(d) * cosf(a);
	out[1] = cosf(d) * sinf(a);
	out[2] = sinf(d);
}

static void galactic(float l_deg, float b_deg, float out[3])
{
	float l = l_deg * (float)M_PI / 180, b = b_deg * (float)M_PI / 180;
	float g[3] = {cosf(b) * cosf(l), cosf(b) * sinf(l), sinf(b)};
	for (int i = 0; i < 3; i++)
		out[i] = T[0][i] * g[0] + T[1][i] * g[1] + T[2][i] * g[2];
}

static void to_galactic(const float e[3], float *l_deg, float *b_deg)
{
	float g[3];
	for (int i = 0; i < 3; i++)
		g[i] = T[i][0] * e[0] + T[i][1] * e[1] + T[i][2] * e[2];
	*b_deg = asinf(clampf(g[2], -1, 1)) * 180 / (float)M_PI;
	float l = atan2f(g[1], g[0]) * 180 / (float)M_PI;
	*l_deg = l < 0 ? l + 360 : l;
}

static void cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static void normalise(float v[3])
{
	float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (l > 1e-9f)
		for (int i = 0; i < 3; i++)
			v[i] /= l;
}

/* The bright stars round the Cross, as the eye sees them: right ascension (hours),
 * declination (degrees), magnitude, colour. */
typedef struct {
	float ra, dec, mag;
	float col[3];
} Named;

#define BLUE {.74f, .84f, 1}
#define WHITE {.95f, .96f, 1}
#define YELLOW {1, .94f, .82f}
#define ORANGE {1, .78f, .56f}
#define RED {1, .66f, .46f}
static const Named NAMED[] = {
	{12.4433f, -63.099f, .76f, BLUE},       /* Acrux, the Cross's foot */
	{12.7954f, -59.689f, 1.25f, BLUE},      /* Mimosa */
	{12.5194f, -57.113f, 1.64f, RED},       /* Gacrux, its head */
	{12.2524f, -58.749f, 2.79f, BLUE},      /* Imai */
	{12.3561f, -60.401f, 3.59f, ORANGE},    /* Ginan */
	{14.6600f, -60.834f, -.27f, YELLOW},    /* Rigil Kentaurus: the Pointers */
	{14.0637f, -60.373f, .61f, BLUE},       /* Hadar */
	{12.6919f, -48.960f, 2.17f, WHITE},     /* Centaurus */
	{13.6648f, -53.466f, 2.30f, BLUE},
	{12.1393f, -50.722f, 2.52f, BLUE},
	{13.9258f, -47.288f, 2.55f, BLUE},
	{6.3992f, -52.696f, -.74f, YELLOW},     /* Canopus */
	{9.2200f, -69.717f, 1.67f, WHITE},      /* Carina */
	{8.3752f, -59.510f, 1.86f, ORANGE},
	{9.2848f, -59.275f, 2.21f, WHITE},
	{10.7159f, -64.394f, 2.76f, BLUE},
	{8.7451f, -54.709f, 1.96f, WHITE},      /* Vela */
	{9.3681f, -55.011f, 2.47f, BLUE},
	{8.1588f, -47.337f, 1.83f, BLUE},
	{9.1333f, -43.433f, 2.21f, ORANGE},
	{12.6198f, -69.136f, 2.69f, BLUE},      /* Musca */
	{12.7714f, -68.108f, 3.04f, BLUE},
	{16.8111f, -69.028f, 1.91f, ORANGE},    /* the Southern Triangle */
	{15.9191f, -63.430f, 2.83f, YELLOW},
	{15.3152f, -68.680f, 2.87f, WHITE},
	{16.4901f, -26.432f, 1.06f, RED},       /* Antares, and Scorpius's tail */
	{17.5601f, -37.104f, 1.62f, BLUE},
	{17.6220f, -42.998f, 1.86f, YELLOW},
	{16.8361f, -34.293f, 2.29f, ORANGE},
	{17.7081f, -39.030f, 2.39f, BLUE},
	{18.4029f, -34.385f, 1.85f, BLUE},      /* Sagittarius */
	{1.6286f, -57.237f, .46f, BLUE},        /* Achernar */
	{20.4275f, -56.735f, 1.94f, BLUE},      /* Peacock */
};
#define NNAMED ((int)(sizeof NAMED / sizeof *NAMED))

/* ---- The Milky Way, as a texture in galactic longitude and latitude ---- */

static float coalsack_l, coalsack_b, carina_l, carina_b;

static float ang_dist(float l1, float b1, float l2, float b2)
{
	float dl = fabsf(l1 - l2);
	if (dl > 180)
		dl = 360 - dl;
	dl *= cosf(b2 * (float)M_PI / 180);
	return sqrtf(dl * dl + (b1 - b2) * (b1 - b2));
}

static void milky_way_texel(float l, float b, float out[3])
{
	float dl = l > 180 ? 360 - l : l;               /* from the galaxy's centre */
	float bulge = expf(-dl * dl / (34 * 34));
	float sigma = 5.5f + 8 * bulge;
	float band = expf(-b * b / (sigma * sigma)) + .35f * expf(-b * b / (sigma * sigma * 5));
	float along = .42f + .58f * bulge + .22f * expf(-powf((l - 300) / 28, 2)) + .2f * expf(-powf((l - 78) / 25, 2));
	/* Clouds of stars, in octaves; a texture's width is one turn of the sky, so the
	 * noise repeats there. */
	float u = l / 360 * 64, v = (b + MW_B) / (2 * MW_B) * 16;
	float clouds = .5f + .7f * fbm2(u, v, 4, 64);
	float lit = band * along * clouds;
	/* Dust: the dark lanes along the middle, thickest towards the centre. */
	float lane = expf(-powf((b + .6f * noise2(u * .5f, 3, 32)) / (1.6f + 1.2f * bulge), 2));
	float dust = lane * (.25f + .55f * bulge) * (.5f + .5f * fbm2(u * 2 + 9, v * 2, 4, 128));
	dust += .45f * fmaxf(0, fbm2(u * 1.5f + 31, v * 2, 4, 96) - .15f) * expf(-b * b / 60);
	/* The Coalsack beside the Cross: a dark cloud you can see with the eye alone. */
	float cs = ang_dist(l, b, coalsack_l, coalsack_b);
	dust += .85f * expf(-cs * cs / (2.6f * 2.6f)) * (.8f + .2f * noise2(u * 4, v * 4, 256));
	lit *= 1 - clampf(dust, 0, .92f);
	float warm = clampf(bulge * 1.2f, 0, 1);
	out[0] = lit * (.84f + .16f * warm);
	out[1] = lit * (.86f + .06f * warm);
	out[2] = lit * (1 - .2f * warm);
	/* The Carina Nebula: a pink glow. */
	float cn = ang_dist(l, b, carina_l, carina_b);
	float neb = expf(-cn * cn / 2.2f) * (.7f + .3f * noise2(u * 3, v * 3, 192));
	out[0] += neb * .55f;
	out[1] += neb * .2f;
	out[2] += neb * .32f;
}

static void make_milky_way(void)
{
	float e[3];
	radec(12.8333f, -62.5f, e);
	to_galactic(e, &coalsack_l, &coalsack_b);
	radec(10.75f, -59.87f, e);
	to_galactic(e, &carina_l, &carina_b);
	unsigned char *px = malloc(MW_W * MW_H * 3);
	if (!px)
		return;
	for (int y = 0; y < MW_H; y++)
		for (int x = 0; x < MW_W; x++) {
			float l = (x + .5f) / MW_W * 360, b = ((y + .5f) / MW_H * 2 - 1) * MW_B, c[3];
			milky_way_texel(l, b, c);
			float edge = smooth((MW_B - fabsf(b)) / 8);
			for (int k = 0; k < 3; k++)
				px[(y * MW_W + x) * 3 + k] = (unsigned char)lrintf(clampf(c[k] * .7f * edge, 0, 1) * 255);
		}
	mw_tex = tex_make(MW_W, MW_H, GL_RGB, px, TEX_REPEAT | TEX_MIPMAP);
	/* (Round the sky it repeats; beyond its band, its black edge goes on.) */
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	free(px);
}

/* ---- Stars ---- */

static void stars_init(Stars *s, int cap)
{
	s->v = calloc(cap, sizeof(StarVert));
	s->cap = s->v ? cap : 0;
	s->n = 0;
	s->vbo = 0;
	if (S.vbo)
		glGenBuffersARB(1, &s->vbo);
}

static void stars_send(Stars *s, bool keep)
{
	if (!s->vbo || !s->n)
		return;
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, s->vbo);
	glBufferDataARB(GL_ARRAY_BUFFER_ARB, (GLsizeiptrARB)s->n * sizeof(StarVert), s->v,
			keep ? GL_STATIC_DRAW_ARB : GL_STREAM_DRAW_ARB);
	glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

static void stars_bind(const Stars *s)
{
	const char *base = s->vbo ? NULL : (const char *)s->v;
	if (s->vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, s->vbo);
	glVertexPointer(3, GL_FLOAT, sizeof(StarVert), base + offsetof(StarVert, x));
	glColorPointer(4, GL_FLOAT, sizeof(StarVert), base + offsetof(StarVert, r));
	glEnableClientState(GL_VERTEX_ARRAY);
	glEnableClientState(GL_COLOR_ARRAY);
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	glTexCoordPointer(2, GL_FLOAT, sizeof(StarVert), base + offsetof(StarVert, u));
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTextureARB(GL_TEXTURE1_ARB);
	glTexCoordPointer(2, GL_FLOAT, sizeof(StarVert), base + offsetof(StarVert, s));
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	if (s->vbo)
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
}

static void stars_unbind(void)
{
	glClientActiveTextureARB(GL_TEXTURE1_ARB);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glClientActiveTextureARB(GL_TEXTURE0_ARB);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);
	glDisableClientState(GL_COLOR_ARRAY);
	glDisableClientState(GL_VERTEX_ARRAY);
}

/* A sprite on the far sky, square to the line of sight d, half wide (radians). */
static void sky_sprite(Stars *s, const float d[3], float half, const float col[3], float a, float tw_s, float tw_t)
{
	if (s->n + 4 > s->cap)
		return;
	float pole[3] = {0, 0, 1}, r[3], u[3];
	if (fabsf(d[2]) > .99f)
		pole[0] = 1, pole[2] = 0;
	cross(d, pole, r);
	normalise(r);
	cross(r, d, u);
	float h = half * SKY;
	static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
	for (int k = 0; k < 4; k++) {
		float cx = corners[k][0], cy = corners[k][1];
		StarVert *v = &s->v[s->n++];
		v->x = d[0] * SKY + (r[0] * cx + u[0] * cy) * h;
		v->y = d[1] * SKY + (r[1] * cx + u[1] * cy) * h;
		v->z = d[2] * SKY + (r[2] * cx + u[2] * cy) * h;
		v->u = (cx + 1) / 2;
		v->v = (cy + 1) / 2;
		v->s = tw_s;
		v->t = tw_t;
		v->r = col[0];
		v->g = col[1];
		v->b = col[2];
		v->a = a;
	}
}

static void star_colour(float out[3])
{
	static const float kinds[][3] = {BLUE, WHITE, WHITE, YELLOW, YELLOW, ORANGE, RED};
	const float *c = kinds[rnd() % 7];
	memcpy(out, c, sizeof(float[3]));
}

#define PIXEL (1.0f / 900)      /* about a pixel at the widest view, in radians */

static void make_far_sky(void)
{
	int count = S.detail == 0 ? 2200 : S.detail == 2 ? 4000 : 3200;
	stars_init(&far, count * 4 + NNAMED * 4 + 5000 * 4);
	stars_init(&glows, NNAMED * 8 + 16);
	/* The background: most stars near the Milky Way, as in the sky. */
	for (int i = 0; i < count; i++) {
		float d[3];
		if (i % 5 < 3) {
			float l = frand() * 360, b = (frand() + frand() + frand() - 1.5f) * 18;
			galactic(l, b, d);
		} else {
			d[0] = srand1();
			d[1] = srand1();
			d[2] = srand1();
			normalise(d);
		}
		float bright = .1f + .9f * powf(frand(), 5);
		float col[3];
		star_colour(col);
		sky_sprite(&far, d, (1.1f + 2.6f * bright) * PIXEL, col, .35f + .65f * bright, frand(), frand());
	}
	/* The named ones: bigger, brighter, with a glow; the brightest with rays. */
	for (int i = 0; i < NNAMED; i++) {
		const Named *n = &NAMED[i];
		float d[3];
		radec(n->ra, n->dec, d);
		float bright = clampf(powf(10, -.4f * (n->mag - 1.0f)), .15f, 3);
		sky_sprite(&far, d, (2.8f + 2.6f * sqrtf(bright)) * PIXEL, n->col, 1, frand(), frand());
		sky_sprite(&glows, d, (7 + 9 * sqrtf(bright)) * PIXEL, n->col, .2f + .14f * fminf(bright, 2), frand(), frand());
	}
	/* The Milky Way's own grain: faint stars thick in its brighter clouds. */
	int dust = S.detail == 0 ? 1800 : S.detail == 2 ? 5000 : 3600;
	for (int i = 0, tries = 0; i < dust && tries < dust * 6; tries++) {
		float l = frand() * 360, b = (frand() + frand() + frand() + frand() - 2) * 9, c[3], d[3];
		milky_way_texel(l, b, c);
		if (frand() > (c[0] + c[1] + c[2]) * .9f)
			continue;
		galactic(l, b, d);
		float col[3] = {.9f, .92f, 1};
		sky_sprite(&far, d, (1.0f + .5f * frand()) * PIXEL, col, .25f + .35f * frand(), frand(), frand());
		i++;
	}
	far_n = far.n;
	spikes_at = glows.n;
	for (int i = 0; i < NNAMED; i++) {
		const Named *n = &NAMED[i];
		if (n->mag > 1.3f)
			continue;
		float d[3];
		radec(n->ra, n->dec, d);
		float bright = clampf(powf(10, -.4f * (n->mag - 1.0f)), .15f, 3);
		sky_sprite(&glows, d, (20 + 16 * bright) * PIXEL, n->col, .5f, frand(), frand());
	}
	spikes_n = glows.n - spikes_at;
	/* The Magellanic Clouds: two faint smudges, the Large and the Small. */
	clouds_at = glows.n;
	float d[3], pale[3] = {.85f, .88f, 1};
	radec(5.3917f, -69.75f, d);
	sky_sprite(&glows, d, .085f, pale, .2f, .5f, .5f);
	sky_sprite(&glows, d, .045f, pale, .14f, .5f, .5f);
	radec(.8778f, -72.83f, d);
	sky_sprite(&glows, d, .045f, pale, .16f, .5f, .5f);
	clouds_n = glows.n - clouds_at;
	stars_send(&far, true);
	stars_send(&glows, true);

	/* The Milky Way's band round the galaxy's plane, and the rest of the sky to the
	 * poles (black): the whole sky, so it can be drawn first, opaque, and the screen
	 * need never be cleared. */
	float lats[BAND_ROWS];
	lats[0] = -90, lats[1] = -62, lats[BAND_ROWS - 2] = 62, lats[BAND_ROWS - 1] = 90;
	for (int j = 0; j <= BAND_B; j++)
		lats[j + 2] = ((float)j / BAND_B * 2 - 1) * MW_B;
	stars_init(&band, (BAND_ROWS - 1) * (BAND_L + 1) * 2);
	for (int j = 0; j < BAND_ROWS - 1; j++)
		for (int i = 0; i <= BAND_L; i++)
			for (int k = 0; k < 2; k++) {
				float l = 360.0f * i / BAND_L, b = lats[j + k];
				galactic(l, b, d);
				StarVert *v = &band.v[band.n++];
				*v = (StarVert){d[0] * SKY * 1.1f, d[1] * SKY * 1.1f, d[2] * SKY * 1.1f,
						l / 360, (b + MW_B) / (2 * MW_B), .5f, .5f, 1, 1, 1, 1};
			}
	stars_send(&band, true);
}

/* A near star, somewhere in the box round the eye (it stays there: the box wraps). */
static void new_near(int i)
{
	for (int k = 0; k < 3; k++)
		near_p[i][k] = cam[k] + srand1() * NEAR_BOX / 2;
	float col[3];
	star_colour(col);
	memcpy(near_c[i], col, sizeof col);
	near_c[i][3] = .5f + .5f * powf(frand(), 2);
	near_tw[i][0] = frand();
	near_tw[i][1] = frand();
}

/* ---- The flight ---- */

/* Where it looks at time t: along the Milky Way from Vela towards the Cross (in view
 * after ten seconds or so), slowing as it arrives a minute or so in; then it lingers
 * round the Cross and the Pointers, drifting. */
static void flight(double t, float *l, float *b, float *roll, float *fov_out)
{
	const float arrive = 75;
	float k = clampf((float)t / arrive, 0, 1);
	float ease = 1 - (1 - k) * (1 - k) * (1 - k);
	float l0 = 248 + 52 * ease, b0 = 5 - 6 * ease;
	float after = fmaxf(0, (float)t - arrive * .6f);
	float w = 2 * (float)M_PI / 260;
	float sway = smooth(after / 60);
	*l = l0 + sway * (9 * sinf(after * w) + 4 * sinf(after * w * 2.3f));
	*b = b0 + sway * (3.5f * sinf(after * w * .7f + 1));
	*roll = -12 + 22 * sinf((float)t * .011f);
	*fov_out = 62 - 26 * ease + 3 * sway * sinf(after * w * .5f);
}

static bool start(void)
{
	if (S.units < 2)
		return false;
	make_milky_way();
	star_tex = tex_glow(32, 3.5f);
	glow_tex = tex_glow(64, .7f);
	/* Rays (four, as from a telescope's struts), with a soft middle. */
	enum { ST = 64 };
	unsigned char *px = malloc(ST * ST > 256 * 16 ? ST * ST : 256 * 16);
	if (!px)
		return false;
	for (int y = 0; y < ST; y++)
		for (int x = 0; x < ST; x++) {
			float dx = (x + .5f) / ST * 2 - 1, dy = (y + .5f) / ST * 2 - 1, r2 = dx * dx + dy * dy;
			float rays = expf(-dx * dx * 900) * powf(1 - fabsf(dy), 3) + expf(-dy * dy * 900) * powf(1 - fabsf(dx), 3);
			float a = (rays * .9f + expf(-r2 * 40) * .5f) * (r2 < 1 ? 1 - r2 : 0);
			px[y * ST + x] = (unsigned char)lrintf(clampf(a, 0, 1) * 255);
		}
	spike_tex = tex_make(ST, ST, GL_ALPHA, px, TEX_MIPMAP);
	/* Twinkling: rows of slow flicker, each row its own pace. */
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 256; x++) {
			float f = 8 + y * 2;
			float n = .5f + .5f * (noise2(x / 256.0f * f, y * 7.3f, (int)f) * .7f + noise2(x / 256.0f * f * 3, y * 3.1f + 50, (int)f * 3) * .3f);
			px[y * 256 + x] = (unsigned char)lrintf(clampf(.42f + .78f * n, 0, 1) * 255);
		}
	twinkle_tex = tex_make(256, 16, GL_LUMINANCE, px, TEX_REPEAT);
	free(px);
	make_far_sky();
	near_count = S.detail == 0 ? 160 : S.detail == 2 ? MAX_NEAR : 300;
	stars_init(&near_v, MAX_NEAR * 4);
	float l, b, roll;
	flight(0, &l, &b, &roll, &fov);
	galactic(l, b, view_f);
	for (int i = 0; i < near_count; i++)
		new_near(i);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_LIGHTING);
	glClearColor(0, 0, 0, 1);
	return true;
}

static void resize(int w, int h)
{
	glViewport(0, 0, w, h);
	aspect = (float)w / (h ? h : 1);
}

static void draw(double t, double dt)
{
	float l, b, roll;
	flight(t, &l, &b, &roll, &fov);
	/* The view: looking at (l, b), the galaxy's north up, turned by the roll. */
	float f[3], up0[3] = {T[2][0], T[2][1], T[2][2]}, side[3];
	galactic(l, b, f);
	cross(f, up0, side);
	normalise(side);
	float rr = roll * (float)M_PI / 180;
	float u0[3];
	cross(side, f, u0);
	for (int k = 0; k < 3; k++)
		u0[k] = u0[k] * cosf(rr) + side[k] * sinf(rr);
	cross(f, u0, view_r);
	normalise(view_r);
	cross(view_r, f, view_u);
	memcpy(view_f, f, sizeof f);
	/* Fly forward, gently. */
	float speed = 7;
	for (int k = 0; k < 3; k++) {
		cam[k] += f[k] * speed * (float)dt;
		/* (Kept inside one box: the stars are where they are modulo the box anyway,
		 * and the numbers stay small however long it runs.) */
		if (cam[k] > NEAR_BOX || cam[k] < -NEAR_BOX) {
			float shift = NEAR_BOX * floorf(cam[k] / NEAR_BOX);
			cam[k] -= shift;
			for (int i = 0; i < near_count; i++)
				near_p[i][k] -= shift;
		}
	}

	/* The near stars: wrapped into the box round the eye; faded in at its far side
	 * and out as they come close, so none pops. */
	near_v.n = 0;
	float half_px = 1.0f / (S.h ? S.h : 768) * 2 * tanf(fov * (float)M_PI / 360);
	/* (fewer at the lower levels) */
	static const float share[4] = {.3f, .5f, .75f, 1};
	int count = (int)(near_count * share[S.level]);
	for (int i = 0; i < count; i++) {
		float rel[3], dist2 = 0;
		for (int k = 0; k < 3; k++) {
			float d = near_p[i][k] - cam[k];
			d -= NEAR_BOX * floorf(d / NEAR_BOX + .5f);
			rel[k] = d;
			dist2 += d * d;
		}
		float z = rel[0] * f[0] + rel[1] * f[1] + rel[2] * f[2];
		if (z < 1)
			continue;
		float dist = sqrtf(dist2);
		float a = near_c[i][3] * smooth((NEAR_BOX * .5f - dist) / (NEAR_BOX * .2f)) * smooth((dist - 2) / 8);
		if (a < .01f)
			continue;
		/* Bigger as they come close: a pixel or two far off, a few close by. */
		float px = 1.4f + fminf(70 / dist, 5);
		float half = px * half_px * z;
		if (near_v.n + 4 > near_v.cap)
			break;
		float p[3] = {cam[0] + rel[0], cam[1] + rel[1], cam[2] + rel[2]};
		static const float corners[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
		for (int c = 0; c < 4; c++) {
			float cx = corners[c][0], cy = corners[c][1];
			StarVert *v = &near_v.v[near_v.n++];
			v->x = p[0] + (view_r[0] * cx + view_u[0] * cy) * half;
			v->y = p[1] + (view_r[1] * cx + view_u[1] * cy) * half;
			v->z = p[2] + (view_r[2] * cx + view_u[2] * cy) * half;
			v->u = (cx + 1) / 2;
			v->v = (cy + 1) / 2;
			v->s = near_tw[i][0];
			v->t = near_tw[i][1];
			v->r = near_c[i][0];
			v->g = near_c[i][1];
			v->b = near_c[i][2];
			v->a = a;
		}
	}
	cost_mark();
	stars_send(&near_v, false);

	glMatrixMode(GL_PROJECTION);
	glLoadIdentity();
	{
		float top = .5f * tanf(fov * (float)M_PI / 360);
		glFrustum(-top * aspect, top * aspect, -top, top, .5f, 2000);
	}
	glMatrixMode(GL_MODELVIEW);
	GLfloat m[16] = {view_r[0], view_u[0], -f[0], 0, view_r[1], view_u[1], -f[1], 0,
			 view_r[2], view_u[2], -f[2], 0, 0, 0, 0, 1};
	glLoadMatrixf(m);

	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

	/* The Milky Way, and the dark sky round it: opaque, the first thing drawn. */
	glDisable(GL_BLEND);
	glBindTexture(GL_TEXTURE_2D, mw_tex);
	stars_bind(&band);
	for (int j = 0; j < BAND_ROWS - 1; j++)
		glDrawArrays(GL_QUAD_STRIP, j * (BAND_L + 1) * 2, (BAND_L + 1) * 2);
	glEnable(GL_BLEND);

	/* The stars twinkle: a second unit multiplies each by its place on the flicker
	 * texture, which slides along as time goes. */
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, twinkle_tex);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glMatrixMode(GL_TEXTURE);
	glLoadIdentity();
	glTranslatef((float)fmod(t * .045, 1.0), 0, 0);
	glMatrixMode(GL_MODELVIEW);
	glActiveTextureARB(GL_TEXTURE0_ARB);

	glBindTexture(GL_TEXTURE_2D, star_tex);
	stars_bind(&far);
	glDrawArrays(GL_QUADS, 0, far_n);

	/* The bright stars' glows and rays, and the Magellanic Clouds: no twinkling (a
	 * second texture costs as much again on the GeForce FX, and they're soft). */
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glDisable(GL_TEXTURE_2D);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	stars_bind(&glows);
	if (S.level >= 1) {
		glBindTexture(GL_TEXTURE_2D, glow_tex);
		glDrawArrays(GL_QUADS, 0, spikes_at);
		glBindTexture(GL_TEXTURE_2D, spike_tex);
		glDrawArrays(GL_QUADS, spikes_at, spikes_n);
	}
	glBindTexture(GL_TEXTURE_2D, glow_tex);
	glDrawArrays(GL_QUADS, clouds_at, clouds_n);

	/* The near stars, from where the eye is now. */
	if (near_v.n) {
		glActiveTextureARB(GL_TEXTURE1_ARB);
		glEnable(GL_TEXTURE_2D);
		glActiveTextureARB(GL_TEXTURE0_ARB);
		glTranslatef(-cam[0], -cam[1], -cam[2]);
		glBindTexture(GL_TEXTURE_2D, star_tex);
		stars_bind(&near_v);
		glDrawArrays(GL_QUADS, 0, near_v.n);
	}
	stars_unbind();
	glActiveTextureARB(GL_TEXTURE1_ARB);
	glDisable(GL_TEXTURE_2D);
	glMatrixMode(GL_TEXTURE);
	glLoadIdentity();
	glMatrixMode(GL_MODELVIEW);
	glActiveTextureARB(GL_TEXTURE0_ARB);
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
}

/* ---- Without OpenGL: the Cross and the Milky Way, still, drifting ---- */

/* Where direction d lands on a w x h picture looking along f (r, u: right and up). */
static bool project(const float d[3], const float f[3], const float r[3], const float u[3], float scale,
		    int w, int h, double *x, double *y)
{
	float z = d[0] * f[0] + d[1] * f[1] + d[2] * f[2];
	if (z < .1f)
		return false;
	*x = w / 2.0 + (d[0] * r[0] + d[1] * r[1] + d[2] * r[2]) / z * scale;
	*y = h / 2.0 - (d[0] * u[0] + d[1] * u[1] + d[2] * u[2]) / z * scale;
	return *x > -50 && *x < w + 50 && *y > -50 && *y < h + 50;
}

static void soft_paint(cairo_t *cr, int w, int h)
{
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	float e[3];
	radec(12.8333f, -62.5f, e);
	to_galactic(e, &coalsack_l, &coalsack_b);
	radec(10.75f, -59.87f, e);
	to_galactic(e, &carina_l, &carina_b);
	float f[3], up0[3] = {T[2][0], T[2][1], T[2][2]}, r[3], u[3];
	galactic(301, -2, f);
	cross(f, up0, r);
	normalise(r);
	cross(r, f, u);
	float scale = h / (2 * tanf(48 * (float)M_PI / 360));
	/* The Milky Way: soft patches along the band, each as bright as the band there. */
	cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
	for (float l = 230; l < 370; l += .9f)
		for (float b = -14; b <= 14; b += 1.8f) {
			float d[3], c[3];
			galactic(l, b + srand1() * .9f, d);
			double x, y;
			if (!project(d, f, r, u, scale, w, h, &x, &y))
				continue;
			milky_way_texel(fmodf(l, 360), b, c);
			double rad = scale * .028;
			cairo_pattern_t *p = cairo_pattern_create_radial(x, y, 0, x, y, rad);
			cairo_pattern_add_color_stop_rgba(p, 0, c[0], c[1], c[2], .16);
			cairo_pattern_add_color_stop_rgba(p, 1, c[0], c[1], c[2], 0);
			cairo_set_source(cr, p);
			cairo_arc(cr, x, y, rad, 0, 2 * M_PI);
			cairo_fill(cr);
			cairo_pattern_destroy(p);
		}
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	for (int i = 0; i < 1600; i++) {
		float d[3], col[3];
		if (i % 5 < 3)
			galactic(frand() * 360, (frand() + frand() + frand() - 1.5f) * 18, d);
		else {
			d[0] = srand1(), d[1] = srand1(), d[2] = srand1();
			normalise(d);
		}
		double x, y;
		if (!project(d, f, r, u, scale, w, h, &x, &y))
			continue;
		star_colour(col);
		float bright = .1f + .9f * powf(frand(), 5);
		cairo_set_source_rgba(cr, col[0], col[1], col[2], .3 + .7 * bright);
		cairo_arc(cr, x, y, .5 + 1.3 * bright, 0, 2 * M_PI);
		cairo_fill(cr);
	}
	for (int i = 0; i < NNAMED; i++) {
		float d[3];
		radec(NAMED[i].ra, NAMED[i].dec, d);
		double x, y;
		if (!project(d, f, r, u, scale, w, h, &x, &y))
			continue;
		float bright = clampf(powf(10, -.4f * (NAMED[i].mag - 1.0f)), .15f, 3);
		const float *c = NAMED[i].col;
		double rad = 6 + 8 * sqrt(bright);
		cairo_pattern_t *p = cairo_pattern_create_radial(x, y, 0, x, y, rad);
		cairo_pattern_add_color_stop_rgba(p, 0, 1, 1, 1, 1);
		cairo_pattern_add_color_stop_rgba(p, .15, c[0], c[1], c[2], .8);
		cairo_pattern_add_color_stop_rgba(p, 1, c[0], c[1], c[2], 0);
		cairo_set_source(cr, p);
		cairo_arc(cr, x, y, rad, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_pattern_destroy(p);
	}
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "southern-cross",
		.title = "Southern Cross",
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_paint = soft_paint,
	};
	return saver_main(&info, argc, argv);
}
