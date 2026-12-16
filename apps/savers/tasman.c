/* Tasman: the sea at first light, in the colours of G4 Linux's Tasman wallpaper. A
 * long, gentle swell rolls in under a pale sky; the sun has just cleared the horizon,
 * and its light glints in a path across the water. Each time it begins it's dawn, and
 * over the first couple of minutes the light comes up to morning.
 *
 * What a 2003 graphics chip does well, and nothing more: the sea is a grid of
 * vertices whose heights and colours are worked out here each frame (five waves, the
 * sky's reflection, the sun's), with two layers of ripples on top that are only
 * textures sliding over each other (the texture combiners add them in, no shaders);
 * the glints are small sprites, added; the sky is a dome of coloured vertices, the
 * clouds a texture drifting across a plane, the haze OpenGL's fog.
 *
 *   tasman --window 0xID   (the lock screen)       tasman --test   (to try it)
 *
 * Its setting, in ~/.config/g4linux/lock:
 *   tasman.speed=1         how fast the sea moves: 0.25 to 4 */
#include "saver.h"

#include <math.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#define COLS 60
#define ROWS 46
#define NWAVES 6
#define MAX_GLINTS 900
#define DOME_AZ 28
#define DOME_EL 10
#define SKY_R 900.0f

typedef struct {
	float dx, dz;           /* which way it travels */
	float k, w, a, ph;      /* wavenumber, angular speed, height, phase */
	float len;
} Wave;

static Wave waves[NWAVES];
static float grid_x[ROWS][COLS], grid_z[ROWS];
static float fade[ROWS][NWAVES];        /* small waves fade out far away (no shimmer) */
/* The sea's vertices: where, and the colour (its ripples' texture places are made by
 * the chip from where, with texgen). Drawn as strips, row by row. */
typedef struct {
	float x, y, z, r, g, b;
} SeaVert;
static SeaVert grid[ROWS][COLS], *strips;
static unsigned sea_vbo;
static Batch sky, fx;
static unsigned ripple_tex, cloud_tex, glow_tex, glint_tex;
static float glint_x[MAX_GLINTS], glint_z[MAX_GLINTS], glint_ph[MAX_GLINTS], glint_w[MAX_GLINTS];
static int nglints;
static float aspect = 4.0f / 3, fovy = 42;
static float cam_y = 2.2f, cam_pitch = -3, cam_roll;
static float sun[3];                    /* towards the sun */

/* ---- Colours: the wallpaper's, at dawn and in the morning ---- */

typedef struct {
	float zenith[3], upper[3], horizon[3], haze[3], warm[3];
	float deep[3], body[3], crest[3];
	float sun_el, light, glow;
} Sky;

static const Sky DAWN = {
	{.10f, .17f, .40f}, {.32f, .42f, .66f}, {.86f, .76f, .74f}, {.80f, .74f, .76f}, {1.0f, .74f, .52f},
	{.02f, .07f, .22f}, {.05f, .20f, .46f}, {.20f, .45f, .62f}, 1.2f, .78f, 1,
};
static const Sky MORNING = {
	{.17f, .36f, .76f}, {.36f, .58f, .88f}, {.82f, .89f, .96f}, {.76f, .85f, .94f}, {1.0f, .93f, .82f},
	{.02f, .12f, .44f}, {.05f, .30f, .74f}, {.25f, .66f, .90f}, 6.0f, 1.0f, .35f,
};
static Sky now_sky;

static void mix3(const float a[3], const float b[3], float t, float out[3])
{
	for (int i = 0; i < 3; i++)
		out[i] = a[i] + (b[i] - a[i]) * t;
}

static void set_light(double t)
{
	/* Dawn to morning over two minutes, from the moment it begins. */
	float d = smooth((float)t / 130);
	const float *a = &DAWN.zenith[0], *b = &MORNING.zenith[0];
	float *o = &now_sky.zenith[0];
	for (unsigned i = 0; i < sizeof(Sky) / sizeof(float); i++)
		o[i] = a[i] + (b[i] - a[i]) * d;
	float el = now_sky.sun_el * (float)M_PI / 180, az = .26f;
	sun[0] = sinf(az) * cosf(el);
	sun[1] = sinf(el);
	sun[2] = -cosf(az) * cosf(el);
}

