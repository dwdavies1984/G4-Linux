/*
 * g4-splash: G4 Linux's boot screen.
 *
 * The rainbow G4 appears in grey on the wallpaper's dark gradient and fills
 * with its colours, left to right, as OpenRC starts the machine's services.
 * When the login screen (or the live CD's desktop) takes the display, it
 * steps aside. Esc shows the boot messages instead.
 *
 * It draws on its own virtual console, in graphics mode, so the text of the
 * boot doesn't scribble over it; that text is still on the first console.
 *
 *   g4-splash            run if the kernel command line says "splash"
 *   g4-splash --force    run regardless (for trying it out)
 *   g4-splash --demo     fill over five seconds, then exit
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* ---- The G4's shapes (branding/art/g4shape.py, the same geometry) ---- */

#define GH 24.0     /* the letters' height, in units */
#define GT 4.0      /* stroke thickness */
#define GW 43.0     /* width of "G4" with the gap */

static const unsigned char STRIPES[6][3] = {
	{97, 187, 70}, {253, 184, 39}, {245, 130, 31},
	{224, 58, 62}, {150, 61, 151}, {0, 157, 220},
};
static const unsigned char UNLIT[3] = {54, 58, 68};

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static int in_round_rect(double x, double y, double x0, double y0, double x1, double y1, double r)
{
	if (x < x0 || x > x1 || y < y0 || y > y1)
		return 0;
	double cx = clampd(x, x0 + r, x1 - r), cy = clampd(y, y0 + r, y1 - r);
	return hypot(x - cx, y - cy) <= r;
}

static int letter_g(double x, double y)
{
	double w = 19;
	int outer = in_round_rect(x, y, 0, 0, w, GH, 8.5);
	int inner = in_round_rect(x, y, GT, GT, w - GT, GH - GT, 4.5);
	int mouth = x > w / 2 && y >= GT + 2 && y < GH / 2 + 0.5;
	int bar = x >= w / 2 + 0.5 && x <= w && y >= GH / 2 + 0.5 && y <= GH / 2 + GT;
	return (outer && !inner && !mouth) || bar;
}

static int letter_4(double x, double y)
{
	double w = 18;
	int stem = x >= w - GT - 2 && x <= w - 2;
	int bar = y >= GH - 9.5 && y < GH - 9.5 + GT && x <= w - 0.5;
	double ax = w - GT - 0.5, ay = 0.5, bx = 1.0, by = GH - 9.5 + GT / 2;
	double t = ((x - ax) * (bx - ax) + (y - ay) * (by - ay)) /
		   ((bx - ax) * (bx - ax) + (by - ay) * (by - ay));
	t = clampd(t, 0, 1);
	int diag = hypot(x - (ax + t * (bx - ax)), y - (ay + t * (by - ay))) <= GT * 0.47;
	return stem || bar || (diag && y < GH - 9.5 + GT && x <= w - 2);
}

static int inside(double x, double y)
{
	if (x < 20)
		return letter_g(x, y);
	if (x >= 24)
		return letter_4(x - 24, y);
	return 0;
}

/* ---- The framebuffer ---- */

static struct fb_var_screeninfo var;
static struct fb_fix_screeninfo fix;
static unsigned char *fb;
static int W, H, bpp;

static uint32_t pack(int r, int g, int b)
{
	return ((uint32_t)(r >> (8 - var.red.length)) << var.red.offset) |
	       ((uint32_t)(g >> (8 - var.green.length)) << var.green.offset) |
	       ((uint32_t)(b >> (8 - var.blue.length)) << var.blue.offset) |
	       (var.transp.length ? ((uint32_t)0xff >> (8 - var.transp.length)) << var.transp.offset : 0);
}

static void put(int x, int y, int r, int g, int b)
{
	unsigned char *p = fb + (size_t)y * fix.line_length + (size_t)x * (bpp / 8);
	uint32_t v = pack(r, g, b);
	if (bpp == 32)
		*(uint32_t *)p = v;
	else if (bpp == 16)
		*(uint16_t *)p = (uint16_t)v;
}

