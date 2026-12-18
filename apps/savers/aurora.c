/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Aurora: G4 Linux's headline screen saver. Streams of coloured light swirl through
 * the dark, each a glowing ribbon that folds as it turns and sheds sparks that drift
 * and fade; behind them, curtains of the aurora australis ripple: green at their
 * sharp lower edge, rising through teal and violet into pink.
 *
 * Light on black, as a GeForce FX or Radeon of 2003 does it: soft glow sprites and
 * ribbons, a few thousand of them a frame, from one buffer of vertices sent to the
 * chip once a frame. The far curtain, stretched to the screen's edges, is drawn first
 * and opaque, so the screen is never cleared (on the 12-inch's GeForce a clear costs a
 * quarter of a frame); everything else is added to it.
 *
 *   aurora --window 0xID   (the lock screen)       aurora --test   (to try it)
 *
 * Its settings, in ~/.config/g4linux/lock:
 *   aurora.speed=1         how fast it moves: 0.25 to 4
 *   aurora.streams=5       how many streams: 1 to 8
 *   aurora.curtains=yes    the curtains behind (no: streams alone, on black) */
#include "saver.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STREAMS 8
#define TRAIL 72                /* the points of a stream's ribbon, a thirtieth of a second apart */
#define MAX_SPARKS 2400
#define CURTAIN_COLS 96
#define STEP (1.0f / 60)        /* the simulation's step */

/* The aurora australis: green, teal, a little blue, violet, pink, and round again. */
static const float AURORA[][3] = {
	{.10f, 1.00f, .45f}, {.05f, .90f, .72f}, {.15f, .60f, 1.00f},
	{.58f, .32f, 1.00f}, {1.00f, .32f, .74f}, {.62f, .28f, .98f}, {.08f, .82f, .80f},
};
#define NCOLOURS ((int)(sizeof AURORA / sizeof *AURORA))

typedef struct {
	float p[3], v[3];
	float hue;
	float freq[3], phase[3], amp[3];
	float trail[TRAIL][3];
	int count;
	float emit;
	float twist;
	int steps;
} Stream;

typedef struct {
	float p[3], v[3];
	float drift[3];         /* the swirl's wandering part where it is (worked out now and then) */
	float age, life, size, hue, bright;
} Spark;

static Stream streams[MAX_STREAMS];
static int nstreams;
static Spark sparks[MAX_SPARKS];
static int nsparks;
static float spark_rate;
static bool curtains = true;
static Batch batch;
static unsigned glow_tex, rays_tex;
static float aspect = 4.0f / 3;
static double sim_t, sim_left;

static void colour_at(float hue, float out[3]) { palette(AURORA, NCOLOURS, hue, out); }

static void cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

static float normalise(float v[3])
{
	float l2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
	if (l2 < 1e-12f)
		return 0;
	float k = inv_sqrt(l2);
	v[0] *= k;
	v[1] *= k;
	v[2] *= k;
	return l2 * k;
}

/* The swirl that carries everything round: turning about an axis that itself turns
 * slowly, plus a gentle lift and sway, so no two minutes look alike. (Its axis and
 * middle change only with time: worked out once a step, not for each spark.) */
static float swirl_ax[3], swirl_c[3], swirl_s;
static double swirl_t;

static void swirl_step(double t)
{
	swirl_ax[0] = sinf(t * .071f) * .5f;
	swirl_ax[1] = 1;
	swirl_ax[2] = cosf(t * .053f) * .6f;
	normalise(swirl_ax);
	swirl_c[0] = sinf(t * .11f) * 1.5f;
	swirl_c[1] = cosf(t * .083f) * .8f;
	swirl_c[2] = -9;
	swirl_s = .55f + .25f * sinf(t * .13f);
	swirl_t = t * .2;
}

/* Its wandering part, from smooth noise: the costly part. */
static void swirl_drift(const float p[3], float out[3])
{
	float tt = (float)swirl_t;
	out[0] = noise3(p[0] * .4f, p[1] * .4f, tt) * .6f;
	out[1] = noise3(p[1] * .4f + 31, p[2] * .4f, tt) * .6f;
	out[2] = noise3(p[2] * .4f + 57, p[0] * .4f, tt) * .4f;
}