/* The sky's colour looking along d (a unit vector). */
static void sky_colour(const float d[3], float out[3])
{
	float el = d[1];
	if (el < 0)
		el = 0;
	float c[3];
	if (el < .12f)
		mix3(now_sky.horizon, now_sky.upper, smooth(el / .12f), c);
	else
		mix3(now_sky.upper, now_sky.zenith, smooth((el - .12f) / .6f), c);
	/* Warmer towards the sun, low down. */
	float toward = d[0] * sun[0] + d[2] * sun[2];
	float warm = toward > 0 ? toward * toward * toward * toward : 0;
	warm *= (1 - smooth(el / .35f)) * .75f;
	mix3(c, now_sky.warm, warm, out);
}

/* A fast sine and cosine, from a table: the sea needs some thirty thousand a frame. */
#define TABLE 4096
static float sine[TABLE + 1];

static void make_table(void)
{
	for (int i = 0; i <= TABLE; i++)
		sine[i] = sinf(i * 2 * (float)M_PI / TABLE);
}

static inline void sin_cos(float th, float *s, float *c)
{
	float f = th * (TABLE / (2 * (float)M_PI));
	f -= floorf(f / TABLE) * TABLE;
	int i = (int)f;
	if (i >= TABLE)
		i = TABLE - 1;
	float k = f - i;
	*s = sine[i] + (sine[i + 1] - sine[i]) * k;
	int j = (i + TABLE / 4) % TABLE;
	*c = sine[j] + (sine[j + 1] - sine[j]) * k;
}

/* ---- The sea ---- */

static void make_waves(void)
{
	/* wavelength (m), height (m), direction (degrees from straight towards us) */
	static const float spec[NWAVES][3] = {
		{58, 1.0f, 8}, {33, .36f, -24}, {17, .13f, 31}, {9, .055f, -48}, {5.2f, .03f, 62}, {3.1f, .016f, -15},
	};
	for (int i = 0; i < NWAVES; i++) {
		Wave *w = &waves[i];
		float ang = spec[i][2] * (float)M_PI / 180;
		w->len = spec[i][0];
		w->k = 2 * (float)M_PI / w->len;
		w->w = sqrtf(9.81f * w->k);     /* deep water: the long ones run fastest */
		w->a = spec[i][1];
		w->dx = sinf(ang);
		w->dz = cosf(ang);              /* +z: towards the camera */
		w->ph = frand() * 6.283f;
	}
}

/* Height and slope of the sea at x, z; f scales each wave (NULL: all of them). */
static void sea_at(float x, float z, float t, const float *f, float *h, float *sx, float *sz)
{
	float hh = 0, gx = 0, gz = 0;
	for (int i = 0; i < NWAVES; i++) {
		const Wave *w = &waves[i];
		float a = w->a * (f ? f[i] : 1);
		if (a <= 0)
			continue;
		float th = w->k * (w->dx * x + w->dz * z) - w->w * t + w->ph, s, c;
		sin_cos(th, &s, &c);
		/* A little sharper at the crest, flatter in the trough. */
		hh += a * (s + .18f * (1 - c * c) - .09f);
		float d = a * w->k * (c + .36f * s * c);
		gx += d * w->dx;
		gz += d * w->dz;
	}
	*h = hh;
	*sx = gx;
	*sz = gz;
}

static void make_grid(void)
{
	/* Rows from just in front to the horizon, closer together near; each as wide as
	 * the view there, with room for the camera's roll. */
	float tanx = tanf(fovy * (float)M_PI / 360) * aspect * 1.25f;
	for (int r = 0; r < ROWS; r++) {
		float f = (float)r / (ROWS - 1);
		float d = 3 * powf(1000 / 3.0f, powf(f, 1.15f));
		grid_z[r] = -d;
		float half = d * tanx + 3;
		for (int c = 0; c < COLS; c++)
			grid_x[r][c] = -half + 2 * half * c / (COLS - 1);
		/* The grid's spacing here: a wave much shorter than four of them would only
		 * shimmer, so it fades out. */
		float spacing = fmaxf(2 * half / (COLS - 1), r ? d + grid_z[r - 1] : 0);
		for (int i = 0; i < NWAVES; i++)
			fade[r][i] = 1 - smooth((spacing * 3.5f - waves[i].len) / (waves[i].len * 1.5f));
	}
}

static inline float pow2n(float x, int n)       /* x to the power 2^n */
{
	while (n--)
		x *= x;
	return x;
}