/* The wallpaper's gradient, top to bottom, and its rainbow rule at the foot. */
static void background(int y, int *r, int *g, int *b)
{
	double t = (double)y / (H - 1);
	*r = (int)(26 + (9 - 26) * t + 0.5);
	*g = (int)(29 + (10 - 29) * t + 0.5);
	*b = (int)(36 + (13 - 36) * t + 0.5);
}

/* ---- The logo, rasterised once ---- */

static int LX, LY, LW, LH;      /* where it sits, and its size, in pixels */
static unsigned char *cover;    /* 0-255: how much of each pixel the letters cover */

static void rasterise(void)
{
	LH = H * 232 / 768;                 /* as on the wallpaper */
	LW = (int)ceil(GW * LH / GH);
	LX = (W - LW) / 2;
	LY = (H - LH) / 2 - H * 40 / 768;
	cover = calloc((size_t)LW * LH, 1);
	double s = GH / LH;
	for (int y = 0; y < LH; y++)
		for (int x = 0; x < LW; x++) {
			int hits = 0;
			for (int i = 0; i < 4; i++)
				for (int j = 0; j < 4; j++)
					hits += inside((x + (i + 0.5) / 4) * s, (y + (j + 0.5) / 4) * s);
			cover[y * LW + x] = (unsigned char)(hits * 255 / 16);
		}
}

/* Draw logo columns [x0, x1) with the colour reaching `edge` (in pixels). */
static void draw_columns(int x0, int x1, double edge)
{
	if (x0 < 0) x0 = 0;
	if (x1 > LW) x1 = LW;
	for (int y = 0; y < LH; y++) {
		const unsigned char *lit = STRIPES[(int)clampd((double)y / LH * 6, 0, 5)];
		int br, bg, bb;
		background(LY + y, &br, &bg, &bb);
		for (int x = x0; x < x1; x++) {
			int c = cover[y * LW + x];
			/* A soft edge, eight pixels wide, between colour and grey. */
			double k = clampd((edge - x) / 8.0 + 0.5, 0, 1);
			double fr = UNLIT[0] + (lit[0] - UNLIT[0]) * k;
			double fg = UNLIT[1] + (lit[1] - UNLIT[1]) * k;
			double fb_ = UNLIT[2] + (lit[2] - UNLIT[2]) * k;
			put(LX + x, LY + y, (int)(br + (fr - br) * c / 255),
			    (int)(bg + (fg - bg) * c / 255), (int)(bb + (fb_ - bb) * c / 255));
		}
	}
}

static void draw_all(void)
{
	for (int y = 0; y < H; y++) {
		int r, g, b;
		background(y, &r, &g, &b);
		for (int x = 0; x < W; x++)
			put(x, y, r, g, b);
	}
	for (int y = H - 4; y < H; y++)
		for (int x = 0; x < W; x++) {
			const unsigned char *c = STRIPES[x * 6 / W];
			put(x, y, c[0], c[1], c[2]);
		}
	draw_columns(0, LW, -8);
}

/* ---- Our own console ---- */

static int tty0 = -1, tty = -1, vt = 0;
static struct termios saved;
/* Set when the kernel asks for the console (X or a login wants it). */
static volatile sig_atomic_t release_asked;
static void on_release(int sig) { (void)sig; release_asked = 1; }

static int active_vt(void)
{
	struct vt_stat st;
	return ioctl(tty0, VT_GETSTATE, &st) == 0 ? st.v_active : -1;
}

static int open_console(void)
{
	char path[32];
	snprintf(path, sizeof path, "/dev/tty%d", vt);
	return open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
}

/* init makes the console in front its own for each stage of the start-up, and the
 * kernel hangs that console up as the stage ends: what we opened goes dead, though the
 * console stays as we set it. Unnoticed, X's request for the screen reached us but our
 * answer got nowhere, and X waited for it for ever. Open it again. */