/* The turning, plus a wandering part already worked out. */
static void swirl_with(const float p[3], const float drift[3], float out[3])
{
	float d[3] = {p[0] - swirl_c[0], p[1] - swirl_c[1], p[2] - swirl_c[2]};
	float r[3];
	cross(swirl_ax, d, r);
	for (int k = 0; k < 3; k++)
		out[k] = r[k] * swirl_s + drift[k];
}

static void swirl(const float p[3], float out[3])
{
	float drift[3];
	swirl_drift(p, drift);
	swirl_with(p, drift, out);
}

static void stream_target(const Stream *s, double t, float out[3])
{
	for (int k = 0; k < 3; k++)
		out[k] = s->amp[k] * sinf(t * s->freq[k] + s->phase[k]) +
			 s->amp[k] * .35f * sinf(t * s->freq[k] * 2.3f + s->phase[k] * 1.7f);
	out[2] -= 9;
}

static void new_stream(Stream *s, int i)
{
	memset(s, 0, sizeof *s);
	s->hue = (float)i / nstreams + frand() * .1f;
	for (int k = 0; k < 3; k++) {
		s->freq[k] = .12f + frand() * .22f;
		s->phase[k] = frand() * 6.283f;
	}
	s->amp[0] = 3.0f * aspect / (4.0f / 3);
	s->amp[1] = 1.9f;
	s->amp[2] = 2.0f;
	stream_target(s, 0, s->p);
	s->twist = frand() * 6.283f;
}

static void add_spark(const Stream *s)
{
	if (nsparks >= MAX_SPARKS)
		return;
	Spark *k = &sparks[nsparks++];
	float d[3] = {srand1(), srand1(), srand1()};
	normalise(d);
	float spread = .25f + frand() * .45f;
	for (int c = 0; c < 3; c++) {
		k->p[c] = s->p[c] + d[c] * .05f;
		k->v[c] = s->v[c] * .3f + d[c] * spread;
	}
	k->age = 0;
	k->life = 1.8f + frand() * 2.2f;
	k->size = .035f + frand() * .055f;
	k->hue = s->hue + srand1() * .04f;
	k->bright = .45f + frand() * .55f;
	swirl_drift(k->p, k->drift);
}