static void build_sea(float t)
{
	for (int r = 0; r < ROWS; r++) {
		float z = grid_z[r];
		for (int c = 0; c < COLS; c++) {
			float x = grid_x[r][c], h, sx, sz;
			sea_at(x, z, t, fade[r], &h, &sx, &sz);
			float n[3] = {-sx, 1, -sz};
			float nl = 1 / sqrtf(n[0] * n[0] + 1 + n[2] * n[2]);
			n[0] *= nl;
			n[1] *= nl;
			n[2] *= nl;
			float e[3] = {-x, cam_y - h, -z};       /* towards the eye */
			float el = 1 / sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
			e[0] *= el;
			e[1] *= el;
			e[2] *= el;
			float ndote = fmaxf(n[0] * e[0] + n[1] * e[1] + n[2] * e[2], 0);
			float refl[3];
			for (int k = 0; k < 3; k++)
				refl[k] = 2 * ndote * n[k] - e[k];
			if (refl[1] < .01f)
				refl[1] = .01f;
			/* How much is the sky's reflection (Fresnel's rule, roughly), how much the
			 * water's own colour, lit through the crests. */
			float m = 1 - ndote;
			float fres = .04f + .7f * m * m * m;
			float skyc[3], body[3];
			sky_colour(refl, skyc);
			float lift = clampf(.4f + h * .55f + sz * 2.2f, 0, 1);
			mix3(now_sky.deep, now_sky.body, smooth(lift * 1.3f), body);
			if (lift > .62f)
				mix3(body, now_sky.crest, smooth((lift - .62f) * 2.6f), body);
			float col[3];
			mix3(body, skyc, fres, col);
			/* The sun, low, in a broad sheen and a bright path. */
			float rs = fmaxf(refl[0] * sun[0] + refl[1] * sun[1] + refl[2] * sun[2], 0);
			float spec = (pow2n(rs, 9) * 1.1f + pow2n(rs, 5) * .14f) * (.55f + .45f * now_sky.glow);
			for (int k = 0; k < 3; k++)
				col[k] = fminf(col[k] * now_sky.light + spec * now_sky.warm[k], 1);
			grid[r][c] = (SeaVert){x, h, z, col[0], col[1], col[2]};
		}
	}
	/* Row by row, as strips (no index arrays: plain arrays of floats are what the
	 * GeForce reads best, big-endian). */
	SeaVert *o = strips;
	for (int r = 0; r < ROWS - 1; r++)
		for (int c = 0; c < COLS; c++) {
			*o++ = grid[r][c];
			*o++ = grid[r + 1][c];
		}
	if (sea_vbo) {
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, sea_vbo);
		glBufferDataARB(GL_ARRAY_BUFFER_ARB, sizeof(SeaVert) * (ROWS - 1) * COLS * 2, strips, GL_STREAM_DRAW_ARB);
		glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
	}
}

/* The glints: points that ride the waves, flashing as a facet turns to the sun. */
static void place_glints(void)
{
	nglints = S.detail == 0 ? MAX_GLINTS / 2 : MAX_GLINTS;
	float az = .26f;
	for (int i = 0; i < nglints; i++) {
		float d = 3.5f * powf(260 / 3.5f, frand());
		float spread = i % 3 ? .07f + .05f * frand() : .5f;        /* most in the path */
		float a = az + srand1() * spread * (1 + 2.5f / d);
		glint_x[i] = sinf(a) * d;
		glint_z[i] = -cosf(a) * d;
		glint_ph[i] = frand() * 6.283f;
		glint_w[i] = 1.5f + frand() * 3;
	}
}