static void keep_console(void)
{
	int mode;
	if (tty < 0 || ioctl(tty, KDGETMODE, &mode) == 0)
		return;
	close(tty);
	tty = open_console();
	struct termios t = saved;
	t.c_lflag &= ~(ICANON | ECHO);
	tcsetattr(tty, TCSANOW, &t);
}

static int take_console(void)
{
	tty0 = open("/dev/tty0", O_RDWR | O_CLOEXEC);
	if (tty0 < 0)
		return -1;
	/* A console of its own, never the first: the live CD's desktop and the
	 * logins start there, and X starting on the splash's own console would
	 * go unnoticed, then be switched back to text under it. */
	vt = 8;
	tty = open_console();
	if (tty < 0) {
		if (ioctl(tty0, VT_OPENQRY, &vt) < 0 || vt < 2)
			return -1;
		tty = open_console();
		if (tty < 0)
			return -1;
	}
	ioctl(tty0, VT_ACTIVATE, vt);
	ioctl(tty0, VT_WAITACTIVE, vt);
	/* Process control of the console: the kernel will not switch away from
	 * a console in graphics mode on its own, so it must ask us (SIGUSR1),
	 * and we let go at once. Without this, X starting on another console
	 * waits until the splash gives up, and the login screen never comes. */
	signal(SIGUSR1, on_release);
	signal(SIGUSR2, SIG_IGN);
	struct vt_mode vm = {.mode = VT_PROCESS, .relsig = SIGUSR1, .acqsig = SIGUSR2};
	ioctl(tty, VT_SETMODE, &vm);
	ioctl(tty, KDSETMODE, KD_GRAPHICS);
	struct termios t;
	if (tcgetattr(tty, &saved) == 0) {
		t = saved;
		t.c_lflag &= ~(ICANON | ECHO);
		tcsetattr(tty, TCSANOW, &t);
	}
	return 0;
}

/* Give the screen back; to the first console if `show_text`. */
static void release_console(int show_text)
{
	keep_console();
	if (tty >= 0) {
		struct vt_mode vm = {.mode = VT_AUTO};
		ioctl(tty, VT_SETMODE, &vm);
		ioctl(tty, KDSETMODE, KD_TEXT);
		tcsetattr(tty, TCSANOW, &saved);
		if (show_text && active_vt() == vt)
			ioctl(tty0, VT_ACTIVATE, 1);
		close(tty);
		tty = -1;
	}
}

/* ---- How far the boot has got: OpenRC's own records ---- */

static int count_dir(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	int n = 0;
	if (!d)
		return 0;
	while ((e = readdir(d)))
		if (e->d_name[0] != '.')
			n++;
	closedir(d);
	return n;
}

static int planned;

/* Software Update installing a year's release at start-up (g4-major) says how far it has
 * got in /run/g4linux/update-progress ("FRACTION TEXT"): the G4 fills with that instead,
 * for as long as it takes. 1 if it is installing (*frac set), else 0. */
static int update_progress(double *frac)
{
	FILE *f = fopen("/run/g4linux/update-progress", "r");
	if (!f)
		return 0;
	double v = 0;
	int ok = fscanf(f, "%lf", &v) == 1;
	fclose(f);
	if (ok)
		*frac = clampd(v, 0, 1);
	return ok;
}

static double boot_progress(int *done)
{
	double installing;
	if (update_progress(&installing)) {
		*done = 0;
		return installing;
	}
	int started = count_dir("/run/openrc/started");
	char level[32] = "";
	FILE *f = fopen("/run/openrc/softlevel", "r");
	if (f) {
		if (fgets(level, sizeof level, f))
			level[strcspn(level, "\n")] = 0;
		fclose(f);
	}
	struct stat st;
	*done = stat("/run/openrc/started/display-manager", &st) == 0 ||
		(strcmp(level, "default") == 0 && count_dir("/run/openrc/starting") == 0 &&
		 started >= planned - 1);
	if (started >= planned)
		planned = started + 1;      /* services pulled in by others */
	return *done ? 1.0 : (double)started / planned;
}

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