static void step(float h)
{
	static int steps;
	sim_t += h;
	swirl_step(sim_t);
	for (int i = 0; i < nstreams; i++) {
		Stream *s = &streams[i];
		float tg[3], sw[3];
		stream_target(s, sim_t, tg);
		swirl(s->p, sw);
		/* Kept in view: pushed back as it nears the edges, or comes too close. */
		float depth = fmaxf(-s->p[2], 1);
		float lim[3] = {.72f * .414f * depth * aspect, .68f * .414f * depth, 0};
		float back[3] = {0, 0, 0};
		for (int k = 0; k < 2; k++) {
			float over = fabsf(s->p[k]) - lim[k];
			if (over > 0)
				back[k] = -copysignf(over * 4, s->p[k]);
		}
		if (s->p[2] > -6.5f)
			back[2] = (-6.5f - s->p[2]) * 4;
		else if (s->p[2] < -13)
			back[2] = (-13 - s->p[2]) * 4;
		for (int k = 0; k < 3; k++) {
			float a = (tg[k] - s->p[k]) * 1.1f + sw[k] * 1.4f - s->v[k] * .7f + back[k];
			s->v[k] += a * h;
			s->p[k] += s->v[k] * h;
		}
		s->hue += h * .012f;
		s->twist += h * (.6f + .4f * sinf(sim_t * .2f + i));
		/* Its ribbon: a point every other step. */
		if (++s->steps % 2 == 0) {
			memmove(s->trail[1], s->trail[0], sizeof(float[3]) * (TRAIL - 1));
			memcpy(s->trail[0], s->p, sizeof s->p);
			if (s->count < TRAIL)
				s->count++;
		}
		/* Sparks, more of them the faster it goes. */
		float v2 = s->v[0] * s->v[0] + s->v[1] * s->v[1] + s->v[2] * s->v[2];
		float speed = v2 > 1e-12f ? v2 * inv_sqrt(v2) : 0;
		/* (fewer at the lower levels: three quarters, half, a third) */
		static const float share[4] = {.35f, .5f, .75f, 1};
		s->emit += h * spark_rate * share[S.level] * (.5f + fminf(speed, 3) * .35f);
		while (s->emit >= 1) {
			s->emit -= 1;
			add_spark(s);
		}
	}
	/* The sparks: every other step, two steps' worth (they drift; half the work). */
	if (++steps & 1)
		return;
	h *= 2;
	static unsigned turn;
	turn++;
	for (int i = 0; i < nsparks;) {
		Spark *k = &sparks[i];
		k->age += h;
		if (k->age >= k->life) {
			*k = sparks[--nsparks];
			continue;
		}
		/* The noise in its swirl changes slowly: a quarter of them each time. */
		if ((i + turn) % 4 == 0)
			swirl_drift(k->p, k->drift);
		float sw[3];
		swirl_with(k->p, k->drift, sw);
		float drag = 1 - .9f * h;
		for (int c = 0; c < 3; c++) {
			k->v[c] = k->v[c] * drag + sw[c] * .35f * h;
			k->p[c] += k->v[c] * h;
		}
		i++;
	}
}

/* ---- Drawing ---- */

/* A ribbon's width and brightness along it (worked out once). */
static float width_at[TRAIL], bright_at[TRAIL];

static void make_profiles(void)
{
	for (int i = 0; i < TRAIL; i++) {
		float f = (float)i / (TRAIL - 1);
		width_at[i] = (.2f + .8f * powf(f, .55f)) * sqrtf(fmaxf(0, 1 - f * f));
		bright_at[i] = powf(1 - f, 1.3f) * (i < 3 ? i / 3.0f : 1);
	}
}

/* A stream's ribbon: a strip along its trail, `width` wide, folding as it twists.
 * strand > 0 is one of the threads that wind round it, spreading as they trail. */
