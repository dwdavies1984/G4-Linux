/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * g4-power: Energy Saver for G4 Linux. As Mac OS X's "Processor Performance", set
 * apart for the power adapter and the battery (/etc/g4linux/energy):
 *
 *   highest    the processor at its full speed (cpufreq: performance), the graphics
 *              core at the top of Apple's own table
 *   automatic  the processor's speed by how busy it is; the graphics core at the top
 *              on the power adapter, at Apple's lowest on the battery
 *   reduced    the processor at its lowest speed (powersave), the graphics core lowest
 *
 * Automatic (the default for both) is done here, not by Linux's ondemand: the
 * PowerMac's cpufreq driver forbids that (CPUFREQ_NO_AUTO_DYNAMIC_SWITCHING), as a
 * change of speed goes through the PMU and stops the processor for some 30-40 ms
 * (timed on a 12-inch). So it changes seldom: up within a second of the processor
 * being half busy, down after 8 seconds under a fifth (userspace's scaling_setspeed).
 * Full speed is each Mac's own (cpuinfo_max_freq): no Mac runs slower than it can
 * when it's busy, whatever its processor.
 *
 * The graphics core's clock is changed only where G4 Linux has tried it: the 12-inch
 * PowerBook's GeForce FX Go5200 (NV34), between the levels of Apple's table in Open
 * Firmware (NVDA,Parent@10/NVPM: core 100/100/150 MHz, memory 200 at each, the same
 * voltage throughout), the way nouveau sets that PLL (setPLL_single in
 * devinit/nv04.c). Tried 32 times while a 3D program drew flat out: no errors.
 *
 * It looks at the power source (and the processor's load) every second, puts back a clock a sleep may have
 * reset, and writes what it set and the clocks it reads to /run/g4linux/power (for
 * the menu bar, which can't read the GPU's registers).
 *
 *   g4-power                         run (as root: /etc/init.d/g4-power)
 *   g4-power --once                  apply once, print the state, and exit
 *   g4-power --set adapter|battery highest|automatic|reduced
 *                                    change a setting (root: pkexec, from the menu)
 */
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CONF "/etc/g4linux/energy"
#define STATE "/run/g4linux/power"
#define CPUFREQ "/sys/devices/system/cpu/cpu0/cpufreq"
#define NVPLL 0x680500        /* the core's PLL */
#define MPLL 0x680504         /* the memory's */
#define POWERCTRL_1 0x001584  /* PMC power control 1: holds a PLL while it's rewritten */

static const char *modes[] = {"highest", "automatic", "reduced"};
static const char *governors[] = {"performance", "userspace", "powersave"};

static int mode_of(const char *s)
{
	for (int i = 0; i < 3; i++)
		if (!strcmp(s, modes[i])) return i;
	return -1;
}

/* ---- Settings ---- */

static int want_adapter = 1, want_battery = 1;   /* automatic, automatic */

static void read_conf(void)
{
	want_adapter = 1; want_battery = 1;
	FILE *f = fopen(CONF, "r");
	if (!f) return;
	char line[128];
	while (fgets(line, sizeof line, f)) {
		char key[32], val[32];
		if (sscanf(line, " %31[a-z] = %31[a-z]", key, val) != 2) continue;
		int m = mode_of(val);
		if (m < 0) continue;
		if (!strcmp(key, "adapter")) want_adapter = m;
		else if (!strcmp(key, "battery")) want_battery = m;
	}
	fclose(f);
}

static int write_conf(void)
{
	mkdir("/etc/g4linux", 0755);
	FILE *f = fopen(CONF ".new", "w");
	if (!f) return -1;
	fprintf(f, "# Energy Saver (g4-power): highest, automatic or reduced, for each power source.\n"
		   "adapter = %s\nbattery = %s\n", modes[want_adapter], modes[want_battery]);
	if (fclose(f)) return -1;
	return rename(CONF ".new", CONF);
}

/* ---- The power source ---- */

/* 1 on the power adapter (or a desktop: no battery), 0 on the battery. */
static int on_adapter(void)
{
	FILE *f = fopen("/proc/pmu/info", "r");
	if (f) {
		char line[128]; int ac = -1, n;
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "AC Power : %d", &n) == 1) ac = n;
		fclose(f);
		if (ac >= 0) return ac != 0;
	}
	glob_t g;
	int ac = 1;
	if (glob("/sys/class/power_supply/*/online", 0, NULL, &g) == 0) {
		for (size_t i = 0; i < g.gl_pathc; i++) {
			char type[256]; snprintf(type, sizeof type, "%s", g.gl_pathv[i]);
			strcpy(strrchr(type, '/'), "/type");
			FILE *t = fopen(type, "r"), *o = fopen(g.gl_pathv[i], "r");
			char ty[32] = "", on[8] = "";
			if (t) { if (!fgets(ty, sizeof ty, t)) ty[0] = 0; fclose(t); }
			if (o) { if (!fgets(on, sizeof on, o)) on[0] = 0; fclose(o); }
			if (!strncmp(ty, "Mains", 5)) ac = on[0] == '1';
		}
		globfree(&g);
	}
	return ac;
}