#ifndef SPLASH_TEST
int main(int argc, char **argv)
{
	int force = 0, demo = 0;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--force")) force = 1;
		else if (!strcmp(argv[i], "--demo")) force = demo = 1;
		else { fprintf(stderr, "usage: g4-splash [--force|--demo]\n"); return 2; }
	}
	if (!force) {
		char cmd[4096] = "";
		FILE *f = fopen("/proc/cmdline", "r");
		if (f) { if (!fgets(cmd, sizeof cmd, f)) cmd[0] = 0; fclose(f); }
		char *p = cmd;
		int found = 0;
		for (char *tok; (tok = strtok(p, " \n")); p = NULL)
			if (!strcmp(tok, "splash")) found = 1;
		if (!found)
			return 0;
	}

	int fd = open("/dev/fb0", O_RDWR | O_CLOEXEC);
	if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) < 0) {
		fprintf(stderr, "g4-splash: no framebuffer: %s\n", strerror(errno));
		return 1;
	}
	W = var.xres; H = var.yres; bpp = var.bits_per_pixel;
	if ((bpp != 32 && bpp != 16) || fix.visual != FB_VISUAL_TRUECOLOR || W < 320 || H < 240) {
		fprintf(stderr, "g4-splash: unsupported screen (%dx%d, %d bits)\n", W, H, bpp);
		return 1;
	}
	fb = mmap(NULL, fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (fb == MAP_FAILED)
		return 1;
	fb += (size_t)var.yoffset * fix.line_length + (size_t)var.xoffset * (bpp / 8);

	if (take_console() < 0) {
		fprintf(stderr, "g4-splash: no free console\n");
		return 1;
	}
	signal(SIGTERM, on_signal);
	signal(SIGINT, on_signal);
	signal(SIGHUP, on_signal);

	planned = count_dir("/etc/runlevels/sysinit") + count_dir("/etc/runlevels/boot") +
		  count_dir("/etc/runlevels/default");
	if (planned < 1)
		planned = 1;

	rasterise();
	draw_all();

	double start = now(), shown = 0, finished_at = 0;
	int show_text = 0;
	while (!stop) {
		int done = 0;
		double target = demo ? clampd((now() - start) / 5.0, 0, 1) : boot_progress(&done);
		if (demo && target >= 1)
			done = 1;
		/* Glide towards the target: never back, never jumping. */
		double next = shown + (target - shown) * 0.12;
		if (target - shown > 0.002 && next - shown < 0.002) next = shown + 0.002;
		if (next > target) next = target;
		if (next > shown) {
			int a = (int)(shown * LW), b = (int)(next * LW);
			draw_columns(a - 8, b + 9, next * LW);
			shown = next;
		}
		if (done && shown >= 0.999 && !finished_at)
			finished_at = now();

		/* Someone wants the screen (X, a login): let the switch happen, and
		 * our work is done. */
		keep_console();
		if (release_asked) {
			ioctl(tty, VT_RELDISP, 1);
			break;
		}
		/* Someone else took the screen: our work is done. */
		int act = active_vt();
		if (act > 0 && act != vt)
			break;
		/* Esc: the boot messages, please. */
		char c;
		while (read(tty, &c, 1) == 1)
			if (c == 27) { show_text = 1; stop = 1; }
		if (demo && finished_at && now() - finished_at > 1.5)
			break;
		/* Nothing took over: show the text console's login prompt. (Not while
		 * Software Update installs: that takes as long as it takes.) */
		double frac;
		if (update_progress(&frac))
			start = now();
		else if ((finished_at && now() - finished_at > 45) || now() - start > 300) {
			show_text = 1;
			break;
		}
		usleep(40000);
	}
	release_console(show_text || demo);
	return 0;
}
#endif