static int ribbon(const Stream *s, float width, float alpha, bool fold, int strand)
{
	int n = s->count;
	if (n < 4)
		return 0;
	Vert *v = batch_add(&batch, n * 2);
	if (!v)
		return 0;
	float last[3] = {0, 0, 0};
	/* The fold's and the thread's angles, turned a step at a time along it. */
	float fc = cosf(s->twist), fs = sinf(s->twist);
	const float fdc = cosf(.09f), fds = sinf(.09f);
	float a0 = s->twist * 1.7f + strand * 3.1416f;
	float tc = cosf(a0), ts = sinf(a0);
	const float tdc = cosf(.16f), tds = sinf(.16f);
	for (int i = 0; i < n; i++) {
		const float *pt = s->trail[i];
		const float *a = s->trail[i > 0 ? i - 1 : 0], *b = s->trail[i < n - 1 ? i + 1 : n - 1];
		float tan[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
		normalise(tan);
		float side[3], toward[3];
		cross(tan, pt, side);
		normalise(side);
		/* Never flipping over from one point to the next (a sharp bend would pinch the
		 * strip to nothing there). */
		if (side[0] * last[0] + side[1] * last[1] + side[2] * last[2] < 0)
			for (int k = 0; k < 3; k++)
				side[k] = -side[k];
		memcpy(last, side, sizeof last);
		cross(tan, side, toward);
		float f = (float)i / (TRAIL - 1);
		float p[3] = {pt[0], pt[1], pt[2]};
		if (strand) {
			/* Round the middle, further out the further back. */
			float r = (.04f + .5f * f) * (strand == 1 ? 1 : .8f);
			for (int k = 0; k < 3; k++)
				p[k] += (side[k] * tc + toward[k] * ts) * r;
			float c = tc * tdc - ts * tds;
			ts = ts * tdc + tc * tds;
			tc = c;
		}
		float w = width * width_at[i];
		float sd[3] = {side[0], side[1], side[2]};
		if (fold) {
			/* Turn the strip about its length: edge on, it narrows to a thread. */
			for (int k = 0; k < 3; k++)
				sd[k] = side[k] * fc + toward[k] * fs;
			float c = fc * fdc - fs * fds;
			fs = fs * fdc + fc * fds;
			fc = c;
		}
		float col[3];
		colour_at(s->hue + f * .38f + strand * .07f, col);
		float al = alpha * bright_at[i];
		v[i * 2] = (Vert){p[0] - sd[0] * w, p[1] - sd[1] * w, p[2] - sd[2] * w, .5f, 0, col[0], col[1], col[2], al};
		v[i * 2 + 1] = (Vert){p[0] + sd[0] * w, p[1] + sd[1] * w, p[2] + sd[2] * w, .5f, 1, col[0], col[1], col[2], al};
	}
	return n * 2;
}

static void sparks_quads(void)
{
	for (int i = 0; i < nsparks; i++) {
		const Spark *k = &sparks[i];
		float f = k->age / k->life;
		float a = k->bright * (1 - f) * (1 - f) * fminf(1, k->age * 10) * .8f;
		float col[3];
		colour_at(k->hue + f * .22f, col);
		float hot = (1 - fminf(1, k->age * 2.5f)) * .5f;      /* new ones nearly white */
		for (int c = 0; c < 3; c++)
			col[c] = mixf(col[c], 1, hot);
		float half = k->size * (.6f + f * 1.3f);
		/* Drawn out along its way across the screen, a little. */
		float dir[3] = {k->v[0], k->v[1], 0};
		float sp = normalise(dir);
		if (sp < 1e-4f) {
			dir[0] = 1;
			dir[1] = 0;
		}
		float stretch = 1 + fminf(sp, 2) * .6f;
		float along[3] = {dir[0] * stretch, dir[1] * stretch, 0}, across[3] = {-dir[1], dir[0], 0};
		Vert *q = batch_add(&batch, 4);
		if (!q)
			return;
		sprite(q, k->p[0], k->p[1], k->p[2], along, across, half, col[0], col[1], col[2], a);
	}
}

/* The curtains: strips hanging from a folding line, sharp and green at the foot.
 * The far one (opaque) is the background: black rows far above and below it reach the
 * screen's edges, and its colours are its light already (premultiplied), as added to
 * black. Returns how many strips. */
static int curtain(int which, double t, bool opaque)
{
	Vert *v = batch_add(&batch, (CURTAIN_COLS + 1) * (opaque ? 10 : 6));
	if (!v)
		return 0;
	float z0 = which ? -24 : -18, ph = which * 2.1f;
	float half = (which ? 21 : 16) * aspect / (4.0f / 3);
	float base = which ? .8f : .1f;
	float rows[4][(CURTAIN_COLS + 1) * 1][8];
	for (int c = 0; c <= CURTAIN_COLS; c++) {
		float u = (float)c / CURTAIN_COLS;
		float x = -half + 2 * half * u;
		/* The foot wanders gently; folds show as soft bright bands that travel along
		 * it, where (seen from here) the curtain turns edge on. */
		float xw = x + .7f * sinf(t * .05f + x * .1f + ph);
		float z = z0 + 2.5f * sinf(x * .2f - t * .09f + ph) + 1.2f * noise1(x * .3f - t * .04f + 9);
		float y = base + .8f * sinf(x * .13f + t * .07f + ph) + .6f * noise1(x * .12f + t * .05f + ph * 3);
		float hgt = 6 + 2.5f * noise1(x * .2f + t * .03f + ph * 5);
		float glow = .06f + .3f * fmaxf(0, noise1(x * .18f - t * .11f + ph * 7));
		for (int f = 0; f < 5; f++) {
			float span = 2 * half + 10;
			float cx = fmodf((float)t * (.25f + f * .09f) * (f & 1 ? -1 : 1) + f * 11.3f + ph * 9 + span * 50, span) - half - 5;
			float d = (x - cx) / (1.1f + .35f * f);
			glow += (.45f + .35f * noise1(t * .07f + f * 3 + ph)) * expf(-d * d);
		}
		/* Each curtain brightens and fades over a minute or two. */
		glow *= .45f + .55f * smooth(.5f + .5f * sinf((float)t * .045f + ph * 1.7f));
		float edge = smooth(u * 6) * smooth((1 - u) * 6);
		float g[3], mid[3], top[3];
		colour_at(which ? .02f : .0f, g);
		colour_at(.42f + .08f * sinf(t * .03f + ph), mid);
		colour_at(.6f + .05f * sinf(t * .04f), top);
		/* foot (dark), just above it (bright green), half way (violet), top (pink, gone) */
		float ys[4] = {y - .1f, y + .55f, y + hgt * .45f, y + hgt};
		float as[4] = {0, .7f * glow * edge, .26f * glow * edge, 0};
		const float *cs[4] = {g, g, mid, top};
		for (int r = 0; r < 4; r++) {
			float *o = rows[r][c];
			o[0] = xw;
			o[1] = ys[r];
			o[2] = z;
			o[3] = u * (which ? 1.1f : 1.8f) + (float)t * .006f;
			o[4] = cs[r][0];
			o[5] = cs[r][1];
			o[6] = cs[r][2];
			o[7] = as[r] * (which ? .75f : 1);
		}
	}
	/* Strips (foot to green, green to violet, violet to top; and for the background
	 * black below the foot and above the top) of quad pairs. */
	int n = 0, first = opaque ? -1 : 0, last = opaque ? 4 : 3;
	for (int r = first; r < last; r++)
		for (int c = 0; c <= CURTAIN_COLS; c++)
			for (int k = 0; k < 2; k++) {
				int row = r + k;
				if (row < 0 || row > 3) {
					const float *o = rows[row < 0 ? 0 : 3][c];
					v[n++] = (Vert){o[0], row < 0 ? -14.0f : 17.0f, o[2], o[3], 0, 0, 0, 0, 1};
					continue;
				}
				const float *o = rows[row][c];
				if (opaque)
					v[n++] = (Vert){o[0], o[1], o[2], o[3], (float)row / 3, o[4] * o[7], o[5] * o[7],
							o[6] * o[7], 1};
				else
					v[n++] = (Vert){o[0], o[1], o[2], o[3], (float)row / 3, o[4], o[5], o[6], o[7]};
			}
	return last - first;
}

static bool start(void)
{
	nstreams = (int)setting_num("STREAMS", S.detail == 0 ? 4 : S.detail == 2 ? 7 : 5, 1, MAX_STREAMS);
	spark_rate = S.detail == 0 ? 30 : S.detail == 2 ? 70 : 42;
	const char *c = setting_str("CURTAINS");
	curtains = !(c && (!strcmp(c, "no") || !strcmp(c, "0") || !strcmp(c, "false")));
	glow_tex = tex_glow(64, 1.4f);
	make_profiles();
	/* The curtains' rays: streaks of light along them, a band of noise. */
	unsigned char rays[512];
	for (int i = 0; i < 512; i++) {
		float x = i / 512.0f;
		float r = .78f + .2f * fbm2(x * 12, .5f, 3, 12) + .06f * noise2(x * 64, 3.5f, 64);
		rays[i] = (unsigned char)lrintf(clampf(r, .4f, 1) * 255);
	}
	/* (Always magnified on screen, so one level: four texels a pixel, not eight.) */
	rays_tex = tex_make(512, 1, GL_LUMINANCE, rays, TEX_REPEAT);
	batch_init(&batch, MAX_SPARKS * 4 + MAX_STREAMS * TRAIL * 8 + (CURTAIN_COLS + 1) * 16 + 256);
	if (!batch.v)
		return false;
	for (int i = 0; i < nstreams; i++)
		new_stream(&streams[i], i);
	/* Begin with the streams already under way. */
	for (int i = 0; i < 150; i++)
		step(STEP);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_LIGHTING);
	glShadeModel(GL_SMOOTH);
	glClearColor(0, 0, 0, 1);
	return true;
}