/* ---- The processor ---- */

static int read_line(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "r");
	if (!f) return -1;
	if (!fgets(buf, (int)n, f)) { fclose(f); return -1; }
	fclose(f);
	buf[strcspn(buf, "\n")] = 0;
	return 0;
}

static void set_governor(const char *g)
{
	char cur[64];
	if (read_line(CPUFREQ "/scaling_governor", cur, sizeof cur) || !strcmp(cur, g)) return;
	FILE *f = fopen(CPUFREQ "/scaling_governor", "w");
	if (f) { fputs(g, f); fclose(f); }
}

/* Automatic: how busy the processor was since the last look (0-100), from /proc/stat. */
static int busy_percent(void)
{
	static unsigned long long last_total, last_idle;
	unsigned long long v[8] = {0}, total = 0, idle;
	FILE *f = fopen("/proc/stat", "r");
	if (!f) return 0;
	int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
	fclose(f);
	if (n < 4) return 0;
	for (int i = 0; i < 8; i++) total += v[i];
	idle = v[3] + v[4];
	int busy = 0;
	if (last_total && total > last_total)
		busy = (int)(100 * ((total - last_total) - (idle - last_idle)) / (total - last_total));
	last_total = total; last_idle = idle;
	return busy;
}

static void automatic_speed(void)
{
	static int quiet;          /* looks in a row (a second apart) under a fifth busy */
	char lo[32], hi[32], cur[32];
	if (read_line(CPUFREQ "/cpuinfo_min_freq", lo, sizeof lo) || read_line(CPUFREQ "/cpuinfo_max_freq", hi, sizeof hi) ||
	    read_line(CPUFREQ "/scaling_cur_freq", cur, sizeof cur))
		return;
	int busy = busy_percent();
	const char *want = NULL;
	if (busy >= 50) { want = hi; quiet = 0; }
	else if (busy < 20) { if (++quiet >= 8) want = lo; }
	else quiet = 0;
	if (!want || !strcmp(want, cur)) return;
	FILE *f = fopen(CPUFREQ "/scaling_setspeed", "w");
	if (f) { fputs(want, f); fclose(f); }
}

/* ---- The graphics core (NV34) ---- */

static volatile uint32_t *bar0;     /* the GPU's registers, or NULL: leave it be */
static int gpu_low, gpu_high;       /* MHz, from Apple's table */
static double xtal;                 /* kHz */

static uint32_t rd(uint32_t a) { return bar0[a / 4]; }
static void wr(uint32_t a, uint32_t v) { bar0[a / 4] = v; __sync_synchronize(); }

/* Apple's table: the core's MHz at each level (28 bytes; levels at 16, memory at 20). */
static int read_nvpm(void)
{
	glob_t g;
	int ok = 0;
	if (glob("/sys/firmware/devicetree/base/*/NVDA,Parent@*/NVPM", 0, NULL, &g) && glob("/sys/firmware/devicetree/base/*/*/NVDA,Parent@*/NVPM", 0, NULL, &g))
		return 0;
	FILE *f = fopen(g.gl_pathv[0], "rb");
	unsigned char t[64];
	size_t n = f ? fread(t, 1, sizeof t, f) : 0;
	if (f) fclose(f);
	globfree(&g);
	if (n >= 24) {
		int levels = t[2] + 1;
		if (levels >= 1 && levels <= 4) {
			gpu_low = 1000; gpu_high = 0;
			for (int i = 0; i < levels; i++) {
				int c = t[16 + i];
				if (c < 50 || c > 300) return 0;
				if (c < gpu_low) gpu_low = c;
				if (c > gpu_high) gpu_high = c;
			}
			ok = gpu_high > 0;
		}
	}
	return ok;
}