static int build_glints(float t)
{
	int n = 0;
	int limit = S.strain >= 2 ? nglints / 2 : nglints;
	for (int i = 0; i < limit; i++) {
		float x = glint_x[i], z = glint_z[i], h, sx, sz;
		sea_at(x, z, t, NULL, &h, &sx, &sz);
		/* Each a tiny facet of its own, rocking. */
		sx += .1f * sinf(t * glint_w[i] + glint_ph[i]);
		sz += .1f * cosf(t * glint_w[i] * .8f + glint_ph[i] * 1.3f);
		float nl = 1 / sqrtf(sx * sx + 1 + sz * sz);
		float nn[3] = {-sx * nl, nl, -sz * nl};
		float e[3] = {-x, cam_y - h, -z};
		float d = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
		e[0] /= d;
		e[1] /= d;
		e[2] /= d;
		float ne = nn[0] * e[0] + nn[1] * e[1] + nn[2] * e[2];
		float rs = 0;
		for (int k = 0; k < 3; k++)
			rs += (2 * ne * nn[k] - e[k]) * sun[k];
		if (rs < .97f)
			continue;
		float b = pow2n(rs, 8) * 1.6f * now_sky.light;
		if (b < .03f)
			continue;
		float fog = 1 - smooth((d - 120) / 400);
		Vert *q = batch_add(&fx, 4);
		if (!q)
			break;
		float half = d * .0042f * (fovy / 42) * (.7f + .6f * b);
		const float *w = now_sky.warm;
		sprite(q, x, h + .02f, z, AXIS_X, AXIS_Y, half, .8f + .2f * w[0], .8f + .2f * w[1], .8f + .2f * w[2],
		       fminf(b, 1) * fog);
		n += 4;
	}
	return n;
}

/* ---- The sky ---- */

static void build_sky(void)
{
	batch_clear(&sky);
	/* A half dome in front: rings of colour from below the horizon to overhead. */
	static const float els[DOME_EL] = {-12, -1, 1.5f, 4, 8, 14, 22, 34, 52, 90};
	for (int e = 0; e < DOME_EL - 1; e++) {
		Vert *v = batch_add(&sky, DOME_AZ * 2);
		if (!v)
			return;
		for (int a = 0; a < DOME_AZ; a++) {
			float az = ((float)a / (DOME_AZ - 1) - .5f) * 3.6f;
			for (int k = 0; k < 2; k++) {
				float el = els[e + k] * (float)M_PI / 180;
				float d[3] = {sinf(az) * cosf(el), sinf(el), -cosf(az) * cosf(el)};
				float c[3];
				if (el < 0)
					memcpy(c, now_sky.haze, sizeof c);
				else
					sky_colour(d, c);
				v[a * 2 + k] = (Vert){d[0] * SKY_R, d[1] * SKY_R, d[2] * SKY_R, 0, 0, c[0], c[1], c[2], 1};
			}
		}
	}
}