static void resize(int w, int h)
{
	glViewport(0, 0, w, h);
	aspect = (float)w / (h ? h : 1);
	perspective(45, aspect, .5, 80);
	for (int i = 0; i < nstreams; i++)
		streams[i].amp[0] = 3.0f * aspect / (4.0f / 3);
}

static void draw(double t, double dt)
{
	(void)t;
	/* Steps of a sixtieth of a second, whatever the frame rate. */
	sim_left += dt;
	if (sim_left > .25)
		sim_left = .25;
	while (sim_left >= STEP) {
		step(STEP);
		sim_left -= STEP;
	}

	batch_clear(&batch);
	/* The far curtain is the background; the near one only at levels 2 and 3. */
	int far_at = batch.n, far_strips = curtains ? curtain(1, sim_t, true) : 0;
	int near_at = batch.n, near_strips = curtains && S.level >= 2 ? curtain(0, sim_t, false) : 0;
	int glow_at = batch.n, glow_n[MAX_STREAMS];
	for (int i = 0; i < nstreams; i++)
		glow_n[i] = ribbon(&streams[i], .5f, .38f, false, 0);
	int sparks_at = batch.n;
	sparks_quads();
	int sparks_n = batch.n - sparks_at;
	int core_at = batch.n, core_n[MAX_STREAMS * 3];
	for (int i = 0; i < nstreams; i++) {
		core_n[i * 3] = ribbon(&streams[i], .17f, 1, true, 0);
		for (int k = 1; k <= 2; k++)
			core_n[i * 3 + k] = S.detail && S.level >= 3 ? ribbon(&streams[i], .05f, .7f, false, k) : 0;
	}
	int heads_at = batch.n;
	for (int i = 0; i < nstreams; i++) {
		const Stream *s = &streams[i];
		float col[3];
		colour_at(s->hue, col);
		float pulse = .8f + .2f * sinf(sim_t * 3.1f + i * 1.3f);
		Vert *q = batch_add(&batch, 8);
		if (!q)
			break;
		sprite(q, s->p[0], s->p[1], s->p[2], AXIS_X, AXIS_Y, S.level ? .62f : .45f, col[0], col[1], col[2],
		       .26f * pulse);
		sprite(q + 4, s->p[0], s->p[1], s->p[2], AXIS_X, AXIS_Y, .2f, .6f + col[0] * .4f,
		       .6f + col[1] * .4f, .6f + col[2] * .4f, .8f * pulse);
	}
	int heads_n = batch.n - heads_at;
	cost_mark();
	batch_send(&batch);
	cost_part("sending");

	glLoadIdentity();
	glEnable(GL_TEXTURE_2D);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	if (!far_strips) {
		/* (No curtains: black, as a quad, which is cheaper than a clear.) */
		glDisable(GL_TEXTURE_2D);
		glDisable(GL_BLEND);
		glColor3f(0, 0, 0);
		glBegin(GL_QUADS);
		glVertex3f(-50, -50, -40), glVertex3f(50, -50, -40), glVertex3f(50, 50, -40), glVertex3f(-50, 50, -40);
		glEnd();
		glEnable(GL_TEXTURE_2D);
	}
	batch_bind(&batch, 1);
	/* The far curtain: coloured vertices only, opaque (its rays, dim and far, hardly
	 * showed, and cost the GeForce FX a third as much again). */
	glDisable(GL_TEXTURE_2D);
	glDisable(GL_BLEND);
	for (int r = 0; r < far_strips; r++)
		glDrawArrays(GL_QUAD_STRIP, far_at + r * (CURTAIN_COLS + 1) * 2, (CURTAIN_COLS + 1) * 2);
	cost_part("far curtain");
	glEnable(GL_TEXTURE_2D);
	glBindTexture(GL_TEXTURE_2D, rays_tex);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);      /* light adds to light */
	for (int r = 0; r < near_strips; r++)
		glDrawArrays(GL_QUAD_STRIP, near_at + r * (CURTAIN_COLS + 1) * 2, (CURTAIN_COLS + 1) * 2);
	cost_part("near curtain");
	glBindTexture(GL_TEXTURE_2D, glow_tex);
	for (int i = 0, at = glow_at; i < nstreams; at += glow_n[i], i++)
		if (glow_n[i])
			glDrawArrays(GL_QUAD_STRIP, at, glow_n[i]);
	cost_part("glow ribbons");
	if (sparks_n)
		glDrawArrays(GL_QUADS, sparks_at, sparks_n);
	cost_part("sparks");
	for (int i = 0, at = core_at; i < nstreams * 3; at += core_n[i], i++)
		if (core_n[i])
			glDrawArrays(GL_QUAD_STRIP, at, core_n[i]);
	cost_part("cores and threads");
	if (heads_n)
		glDrawArrays(GL_QUADS, heads_at, heads_n);
	cost_part("heads");
	batch_unbind(1);
}

