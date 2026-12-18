/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The Mac as a whole, for the panels under the table: the processor (/proc/stat,
 * /proc/loadavg), memory (/proc/meminfo, compressed memory from zram, and pressure
 * from /proc/pressure/memory where the kernel has it), the disks (/proc/diskstats),
 * the network (/proc/net/dev), and power: Energy Saver's state, which g4-power writes
 * to /run/g4linux/power (it alone can read the graphics core's clocks), and the
 * battery, from the PMU (/proc/pmu) on a PowerBook or iBook, else power_supply. */
#include "activity.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

Sys sys;
int hist_count;
static int hist_head;
static double hist[N_H][HIST];
static char sbuf[16384];
static GPtrArray *zrams;                /* "/sys/block/zram0/mm_stat" ... */
static GHashTable *whole_disks;         /* name -> 1 a whole disk, 2 not */

static ssize_t slurp(const char *path)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	size_t got = 0;
	for (;;) {
		ssize_t n = read(fd, sbuf + got, sizeof sbuf - 1 - got);
		if (n <= 0)
			break;
		got += n;
		if (got >= sizeof sbuf - 1)
			break;
	}
	close(fd);
	sbuf[got] = 0;
	return got;
}

/* "key=value" or "key : value", a line of TEXT (as the menu bar's Activity reads them). */
static gboolean text_value(const char *text, const char *key, char *out, size_t n)
{
	size_t k = strlen(key);
	for (const char *l = text; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		if (strncmp(l, key, k))
			continue;
		const char *v = l + k;
		while (*v == ' ' || *v == '\t')
			v++;
		if (*v != '=' && *v != ':')
			continue;
		v++;
		while (*v == ' ' || *v == '\t')
			v++;
		size_t len = strcspn(v, "\n");
		if (len >= n)
			len = n - 1;
		memcpy(out, v, len);
		out[len] = 0;
		return TRUE;
	}
	return FALSE;
}

static double text_number(const char *text, const char *key, double none)
{
	char v[48];
	return text_value(text, key, v, sizeof v) ? g_ascii_strtod(v, NULL) : none;
}

static double file_number(const char *path)
{
	return slurp(path) > 0 ? g_ascii_strtod(sbuf, NULL) : -1;
}

/* ---- The processor ---- */

static void look_processor(void)
{
	static unsigned long long last[8];
	unsigned long long v[8] = {0};
	if (slurp("/proc/stat") > 0 &&
	    sscanf(sbuf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) >= 4) {
		unsigned long long d[8], total = 0;
		for (int i = 0; i < 8; i++) {
			d[i] = v[i] >= last[i] ? v[i] - last[i] : 0;
			total += d[i];
		}
		if (last[3] && total) {
			sys.user = 100.0 * (d[0] + d[1]) / total;
			sys.system = 100.0 * (d[2] + d[5] + d[6] + d[7]) / total;
			sys.idle = MAX(0, 100.0 - sys.user - sys.system);
		} else {
			sys.user = sys.system = 0;
			sys.idle = 100;
		}
		memcpy(last, v, sizeof last);
	}
	if (slurp("/proc/loadavg") > 0) {
		char *e = sbuf;
		for (int i = 0; i < 3; i++)
			sys.load[i] = g_ascii_strtod(e, &e);
		char *slash = strchr(e, '/');
		sys.all_threads = slash ? atoi(slash + 1) : 0;
	}
}

/* ---- Memory ---- */

static guint64 kb(const char *text, const char *key)
{
	return (guint64)MAX(0, text_number(text, key, 0)) * 1024;
}

