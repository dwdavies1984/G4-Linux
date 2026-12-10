// G4 Linux's photo studio: a small path tracer for pictures of a 12-inch
// PowerBook G4 and of its processor. Run by make-studio.sh.
//
//   studio powerbook W H SAMPLES screen.ppm keys.ppm label.ppm > picture.ppm
//   studio cutout    W H SAMPLES screen.ppm keys.ppm label.ppm > picture.ppm   (and alpha.pgm)
//   studio altivec   W H SAMPLES chip.ppm > picture.ppm
//
// Lengths are in centimetres: the PowerBook is 27.7 wide and 21.9 deep.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

typedef float f;
struct v3 { f x, y, z; };
static inline v3 operator+(v3 a, v3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline v3 operator-(v3 a, v3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline v3 operator*(v3 a, f s) { return {a.x * s, a.y * s, a.z * s}; }
static inline v3 operator*(v3 a, v3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline v3 &operator+=(v3 &a, v3 b) { return a = a + b; }
static inline f dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline v3 norm(v3 a) { return a * (1.f / sqrtf(dot(a, a))); }
static inline v3 cross(v3 a, v3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline v3 reflect(v3 d, v3 n) { return d - n * (2 * dot(d, n)); }
static inline f clampf(f x, f a = 0, f b = 1) { return x < a ? a : x > b ? b : x; }
static inline f mix(f a, f b, f t) { return a + (b - a) * t; }
static inline v3 mix(v3 a, v3 b, f t) { return a + (b - a) * t; }
static inline f step(f a, f b, f x) { f t = clampf((x - a) / (b - a)); return t * t * (3 - 2 * t); }
static inline f hyp(f a, f b) { return sqrtf(a * a + b * b); }
static const f PI = 3.14159265f;

struct Rng {
	uint32_t s;
	f next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s >> 8) * (1.f / 16777216); }
};
static f hash(int x, int y) {
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return ((h ^ (h >> 16)) & 0xffffff) / 16777216.f;
}

// The six stripes, in linear light.
static const v3 SIX[6] = {{.119f, .497f, .061f}, {.982f, .479f, .020f}, {.913f, .223f, .014f},
	{.745f, .042f, .048f}, {.305f, .047f, .309f}, {.004f, .337f, .716f}};
static v3 rainbow(f t) {
	t = clampf(t) * 5;
	int i = std::min(4, (int)t);
	return mix(SIX[i], SIX[i + 1], step(0, 1, t - i));
}

// ---- Pictures ----
struct Img {
	int w = 0, h = 0;
	std::vector<v3> px;
	v3 at(int x, int y) const { return px[std::clamp(y, 0, h - 1) * w + std::clamp(x, 0, w - 1)]; }
	v3 get(f u, f v) const {   // bilinear; u, v from 0 to 1
		f x = u * w - .5f, y = v * h - .5f;
		int i = (int)floorf(x), j = (int)floorf(y);
		f a = x - i, b = y - j;
		return mix(mix(at(i, j), at(i + 1, j), a), mix(at(i, j + 1), at(i + 1, j + 1), a), b);
	}
};
static Img load(const char *file) {
	Img im;
	FILE *fp = fopen(file, "rb");
	int max;
	if (!fp || fscanf(fp, "P6 %d %d %d", &im.w, &im.h, &max) != 3) { fprintf(stderr, "can't read %s\n", file); exit(1); }
	fgetc(fp);
	std::vector<unsigned char> b(im.w * im.h * 3);
	if (fread(b.data(), 1, b.size(), fp) != b.size()) exit(1);
	fclose(fp);
	for (int i = 0; i < im.w * im.h; i++) {
		f c[3];
		for (int k = 0; k < 3; k++) { f x = b[i * 3 + k] / 255.f; c[k] = x <= .04045f ? x / 12.92f : powf((x + .055f) / 1.055f, 2.4f); }
		im.px.push_back({c[0], c[1], c[2]});
	}
	return im;
}

// ---- Shapes ----
static f rrect(f x, f y, f hx, f hy, f r) {
	f a = fabsf(x) - hx + r, b = fabsf(y) - hy + r;
	return fminf(fmaxf(a, b), 0) + hyp(fmaxf(a, 0), fmaxf(b, 0)) - r;
}
// A flat shape (q: distance to its outline) made hy thick each way, its edges rounded by e.
static f slab(f q, f y, f hy, f e) {
	f a = q + e, b = fabsf(y) - hy + e;
	return fminf(fmaxf(a, b), 0) + hyp(fmaxf(a, 0), fmaxf(b, 0)) - e;
}

struct Mat {
	v3 alb = {.5f, .5f, .5f};   // its colour
	f gloss = 0;                // how much of the light it mirrors
	f rough = .3f;              // how blurred that is
	bool metal = false;         // tints its reflections
	v3 emit = {0, 0, 0};
};

// =============================== The PowerBook ===============================
static Img screen_img, keys_img, label_img;
static bool cutout;

static const f TOP = 2.1f;                               // the height of its deck
static const f KX = -13.1f, KZ = -7.55f, KW = 26.2f, KH = 9.95f;   // the keyboard
static const f KGAP = .15f;
struct Key { f x0, x1; };
static std::vector<Key> rows[6];
static unsigned char key_of[6][1024];

static void lay_keys() {
	std::vector<f> w[6];
	w[0] = std::vector<f>(14, 14.5f / 14);
	w[1] = std::vector<f>(13, 1.f); w[1].push_back(1.5f);
	w[2] = std::vector<f>(14, 1.f); w[2][0] = 1.5f;
	w[3] = std::vector<f>(13, 1.f); w[3][0] = w[3][12] = 1.75f;
	w[4] = std::vector<f>(12, 1.f); w[4][0] = w[4][11] = 2.25f;
	w[5] = {1, 1, 1, 1.25f, 5, 1.25f, 1, 1, 1, 1};
	for (int r = 0; r < 6; r++) {
		f x = 0;
		for (f k : w[r]) { rows[r].push_back({x, x + k * KW / 14.5f}); x += k * KW / 14.5f; }
		for (int i = 0; i < 1024; i++) {
			f X = (i + .5f) / 1024 * KW;
			int k = 0;
			while (k + 1 < (int)rows[r].size() && X >= rows[r][k].x1) k++;
			key_of[r][i] = k;
		}
	}
}

static f keys(v3 p) {
	f X = p.x - KX, Z = p.z - KZ, cz = clampf(Z, 0, KH - .001f);
	int r = cz < .95f ? 0 : std::min(5, 1 + (int)((cz - .95f) / 1.8f));
	f z0 = r ? .95f + (r - 1) * 1.8f : 0, z1 = r ? z0 + 1.8f : .95f;
	int i = key_of[r][std::clamp((int)(X / KW * 1024), 0, 1023)];
	const Key &k = rows[r][i];
	f hw = (k.x1 - k.x0 - KGAP) / 2, hz = (z1 - z0 - KGAP) / 2;
	f dx = X - (k.x0 + k.x1) / 2, dz = Z - (z0 + z1) / 2;
	if (r == 5 && i == 8) { dz = fabsf(dz) - hz / 2 - .02f; hz = hz / 2 - .03f; }   // up and down
	f tx = clampf(dx / hw, -1, 1);
	f top = TOP + .16f - .035f * (1 - tx * tx);
	f d = slab(rrect(dx, dz, hw, hz, .2f), p.y - (top - .2f), .2f, .07f);
	f next = fminf(fminf(X - k.x0, k.x1 - X), fminf(Z - z0, z1 - Z)) + KGAP / 2;
	return fminf(d, fmaxf(next, .04f));
}

static const f OPEN = 112 * PI / 180;
static const f DY = sinf(OPEN), DZ = cosf(OPEN), NY = -cosf(OPEN), NZ = sinf(OPEN);
static const f HY = 2.16f, HZ = -10.45f;                 // the hinge
static const f LIDC = 10.95f, SCRC = 11.125f;            // middles of the lid and the screen

static inline void lid_uv(v3 p, f &u, f &v) {
	f y = p.y - HY, z = p.z - HZ;
	u = z * DZ + y * DY;
	v = z * NZ + y * NY;
}

static f map_pb(v3 p) {
	f q = rrect(p.x, p.z, 13.85f, 10.95f, 1.15f);
	f d = slab(q, p.y - 1.15f, .95f, .2f);
	if (d < .5f) {
		f qk = rrect(p.x, p.z - (KZ + KH / 2), 13.2f, 5.07f, .3f);
		d = fmaxf(d, -slab(qk, p.y - TOP, .22f, .02f));
		if (qk < .3f && p.y > 1.5f) d = fminf(d, keys(p));
	}
	f hinge = slab(hyp(p.y - 2.02f, p.z + 10.55f) - .5f, p.x, 9.4f, .08f);
	f u, v;
	lid_uv(p, u, v);
	f lid = slab(rrect(p.x, u - LIDC, 13.85f, 10.6f, 1.15f), v + .36f, .36f, .18f);
	if (lid < .5f) lid = fmaxf(lid, -slab(rrect(p.x, u - SCRC, 12.42f, 9.35f, .12f), v, .13f, .02f));
	return fminf(fminf(d, hinge), lid);
}

static Mat mat_pb(v3 p, v3 n) {
	Mat alu;
	alu.alb = {.66f, .665f, .68f};
	alu.gloss = .55f; alu.rough = .26f; alu.metal = true;
	f u, v;
	lid_uv(p, u, v);
	f lid = slab(rrect(p.x, u - LIDC, 13.85f, 10.6f, 1.15f), v + .36f, .36f, .18f);
	if (lid < .02f && u > .2f) {
		f face = n.y * NY + n.z * NZ;
		if (fabsf(p.x) < 12.42f && fabsf(u - SCRC) < 9.36f && v > -.2f && v < -.05f) {
			Mat m;
			m.alb = {.01f, .01f, .011f};
			m.gloss = .016f; m.rough = .12f;
			if (fabsf(p.x) < 12.3f && fabsf(u - SCRC) < 9.225f)
				m.emit = screen_img.get((p.x + 12.3f) / 24.6f, (SCRC + 9.225f - u) / 18.45f) * 1.05f;
			return m;
		}
		if (face > .7f) {
			Mat m;
			m.alb = {.50f, .505f, .52f};
			m.gloss = .10f; m.rough = .35f;
			f q = rrect(p.x, u - LIDC, 13.85f, 10.6f, 1.15f);
			if (q > -.40f && q < -.31f) m.alb = {.16f, .16f, .17f}, m.gloss = 0;   // the rubber seal
			if (rrect(p.x, u - 21.02f, .75f, .08f, .08f) < 0) m.alb = {.02f, .02f, .02f}, m.gloss = 0;
			if (fabsf(p.x) < 2.4f && fabsf(u - 1.10f) < .4f) {
				f t = label_img.get((p.x + 2.4f) / 4.8f, (1.10f + .4f - u) / .8f).x;
				m.alb = mix(m.alb, v3{.10f, .10f, .11f}, t);
			}
			return m;
		}
		return alu;
	}
	if (hyp(p.y - 2.02f, p.z + 10.55f) < .53f && p.y > 2.f) { alu.alb = alu.alb * .72f; return alu; }
	f X = p.x - KX, Z = p.z - KZ;
	if (X > -.3f && X < KW + .3f && Z > -.3f && Z < KH + .3f && p.y > 1.8f) {
		if (keys(p) < .02f) {
			Mat m;
			f ink = p.y > TOP - .02f && n.y > .6f ? keys_img.get(X / KW, Z / KH).x : 0;
			m.alb = mix(v3{.50f, .505f, .52f}, v3{.035f, .035f, .04f}, ink);
			m.gloss = .07f; m.rough = .30f;
			return m;
		}
		if (p.y < TOP - .05f) { Mat m; m.alb = {.050f, .051f, .055f}; m.gloss = .03f; return m; }
	}
	if (n.y > .7f) {
		f pad = rrect(p.x, p.z - 6.0f, 3.95f, 2.55f, .25f), btn = rrect(p.x, p.z - 9.32f, 3.95f, .58f, .22f);
		if (fabsf(pad) < .045f || fabsf(btn) < .045f) alu.alb = alu.alb * .22f, alu.gloss = .1f;
		else if (pad < 0) alu.alb = alu.alb * .90f, alu.rough = .34f;
		if (p.z > -9.45f && p.z < -8.4f && fabsf(p.x) > 3.0f && fabsf(p.x) < 10.8f) {
			f a = p.x / .2f - floorf(p.x / .2f) - .5f, b = p.z / .2f - floorf(p.z / .2f) - .5f;
			if (hyp(a, b) < .30f) alu.alb = alu.alb * .12f, alu.gloss = 0;
		}
		f power = hyp(p.x - 12.15f, p.z + 8.92f);
		if (fabsf(power - .56f) < .05f) alu.alb = alu.alb * .25f, alu.gloss = .1f;
		else if (power < .56f) alu.alb = {.82f, .82f, .83f};
	} else if (fabsf(n.y) < .6f) {
		if (fabsf(p.y - 1.60f) < .035f) alu.alb = alu.alb * .25f, alu.gloss = .1f;    // the case's seam
		if (p.x > 13.7f && p.z > -4.2f && p.z < 8.8f && fabsf(p.y - 1.08f) < .10f) { Mat m; m.alb = {.008f, .008f, .008f}; return m; }
		if (p.z > 10.8f) {
			f latch = rrect(p.x, p.y - 1.28f, .95f, .17f, .17f);
			if (fabsf(latch) < .035f) alu.alb = alu.alb * .2f, alu.gloss = .1f;
			if (hyp(p.x, p.y - 1.28f) < .07f) alu.emit = {3.f, 3.1f, 3.3f};     // the sleep light
		}
	}
	return alu;
}

static f aim;    // which way the camera faces

static v3 env_pb(v3 d, bool seen) {
	// Behind it, six colours of light. The camera looks down, so what shows
	// is their reflection in the dark floor.
	f e = fabsf(d.y), a = atan2f(d.x, -d.z) - aim;
	v3 c = {.004f, .005f, .009f};
	f across = a / .40f;
	v3 hue = rainbow(.5f + .52f * across + .06f * sinf(e * 11 + .6f));
	f fan = expf(-powf(fabsf(across) * .92f, 3.2f));
	f lift = (e - .235f) / (e > .235f ? .15f : .105f);
	c += hue * (1.75f * fan * expf(-lift * lift));
	c += hue * (.14f * fan * expf(-e * 2.2f) * step(0, .16f, e));
	if (!seen) {
		// The lamps, which only show in reflections.
		f top = dot(d, norm({-.25f, .90f, .35f}));
		c += v3{1.f, .985f, .965f} * (1.30f * step(.50f, .92f, top));
		f left = step(.80f, .95f, dot(d, norm({-.93f, .28f, .20f})));
		c += v3{.88f, .94f, 1.f} * (.95f * left);
		f right = step(.86f, .97f, dot(d, norm({.80f, .42f, -.35f})));
		c += v3{1.f, .96f, .92f} * (1.5f * right);
		c += v3{.10f, .105f, .12f} * (.25f + .25f * d.y);
	}
	return c;
}

// =============================== The processor ===============================
static Img chip_img;
static const int TN = 2400;                  // the circuit board's picture
static const f TW = 15;                      // it covers -TW to TW
struct Trace { v3 glow; };
static std::vector<v3> board;

static void lay_board() {
	struct Seg { f x0, z0, x1, z1, s; int id; };
	std::vector<Seg> segs;
	const int N = 20;
	int id = 0;
	for (int side = 0; side < 4; side++)
		for (int i = 0; i < N; i++, id++) {
			f a0 = (i - (N - 1) / 2.f) * .205f, far = (N - 1) / 2.f * .205f;
			f b0 = 2.0f, b1 = 2.75f + (far - fabsf(a0)) * .80f, a1 = a0 * 2.5f, b2 = b1 + fabsf(a1 - a0), b3 = 22;
			f pa[4] = {a0, a0, a1, a1}, pb[4] = {b0, b1, b2, b3};
			f s = hash(id, 77) * 20;
			for (int k = 0; k < 3; k++) {
				f x0 = pa[k], z0 = pb[k], x1 = pa[k + 1], z1 = pb[k + 1];
				for (int t = 0; t < side; t++) { f x = x0; x0 = z0; z0 = -x; x = x1; x1 = z1; z1 = -x; }
				segs.push_back({x0, z0, x1, z1, s, id});
				s += hyp(pa[k + 1] - pa[k], pb[k + 1] - pb[k]);
			}
		}
	board.assign(TN * TN, v3{0, 0, 0});
#pragma omp parallel for schedule(dynamic, 8)
	for (int j = 0; j < TN; j++)
		for (int i = 0; i < TN; i++) {
			f x = ((i + .5f) / TN * 2 - 1) * TW, z = ((j + .5f) / TN * 2 - 1) * TW;
			f best = .3f, along = 0;
			int who = -1;
			for (const Seg &g : segs) {
				f ex = g.x1 - g.x0, ez = g.z1 - g.z0, l2 = ex * ex + ez * ez;
				f t = clampf(((x - g.x0) * ex + (z - g.z0) * ez) / l2);
				f d = hyp(x - g.x0 - ex * t, z - g.z0 - ez * t);
				if (d < best) { best = d; along = g.s + t * sqrtf(l2); who = g.id; }
			}
			if (who < 0) continue;
			f line = 1 - step(.020f, .038f, best), halo = expf(-best * best / (2 * .055f * .055f));
			f wave = .5f + .5f * sinf(along * 1.05f + hash(who, 5) * 6.3f);
			f pulse = powf(wave, 14);
			f away = hyp(x, z);
			f dim = expf(-fmaxf(away - 3, 0) * .10f);
			v3 hue = rainbow(.5f + (x * .82f + z * .25f) / 11.f);
			v3 white = mix(hue, v3{1, 1, 1}, .30f * pulse);
			board[j * TN + i] = hue * (dim * (.42f * line + .035f * halo)) + white * (dim * pulse * (3.6f * line + .26f * halo));
		}
}

static const f TURN = -.46f;                 // the chip is turned a little
static inline v3 turned(v3 p) { f c = cosf(TURN), s = sinf(TURN); return {p.x * c - p.z * s, p.y, p.x * s + p.z * c}; }

static f map_chip(v3 p0) {
	v3 p = turned(p0);
	f d = slab(rrect(p.x, p.z, 2.3f, 2.3f, .10f), p.y - .10f, .10f, .025f);
	f lid = slab(rrect(p.x, p.z, 1.72f, 1.72f, .24f), p.y - .33f, .17f, .05f);
	// A bevelled step around the lid's top.
	lid = fmaxf(lid, -slab(fabsf(rrect(p.x, p.z, 1.56f, 1.56f, .14f)) - .012f, p.y - .50f, .02f, .004f));
	d = fminf(d, lid);
	if (d < 1) {
		// Capacitors along the edges of the package.
		f ax = fabsf(p.x), az = fabsf(p.z);
		f s = az > ax ? p.x : p.z, o = fmaxf(ax, az);
		f k = clampf(floorf(s / .30f + .5f), -6, 6) * .30f;
		f cap = slab(rrect(s - k, o - 2.02f, .075f, .115f, .02f), p.y - .25f, .06f, .015f);
		d = fminf(d, cap);
	}
	// Small parts scattered over the board, away from the traces' bends.
	if (p.y < 1.2f) {
		f gx = floorf(p.x / 1.5f), gz = floorf(p.z / 1.5f);
		f h = hash((int)gx + 50, (int)gz + 90);
		f cx = (gx + .5f) * 1.5f, cz = (gz + .5f) * 1.5f;
		if (hyp(cx, cz) > 5.2f && h > .60f) {
			bool turn = hash((int)gx, (int)gz) > .5f;
			f hx = turn ? .20f : .36f, hz = turn ? .36f : .20f;
			f part = slab(rrect(p.x - cx, p.z - cz, hx, hz, .03f), p.y - .14f, .14f, .03f);
			d = fminf(d, part);
		} else {
			d = fminf(d, fmaxf(.25f, hyp(cx, cz) > 4.f ? .25f : 1.f));
		}
	}
	return d;
}

static Mat mat_chip(v3 p0, v3 n) {
	v3 p = turned(p0);
	Mat m;
	f ax = fabsf(p.x), az = fabsf(p.z);
	if (ax < 1.75f && az < 1.75f && p.y > .2f) {
		m.alb = {.040f, .042f, .050f};
		m.gloss = .50f; m.rough = .17f; m.metal = true;
		if (n.y > .7f) {
			v3 c = chip_img.get((p.x + 1.72f) / 3.44f, (p.z + 1.72f) / 3.44f);
			f on = fmaxf(c.x, fmaxf(c.y, c.z));
			if (on > .004f) {
				m.emit = c * .62f;
				m.alb = mix(m.alb, c, .8f);
				m.gloss = mix(.50f, .12f, clampf(on * 3));
			}
		}
		return m;
	}
	if (ax < 2.32f && az < 2.32f) {
		f s = az > ax ? p.x : p.z, o = fmaxf(ax, az);
		f k = clampf(floorf(s / .30f + .5f), -6, 6) * .30f;
		if (p.y > .205f && o > 1.75f) {
			bool end = fabsf(o - 2.02f) > .065f;
			m.alb = end ? v3{.66f, .65f, .63f} : v3{.34f, .24f, .15f};
			m.gloss = end ? .5f : .1f; m.rough = .25f; m.metal = end;
			(void)k;
			return m;
		}
		m.alb = {.012f, .032f, .026f};
		m.gloss = .06f; m.rough = .18f;
		return m;
	}
	f gx = floorf(p.x / 1.5f);
	m.alb = hash((int)gx, 3) > .5f ? v3{.05f, .05f, .055f} : v3{.20f, .15f, .10f};
	m.gloss = .12f; m.rough = .25f;
	return m;
}

static v3 env_chip(v3 d) {
	v3 c = v3{.010f, .012f, .020f} * (1 + d.y);
	f back = step(.86f, .99f, dot(d, norm({.30f, .16f, -.94f})));
	c += v3{.62f, .78f, 1.f} * (1.5f * back);
	f sheen = step(.80f, .99f, dot(d, norm({-.35f, .60f, -.72f})));   // a soft gradient across the lid
	c += v3{.55f, .66f, .95f} * (.42f * sheen);
	f side = step(.80f, .97f, dot(d, norm({-.86f, .48f, .15f})));
	c += v3{1.f, .74f, .55f} * (.85f * side);
	f top = step(.80f, 1.f, d.y);
	c += v3{1, 1, 1} * (.16f * top);
	return c;
}

// =============================== The light ===============================
enum { PB, CHIP };
static int scene = PB;
static v3 blo, bhi;    // a box around everything that has to be marched

static f map(v3 p) { return scene == PB ? map_pb(p) : map_chip(p); }

static bool in_box(v3 o, v3 d, f &t0, f &t1) {
	f lo[3] = {blo.x, blo.y, blo.z}, hi[3] = {bhi.x, bhi.y, bhi.z}, oo[3] = {o.x, o.y, o.z}, dd[3] = {d.x, d.y, d.z};
	t0 = 0; t1 = 1e9f;
	for (int k = 0; k < 3; k++) {
		f i = 1 / (fabsf(dd[k]) < 1e-7f ? 1e-7f : dd[k]);
		f a = (lo[k] - oo[k]) * i, b = (hi[k] - oo[k]) * i;
		if (a > b) std::swap(a, b);
		t0 = fmaxf(t0, a); t1 = fminf(t1, b);
	}
	return t0 < t1;
}

static f march(v3 o, v3 d, f limit) {
	f t, end;
	if (!in_box(o, d, t, end)) return -1;
	end = fminf(end, limit);
	f eps = scene == PB ? .003f : .0012f;
	for (int i = 0; i < 260 && t < end; i++) {
		f h = map(o + d * t);
		if (h < eps) return t;
		t += h * .92f;
	}
	return -1;
}

static v3 normal(v3 p) {
	f e = scene == PB ? .006f : .002f;
	v3 a = {1, -1, -1}, b = {-1, -1, 1}, c = {-1, 1, -1}, d = {1, 1, 1};
	return norm(a * map(p + a * e) + b * map(p + b * e) + c * map(p + c * e) + d * map(p + d * e));
}

static v3 around(v3 n, f c, f a) {   // a direction at angle acos(c) from n
	v3 t = norm(cross(fabsf(n.y) < .9f ? v3{0, 1, 0} : v3{1, 0, 0}, n)), b = cross(n, t);
	f s = sqrtf(fmaxf(0, 1 - c * c));
	return t * (s * cosf(a)) + b * (s * sinf(a)) + n * c;
}
static v3 glossy(v3 d, v3 n, f rough, Rng &r) {
	f u = r.next(), a2 = rough * rough * rough * rough;
	v3 h = around(n, sqrtf((1 - u) / (1 + (a2 - 1) * u)), 2 * PI * r.next());
	if (dot(h, d) > 0) h = h - n * (2 * dot(h, n)) * -1;
	return reflect(d, h);
}

static v3 trace(v3 o, v3 d, Rng &r, bool *touched) {
	v3 sum = {0, 0, 0}, w = {1, 1, 1};
	bool seen = true;
	*touched = false;
	for (int bounce = 0; bounce < 6; bounce++) {
		f tf = d.y < -1e-5f ? -o.y / d.y : 1e9f;
		f t = march(o, d, fminf(tf, 400));
		if (t < 0 && tf > 5e3f) {
			sum += w * (scene == PB ? env_pb(d, seen && !cutout) : env_chip(d));
			break;
		}
		if (t < 0) {
			// The floor, or the circuit board.
			v3 p = o + d * tf;
			if (scene == PB) {
				if (cutout) {   // a white table, seen only by its light
					if (seen) break;
					sum += w * v3{.5f, .5f, .52f};
					break;
				}
				f fr = .055f + .945f * powf(1 - clampf(-d.y), 5);
				w = w * fr;
				v3 n = around({0, 1, 0}, 1 - .00035f * r.next(), 2 * PI * r.next());
				d = norm(reflect(d, n));
				if (d.y < .0005f) d.y = .0005f;
				o = p + v3{0, .002f, 0};
				continue;
			}
			v3 q = turned(p);
			f u = (q.x / TW + 1) * .5f, v = (q.z / TW + 1) * .5f;
			if (u > 0 && u < 1 && v > 0 && v < 1) sum += w * board[(int)(v * TN) * TN + (int)(u * TN)];
			f fr = .05f + .95f * powf(1 - clampf(-d.y), 5);
			seen = false;
			if (r.next() < .5f) {
				w = w * (2 * fr);
				d = glossy(d, {0, 1, 0}, .30f, r);
				if (d.y <= 0) break;
			} else {
				w = w * v3{.018f, .024f, .034f} * 2.f;
				d = around({0, 1, 0}, sqrtf(r.next()), 2 * PI * r.next());
			}
			o = p + v3{0, .003f, 0};
			continue;
		}
		v3 p = o + d * t;
		v3 n = normal(p);
		if (seen) *touched = true;
		Mat m = scene == PB ? mat_pb(p, n) : mat_chip(p, n);
		sum += w * m.emit;
		f fr = m.metal ? m.gloss : m.gloss + (1 - m.gloss) * powf(1 - clampf(-dot(d, n)), 5) * (m.rough < .3f ? 1 : .4f);
		seen = false;
		if (r.next() < fr) {
			d = glossy(d, n, m.rough, r);
			if (dot(d, n) <= 0) break;
			if (m.metal) w = w * mix(m.alb, v3{1, 1, 1}, .25f);
		} else {
			d = around(n, sqrtf(r.next()), 2 * PI * r.next());
			w = w * m.alb;
		}
		o = p + n * (scene == PB ? .012f : .004f);
		f keep = fmaxf(w.x, fmaxf(w.y, w.z));
		if (bounce > 1) {
			if (r.next() > keep) break;
			w = w * (1 / fmaxf(keep, 1e-3f));
		}
	}
	return sum;
}

static f filmic(f x) {
	x = fmaxf(x, 0) * .92f;
	return clampf(x * (2.51f * x + .03f) / (x * (2.43f * x + .59f) + .14f));
}
static f srgb(f x) { x = clampf(x); return x <= .0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - .055f; }

static void blur(std::vector<v3> &im, int W, int H, f sigma) {
	int R = (int)(sigma * 2.6f);
	std::vector<f> k(R + 1);
	f sum = 0;
	for (int i = 0; i <= R; i++) { k[i] = expf(-i * i / (2 * sigma * sigma)); sum += i ? 2 * k[i] : k[i]; }
	std::vector<v3> tmp(W * H);
#pragma omp parallel for
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			v3 s = {0, 0, 0};
			for (int i = -R; i <= R; i++) s += im[y * W + std::clamp(x + i, 0, W - 1)] * k[abs(i)];
			tmp[y * W + x] = s * (1 / sum);
		}
#pragma omp parallel for
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			v3 s = {0, 0, 0};
			for (int i = -R; i <= R; i++) s += tmp[std::clamp(y + i, 0, H - 1) * W + x] * k[abs(i)];
			im[y * W + x] = s * (1 / sum);
		}
}