/* ---- Without OpenGL: a still of the curtains, drifting ---- */

static void soft_paint(cairo_t *cr, int w, int h)
{
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_ADD);
	for (int k = 1; k >= 0; k--) {
		float ph = k * 2.1f, base = h * (k ? .52f : .62f), tall = h * (k ? .38f : .45f);
		for (int x = 0; x < w; x += 2) {
			float u = (float)x / w;
			float y = base + h * .08f * sinf(u * 9 + ph) + h * .05f * noise1(u * 6 + ph * 3);
			float hgt = tall * (.8f + .4f * noise1(u * 10 + ph * 5));
			float glow = (.35f + .65f * fmaxf(0, noise1(u * 14 + ph * 7) * .8f + .45f)) * (k ? .6f : 1);
			float ray = .6f + .4f * noise1(u * 220 + k * 40);
			float g[3], mid[3], top[3];
			colour_at(0, g);
			colour_at(.42f, mid);
			colour_at(.6f, top);
			cairo_pattern_t *p = cairo_pattern_create_linear(0, y, 0, y - hgt);
			cairo_pattern_add_color_stop_rgba(p, 0, g[0], g[1], g[2], 0);
			cairo_pattern_add_color_stop_rgba(p, .04, g[0], g[1], g[2], .5 * glow * ray);
			cairo_pattern_add_color_stop_rgba(p, .45, mid[0], mid[1], mid[2], .2 * glow * ray);
			cairo_pattern_add_color_stop_rgba(p, 1, top[0], top[1], top[2], 0);
			cairo_set_source(cr, p);
			cairo_rectangle(cr, x, y - hgt, 2, hgt);
			cairo_fill(cr);
			cairo_pattern_destroy(p);
		}
	}
	/* A few soft lights, as the streams would leave them. */
	for (int i = 0; i < 6; i++) {
		float col[3];
		colour_at(i / 6.0f, col);
		double x = w * (.15 + .7 * frand()), y = h * (.25 + .5 * frand()), r = h * (.08 + .1 * frand());
		cairo_pattern_t *p = cairo_pattern_create_radial(x, y, 0, x, y, r);
		cairo_pattern_add_color_stop_rgba(p, 0, col[0], col[1], col[2], .45);
		cairo_pattern_add_color_stop_rgba(p, 1, col[0], col[1], col[2], 0);
		cairo_set_source(cr, p);
		cairo_arc(cr, x, y, r, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_pattern_destroy(p);
	}
}

int main(int argc, char **argv)
{
	static const SaverInfo info = {
		.name = "aurora",
		.title = "Aurora",
		.start = start,
		.resize = resize,
		.draw = draw,
		.soft_paint = soft_paint,
	};
	return saver_main(&info, argc, argv);
}