/* The clouds: a plane high up, its texture drifting. Returns the vertices made. */
static int build_clouds(float t)
{
	enum { N = 10 };
	int start = fx.n;
	Vert *v = batch_add(&fx, (N - 1) * N * 2);
	if (!v)
		return 0;
	float drift = t * .0016f;
	int k = 0;
	for (int r = 0; r < N - 1; r++)
		for (int c = 0; c < N; c++)
			for (int j = 0; j < 2; j++) {
				float fz = (float)(r + j) / (N - 1), fx_ = (float)c / (N - 1);
				float z = -40 - 3000 * fz * fz, x = (fx_ - .5f) * (400 + 5000 * fz);
				float y = 260;
				float dir[3] = {x, y - cam_y, z};
				float l = sqrtf(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
				for (int i = 0; i < 3; i++)
					dir[i] /= l;
				/* Lit from the sun's side; thinning to nothing at the horizon. */
				float toward = fmaxf(0, dir[0] * sun[0] + dir[2] * sun[2]);
				float col[3];
				mix3((float[3]){.95f, .96f, 1}, now_sky.warm, toward * toward * .8f, col);
				float a = smooth((dir[1] - .02f) * 12) * (.55f + .2f * now_sky.light);
				v[k++] = (Vert){x, y, z, x * .0009f + drift, z * .0009f + drift * .3f, col[0], col[1], col[2], a};
			}
	return fx.n - start;
}

/* ---- Start ---- */

static bool start(void)
{
	if (S.units < 2 || !S.combine)
		return false;
	make_waves();
	set_light(0);
	/* The ripples: soft lumps of light and shade, centred on mid grey (added in, so
	 * grey changes nothing; far away they blur to grey and vanish). */
	enum { RT = 256 };
	unsigned char *px = malloc(RT * RT * 4);
	if (!px)
		return false;
	for (int y = 0; y < RT; y++)
		for (int x = 0; x < RT; x++) {
			float n = fbm2(x / 16.0f, y / 16.0f, 4, RT / 16);
			float ridge = 1 - fabsf(fbm2(x / 16.0f + 7, y / 10.67f, 3, 16));
			px[y * RT + x] = (unsigned char)lrintf(clampf(.5f + n * .085f + (ridge - .55f) * .07f, 0, 1) * 255);
		}
	ripple_tex = tex_make(RT, RT, GL_LUMINANCE, px, TEX_REPEAT | TEX_MIPMAP);
	/* Clouds: wisps, as alpha. */
	for (int y = 0; y < RT; y++)
		for (int x = 0; x < RT; x++) {
			float n = fbm2(x / 64.0f, y / 32.0f, 5, 4) * .5f + .5f;
			float a = smooth((n - .5f) * 3.2f) * .85f;
			px[(y * RT + x) * 2] = 255;
			px[(y * RT + x) * 2 + 1] = (unsigned char)lrintf(a * 255);
		}
	cloud_tex = tex_make(RT, RT, GL_LUMINANCE_ALPHA, px, TEX_REPEAT | TEX_MIPMAP);
	/* A glint: a bright point with four short rays. */
	enum { GT = 32 };
	for (int y = 0; y < GT; y++)
		for (int x = 0; x < GT; x++) {
			float dx = (x + .5f) / GT * 2 - 1, dy = (y + .5f) / GT * 2 - 1, r2 = dx * dx + dy * dy;
			float core = expf(-r2 * 30), rays = expf(-dx * dx * 400) * (1 - fabsf(dy)) + expf(-dy * dy * 400) * (1 - fabsf(dx));
			float a = r2 >= 1 ? 0 : fminf(1, core + rays * .55f + expf(-r2 * 6) * .25f) * (1 - r2);
			px[y * GT + x] = (unsigned char)lrintf(clampf(a, 0, 1) * 255);
		}
	glint_tex = tex_make(GT, GT, GL_ALPHA, px, TEX_MIPMAP);
	free(px);
	glow_tex = tex_glow(64, .6f);
	make_table();
	strips = malloc(sizeof *strips * (ROWS - 1) * COLS * 2);
	if (!strips)
		return false;
	if (S.vbo)
		glGenBuffersARB(1, &sea_vbo);
	batch_init(&sky, (DOME_EL - 1) * DOME_AZ * 2);
	batch_init(&fx, MAX_GLINTS * 4 + 400 + 64);
	place_glints();
	glShadeModel(GL_SMOOTH);
	glDisable(GL_LIGHTING);
	glDisable(GL_CULL_FACE);
	glFogi(GL_FOG_MODE, GL_LINEAR);
	glFogf(GL_FOG_START, 60);
	glFogf(GL_FOG_END, 900);
	glHint(GL_FOG_HINT, GL_NICEST);
	return true;
}

static void resize(int w, int h)
{
	glViewport(0, 0, w, h);
	aspect = (float)w / (h ? h : 1);
	/* Wide screens see more sideways, not less up and down. */
	fovy = aspect > 1.5f ? 38 : 42;
	perspective(fovy, aspect, .5, 1400);
	make_grid();
}

static void texture_unit(int unit, unsigned tex, float sx, float sy, float rot, float tx, float ty)
{
	glActiveTextureARB(GL_TEXTURE0_ARB + unit);
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, tex);
	glMatrixMode(GL_TEXTURE);
	glLoadIdentity();
	glTranslatef(tx, ty, 0);
	glRotatef(rot, 0, 0, 1);
	glScalef(sx, sy, 1);
	glMatrixMode(GL_MODELVIEW);
}