static void look_memory(void)
{
	if (slurp("/proc/meminfo") <= 0)
		return;
	sys.mem_total = kb(sbuf, "MemTotal");
	guint64 free_ = kb(sbuf, "MemFree");
	sys.buffers = kb(sbuf, "Buffers");
	sys.cached = kb(sbuf, "Cached");
	sys.mem_avail = text_number(sbuf, "MemAvailable", -1) >= 0 ? kb(sbuf, "MemAvailable") : free_ + sys.cached + sys.buffers;
	sys.mem_used = sys.mem_total > sys.mem_avail ? sys.mem_total - sys.mem_avail : 0;
	sys.app = kb(sbuf, "AnonPages");
	sys.kernel = kb(sbuf, "SUnreclaim") + kb(sbuf, "KernelStack") + kb(sbuf, "PageTables");
	sys.swap_total = kb(sbuf, "SwapTotal");
	guint64 swap_free = kb(sbuf, "SwapFree");
	sys.swap_used = sys.swap_total > swap_free ? sys.swap_total - swap_free : 0;

	/* Compressed memory: what each zram device holds, and what it takes. */
	sys.zram_stored = sys.zram_used = 0;
	sys.have_zram = zrams && zrams->len;
	for (guint i = 0; zrams && i < zrams->len; i++) {
		if (slurp(zrams->pdata[i]) <= 0)
			continue;
		char *e;
		sys.zram_stored += g_ascii_strtoull(sbuf, &e, 10);
		g_ascii_strtoull(e, &e, 10);                    /* compr_data_size */
		sys.zram_used += g_ascii_strtoull(e, &e, 10);   /* mem_used_total */
	}

	/* Pressure: how much of the last 10 seconds something waited for memory, where the
	 * kernel keeps count; else a guess from how little memory is left. 0-100, where
	 * 30 and 60 are where the graph turns yellow and red. */
	sys.psi = FALSE;
	if (slurp("/proc/pressure/memory") > 0) {
		char *a = strstr(sbuf, "some avg10=");
		if (a) {
			sys.psi = TRUE;
			sys.pressure = MIN(100, g_ascii_strtod(a + 11, NULL) * 4);
		}
	}
	if (!sys.psi && sys.mem_total) {
		double used = 1.0 - (double)sys.mem_avail / sys.mem_total;
		sys.pressure = CLAMP((used - 0.6) / 0.35, 0, 1) * 100;
	}
}

/* ---- Disks ---- */

static gboolean whole_disk(const char *name)
{
	int known = GPOINTER_TO_INT(g_hash_table_lookup(whole_disks, name));
	if (!known) {
		/* Partitions aren't in /sys/block; loop, RAM and compressed-memory devices,
		 * and device-mapper and RAID devices over other disks, would count twice. */
		static const char *skip[] = {"loop", "ram", "zram", "dm-", "md", "nbd", NULL};
		gboolean ok = TRUE;
		for (int i = 0; skip[i]; i++)
			ok &= !g_str_has_prefix(name, skip[i]);
		g_autofree char *dir = g_strdup_printf("/sys/block/%s", name);
		ok = ok && access(dir, F_OK) == 0;
		known = ok ? 1 : 2;
		g_hash_table_insert(whole_disks, g_strdup(name), GINT_TO_POINTER(known));
	}
	return known == 1;
}

static void look_disks(double dt)
{
	if (slurp("/proc/diskstats") <= 0)
		return;
	guint64 rd_ops = 0, wr_ops = 0, rd = 0, wr = 0;
	for (char *l = sbuf; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		unsigned maj, min;
		char name[40];
		unsigned long long f[8];
		if (sscanf(l, " %u %u %39s %llu %llu %llu %llu %llu %llu %llu", &maj, &min, name,
			   &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6]) != 10)
			continue;
		if (!whole_disk(name))
			continue;
		rd_ops += f[0];
		rd += f[2] * 512;                               /* sectors are 512 bytes here, always */
		wr_ops += f[4];
		wr += f[6] * 512;
	}
	if (dt > 0 && sys.rd_bytes) {
		sys.rd_ops_s = (rd_ops >= sys.rd_ops ? rd_ops - sys.rd_ops : 0) / dt;
		sys.wr_ops_s = (wr_ops >= sys.wr_ops ? wr_ops - sys.wr_ops : 0) / dt;
		sys.rd_s = (rd >= sys.rd_bytes ? rd - sys.rd_bytes : 0) / dt;
		sys.wr_s = (wr >= sys.wr_bytes ? wr - sys.wr_bytes : 0) / dt;
	}
	sys.rd_ops = rd_ops;
	sys.wr_ops = wr_ops;
	sys.rd_bytes = rd;
	sys.wr_bytes = wr;
}

/* ---- Network ---- */

