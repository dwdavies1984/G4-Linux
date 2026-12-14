// G4 Linux's wallpapers: original landscapes and abstracts, ray-marched at
// the 12-inch PowerBook's 1024x768. Build and run with make-wallpapers.sh.
//
//   wallpapers SCENE [WIDTH HEIGHT SAMPLES] > picture.ppm   (SAMPLES squared per pixel)
//
// Scenes: dawn night dunes silk iris six
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <thread>
#include <atomic>

typedef float f;
struct v2 { f x, y; };
struct v3 { f x, y, z; };
static inline v2 operator+(v2 a, v2 b) { return {a.x + b.x, a.y + b.y}; }
static inline v2 operator-(v2 a, v2 b) { return {a.x - b.x, a.y - b.y}; }
static inline v2 operator*(v2 a, f s) { return {a.x * s, a.y * s}; }
static inline f dot(v2 a, v2 b) { return a.x * b.x + a.y * b.y; }
static inline f len(v2 a) { return sqrtf(dot(a, a)); }
static inline v3 operator+(v3 a, v3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static inline v3 operator-(v3 a, v3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static inline v3 operator*(v3 a, f s) { return {a.x * s, a.y * s, a.z * s}; }
static inline v3 operator*(v3 a, v3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
static inline v3 &operator+=(v3 &a, v3 b) { return a = a + b; }
static inline f dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline v3 norm(v3 a) { return a * (1.f / sqrtf(dot(a, a))); }
static inline v3 cross(v3 a, v3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static inline f clampf(f x, f a = 0, f b = 1) { return x < a ? a : x > b ? b : x; }
static inline f mix(f a, f b, f t) { return a + (b - a) * t; }
static inline v3 mix(v3 a, v3 b, f t) { return a + (b - a) * t; }
static inline f step(f a, f b, f x) { f t = clampf((x - a) / (b - a)); return t * t * (3 - 2 * t); }
static inline f sq(f x) { return x * x; }
static inline f fractf(f x) { return x - floorf(x); }
static const f PI = 3.14159265f;

// ---- Noise ----
static inline f hash(int x, int y) {
	uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	h ^= h >> 16;
	return (h & 0xffffff) / 16777216.f;
}
// Value noise with its slope: (value, d/dx, d/dy).
static inline v3 noised(v2 p) {
	f fx = floorf(p.x), fy = floorf(p.y);
	int ix = (int)fx, iy = (int)fy;
	f x = p.x - fx, y = p.y - fy;
	f ux = x * x * x * (x * (x * 6 - 15) + 10), uy = y * y * y * (y * (y * 6 - 15) + 10);
	f dx = 30 * x * x * (x * (x - 2) + 1), dy = 30 * y * y * (y * (y - 2) + 1);
	f a = hash(ix, iy), b = hash(ix + 1, iy), c = hash(ix, iy + 1), d = hash(ix + 1, iy + 1);
	f k1 = b - a, k2 = c - a, k4 = a - b - c + d;
	return {a + k1 * ux + k2 * uy + k4 * ux * uy, dx * (k1 + k4 * uy), dy * (k2 + k4 * ux)};
}
static inline f noise(v2 p) { return noised(p).x; }
static inline v2 turn(v2 p) { return {1.6f * p.x - 1.2f * p.y, 1.2f * p.x + 1.6f * p.y}; }
static f fbm(v2 p, int n) {
	f a = 0.5f, s = 0;
	for (int i = 0; i < n; i++) { s += a * noise(p); p = turn(p) + v2{17.3f, 9.1f}; a *= 0.5f; }
	return s;
}

struct Rng {  // per-sample jitter
	uint32_t s;
	f next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s & 0xffffff) / 16777216.f; }
};

// ======================= Southern Alps: dawn and night =======================
// A lake with the Alps behind it. Heights in a made-up unit; the lake is y = 0.
static f alps(v2 p, int octaves) {
	// Eroded mountains: each finer octave counts for less where it is steep.
	v2 q = p * 0.265f + v2{3.1f, 7.7f};
	f a = 0, b = 1;
	v2 d = {0, 0};
	for (int i = 0; i < octaves; i++) {
		v3 n = noised(q);
		d.x += n.y; d.y += n.z;
		a += b * n.x / (1 + dot(d, d));
		b *= i < 4 ? 0.5f : 0.46f;
		q = turn(q);
	}
	// The valley: the shore is near at the sides and far in the middle.
	f shore = 9.0f - 0.24f * p.x * p.x * (p.x > 0 ? 0.75f : 1.1f);
	f m = step(shore - 1.0f, shore + 9.5f, p.y);
	f h = 3.0f * a * m - 0.13f * (1 - m);
	// One great peak, right of centre, with a shoulder; a lesser one at left.
	v2 c = {(p.x - 2.3f) / 3.3f, (p.y - 17.5f) / 4.0f};
	h += 2.55f * expf(-powf(dot(c, c), .62f) * 2.1f) * (0.62f + 0.55f * a);
	v2 c2 = {(p.x + 6.4f) / 3.0f, (p.y - 16.5f) / 3.6f};
	h += 1.25f * expf(-powf(dot(c2, c2), .70f) * 1.9f) * (0.55f + 0.6f * a);
	return h - 0.04f;
}

struct Light { v3 sun, sunc, amb, fog; bool night; };

static f starfield(v3 rd, f density, v3 &tint) {
	// Stars on a grid over the sky; a few bright, most faint.
	f u = atan2f(rd.x, rd.z) * 300, v = asinf(clampf(rd.y, -1, 1)) * 300;
	f s = 0;
	tint = {1, 1, 1};
	for (int k = -1; k <= 1; k++) for (int j = -1; j <= 1; j++) {
		int cx = (int)floorf(u) + j, cy = (int)floorf(v) + k;
		if (hash(cx * 3 + 11, cy * 7 + 5) > density) continue;
		f px = cx + 0.2f + 0.6f * hash(cx, cy + 999), py = cy + 0.2f + 0.6f * hash(cx + 777, cy);
		f m = hash(cx + 31, cy + 57);
		f big = powf(m, 26);
		f b = 0.030f + .16f * powf(m, 5) + 1.0f * big;
		f r2 = (u - px) * (u - px) + (v - py) * (v - py);
		f g = b * expf(-r2 * (11 - 6 * big));
		if (g > s) {
			s = g;
			f t = hash(cx + 5, cy + 3);
			tint = t < 0.25f ? v3{1, .80f, .62f} : t < 0.6f ? v3{1, .98f, .95f} : v3{.70f, .82f, 1};
		}
	}
	return s;
}

static v3 sky_dawn(v3 rd) {
	f e = fmaxf(rd.y, 0);
	v3 c = mix(v3{1.10f, .60f, .42f}, v3{.96f, .52f, .58f}, step(0, .10f, e));
	c = mix(c, v3{.50f, .42f, .70f}, step(.06f, .27f, e));
	c = mix(c, v3{.17f, .26f, .56f}, step(.18f, .48f, e));
	c = mix(c, v3{.07f, .13f, .34f}, step(.40f, .85f, e));
	// The sun is about to come up, left of centre.
	f g = fmaxf(dot(rd, norm({-.42f, .05f, 1})), 0);
	c += v3{1.5f, .74f, .30f} * (.75f * powf(g, 26)) + v3{.9f, .35f, .2f} * (.30f * powf(g, 5));
	// High cirrus, lit pink from below.
	if (rd.y > .02f) {
		v2 q = {rd.x / (rd.y + .16f) * 1.5f, rd.z / (rd.y + .16f) * .55f};
		f w = fbm(q * 1.7f + v2{fbm(q, 4) * 2.4f, 3}, 6);
		f cl = step(.46f, .80f, w) * step(.05f, .20f, e) * (1 - step(.42f, .66f, e));
		c = mix(c, v3{1.25f, .62f, .56f}, cl * .62f);
	}
	return c;
}

static v3 sky_night(v3 rd, f stars = 1) {
	f e = fmaxf(rd.y, 0);
	v3 c = mix(v3{.020f, .060f, .075f}, v3{.007f, .018f, .042f}, step(0, .30f, e));
	c = mix(c, v3{.003f, .007f, .022f}, step(.25f, .85f, e));
	// The Milky Way, rising from the mountains to the upper right.
	v3 pole = norm({-.80f, .50f, .02f});
	f d = dot(rd, pole) + .04f;
	v3 ax = norm(cross(pole, {0, 1, 0})), ay = cross(pole, ax);
	v2 q = {atan2f(dot(rd, ax), dot(rd, ay)) * 2.2f, d * 3.0f};
	f n = fbm(q * 2.4f + v2{4, 8}, 7), n2 = fbm(q * 4.2f + v2{9, 1} + v2{n * 2.2f, n}, 7);
	f band = expf(-d * d / (2 * .17f * .17f)), core = expf(-d * d / (2 * .07f * .07f));
	f dust = step(.43f, .60f, n2) * expf(-d * d / (2 * .06f * .06f));
	v3 mw = v3{.030f, .040f, .068f} * (band * (.15f + 1.5f * n * n * 2)) + v3{.125f, .088f, .070f} * (core * (.10f + 2.0f * n * n));
	mw = mw * (1 - .86f * dust);
	f knot = step(.62f, .80f, fbm(q * 7 + v2{2, 2}, 4)) * core;
	mw += v3{.14f, .035f, .065f} * (knot * .55f);   // the pink of its nebulae
	c += mw;
	v3 tint;
	f s = stars * starfield(rd, .20f + .50f * band, tint);
	c += tint * (s * (1 - .7f * dust) * step(.01f, .16f, e));
	// The aurora australis, low in the south behind the mountains.
	f az = atan2f(rd.x, rd.z);
	for (int k = 0; k < 3; k++) {
		f w = az * (2.0f + k * .6f) + k * 4.1f;
		f base = .150f + .030f * k + .035f * sinf(w * 1.7f + k) + .018f * sinf(w * 4.1f + 2 * k);
		f rays = .25f + .55f * noise({az * 30 + k * 31 + sinf(az * 9) * 2, 2.f * k}) + .45f * noise({az * 85, 7.f + k});
		f up = e - base;
		f glow = up > 0 ? expf(-up * 8.5f) : expf(up * 38);
		f along = step(.22f, .85f, noise({w * 1.15f + 8.6f, 3.f + k})) * (1 - step(.35f, .8f, fabsf(az + .12f - .1f * k)));
		v3 col = mix(v3{.05f, .62f, .30f}, v3{.50f, .10f, .34f}, step(.02f, .16f, up));
		col = mix(col, v3{.22f, .06f, .40f}, step(.12f, .30f, up));
		c += col * (glow * rays * along * (.62f - .10f * k));
	}
	c += v3{.010f, .050f, .032f} * expf(-e * 7.f);   // its glow along the horizon
	return c;
}

static const v3 EYE = {0, .20f, 0};

// March a ray to the mountains. Returns the distance, or -1.
static f hit_alps(v3 ro, v3 rd, f t0, f tmax, int oct) {
	f t = t0, last = t0;
	for (int i = 0; i < 600 && t < tmax; i++) {
		v3 p = ro + rd * t;
		if (p.y > 7.0f && rd.y > 0) return -1;
		f h = p.y - alps({p.x, p.z}, oct);
		if (h < .0005f * t) {
			f a = last, b = t;  // refine
			for (int k = 0; k < 8; k++) {
				f m = .5f * (a + b);
				v3 q = ro + rd * m;
				if (q.y - alps({q.x, q.z}, oct) < .0004f * m) b = m; else a = m;
			}
			return b;
		}
		last = t;
		t += fmaxf(.26f * h, .0010f * t);
	}
	return -1;
}

static v3 shade_alps(v3 ro, v3 rd, f t, const Light &L, v3 sky, bool fine, f before = 0) {
	v3 p = ro + rd * t;
	f e = fmaxf(.0011f * t, .002f);
	int oct = fine ? 13 : 9;
	v2 g = {p.x, p.z};
	f h0 = alps(g, oct);
	v3 n = norm({alps(g - v2{e, 0}, oct) - alps(g + v2{e, 0}, oct), 2 * e, alps(g - v2{0, e}, oct) - alps(g + v2{0, e}, oct)});
	// Snow lies on the high, gentle slopes; rock shows on the steep ones.
	f r = fbm(g * 7, 5);
	f hi = step(.50f, 1.75f, h0 + 1.0f * (r - .5f));
	f snow = hi * step(.46f - .26f * hi, .74f - .26f * hi, n.y + .22f * (r - .5f));
	v3 rock = mix(v3{.105f, .088f, .090f}, v3{.20f, .165f, .15f}, fbm(g * 18, 4));
	v3 bush = mix(v3{.030f, .048f, .030f}, v3{.075f, .080f, .038f}, r);
	v3 alb = mix(bush, rock, step(.25f, 1.0f, h0 + .5f * r) );
	alb = mix(alb, rock, step(.75f, .45f, n.y));
	alb = mix(alb, v3{.80f, .84f, .92f}, snow);
	f sh = 1;
	if (dot(n, L.sun) > 0) {
		f res = 1, s = .03f;
		for (int i = 0; i < 70 && s < 14; i++) {
			v3 q = p + L.sun * s;
			f hh = q.y - alps({q.x, q.z}, 7);
			res = fminf(res, 18 * hh / s);
			if (res < .01f || q.y > 8) break;
			s += clampf(hh * .6f, .02f, .6f);
		}
		sh = step(0, 1, clampf(res));
	}
	f dif = fmaxf(dot(n, L.sun), 0) * sh;
	f up = .5f + .5f * n.y;
	f back = fmaxf(dot(n, norm({-L.sun.x, 0, -L.sun.z})), 0);
	v3 lin = L.sunc * dif + L.amb * up + L.amb * (.28f * back) + sky * (.12f * up);
	v3 c = alb * lin;
	// Haze fills the valleys and the distance.
	t += before;
	f fog = 1 - expf(-powf(t * .034f, 1.9f));
	f low = expf(-fmaxf(p.y, 0) * 3.4f) * step(6, 14, t) * (L.night ? .30f : .55f);
	return mix(c, L.fog, clampf(fog + low * (1 - fog)));
}

static v3 scene_alps(v2 uv, Rng &r, bool night) {
	Light L;
	if (night) {
		L = {norm({-.72f, .50f, -.50f}), v3{.105f, .135f, .20f}, v3{.014f, .030f, .046f}, v3{.014f, .045f, .050f}, true};
	} else {
		L = {norm({-.84f, .255f, -.42f}), v3{3.1f, 1.22f, .62f}, v3{.17f, .22f, .44f}, v3{.60f, .40f, .50f}, false};
	}
	v3 rd = norm({uv.x, uv.y + .30f, 1.75f});
	auto sky = [&](v3 d) { return night ? sky_night(d) : sky_dawn(d); };
	f t = hit_alps(EYE, rd, 2.f, 34.f, 10);
	f tw = rd.y < 0 ? -EYE.y / rd.y : 1e9f;
	if (t > 0 && t < tw) return shade_alps(EYE, rd, t, L, sky({rd.x, fabsf(rd.y), rd.z}), true);
	if (tw > 60) return sky(rd);
	// The lake: long low ripples, mirror-calm near the far shore.
	v3 p = EYE + rd * tw;
	f calm = clampf(1.6f / tw);
	v3 n1 = noised({p.x * 7, p.z * 22}), n2 = noised({p.x * 19 + 5, p.z * 60});
	f a = .010f + .030f * calm;
	v3 n = norm({(n1.y * .5f + n2.y * .35f) * a + (r.next() - .5f) * .004f, 1, (n1.z * .6f + n2.z * .4f) * a + (r.next() - .5f) * .012f});
	v3 rr = rd - n * (2 * dot(rd, n));
	if (rr.y < .004f) rr.y = .004f;
	rr = norm(rr);
	f t2 = hit_alps(p, rr, .6f, 30.f, 8);
	v3 s2 = night ? sky_night(rr, .15f) : sky(rr);   // ripples smear the stars away
	v3 ref = t2 > 0 ? shade_alps(p, rr, t2, L, s2, false, tw) : s2;
	f fres = .03f + .97f * powf(1 - fmaxf(-dot(rd, n), 0), 5);
	fres = mix(.50f, 1.f, clampf(fres));
	v3 deep = night ? v3{.004f, .012f, .018f} : v3{.030f, .055f, .105f};
	v3 c = mix(deep, ref, fres * .90f);
	// Morning mist where the lake meets the land.
	f mist = step(4.5f, 11.f, tw) * .40f;
	return mix(c, L.fog, mist);
}

// ================================= Dunes =================================
static f dune(v2 p, bool fine) {
	// Big dunes with a sharp crest: a long windward side, a short steep lee.
	v2 w = {fbm(p * .22f + v2{3, 1}, 3) * 3.2f, fbm(p * .20f + v2{8, 4}, 3) * 2.6f};
	f h = 0;
	f x = (p.x * .30f + p.y * .22f) + w.x * .62f;
	f t = fractf(x), k = floorf(x);
	f prof = t < .70f ? powf(t / .70f, 1.5f) : 1 - step(0, 1, (t - .70f) / .30f);
	f amp = .55f + .9f * noise({k * 3.7f + p.y * .16f, k * 1.3f + w.y * .4f});
	h += 1.25f * amp * prof;
	f y = (p.x * -.55f + p.y * .62f) + w.y * .55f;
	f t2 = fractf(y), k2 = floorf(y);
	f prof2 = t2 < .72f ? powf(t2 / .72f, 1.4f) : 1 - step(0, 1, (t2 - .72f) / .28f);
	h += .30f * prof2 * (.4f + .8f * noise({k2 * 2.1f, p.x * .3f}));
	if (fine) {
		f rp = p.x * 26 + p.y * 40 + 5 * fbm(p * 2.2f, 3);
		h += .0032f * sinf(rp) * step(.2f, .9f, noise(p * .8f));
	}
	return h;
}

static v3 scene_dunes(v2 uv, Rng &) {
	v3 ro = {0, 2.35f, 0};
	v3 rd = norm({uv.x, uv.y - .10f, 1.75f});
	v3 sun = norm({-.82f, .25f, .46f});
	f e = fmaxf(rd.y, 0);
	v3 sky = mix(v3{1.15f, .78f, .52f}, v3{.96f, .62f, .52f}, step(0, .10f, e));
	sky = mix(sky, v3{.46f, .56f, .72f}, step(.08f, .30f, e));
	sky = mix(sky, v3{.16f, .33f, .56f}, step(.24f, .60f, e));
	f gl = fmaxf(dot(rd, norm({-.80f, .12f, 1.2f})), 0);
	sky += v3{1.1f, .55f, .22f} * (.45f * powf(gl, 10));
	f t = 1, last = 1;
	bool hit = false;
	for (int i = 0; i < 500 && t < 70; i++) {
		v3 p = ro + rd * t;
		f h = p.y - dune({p.x, p.z}, false);
		if (h < .0006f * t) { hit = true; break; }
		if (p.y > 3.5f && rd.y > 0) break;
		last = t;
		t += fmaxf(.22f * h, .0016f * t);
	}
	if (!hit) return sky;
	f a = last, b = t;
	for (int k = 0; k < 9; k++) { f m = .5f * (a + b); v3 q = ro + rd * m; if (q.y < dune({q.x, q.z}, false)) b = m; else a = m; }
	t = b;
	v3 p = ro + rd * t;
	v2 g = {p.x, p.z};
	f ep = fmaxf(.0009f * t, .0025f);
	v3 n = norm({dune(g - v2{ep, 0}, true) - dune(g + v2{ep, 0}, true), 2 * ep, dune(g - v2{0, ep}, true) - dune(g + v2{0, ep}, true)});
	f sh = 1;
	if (dot(n, sun) > 0) {
		f res = 1, s = .05f;
		for (int i = 0; i < 90 && s < 16; i++) {
			v3 q = p + sun * s;
			f hh = q.y - dune({q.x, q.z}, false);
			res = fminf(res, 14 * hh / s);
			if (res < .01f || q.y > 4) break;
			s += clampf(hh * .5f, .03f, .5f);
		}
		sh = step(0, 1, clampf(res));
	}
	f dif = powf(fmaxf(dot(n, sun), 0), .85f) * sh;
	v3 sand = mix(v3{.62f, .33f, .165f}, v3{.74f, .44f, .24f}, fbm(g * 1.2f, 4));
	sand = sand * (.94f + .12f * hash((int)floorf(p.x * 420), (int)floorf(p.z * 420)));
	v3 c = sand * (v3{3.0f, 1.55f, .72f} * dif + v3{.15f, .19f, .40f} * (.5f + .5f * n.y) + v3{.30f, .16f, .10f} * (.5f - .5f * n.y));
	f fog = 1 - expf(-powf(t * .026f, 1.6f));
	return mix(c, mix(v3{1.06f, .70f, .50f}, sky, .35f), clampf(fog));
}

// ============================ Silk: the rainbow =============================
static const v3 SIX[6] = {  // the six colours, top to bottom, in linear light
	{.12f, .50f, .065f}, {.98f, .48f, .022f}, {.91f, .22f, .014f}, {.74f, .042f, .048f}, {.30f, .047f, .31f}, {.0f, .33f, .72f}};

static v3 scene_silk(v2 uv, Rng &) {
	f x = uv.x, y = uv.y;
	v3 c = mix(v3{.010f, .012f, .050f}, v3{.10f, .030f, .16f}, step(-1, 1.1f, y + .35f * x));
	c = mix(c, v3{.015f, .075f, .22f}, step(.1f, 1.5f, y - .45f * x));
	// Sheets of silk, back to front, each lit along its folded edge.
	for (int i = 0; i < 9; i++) {
		f k = i;
		f ed = .62f - .205f * k
			+ .30f * sinf(x * 1.15f + .55f * k + .4f)
			+ .10f * sinf(x * 2.3f - .9f * k + 1.1f)
			+ (.10f + .02f * k) * x;
		f d = ed - y;                       // below the edge of this sheet
		if (d <= 0) {                       // the shadow it throws on the sheet behind
			c = c * (1 - .38f * expf(d * 9.f));
			continue;
		}
		f u = k * .70f + d * 1.25f + .22f * x;
		f s = fractf(u / 6) * 6;
		int ia = (int)s;
		v3 col = mix(SIX[ia % 6], SIX[(ia + 1) % 6], step(0, 1, s - ia));
		f fold = sinf(x * 3.1f + d * 5.2f + k * 1.9f) + .5f * sinf(x * 6.3f - d * 4.1f + k * 2.7f);
		f lit = .42f + .30f * expf(-d * 2.6f) + .16f * fold;
		f sheen = powf(clampf(.5f + .5f * sinf(x * 3.1f + d * 5.2f + k * 1.9f + .7f)), 7);
		v3 sheet = col * (lit * 1.5f) + v3{1, .92f, .95f} * (sheen * .10f * expf(-d * 1.8f));
		sheet += mix(col, v3{1, 1, 1}, .55f) * (.75f * expf(-d * 42));   // the bright hem
		f alpha = .95f * expf(-d * .62f);
		f aa = clampf(d * 384 + .5f);
		c = mix(c, sheet, alpha * aa);
	}
	return c * 1.05f;
}

// ================================= Iris =================================
static v3 hue(f h) {
	f s = fractf(h) * 6;
	int a = (int)s;
	return mix(SIX[a % 6], SIX[(a + 1) % 6], step(0, 1, s - a));
}
static v3 scene_iris(v2 uv, Rng &) {
	v2 p = {uv.x, uv.y - .02f};
	v3 c = mix(v3{.022f, .020f, .045f}, v3{.004f, .004f, .010f}, clampf(len(p) * .75f));
	const int N = 30;
	for (int i = 0; i < N; i++) {
		f a = 2 * PI * i / N + .2f;
		v2 ctr = {cosf(a) * .40f, sinf(a) * .40f};
		f d = len(p - ctr), R = .47f;
		if (d < R) {
			f q = d / R;
			f rim = powf(q, 11), body = powf(q, 2.6f);
			f th = atan2f(p.y - ctr.y, p.x - ctr.x) - a;
			f lit = .55f + .45f * cosf(th - .9f);
			v3 col = hue(i / (f)N + .10f * q);
			f aa = clampf((R - d) * 384);
			c += (col * (body * .085f * lit) + mix(col, v3{1, 1, 1}, .06f) * (rim * .40f * lit)) * aa;
		}
	}
	f l = len(p);
	c = c * step(0, .085f, l) + v3{0, 0, 0};
	return c * 1.0f;
}

// ============================== Six colours ==============================
static v3 scene_six(v2 uv, Rng &) {
	f x = uv.x, y = uv.y;
	v3 c = mix(v3{.905f, .875f, .815f}, v3{.80f, .765f, .70f}, step(-1.2f, 1.4f, -y + .3f * x));
	// Six broad bands sweep up from the lower left and over the top right.
	f curve = -.60f + .95f * step(-1.1f, 1.0f, x) * 1.05f + .10f * sinf(x * 1.7f);
	f slope = (.95f * 1.05f * 6 * clampf((x + 1.1f) / 2.1f) * (1 - clampf((x + 1.1f) / 2.1f)) / 2.1f) + .17f * cosf(x * 1.7f);
	f d = (curve - y) / sqrtf(1 + slope * slope);
	const f wd = .115f;
	// A soft shadow under the whole sweep.
	f under = d - 6 * wd;
	if (under > 0) c = c * (1 - .42f * expf(-under * 9));
	if (d > 0 && d < 6 * wd) {
		f s = d / wd;
		int i = (int)s;
		f fr = s - i;
		v3 col = SIX[i];
		f lit = 1.10f - .22f * fr + .10f * sinf(x * 1.3f + .6f);
		col = col * lit + v3{1, 1, 1} * (.028f * expf(-fr * 22));
		if (i < 5) col = mix(col, SIX[i + 1] * .72f, step(.965f, 1.f, fr) * .5f);
		c = mix(c, col, clampf(fminf(d, 6 * wd - d) * 384));
	}
	return c;
}

// ---------------------------------------------------------------------------
static f tone(f x) {  // a gentle film curve, then sRGB
	x = fmaxf(x, 0);
	x = x * (2.35f * x + .03f) / (x * (2.18f * x + .59f) + .14f);
	x = clampf(x);
	return x <= .0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - .055f;
}
// ================================= Tasman =================================
// A swell rising out of the Tasman at first light, the low sun behind it: the
// light comes through its thin crest aqua, and deepens to blue where the water
// is thick. Ray-marched water with the sky reflected and refracted through it,
// the water's own colour from how far the light went through it, ripples on
// the surface, and the near water out of focus.
static const v3 T_SUN = norm(v3{.18f, .13f, 1});
static v3 sky_tasman(v3 rd) {
	f e = fmaxf(rd.y, 0);
	v3 c = mix(v3{.92f, .80f, .56f}, v3{.56f, .66f, .84f}, step(0, .12f, e));
	c = mix(c, v3{.16f, .36f, .76f}, step(.06f, .32f, e));
	c = mix(c, v3{.035f, .14f, .52f}, step(.25f, .62f, e));
	f g = fmaxf(dot(rd, T_SUN), 0);
	c += v3{1.6f, 1.05f, .55f} * (.40f * powf(g, 90)) + v3{.55f, .40f, .25f} * (.18f * powf(g, 9));
	// High thin cloud, lit warm on the sun's side.
	if (rd.y > .01f) {
		v2 q = {rd.x / (rd.y + .12f) * 1.2f, rd.z / (rd.y + .12f) * .45f};
		f w = fbm(q * 1.5f + v2{fbm(q * .8f, 4) * 2.2f, 1.7f}, 6);
		f cl = step(.56f, .86f, w) * step(.03f, .14f, e) * (1 - step(.35f, .65f, e));
		c = mix(c, mix(v3{.80f, .86f, .96f}, v3{1.15f, .95f, .75f}, powf(g, 4)), cl * .30f);
	}
	return c;
}
// The sea's height: the swell, steep on the side facing us, and long low swells beyond.
static f sea(f x, f z, bool fine) {
	f zc = 3.1f + .34f * x + .22f * sinf(x * .65f + .3f);
	f sz = z - zc;
	f A = 2.05f + 1.65f * tanhf((x - .05f) * .80f);
	f face = sz < 0 ? powf(expf(-sq(sz / (.70f + .10f * x))), 1.35f) : expf(-sq(sz / 2.6f));
	f h = A * face
		+ .10f * sinf(z * 1.05f + x * .35f) + .06f * sinf(z * 1.85f - x * .80f + 1.f)
		+ .04f * sinf(x * 1.7f + z * .6f + 2.f);
	if (fine) {
		h += .05f * (fbm(v2{x * 1.3f, z * 1.1f}, 4) - .5f);
		// Lines along the swell where the wind has dragged its face.
		f u = x * .94f + z * .34f, v = -x * .34f + z * .94f;
		h += .040f * (fbm(v2{u * 1.1f, v * 11.f}, 4) - .5f) * (.4f + face);
	}
	return h;
}
// The bottom: sand shelving away towards the swell, in ripples the waves left.
static f bed(f x, f z) {
	f u = x * .30f + z * .95f + .35f * fbm(v2{x * .7f, z * .7f}, 3);
	f rip = powf(1 - fabsf(sinf(u * 7.f)), 1.6f);
	return -.08f - .24f * fmaxf(z, 0) + .065f * rip + .03f * (fbm(v2{x * 1.5f, z * 1.5f}, 3) - .5f);
}
// Light on the sand, gathered into bright threads by the ripples above it.
static f caustic(f x, f z) {
	v2 p = {x * 3.2f, z * 3.2f};
	f a = 1 - fabsf(noise(p + v2{fbm(p * .5f, 2), 0}) * 2 - 1);
	f b = 1 - fabsf(noise(p * 1.9f + v2{3.1f, 7.7f}) * 2 - 1);
	return powf(a, 7) + .6f * powf(b, 9);
}
static v3 sea_normal(v3 p, f t) {
	f e = .004f + .0008f * t;
	f h = sea(p.x, p.z, true);
	v3 n = norm(v3{h - sea(p.x + e, p.z, true), e, h - sea(p.x, p.z + e, true)});
	// Ripples, finer than the march can see, faded with distance.
	f k = 1 / (1 + .25f * t);
	v3 r1 = noised(v2{p.x * 5.5f, p.z * 7.f}), r2 = noised(v2{p.x * 15.f + 3, p.z * 19.f}), r3 = noised(v2{p.x * 41.f + 7, p.z * 47.f});
	n = n + v3{r1.y * .018f + r2.y * .008f + r3.y * .003f, 0, r1.z * .018f + r2.z * .008f + r3.z * .003f} * (-k);
	// Low, long swells on the water in front, catching the light in bands.
	f calm = clampf(1 - sea(p.x, p.z, false) / .6f);
	v3 m1 = noised(v2{p.x * 1.4f, p.z * 3.2f}), m2 = noised(v2{p.x * 2.9f + 11, p.z * 6.5f});
	n = n + v3{m1.y * .20f + m2.y * .10f, 0, m1.z * .34f + m2.z * .18f} * (-calm * k);
	return norm(n);
}
static f hit_sea(v3 ro, v3 rd, f tmax) {
	f t = .05f, last = t;
	for (int i = 0; i < 900 && t < tmax; i++) {
		v3 p = ro + rd * t;
		f h = p.y - sea(p.x, p.z, true);
		if (h < .0004f * t) {
			f a = last, b = t;
			for (int k = 0; k < 10; k++) {
				f m = .5f * (a + b);
				v3 q = ro + rd * m;
				if (q.y - sea(q.x, q.z, true) < .0003f * m) b = m; else a = m;
			}
			return b;
		}
		last = t;
		t += fmaxf(.22f * h, .0015f * t + .002f);
	}
	return -1;
}
static v3 scene_tasman(v2 uv, Rng &r) {
	const v3 eye = {0, .34f, 0};
	v3 rd = norm(v3{uv.x, uv.y + .22f, 1.45f});
	// Out of focus away from the crest: a lens, focused 5.4 away.
	f focus = 3.0f, ap = .010f;
	f ang = 2 * PI * r.next(), rad = sqrtf(r.next()) * ap;
	v3 o = eye + v3{cosf(ang) * rad, sinf(ang) * rad, 0};
	rd = norm(eye + rd * (focus / rd.z) - o);
	f t = hit_sea(o, rd, 80.f);
	if (t < 0) return sky_tasman(rd) * .86f;
	v3 p = o + rd * t, n = sea_normal(p, t);
	if (dot(n, rd) > 0) n = norm(n - rd * (2 * dot(n, rd)));
	f cosi = -dot(rd, n);
	f F = .02f + .98f * powf(1 - cosi, 5);
	v3 rr = rd + n * (2 * cosi);
	v3 refl;
	// What the water in front mirrors: mostly the swell itself, else the sky.
	f t2 = rr.y > 0 ? hit_sea(p + n * .01f, rr, 14.f) : .01f;
	if (t2 > 0) {
		v3 p2 = p + n * .01f + rr * t2;
		f lit = clampf(p2.y / 2.3f);
		refl = mix(v3{.008f, .045f, .30f}, v3{.20f, .70f, .85f}, powf(lit, 1.5f)) + v3{.02f, .05f, .08f};
	} else {
		refl = sky_tasman(v3{rr.x, fmaxf(rr.y, .002f), rr.z});
		refl += v3{2.4f, 1.7f, 1.0f} * (1.2f * powf(fmaxf(dot(norm(rr), T_SUN), 0), 1200));   // the sun's glints
	}
	// Into the water: on until it comes out the far side of the swell (or doesn't).
	f eta = 1 / 1.333f, k = 1 - eta * eta * (1 - cosi * cosi);
	v3 rt = rd * eta + n * (eta * cosi - sqrtf(fmaxf(k, 0)));
	f L = 0; bool out = false, sand = false;
	v3 q = p;
	for (int i = 0; i < 120; i++) {
		f st = .012f + L * .05f;
		q = q + rt * st; L += st;
		if (q.y > sea(q.x, q.z, false) + .01f) { out = true; break; }
		if (q.y < bed(q.x, q.z)) { sand = true; break; }
		if (L > 4.5f) break;
	}
	const v3 sigma = {2.7f, 1.10f, .30f};     // water takes the red first, then the green
	v3 through = out ? sky_tasman(norm(rt * .6f + rd * .4f)) : v3{0, 0, 0};
	v3 absorb = {expf(-sigma.x * L), expf(-sigma.y * L), expf(-sigma.z * L)};
	v3 deepc = v3{.004f, .030f, .19f} + v3{.010f, .06f, .14f} * clampf(p.y * .6f);   // light scattered back from inside
	v3 tran = through * absorb + deepc * (v3{1, 1, 1} - absorb * (out ? 1.f : 0.f));
	if (sand) {
		// Down through the water to the sand, and back up to us.
		f down = fmaxf(sea(q.x, q.z, false) - q.y, 0) + L;
		v3 ab = {expf(-sigma.x * down), expf(-sigma.y * down), expf(-sigma.z * down)};
		f e = .01f, b0 = bed(q.x, q.z);
		v3 bn = norm(v3{b0 - bed(q.x + e, q.z), e, b0 - bed(q.x, q.z + e)});
		f shade = .30f + .70f * clampf(dot(bn, norm(v3{T_SUN.x - .3f, .42f, T_SUN.z})));
		f grain = .88f + .24f * noise(v2{q.x * 70.f, q.z * 70.f});
		v3 sandc = v3{.95f, .80f, .56f} * (shade * grain * (.55f + 1.5f * caustic(q.x, q.z)));
		tran = sandc * ab + deepc * (v3{1, 1, 1} - ab);
	}
	// The low sun shining through the thinnest water at the crest.
	if (out) tran += v3{1.4f, 1.1f, .6f} * (.9f * expf(-L * 5.f) * powf(fmaxf(dot(rt, T_SUN), 0), 6)) * absorb;
	v3 c = tran * (1 - F) + refl * F;
	// Haze far off.
	c = mix(c, sky_tasman(v3{rd.x, .01f, rd.z}), step(18.f, 75.f, t));
	return c * .86f;   // richer: the 12-inch's screen shows it light
}

static f srgb(f x) { x = clampf(x); return x <= .0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - .055f; }

int main(int argc, char **argv) {
	if (argc < 2) { fprintf(stderr, "usage: wallpapers SCENE [W H SAMPLES]\n"); return 2; }
	const char *name = argv[1];
	int W = argc > 2 ? atoi(argv[2]) : 1024, H = argc > 3 ? atoi(argv[3]) : 768, SS = argc > 4 ? atoi(argv[4]) : 4;
	std::vector<v3> img(W * H);
	bool flat = !strcmp(name, "six");
	// Rows shared out among the processor's threads.
	std::atomic<int> next{0};
	auto work = [&]() {
		for (int y; (y = next++) < H;)
		for (int x = 0; x < W; x++) {
			v3 s = {0, 0, 0};
			Rng r = {(uint32_t)(x * 1973 + y * 9277 + 26699) | 1};
			for (int i = 0; i < 4; i++) r.next();
			for (int j = 0; j < SS; j++)
				for (int i = 0; i < SS; i++) {
					f px = x + (i + r.next()) / SS, py = y + (j + r.next()) / SS;
					v2 uv = {(2 * px - W) / H, (H - 2 * py) / H};
					v3 c = !strcmp(name, "dawn") ? scene_alps(uv, r, false)
						: !strcmp(name, "night") ? scene_alps(uv, r, true)
						: !strcmp(name, "dunes") ? scene_dunes(uv, r)
						: !strcmp(name, "silk") ? scene_silk(uv, r)
						: !strcmp(name, "iris") ? scene_iris(uv, r)
						: !strcmp(name, "tasman") ? scene_tasman(uv, r)
						: scene_six(uv, r);
					c = {fminf(c.x, 6), fminf(c.y, 6), fminf(c.z, 6)};
					s += c;
				}
			img[y * W + x] = s * (1.f / (SS * SS));
		}
	};
	unsigned nt = std::max(1u, std::thread::hardware_concurrency());
	std::vector<std::thread> threads;
	for (unsigned i = 0; i < nt; i++) threads.emplace_back(work);
	for (auto &t : threads) t.join();
	printf("P6\n%d %d\n255\n", W, H);
	std::vector<unsigned char> out(W * H * 3);
	for (int i = 0; i < W * H; i++) {
		// A touch of noise hides the banding 8 bits would show.
		f n = hash(i % W * 7 + 3, i / W * 13 + 1) + hash(i % W * 5 + 9, i / W * 3 + 77) - 1;
		v3 c = img[i];
		f v[3] = {c.x, c.y, c.z};
		for (int k = 0; k < 3; k++)
			out[i * 3 + k] = (unsigned char)clampf((flat ? srgb(v[k]) : tone(v[k])) * 255 + .5f + n * .6f, 0, 255);
	}
	fwrite(out.data(), 1, out.size(), stdout);
	return 0;
}