int main(int argc, char **argv) {
	if (argc < 6) { fprintf(stderr, "usage: studio powerbook|cutout|altivec W H SAMPLES pictures...\n"); return 2; }
	std::string name = argv[1];
	int W = atoi(argv[2]), H = atoi(argv[3]), N = atoi(argv[4]);
	v3 at, eye;
	f fov, lens = 0;
	f shift = 0;
	if (name == "altivec") {
		scene = CHIP;
		chip_img = load(argv[5]);
		lay_board();
		blo = {-40, 0, -40}; bhi = {40, .56f, 40};
		eye = {.35f, 5.1f, 8.3f}; at = {0.1f, .1f, -.10f};
		fov = 33 * PI / 180; lens = .115f;
	} else {
		cutout = name == "cutout";
		screen_img = load(argv[5]);
		keys_img = load(argv[6]);
		label_img = load(argv[7]);
		lay_keys();
		blo = {-13.9f, 0.1f, -19.2f}; bhi = {13.9f, 22.6f, 11.f};
		f az = 24 * PI / 180, el = 18 * PI / 180, R = 95;
		aim = -az;
		at = {0, 9.2f, -3.2f};
		eye = at + v3{sinf(az) * cosf(el), sinf(el), cosf(az) * cosf(el)} * R;
		fov = (cutout ? 23.5f : 38) * PI / 180;
		shift = cutout ? 0 : .055f;   // leave room above it for the words
	}
	v3 fw = norm(at - eye), right = norm(cross(fw, {0, 1, 0})), up = cross(right, fw);
	f focus = sqrtf(dot(at - eye, at - eye)) * (scene == CHIP ? .985f : 1);
	f k = tanf(fov / 2);
	std::vector<v3> img(W * H);
	std::vector<f> alpha(W * H);
	int done = 0;
#pragma omp parallel for schedule(dynamic, 2)
	for (int y = 0; y < H; y++) {
		for (int x = 0; x < W; x++) {
			Rng r = {(uint32_t)(x * 1973 + y * 9277 + 26699) * 2654435761u | 1};
			for (int i = 0; i < 6; i++) r.next();
			v3 s = {0, 0, 0};
			f cover = 0;
			int G = (int)ceilf(sqrtf((f)N));
			for (int i = 0; i < N; i++) {
				f px = x + (i % G + r.next()) / G, py = y + (i / G % G + r.next()) / G;
				f u = (2 * px - W) / W * k, v = ((H - 2 * py) / W + shift) * k;
				v3 d = norm(fw + right * u + up * v), o = eye;
				if (lens > 0) {
					v3 hit = eye + d * (focus / dot(d, fw));
					f a = 2 * PI * r.next(), q = lens * sqrtf(r.next());
					o = eye + right * (q * cosf(a)) + up * (q * sinf(a));
					d = norm(hit - o);
				}
				bool touched;
				v3 c = trace(o, d, r, &touched);
				cover += touched;
				f m = fmaxf(c.x, fmaxf(c.y, c.z));
				if (m > 5) c = c * (5 / m);
				s += c;
			}
			img[y * W + x] = s * (1.f / N);
			alpha[y * W + x] = cover / N;
		}
#pragma omp critical
		if (++done % (H / 10) == 0) fprintf(stderr, "%s %d%%\n", name.c_str(), done * 100 / H);
	}
	if (!cutout) {
		// The glow a lens gives bright things.
		for (int pass = 0; pass < 2; pass++) {
			std::vector<v3> g(W * H);
			for (int i = 0; i < W * H; i++) {
				f m = fmaxf(img[i].x, fmaxf(img[i].y, img[i].z)), o = fmaxf(0, m - (scene == CHIP ? .30f : .55f));
				g[i] = img[i] * (o / fmaxf(m, 1e-4f));
			}
			f sigma = (pass ? 26.f : 5.f) * W / 1024;
			blur(g, W, H, sigma);
			f amount = scene == CHIP ? (pass ? .28f : .22f) : (pass ? .10f : .08f);
			for (int i = 0; i < W * H; i++) img[i] += g[i] * amount;
		}
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++) {
				f dx = (2.f * x / W - 1), dy = (2.f * y / H - 1);
				img[y * W + x] = img[y * W + x] * (1 - .30f * step(.5f, 1.6f, dx * dx + dy * dy));
			}
	}
	printf("P6\n%d %d\n255\n", W, H);
	std::vector<unsigned char> out(W * H * 3);
	for (int i = 0; i < W * H; i++) {
		f n = cutout ? 0 : hash(i % W * 7 + 3, i / W * 13 + 1) + hash(i % W * 5 + 9, i / W * 3 + 77) - 1;
		f a = cutout && alpha[i] > 0 ? 1 / alpha[i] : 1;
		f c[3] = {img[i].x * a, img[i].y * a, img[i].z * a};
		for (int j = 0; j < 3; j++) out[i * 3 + j] = (unsigned char)clampf(srgb(filmic(c[j])) * 255 + .5f + n * .6f, 0, 255);
	}
	fwrite(out.data(), 1, out.size(), stdout);
	if (cutout) {
		FILE *fp = fopen("alpha.pgm", "wb");
		fprintf(fp, "P5\n%d %d\n255\n", W, H);
		for (f a : alpha) fputc((int)(clampf(a) * 255 + .5f), fp);
		fclose(fp);
	}
	return 0;
}