static void look_network(double dt)
{
	if (slurp("/proc/net/dev") <= 0)
		return;
	guint64 rxp = 0, txp = 0, rxb = 0, txb = 0;
	for (int i = 0; i < sys.n_ifs; i++)
		sys.ifs[i].seen = FALSE;
	for (char *l = sbuf; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
		char *colon = strchr(l, ':'), *nl = strchr(l, '\n');
		if (!colon || (nl && colon > nl))
			continue;
		char name[16];
		const char *s = l;
		while (*s == ' ')
			s++;
		size_t n = MIN((size_t)(colon - s), sizeof name - 1);
		memcpy(name, s, n);
		name[n] = 0;
		if (!strcmp(name, "lo"))
			continue;
		unsigned long long f[10];
		if (sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
			   &f[0], &f[1], &f[2], &f[3], &f[4], &f[5], &f[6], &f[7], &f[8], &f[9]) != 10)
			continue;
		rxb += f[0];
		rxp += f[1];
		txb += f[8];
		txp += f[9];
		NetIf *it = NULL;
		for (int i = 0; i < sys.n_ifs && !it; i++)
			if (!strcmp(sys.ifs[i].name, name))
				it = &sys.ifs[i];
		if (!it && sys.n_ifs < (int)G_N_ELEMENTS(sys.ifs)) {
			it = &sys.ifs[sys.n_ifs++];
			memset(it, 0, sizeof *it);
			g_strlcpy(it->name, name, sizeof it->name);
			it->rx = f[0];
			it->tx = f[8];
		}
		if (!it)
			continue;
		if (dt > 0) {
			it->rx_s = (f[0] >= it->rx ? f[0] - it->rx : 0) / dt;
			it->tx_s = (f[8] >= it->tx ? f[8] - it->tx : 0) / dt;
		}
		it->rx = f[0];
		it->tx = f[8];
		it->seen = TRUE;
	}
	/* Interfaces that have gone (a USB adaptor unplugged). */
	for (int i = 0; i < sys.n_ifs;)
		if (!sys.ifs[i].seen)
			sys.ifs[i] = sys.ifs[--sys.n_ifs];
		else
			i++;
	if (dt > 0 && sys.rx_pkts + sys.tx_pkts) {
		sys.rx_pkts_s = (rxp >= sys.rx_pkts ? rxp - sys.rx_pkts : 0) / dt;
		sys.tx_pkts_s = (txp >= sys.tx_pkts ? txp - sys.tx_pkts : 0) / dt;
		sys.rx_s = (rxb >= sys.rx_bytes ? rxb - sys.rx_bytes : 0) / dt;
		sys.tx_s = (txb >= sys.tx_bytes ? txb - sys.tx_bytes : 0) / dt;
	}
	sys.rx_pkts = rxp;
	sys.tx_pkts = txp;
	sys.rx_bytes = rxb;
	sys.tx_bytes = txb;
}

/* ---- Power ---- */

static void look_power_supply(void)
{
	GDir *d = g_dir_open("/sys/class/power_supply", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));) {
		g_autofree char *base = g_build_filename("/sys/class/power_supply", n, NULL);
		g_autofree char *type_f = g_build_filename(base, "type", NULL);
		if (slurp(type_f) <= 0)
			continue;
		if (g_str_has_prefix(sbuf, "Mains")) {
			g_autofree char *on = g_build_filename(base, "online", NULL);
			sys.adapter = file_number(on) > 0;
		} else if (g_str_has_prefix(sbuf, "Battery")) {
			g_autofree char *cap = g_build_filename(base, "capacity", NULL);
			g_autofree char *status = g_build_filename(base, "status", NULL);
			g_autofree char *e_now = g_build_filename(base, "energy_now", NULL);
			g_autofree char *e_full = g_build_filename(base, "energy_full", NULL);
			g_autofree char *p_now = g_build_filename(base, "power_now", NULL);
			sys.have_battery = TRUE;
			sys.battery_pc = file_number(cap);
			if (slurp(status) > 0)
				sys.charging = g_str_has_prefix(sbuf, "Charging");
			double en = file_number(e_now), ef = file_number(e_full), pw = file_number(p_now);
			if (pw > 0) {
				sys.watts = pw / 1e6;
				if (sys.charging && ef > en)
					sys.minutes_left = (long)((ef - en) / pw * 60);
				else if (!sys.charging && en > 0)
					sys.minutes_left = (long)(en / pw * 60);
			}
		}
	}
	if (d)
		g_dir_close(d);
}