static void draw(double t, double dt)
{
	(void)dt;
	set_light(t);
	float st = (float)t;
	/* The camera rides the swell, a moment behind it. */
	float h, sx, sz;
	sea_at(0, -1, st, NULL, &h, &sx, &sz);
	cam_y = 3.1f + h * .7f;
	cam_pitch = -2.6f + atanf(sz) * 18;
	cam_roll = atanf(sx) * 22 + .6f * sinf(st * .23f);

	build_sky();
	build_sea(st);
	batch_clear(&fx);
	int glints_n = build_glints(st);
	int clouds_at = fx.n, clouds_n = build_clouds(st);
	int sun_at = fx.n;
	{
		float d[3] = {sun[0] * (SKY_R - 30), sun[1] * (SKY_R - 30), sun[2] * (SKY_R - 30)};
		const float *w = now_sky.warm;
		/* Right and up, square to the line of sight to the sun. */
		float right[3] = {-sun[2], 0, sun[0]}, rl = sqrtf(sun[0] * sun[0] + sun[2] * sun[2]);
		right[0] /= rl;
		right[2] /= rl;
		float up[3] = {-right[2] * sun[1], right[2] * sun[0] - right[0] * sun[2], right[0] * sun[1]};
		Vert *q = batch_add(&fx, 12);
		if (q) {
			float g = now_sky.glow;
			sprite(q, d[0], d[1], d[2], right, up, 250, w[0], w[1], w[2], .3f * g);
			sprite(q + 4, d[0], d[1], d[2], right, up, 70, w[0], w[1] * .98f, w[2] * .95f, .1f + .5f * g);
			sprite(q + 8, d[0], d[1], d[2], right, up, 13, 1, 1, .97f, 1);
		}
	}
	cost_mark();
	batch_send(&sky);
	batch_send(&fx);

	glMatrixMode(GL_MODELVIEW);
	glLoadIdentity();
	glRotatef(-cam_roll, 0, 0, 1);
	glRotatef(-cam_pitch, 1, 0, 0);

	/* The sky, then the sun's glow on it. (No clearing: the dome covers it all.) */
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_FOG);
	glDisable(GL_TEXTURE_2D);
	batch_bind(&sky, 0);
	for (int e = 0; e < DOME_EL - 1; e++)
		glDrawArrays(GL_QUAD_STRIP, e * DOME_AZ * 2, DOME_AZ * 2);
	batch_unbind(0);

	batch_bind(&fx, 1);
	glEnable(GL_BLEND);
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);
	glBindTexture(GL_TEXTURE_2D, glow_tex);
	glDrawArrays(GL_QUADS, sun_at, 12);

	/* Clouds over it, then everything else from where the eye is. */
	glTranslatef(0, -cam_y, 0);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glBindTexture(GL_TEXTURE_2D, cloud_tex);
	for (int r = 0; r < 9; r++)
		glDrawArrays(GL_QUAD_STRIP, clouds_at + r * 20, 20);
	(void)clouds_n;
	batch_unbind(1);

	/* The sea: its own colours, and two layers of ripples sliding across each other,
	 * each added in (ADD_SIGNED: mid grey adds nothing), then the haze. */
	glDisable(GL_BLEND);
	glEnable(GL_FOG);
	float haze[4] = {now_sky.haze[0], now_sky.haze[1], now_sky.haze[2], 1};
	glFogfv(GL_FOG_COLOR, haze);
	texture_unit(0, ripple_tex, 1, 1, 0, st * .013f, st * .031f);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PRIMARY_COLOR_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
	glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
	glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
	texture_unit(1, ripple_tex, 2.3f, 2.3f, 37, -st * .021f, st * .017f);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_COMBINE_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_COMBINE_RGB_ARB, GL_ADD_SIGNED_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE0_RGB_ARB, GL_PREVIOUS_ARB);
	glTexEnvi(GL_TEXTURE_ENV, GL_SOURCE1_RGB_ARB, GL_TEXTURE);
	glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND0_RGB_ARB, GL_SRC_COLOR);
	glTexEnvi(GL_TEXTURE_ENV, GL_OPERAND1_RGB_ARB, GL_SRC_COLOR);
	{
		/* The ripples' places: from where on the sea, by the chip (texgen). */
		static const GLfloat ps[4] = {.19f, 0, 0, 0}, pt[4] = {0, 0, .19f, 0};
		for (int u = 0; u < 2; u++) {
			glActiveTextureARB(GL_TEXTURE0_ARB + u);
			glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
			glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
			glTexGenfv(GL_S, GL_OBJECT_PLANE, ps);
			glTexGenfv(GL_T, GL_OBJECT_PLANE, pt);
			glEnable(GL_TEXTURE_GEN_S);
			glEnable(GL_TEXTURE_GEN_T);
		}
		const char *base = sea_vbo ? NULL : (const char *)strips;
		if (sea_vbo)
			glBindBufferARB(GL_ARRAY_BUFFER_ARB, sea_vbo);
		glVertexPointer(3, GL_FLOAT, sizeof(SeaVert), base + offsetof(SeaVert, x));
		glColorPointer(3, GL_FLOAT, sizeof(SeaVert), base + offsetof(SeaVert, r));
		glEnableClientState(GL_VERTEX_ARRAY);
		glEnableClientState(GL_COLOR_ARRAY);
		if (sea_vbo)
			glBindBufferARB(GL_ARRAY_BUFFER_ARB, 0);
		for (int r = 0; r < ROWS - 1; r++)
			glDrawArrays(GL_QUAD_STRIP, r * COLS * 2, COLS * 2);
		glDisableClientState(GL_COLOR_ARRAY);
		glDisableClientState(GL_VERTEX_ARRAY);
		/* Both units back as they were: no texgen, no texture matrix, modulate;
		 * the second off. */
		for (int u = 1; u >= 0; u--) {
			glActiveTextureARB(GL_TEXTURE0_ARB + u);
			glDisable(GL_TEXTURE_GEN_S);
			glDisable(GL_TEXTURE_GEN_T);
			glMatrixMode(GL_TEXTURE);
			glLoadIdentity();
			glMatrixMode(GL_MODELVIEW);
			glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
			if (u)
				glDisable(GL_TEXTURE_2D);
		}
	}

	/* The glints, added on top. */
	glDisable(GL_FOG);
	if (glints_n) {
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE);
		glBindTexture(GL_TEXTURE_2D, glint_tex);
		batch_bind(&fx, 1);
		glDrawArrays(GL_QUADS, 0, glints_n);
		batch_unbind(1);
	}
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
}