/* The NV34's registers, if this is one and Apple's table is there. */
static void open_gpu(void)
{
	glob_t g;
	if (glob("/sys/bus/pci/devices/*/vendor", 0, NULL, &g)) return;
	for (size_t i = 0; i < g.gl_pathc && !bar0; i++) {
		char dir[256], buf[32], path[300];
		snprintf(dir, sizeof dir, "%s", g.gl_pathv[i]);
		*strrchr(dir, '/') = 0;
		if (read_line(g.gl_pathv[i], buf, sizeof buf) || strcmp(buf, "0x10de")) continue;
		snprintf(path, sizeof path, "%s/class", dir);
		if (read_line(path, buf, sizeof buf) || strncmp(buf, "0x0300", 6)) continue;
		snprintf(path, sizeof path, "%s/resource0", dir);
		int fd = open(path, O_RDWR | O_SYNC);
		if (fd < 0) continue;
		void *m = mmap(NULL, 0x1000000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		close(fd);
		if (m == MAP_FAILED) continue;
		bar0 = m;
		if (((rd(0) >> 20) & 0xff) != 0x34 || !read_nvpm()) {   /* only where it's been tried */
			munmap(m, 0x1000000); bar0 = NULL;
		}
	}
	globfree(&g);
	if (bar0) xtal = rd(0x101000) & (1 << 6) ? 14318.18 : 13500.0;
}

static double pll_mhz(uint32_t c)
{
	int M = c & 0xff, N = (c >> 8) & 0xff, P = (c >> 16) & 7;
	return M ? xtal * N / M / (1 << P) / 1000 : 0;
}

/* The core to mhz, as setPLL_single does: hold it (power control 1, bits 0-3 for the
 * NVPLL on chipset 0x34), write the half the direction needs first, then all of it.
 * M and the post divider stay as the firmware set them. */
static void set_core(int mhz)
{
	if (!bar0) return;
	uint32_t old = rd(NVPLL);
	int M = old & 0xff, N0 = (old >> 8) & 0xff, P = (old >> 16) & 7;
	int N = (int)lround(mhz * 1000.0 * M * (1 << P) / xtal);
	double vco = xtal * N / (M ? M : 1);
	if (!M || N < 1 || N > 255 || vco < 128000 || vco > 600000 || N == N0) return;
	uint32_t pll = (old & 0xfff80000) | (uint32_t)P << 16 | (uint32_t)N << 8 | (uint32_t)M;
	uint32_t pc = rd(POWERCTRL_1);
	wr(POWERCTRL_1, (pc & ~0xfu) | 1);
	if (N0 < N) wr(NVPLL, (uint32_t)P << 16 | (old & 0xffff));       /* up: post divider first */
	else wr(NVPLL, (old & 0xffff0000) | (uint32_t)N << 8 | (uint32_t)M); /* down: N and M first */
	(void)rd(NVPLL);
	wr(NVPLL, pll);
	wr(POWERCTRL_1, pc);
}

/* ---- Applying it, and saying what it did ---- */

static void apply(int quiet)
{
	int ac = on_adapter(), m = ac ? want_adapter : want_battery;
	set_governor(governors[m]);
	if (m == 1) automatic_speed();
	set_core(m == 0 || (m == 1 && ac) ? gpu_high : gpu_low);

	char cur[32] = "", gov[32] = "", lo[32] = "", hi[32] = "";
	read_line(CPUFREQ "/scaling_cur_freq", cur, sizeof cur);
	read_line(CPUFREQ "/scaling_governor", gov, sizeof gov);
	read_line(CPUFREQ "/cpuinfo_min_freq", lo, sizeof lo);
	read_line(CPUFREQ "/cpuinfo_max_freq", hi, sizeof hi);
	char s[512];
	int n = snprintf(s, sizeof s, "source=%s\nmode=%s\nadapter=%s\nbattery=%s\n"
			 "cpu_mhz=%ld\ncpu_min_mhz=%ld\ncpu_max_mhz=%ld\ncpu_governor=%s\n",
			 ac ? "adapter" : "battery", modes[m], modes[want_adapter], modes[want_battery],
			 atol(cur) / 1000, atol(lo) / 1000, atol(hi) / 1000, gov);
	if (bar0)
		n += snprintf(s + n, sizeof s - n, "gpu_core_mhz=%.1f\ngpu_memory_mhz=%.1f\ngpu_low_mhz=%d\ngpu_high_mhz=%d\n",
			      pll_mhz(rd(NVPLL)), pll_mhz(rd(MPLL)), gpu_low, gpu_high);
	mkdir("/run/g4linux", 0755);
	FILE *f = fopen(STATE ".new", "w");
	if (f) { fputs(s, f); fclose(f); rename(STATE ".new", STATE); }
	if (!quiet) fputs(s, stdout);
}

static volatile sig_atomic_t stop;
static void on_term(int sig) { (void)sig; stop = 1; }

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "--set")) {
		int m = mode_of(argv[3]);
		if (m < 0 || (strcmp(argv[2], "adapter") && strcmp(argv[2], "battery"))) {
			fprintf(stderr, "usage: g4-power --set adapter|battery highest|automatic|reduced\n");
			return 2;
		}
		read_conf();
		if (!strcmp(argv[2], "adapter")) want_adapter = m; else want_battery = m;
		if (write_conf()) { perror("g4-power: " CONF); return 1; }
		/* (The running service reads it again within a second.) */
		return 0;
	}
	int once = argc > 1 && !strcmp(argv[1], "--once");
	if (argc > 1 && !once) {
		fprintf(stderr, "usage: g4-power [--once | --set adapter|battery highest|automatic|reduced]\n");
		return 2;
	}
	read_conf();
	open_gpu();
	if (once) { apply(0); return 0; }
	signal(SIGTERM, on_term); signal(SIGINT, on_term);
	/* (A setting saved is a new file: its inode tells, even twice in a second.) */
	ino_t conf_ino = 0; time_t conf_mtime = 0;
	while (!stop) {
		struct stat st;
		if (stat(CONF, &st) == 0 && (st.st_ino != conf_ino || st.st_mtime != conf_mtime)) {
			conf_ino = st.st_ino; conf_mtime = st.st_mtime; read_conf();
		}
		apply(1);
		sleep(1);
	}
	unlink(STATE);
	return 0;
}