static void look_power(void)
{
	const char *file = g_getenv("G4_ACTIVITY_POWER_FILE");
	const char *pmu = g_getenv("G4_ACTIVITY_PMU_DIR");
	if (!file)
		file = "/run/g4linux/power";
	if (!pmu)
		pmu = "/proc/pmu";
	sys.adapter = TRUE;
	sys.have_battery = sys.charging = FALSE;
	sys.battery_pc = sys.watts = -1;
	sys.minutes_left = -1;
	sys.mode[0] = sys.adapter_mode[0] = sys.battery_mode[0] = sys.governor[0] = 0;
	sys.gpu_core = sys.gpu_mem = 0;
	sys.cpu_mhz = sys.cpu_min_mhz = sys.cpu_max_mhz = 0;
	sys.have_power = slurp(file) > 0;
	if (sys.have_power) {
		char v[32];
		if (text_value(sbuf, "source", v, sizeof v))
			sys.adapter = !strcmp(v, "adapter");
		text_value(sbuf, "mode", sys.mode, sizeof sys.mode);
		text_value(sbuf, "adapter", sys.adapter_mode, sizeof sys.adapter_mode);
		text_value(sbuf, "battery", sys.battery_mode, sizeof sys.battery_mode);
		text_value(sbuf, "cpu_governor", sys.governor, sizeof sys.governor);
		sys.cpu_mhz = text_number(sbuf, "cpu_mhz", 0);
		sys.cpu_min_mhz = text_number(sbuf, "cpu_min_mhz", 0);
		sys.cpu_max_mhz = text_number(sbuf, "cpu_max_mhz", 0);
		sys.gpu_core = text_number(sbuf, "gpu_core_mhz", 0);
		sys.gpu_mem = text_number(sbuf, "gpu_memory_mhz", 0);
	}
	if (sys.cpu_mhz <= 0) {
		sys.cpu_mhz = file_number("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq") / 1000;
		sys.cpu_max_mhz = file_number("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq") / 1000;
	}
	/* No cpufreq (a Mac mini): the speed never changes, so /proc/cpuinfo is read once. */
	static double fixed_mhz = -1;
	if (sys.cpu_mhz <= 0 && fixed_mhz < 0) {
		fixed_mhz = 0;
		if (slurp("/proc/cpuinfo") > 0) {
			fixed_mhz = text_number(sbuf, "clock", 0);      /* PowerPC: "clock : 1249.999MHz" */
			if (fixed_mhz <= 0)
				fixed_mhz = text_number(sbuf, "cpu MHz", 0);
		}
	}
	if (sys.cpu_mhz <= 0) {
		sys.cpu_mhz = fixed_mhz;
		sys.cpu_max_mhz = 0;
	}

	/* The PMU (PowerBooks and iBooks): the power adapter, and the battery's charge,
	 * current (mA, negative while it runs the Mac), voltage (mV) and time left (s). */
	g_autofree char *info = g_build_filename(pmu, "info", NULL);
	g_autofree char *bat = g_build_filename(pmu, "battery_0", NULL);
	gboolean have_pmu = FALSE;
	if (slurp(info) > 0) {
		have_pmu = TRUE;
		if (!sys.have_power)
			sys.adapter = text_number(sbuf, "AC Power", 1) != 0;
	}
	if (slurp(bat) > 0) {
		char fl[32];
		unsigned long flags = text_value(sbuf, "flags", fl, sizeof fl) ? strtoul(fl, NULL, 16) : 1;
		double charge = text_number(sbuf, "charge", -1), max = text_number(sbuf, "max_charge", -1);
		double cur = text_number(sbuf, "current", 0), volt = text_number(sbuf, "voltage", 0);
		double rem = text_number(sbuf, "time rem.", -1);
		if ((flags & 1) && max > 0) {
			sys.have_battery = TRUE;
			sys.charging = (flags & 2) != 0;
			sys.battery_pc = CLAMP(100 * charge / max, 0, 100);
			if (cur != 0 && volt > 0)
				sys.watts = fabs(cur) * volt / 1e6;
			if (rem > 0)
				sys.minutes_left = (long)(rem / 60);
		}
	} else if (!have_pmu) {
		look_power_supply();
	}
}

/* ---- Sampling ---- */

void sys_init(void)
{
	sys.cpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
	if (sys.cpus < 1)
		sys.cpus = 1;
	whole_disks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	zrams = g_ptr_array_new_with_free_func(g_free);
	GDir *d = g_dir_open("/sys/block", 0, NULL);
	for (const char *n; d && (n = g_dir_read_name(d));)
		if (g_str_has_prefix(n, "zram"))
			g_ptr_array_add(zrams, g_strdup_printf("/sys/block/%s/mm_stat", n));
	if (d)
		g_dir_close(d);
}

static void push(HistKind h, double v)
{
	hist[h][hist_head] = v;
}

void sys_sample(double dt)
{
	look_processor();
	altivec_sample();
	look_memory();
	look_disks(dt);
	look_network(dt);
	if (act_needs & NEED_POWER)
		look_power();
	push(H_USER, sys.user);
	push(H_SYSTEM, sys.system);
	push(H_PRESSURE, sys.pressure);
	push(H_ENERGY, proc_totals.energy);
	push(H_RD, sys.rd_s);
	push(H_WR, sys.wr_s);
	push(H_RX, sys.rx_s);
	push(H_TX, sys.tx_s);
	push(H_ALTIVEC, sys.have_altivec ? sys.altivec : 0);
	hist_head = (hist_head + 1) % HIST;
	if (hist_count < HIST)
		hist_count++;
}

double hist_at(HistKind h, int k)
{
	return hist[h][(hist_head - hist_count + k + 2 * HIST) % HIST];
}