/* ---- Without OpenGL: a still of the sea, drifting ---- */

static void soft_paint(cairo_t *cr, int w, int h)
{
	set_light(300);
	double hz = h * .46;
	cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, 0, hz);
	cairo_pattern_add_color_stop_rgb(p, 0, MORNING.zenith[0], MORNING.zenith[1], MORNING.zenith[2]);
	cairo_pattern_add_color_stop_rgb(p, .7, MORNING.upper[0], MORNING.upper[1], MORNING.upper[2]);
	cairo_pattern_add_color_stop_rgb(p, 1, MORNING.horizon[0], MORNING.horizon[1], MORNING.horizon[2]);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
	p = cairo_pattern_create_linear(0, hz, 0, h);
	cairo_pattern_add_color_stop_rgb(p, 0, MORNING.haze[0] * .8, MORNING.haze[1] * .85, MORNING.haze[2]);
	cairo_pattern_add_color_stop_rgb(p, .08, MORNING.body[0], MORNING.body[1], MORNING.body[2]);
	cairo_pattern_add_color_stop_rgb(p, 1, MORNING.deep[0], MORNING.deep[1], MORNING.deep[2]);
	cairo_set_source(cr, p);
	cairo_rectangle(cr, 0, hz, w, h - hz);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	/* The sun's glow and its path on the water. */
	double sx = w * .62;
	p = cairo_pattern_create_radial(sx, hz, 0, sx, hz, h * .3);
	cairo_pattern_add_color_stop_rgba(p, 0, 1, .97, .9, .9);
	cairo_pattern_add_color_stop_rgba(p, .08, 1, .93, .82, .5);
	cairo_pattern_add_color_stop_rgba(p, 1, 1, .93, .82, 0);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
	/* Bands of swell, lighter on their faces. */
	for (int i = 0; i < 14; i++) {
		double f = i / 14.0, y = hz + (h - hz) * f * f + 4, a = .05 + .1 * f;
		cairo_move_to(cr, 0, y);
		for (int x = 0; x <= w; x += 16)
			cairo_line_to(cr, x, y + sin(x * (.004 + .002 * i) + i * 1.7) * (2 + 18 * f * f));
		cairo_set_source_rgba(cr, MORNING.crest[0], MORNING.crest[1], MORNING.crest[2], a);
		cairo_set_line_width(cr, 2 + 10 * f * f);
		cairo_stroke(cr);
	}
	for (int i = 0; i < 500; i++) {
		double f = frand(), y = hz + 2 + (h - hz) * f * f * .9, x = sx + srand1() * (6 + 120 * f * f) * (1 + frand());
		double r = .6 + 2.2 * f * frand();
		cairo_arc(cr, x, y, r, 0, 2 * M_PI);
		cairo_set_source_rgba(cr, 1, .96, .88, .25 + .6 * frand());
		cairo_fill(cr);
	}
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "tasman",
		.title = "Tasman",
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_paint = soft_paint,
	};
	return saver_main(&info, argc, argv);
}
