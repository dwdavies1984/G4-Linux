/* SPDX-License-Identifier: GPL-2.0-or-later */
/* g4-sysinfo: System Information, G4 Linux's System Profiler.
 *
 * What this Mac is made of, read from Open Firmware's device tree, /proc and /sys:
 * a section for each part (processor, memory, storage, graphics, power, temperatures,
 * network, USB, PCI, sound), each left out when this Mac has none of it. It runs as an
 * ordinary user, reads a section only when it is first shown, and every two seconds
 * reads the live values of the one on show (memory in use, the battery, temperatures,
 * clocks) again.
 *
 *   g4-sysinfo [--section NAME] [--private] [--size WIDTHxHEIGHT]
 *
 *   --section NAME   open at overview, processor, memory, storage, graphics, power,
 *                    temperatures, network, usb, pci or audio
 *   --private        hide what identifies this one Mac (its serial number, network
 *                    addresses, the user's name in mount points): for screenshots
 *                    that will be published. G4_SYSINFO_PRIVATE=1 does the same.
 *   --size WxH       the window's size (760x520 when not given)
 *
 * Any file may be missing: the Titanium, the aluminium 15- and 17-inch PowerBooks and
 * the iBook G4 have other parts, and the kernel offers only what its drivers found.
 * Device-tree properties are big-endian binary.
 */
#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <limits.h>
#include <math.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/utsname.h>

#define DATA "/usr/share/g4linux"
#define DT "/proc/device-tree"
#define POWER_STATE "/run/g4linux/power"
#define CPU0 "/sys/devices/system/cpu/cpu0"
#define THERM "/sys/devices/platform/temperatures"

/* The words, track and line colours of what's drawn by hand (meters, graphs, the battery):
 * the theme's (g4_text, g4_text_secondary, g4_trough, g4_separator, g4_window), read at the
 * start and again when Light and Dark switch (theme_colours); until then, Light's. */
static guint32 C_TEXT = 0x1d1d1f, C_GREY = 0x77777d, C_TRACK = 0xe5e5ea, C_LINE = 0xd1d1d6, C_BG = 0xf6f6f8;
#define C_ACCENT 0x0a78f0
#define C_LIGHT  0x9ccbfa
#define C_GREEN  0x34c759
#define C_ORANGE 0xff9f0a
#define C_RED    0xff3b30
#define C_PURPLE 0xaf52de
#define C_YELLOW 0xffcc00

/* --private: what identifies this one Mac stays off the screen. */
static gboolean private_mode;
#define HIDDEN "•••••••••••"

static const char *priv(const char *s)
{
	return private_mode && s && *s ? HIDDEN : s;
}

/* "00:0a:95:cc:f5:ea" -> "••:••:••:••:••:••" */
static const char *priv_mac(const char *s)
{
	return private_mode && s && *s ? "••:••:••:••:••:••" : s;
}

/* "/media/dylan/USB" -> "/media/•••/USB": a mount point can carry the user's name. */
static char *priv_path(const char *dir)
{
	if (!private_mode || !dir)
		return g_strdup(dir);
	static const char *const homes[] = {"/home/", "/media/", "/run/media/", "/mnt/", NULL};
	for (int i = 0; homes[i]; i++)
		if (g_str_has_prefix(dir, homes[i]) && dir[strlen(homes[i])]) {
			const char *rest = strchr(dir + strlen(homes[i]), '/');
			return g_strconcat(homes[i], "•••", rest ? rest : "", NULL);
		}
	return g_strdup(dir);
}

/* ---- Reading files ---- */

static char *slurp(const char *path, gsize *len)
{
	char *s = NULL;
	if (!path || !g_file_get_contents(path, &s, len, NULL))
		return NULL;
	return s;
}

/* A file's text without the white space around it: NULL when missing or empty. */
static char *read_str(const char *path)
{
	char *s = slurp(path, NULL);
	if (s && !*g_strstrip(s))
		g_clear_pointer(&s, g_free);
	return s;
}

static char *read_strf(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static char *read_strf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *path = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	return read_str(path);
}

/* Decimal, or hex after "0x". */
static gboolean parse_num(const char *s, long long *v)
{
	if (!s)
		return FALSE;
	while (g_ascii_isspace(*s))
		s++;
	int base = s[0] == '0' && (s[1] == 'x' || s[1] == 'X') ? 16 : 10;
	char *end;
	long long n = strtoll(s, &end, base);
	if (end == s)
		return FALSE;
	*v = n;
	return TRUE;
}

static long long read_num(long long dflt, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static long long read_num(long long dflt, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *path = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_autofree char *s = read_str(path);
	long long v;
	return parse_num(s, &v) ? v : dflt;
}

static gboolean exists(const char *path)
{
	return g_file_test(path, G_FILE_TEST_EXISTS);
}

/* The value of a "key=value" or "key : value" line; NULL when there is none. */
static char *kv(const char *text, const char *key, char sep)
{
	if (!text)
		return NULL;
	size_t kl = strlen(key);
	for (const char *l = text; *l;) {
		const char *e = strchr(l, '\n');
		size_t len = e ? (size_t)(e - l) : strlen(l);
		const char *s = memchr(l, sep, len);
		if (s) {
			const char *k = l, *ke = s;
			while (k < ke && g_ascii_isspace(*k))
				k++;
			while (ke > k && g_ascii_isspace(ke[-1]))
				ke--;
			if ((size_t)(ke - k) == kl && !memcmp(k, key, kl))
				return g_strstrip(g_strndup(s + 1, len - (size_t)(s + 1 - l)));
		}
		if (!e)
			break;
		l = e + 1;
	}
	return NULL;
}

static long long kv_num(const char *text, const char *key, char sep, long long dflt)
{
	g_autofree char *v = kv(text, key, sep);
	long long n;
	return parse_num(v, &n) ? n : dflt;
}

static double kv_double(const char *text, const char *key, char sep, double dflt)
{
	g_autofree char *v = kv(text, key, sep);
	if (!v)
		return dflt;
	char *end;
	double d = g_ascii_strtod(v, &end);
	return end == v ? dflt : d;
}

static int cmp_str(gconstpointer a, gconstpointer b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The names in a directory, sorted; NULL when it can't be read. */
static GPtrArray *list_dir(const char *dir)
{
	GDir *d = g_dir_open(dir, 0, NULL);
	if (!d)
		return NULL;
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	for (const char *e; (e = g_dir_read_name(d));)
		g_ptr_array_add(a, g_strdup(e));
	g_dir_close(d);
	g_ptr_array_sort(a, cmp_str);
	return a;
}

/* The name a symbolic link points at ("nouveau" for .../driver); NULL when none. */
static char *link_name(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static char *link_name(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *path = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	g_autofree char *to = g_file_read_link(path, NULL);
	return to ? g_path_get_basename(to) : NULL;
}

/* ---- Open Firmware's device tree ---- */

static guint32 be32(const guint8 *p)
{
	return (guint32)p[0] << 24 | (guint32)p[1] << 16 | (guint32)p[2] << 8 | p[3];
}

static gboolean dt_u32(const char *path, guint32 *v)
{
	gsize n = 0;
	g_autofree guint8 *b = (guint8 *)slurp(path, &n);
	if (!b || n < 4)
		return FALSE;
	*v = be32(b);
	return TRUE;
}

static gboolean dt_u32f(guint32 *v, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static gboolean dt_u32f(guint32 *v, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	g_autofree char *path = g_strdup_vprintf(fmt, ap);
	va_end(ap);
	return dt_u32(path, v);
}

/* A property's strings, "a\0b\0" (after skip bytes), empty ones kept: their place
 * says which slot they belong to. */
static GPtrArray *dt_strings(const char *path, gsize skip)
{
	GPtrArray *a = g_ptr_array_new_with_free_func(g_free);
	gsize n = 0;
	g_autofree char *b = slurp(path, &n);
	for (gsize i = skip; b && i < n;) {
		gsize l = strnlen(b + i, n - i);
		g_ptr_array_add(a, g_strstrip(g_strndup(b + i, l)));
		i += l + 1;
	}
	return a;
}

/* The first cpu node: /proc/device-tree/cpus/PowerPC,G4@0 */
static char *dt_cpu(void)
{
	g_autoptr(GPtrArray) names = list_dir(DT "/cpus");
	for (guint i = 0; names && i < names->len; i++) {
		g_autofree char *p = g_build_filename(DT "/cpus", names->pdata[i], NULL);
		g_autofree char *type = read_strf("%s/device_type", p);
		if (!g_strcmp0(type, "cpu"))
			return g_steal_pointer(&p);
	}
	return NULL;
}

/* ---- Formatting ---- */

static char *trim0(char *s)
{
	if (strchr(s, '.')) {
		char *e = s + strlen(s) - 1;
		while (*e == '0')
			*e-- = 0;
		if (*e == '.')
			*e = 0;
	}
	return s;
}

/* Memory, in binary units as Apple counts it: "1.25 GB", "512 KB". */
static char *fmt_mem(guint64 b)
{
	if (b >= G_GUINT64_CONSTANT(1) << 30) {
		g_autofree char *n = trim0(g_strdup_printf("%.2f", b / 1073741824.0));
		return g_strdup_printf("%s GB", n);
	}
	if (b >= 1 << 20)
		return g_strdup_printf("%" G_GUINT64_FORMAT " MB", (b + (1 << 19)) >> 20);
	if (b >= 1024)
		return g_strdup_printf("%" G_GUINT64_FORMAT " KB", (b + 512) >> 10);
	return g_strdup_printf("%" G_GUINT64_FORMAT " bytes", b);
}

/* Disks, in decimal units as their makers count them: "128 GB". */
static char *fmt_disk(guint64 b)
{
	if (b >= 1000000000000ULL) {
		g_autofree char *n = trim0(g_strdup_printf("%.2f", b / 1e12));
		return g_strdup_printf("%s TB", n);
	}
	if (b >= 1000000000ULL) {
		double g = b / 1e9;
		if (g >= 100)
			return g_strdup_printf("%.0f GB", g);
		g_autofree char *n = trim0(g_strdup_printf("%.1f", g));
		return g_strdup_printf("%s GB", n);
	}
	if (b >= 1000000)
		return g_strdup_printf("%.0f MB", b / 1e6);
	if (b >= 1000)
		return g_strdup_printf("%.0f KB", b / 1e3);
	return g_strdup_printf("%" G_GUINT64_FORMAT " bytes", b);
}

static char *fmt_mhz(double mhz)
{
	if (mhz >= 995) {
		g_autofree char *n = trim0(g_strdup_printf("%.2f", mhz / 1000));
		return g_strdup_printf("%s GHz", n);
	}
	return g_strdup_printf("%.0f MHz", mhz);
}

/* "CPU TOPSIDE" -> "CPU topside" */
static char *nice_case(const char *s)
{
	static const char *const keep[] = {"CPU", "GPU", "HD", "HDD", "ODD", "DVD", "AC", "MLB", "PCI", "AGP", "RAM", "LCD", NULL};
	g_auto(GStrv) w = g_strsplit(s, " ", -1);
	for (int i = 0; w[i]; i++) {
		if (g_strv_contains(keep, w[i]))
			continue;
		char *low = g_ascii_strdown(w[i], -1);
		if (i == 0)
			low[0] = g_ascii_toupper(low[0]);
		g_free(w[i]);
		w[i] = low;
	}
	return g_strjoinv(" ", w);
}

static char *capital(const char *s)
{
	char *c = g_strdup(s ? s : "");
	c[0] = g_ascii_toupper(c[0]);
	return c;
}

/* "CD-RW  CW-8122" -> "CD-RW CW-8122" */
static char *squash(const char *s)
{
	GString *g = g_string_new(NULL);
	for (; s && *s; s++)
		if (!(*s == ' ' && (g->len == 0 || g->str[g->len - 1] == ' ')))
			g_string_append_c(g, *s);
	while (g->len && g->str[g->len - 1] == ' ')
		g_string_truncate(g, g->len - 1);
	return g_string_free(g, FALSE);
}

/* ---- pci.ids and usb.ids ---- */

typedef struct {
	const char *paths[3];
	GMappedFile *f;
	const char *p;
	gsize n;
	gboolean tried;
} Ids;
static Ids pci_ids = {{"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", NULL}, NULL, NULL, 0, FALSE};
static Ids usb_ids = {{"/usr/share/hwdata/usb.ids", "/usr/share/misc/usb.ids", NULL}, NULL, NULL, 0, FALSE};

static gboolean ids_open(Ids *ids)
{
	if (!ids->tried) {
		ids->tried = TRUE;
		for (int i = 0; ids->paths[i] && !ids->f; i++)
			ids->f = g_mapped_file_new(ids->paths[i], FALSE, NULL);
		if (ids->f) {
			ids->p = g_mapped_file_get_contents(ids->f);
			ids->n = g_mapped_file_get_length(ids->f);
		}
	}
	return ids->p != NULL;
}

/* The rest of the first line that starts with key ("\n10de  "). */
static const char *ids_line(const char *from, const char *end, const char *key, const char **eol)
{
	size_t kl = strlen(key);
	const char *hit = memmem(from, (size_t)(end - from), key, kl);
	if (!hit)
		return NULL;
	hit += kl;
	*eol = memchr(hit, '\n', (size_t)(end - hit));
	if (!*eol)
		*eol = end;
	return hit;
}

/* Under the line at eol, the indented line starting with key ("\t0329  "). */
static char *ids_sub(const char *eol, const char *end, const char *key)
{
	size_t kl = strlen(key);
	for (const char *l = eol + 1; l < end;) {
		const char *e = memchr(l, '\n', (size_t)(end - l));
		if (!e)
			e = end;
		if (l < e && *l != '\t' && *l != '#')
			break;
		if ((size_t)(e - l) > kl && !memcmp(l, key, kl))
			return g_strndup(l + kl, (gsize)(e - l - (long)kl));
		l = e + 1;
	}
	return NULL;
}

/* The vendor's name, and the device's (device < 0: no device). */
static void ids_lookup(Ids *ids, unsigned vendor, int device, char **vname, char **dname)
{
	*vname = NULL;
	if (dname)
		*dname = NULL;
	if (!ids_open(ids))
		return;
	char key[16];
	const char *end = ids->p + ids->n, *eol;
	g_snprintf(key, sizeof key, "\n%04x  ", vendor);
	const char *v = ids_line(ids->p, end, key, &eol);
	if (!v)
		return;
	*vname = g_strndup(v, (gsize)(eol - v));
	if (device >= 0 && dname) {
		g_snprintf(key, sizeof key, "\t%04x  ", (unsigned)device);
		*dname = ids_sub(eol, end, key);
	}
}

static char *pci_class_name(unsigned cls)
{
	unsigned base = cls >> 16 & 0xff, sub = cls >> 8 & 0xff;
	if (ids_open(&pci_ids)) {
		char key[16];
		const char *end = pci_ids.p + pci_ids.n, *eol;
		g_snprintf(key, sizeof key, "\nC %02x  ", base);
		const char *c = ids_line(pci_ids.p, end, key, &eol);
		if (c) {
			g_snprintf(key, sizeof key, "\t%02x  ", sub);
			char *s = ids_sub(eol, end, key);
			return s ? s : g_strndup(c, (gsize)(eol - c));
		}
	}
	return g_strdup_printf("Class %04x", cls >> 8);
}

/* "NVIDIA Corporation" -> "NVIDIA" */
static char *vendor_short(unsigned id, const char *full)
{
	static const struct { unsigned id; const char *name; } known[] = {
		{0x10de, "NVIDIA"}, {0x1002, "ATI"}, {0x106b, "Apple"}, {0x05ac, "Apple"}, {0x14e4, "Broadcom"},
		{0x1033, "NEC"}, {0x104c, "Texas Instruments"}, {0x11c1, "Agere"}, {0x046d, "Logitech"},
		{0x045e, "Microsoft"}, {0x8086, "Intel"}, {0x168c, "Atheros"}, {0x10ec, "Realtek"}, {0x0bda, "Realtek"},
		{0x0781, "SanDisk"}, {0x0951, "Kingston"}, {0x1d6b, "Linux"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(known); i++)
		if (known[i].id == id)
			return g_strdup(known[i].name);
	if (!full)
		return NULL;
	static const char *const tails[] = {" and subsidiaries", ", Inc.", " Inc.", " Inc", " Corporation", " Corp.", ", Ltd.",
					    " Co., Ltd.", " Co., Ltd", " Ltd.", " GmbH", " AG", NULL};
	char *s = g_strdup(full);
	for (gboolean again = TRUE; again;) {
		again = FALSE;
		for (int i = 0; tails[i]; i++)
			if (g_str_has_suffix(s, tails[i])) {
				s[strlen(s) - strlen(tails[i])] = 0;
				again = TRUE;
			}
	}
	return s;
}

/* "NV34M [GeForce FX Go5200]" -> "GeForce FX Go5200" */
static char *marketing_name(const char *dn)
{
	const char *a = dn ? strchr(dn, '[') : NULL, *b = a ? strchr(a, ']') : NULL;
	return a && b ? g_strndup(a + 1, (gsize)(b - a - 1)) : g_strdup(dn ? dn : "");
}

/* The name of a PCI device: "NVIDIA NV34M [GeForce FX Go5200]" */
static char *pci_name(const char *sys, gboolean marketing, char **vendor_out)
{
	unsigned v = (unsigned)read_num(0, "%s/vendor", sys), d = (unsigned)read_num(0, "%s/device", sys);
	g_autofree char *vn = NULL, *dn = NULL;
	ids_lookup(&pci_ids, v, (int)d, &vn, &dn);
	g_autofree char *vs = vendor_short(v, vn);
	g_autofree char *name = dn ? (marketing ? marketing_name(dn) : g_strdup(dn)) : g_strdup_printf("device %04x", d);
	if (vendor_out)
		*vendor_out = g_strdup(vs);
	return vs ? g_strdup_printf("%s %s", vs, name) : g_strdup_printf("%04x %s", v, name);
}

/* ---- This Mac ---- */

typedef struct { char *id, *icon, *name, *detail; } Machine;
static Machine machine;

static void find_machine(void)
{
	g_autofree char *id = read_str(DT "/model"), *table = slurp(DATA "/models.txt", NULL);
	machine.id = g_strdup(id ? id : "");
	if (table) {
		g_auto(GStrv) lines = g_strsplit(table, "\n", -1);
		for (char **l = lines; *l && !machine.name; l++) {
			g_auto(GStrv) f = g_strsplit(*l, "|", 4);
			if (g_strv_length(f) == 4 && !strcmp(f[0], machine.id)) {
				machine.icon = g_strdup(f[1]);
				machine.name = g_strdup(f[2]);
				machine.detail = g_strdup(f[3]);
			}
		}
	}
	if (!machine.name) {
		machine.icon = g_strdup("computer");
		machine.name = g_strdup(g_str_has_prefix(machine.id, "PowerBook") ? "PowerBook" : "G4 Linux");
		machine.detail = g_strdup(machine.id);
	}
	/* The 12- and 14-inch iBook G4 share their model names: the panel's own size
	 * tells them apart (about 246 mm across, or 285). */
	if (g_str_has_prefix(machine.name, "iBook")) {
		GdkMonitor *mon = gdk_display_get_monitor(gdk_display_get_default(), 0);
		int mm = mon ? gdk_monitor_get_width_mm(mon) : 0;
		if (mm > 0) {
			gboolean big = mm > 265;
			char *detail = g_strdup_printf("%s, %s", big ? "14-inch" : "12-inch", machine.detail);
			g_free(machine.detail);
			machine.detail = detail;
			g_free(machine.icon);
			machine.icon = g_strdup(big ? "ibook-g4-14" : "ibook-g4-12");
		}
	}
}

static GtkWidget *machine_picture(int size)
{
	g_autofree char *file = g_strdup_printf(DATA "/icons/models/%s.png", machine.icon);
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(file, size, size, TRUE, NULL);
	/* No picture of this model: a PowerBook for a laptop, the icon theme's computer for a
	 * desktop (models.txt's icons: powerbook-..., ibook-... for the laptops). */
	gboolean laptop = g_str_has_prefix(machine.icon, "powerbook") || g_str_has_prefix(machine.icon, "ibook") ||
			  g_str_has_prefix(machine.id, "PowerBook");
	if (!p && laptop)
		p = gdk_pixbuf_new_from_file_at_scale(DATA "/icons/powerbook.png", size, size, TRUE, NULL);
	if (!p && laptop)
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "computer-laptop", size, 0, NULL);
	if (!p)
		p = gtk_icon_theme_load_icon(gtk_icon_theme_get_default(), "computer", size, 0, NULL);
	GtkWidget *img = p ? gtk_image_new_from_pixbuf(p) : gtk_image_new();
	if (p)
		g_object_unref(p);
	return img;
}

/* "UV3413WUPHK": Open Firmware keeps the last three characters first. */
static char *serial_number(void)
{
	g_autoptr(GPtrArray) s = dt_strings(DT "/serial-number", 0);
	GPtrArray *parts = g_ptr_array_new();
	for (guint i = 0; i < s->len; i++)
		if (*(char *)s->pdata[i])
			g_ptr_array_add(parts, s->pdata[i]);
	char *r = parts->len == 2 ? g_strconcat(parts->pdata[1], parts->pdata[0], NULL)
		: parts->len ? g_strdup(parts->pdata[0]) : NULL;
	g_ptr_array_free(parts, TRUE);
	return r;
}

/* "4.7.5f1", from "Apple PowerBook6,2 4.7.5f1 BootROM built on ..." */
static char *boot_rom(void)
{
	g_autofree char *m = read_str(DT "/rom@ff800000/boot-rom@fff00000/model");
	if (!m)
		return NULL;
	g_auto(GStrv) w = g_strsplit(m, " ", -1);
	for (int i = 1; w[i]; i++)
		if (!strcmp(w[i], "BootROM"))
			return g_strdup(w[i - 1]);
	return NULL;
}

static char *os_version(void)
{
	g_autofree char *rel = slurp("/etc/os-release", NULL), *pretty = kv(rel, "PRETTY_NAME", '=');
	if (pretty && pretty[0] == '"') {
		memmove(pretty, pretty + 1, strlen(pretty));
		char *q = strrchr(pretty, '"');
		if (q)
			*q = 0;
	}
	long long r = read_num(0, "/etc/g4linux/revision");
	const char *name = pretty && *pretty ? pretty : "G4 Linux";
	return r > 0 ? g_strdup_printf("%s, update %lld", name, r) : g_strdup(name);
}

/* ---- The processor ---- */

typedef struct { int level; char kind; guint64 size; int ways, line; double mhz; } Cache;
static Cache caches[8];
static int ncaches;

static Cache *cache_level(int level, char kind)
{
	for (int i = 0; i < ncaches; i++)
		if (caches[i].level == level && (!kind || caches[i].kind == kind))
			return &caches[i];
	return NULL;
}

static guint64 parse_size(const char *s)
{
	long long n;
	if (!parse_num(s, &n))
		return 0;
	const char *u = s + strspn(s, "0123456789 ");
	return (guint64)n << (*u == 'K' ? 10 : *u == 'M' ? 20 : *u == 'G' ? 30 : 0);
}

/* The L2 and L3 nodes under the cpu's (the L3's sits in the L2's). */
static void dt_caches(const char *dir, int depth)
{
	g_autoptr(GPtrArray) names = list_dir(dir);
	for (guint i = 0; names && i < names->len; i++) {
		g_autofree char *sub = g_build_filename(dir, names->pdata[i], NULL);
		if (!g_file_test(sub, G_FILE_TEST_IS_DIR))
			continue;
		g_autofree char *type = read_strf("%s/device_type", sub), *name = read_strf("%s/name", sub);
		if (g_strcmp0(type, "cache"))
			continue;
		int level = name && name[0] == 'l' && g_ascii_isdigit(name[1]) ? name[1] - '0' : depth + 2;
		guint32 size = 0, sets = 0, line = 0, hz = 0;
		dt_u32f(&size, "%s/d-cache-size", sub);
		dt_u32f(&sets, "%s/d-cache-sets", sub);
		dt_u32f(&line, "%s/d-cache-line-size", sub);
		dt_u32f(&hz, "%s/clock-frequency", sub);
		Cache *c = cache_level(level, 0);
		if (!c && ncaches < 8 && size) {
			c = &caches[ncaches++];
			*c = (Cache){level, 'U', size, sets && line ? (int)(size / (sets * line)) : 0, (int)line, 0};
		}
		if (c && hz && !c->mhz)
			c->mhz = hz / 1e6;
		dt_caches(sub, depth + 1);
	}
}

static int cache_cmp(const void *a, const void *b)
{
	const Cache *x = a, *y = b;
	return x->level != y->level ? x->level - y->level : x->kind == 'I' ? -1 : y->kind == 'I' ? 1 : 0;
}

static void read_caches(void)
{
	for (int i = 0; i < 8 && ncaches < 8; i++) {
		g_autofree char *dir = g_strdup_printf(CPU0 "/cache/index%d", i);
		g_autofree char *type = read_strf("%s/type", dir), *size = read_strf("%s/size", dir);
		if (!type || !size)
			continue;
		caches[ncaches++] = (Cache){(int)read_num(0, "%s/level", dir), type[0] == 'D' ? 'D' : type[0] == 'I' ? 'I' : 'U',
					    parse_size(size), (int)read_num(0, "%s/ways_of_associativity", dir),
					    (int)read_num(0, "%s/coherency_line_size", dir), 0};
	}
	g_autofree char *node = dt_cpu();
	if (node && !cache_level(1, 0)) {
		guint32 d = 0, i = 0, line = 0, sets = 0;
		dt_u32f(&line, "%s/d-cache-block-size", node);
		dt_u32f(&sets, "%s/d-cache-sets", node);
		if (dt_u32f(&i, "%s/i-cache-size", node) && i)
			caches[ncaches++] = (Cache){1, 'I', i, sets && line ? (int)(i / (sets * line)) : 0, (int)line, 0};
		if (dt_u32f(&d, "%s/d-cache-size", node) && d)
			caches[ncaches++] = (Cache){1, 'D', d, sets && line ? (int)(d / (sets * line)) : 0, (int)line, 0};
	}
	if (node)
		dt_caches(node, 0);
	qsort(caches, (size_t)ncaches, sizeof *caches, cache_cmp);
}

typedef struct {
	char *chip, *name, *revision;
	double mhz, bus_mhz, timebase_mhz, ratio;
	gboolean altivec;
	int count;
} Cpu;
static Cpu cpu;

static void read_cpu(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	read_caches();
	g_autofree char *info = slurp("/proc/cpuinfo", NULL), *c = kv(info, "cpu", ':');
	cpu.revision = kv(info, "revision", ':');
	cpu.altivec = c && strstr(c, "altivec");
	for (const char *l = info; l && (l = strstr(l, "processor")); l++)
		if (l == info || l[-1] == '\n')
			cpu.count++;
	g_autofree char *chip = c ? g_strndup(c, strcspn(c, ",")) : NULL;
	/* The processor version register tells the 7447 from the 7457 only by its L3. */
	unsigned pvr = 0;
	const char *p = cpu.revision ? strstr(cpu.revision, "pvr ") : NULL;
	if (p)
		pvr = (unsigned)strtoul(p + 4, NULL, 16);
	gboolean l3 = cache_level(3, 0) != NULL;
	const char *model = NULL;
	switch (pvr) {
	case 0x000c: model = "7400"; break;
	case 0x800c: model = "7410"; break;
	case 0x8000: model = l3 ? "7450" : "7441"; break;
	case 0x8001: model = l3 ? "7455" : "7445"; break;
	case 0x8002: model = l3 ? "7457" : "7447"; break;
	case 0x8003: model = "7447A"; break;
	case 0x8004: model = "7448"; break;
	}
	cpu.chip = g_strdup(model ? model : chip ? chip : "");
	const char *family = g_str_has_prefix(cpu.chip, "74") ? "PowerPC G4" : g_str_has_prefix(cpu.chip, "7") ? "PowerPC G3" : "PowerPC";
	cpu.name = *cpu.chip ? g_strdup_printf("%s (%s)", family, cpu.chip) : g_strdup(family);
	g_autofree char *node = dt_cpu();
	guint32 hz = 0, bus = 0, ratio = 0;
	if (node && dt_u32f(&hz, "%s/clock-frequency", node) && hz)
		cpu.mhz = hz / 1e6;
	else
		cpu.mhz = kv_double(info, "clock", ':', 0);
	if (node && dt_u32f(&bus, "%s/bus-frequency", node))
		cpu.bus_mhz = bus / 1e6;
	if (node && dt_u32f(&ratio, "%s/processor-to-bus-ratio*2", node))
		cpu.ratio = ratio / 2.0;
	cpu.timebase_mhz = kv_num(info, "timebase", ':', 0) / 1e6;
}

static char *cache_text(const Cache *c, gboolean full)
{
	g_autofree char *size = fmt_mem(c->size);
	GString *s = g_string_new(size);
	if (full && c->kind == 'U' && c->level > 1)
		g_string_append(s, " unified");
	if (c->ways)
		g_string_append_printf(s, ", %d-way", c->ways);
	if (full && c->line)
		g_string_append_printf(s, ", %d-byte lines", c->line);
	if (full && c->mhz) {
		g_autofree char *m = fmt_mhz(c->mhz);
		g_string_append_printf(s, ", at %s", m);
	}
	return g_string_free(s, FALSE);
}

/* ---- Memory: the device tree's banks and slots ---- */

typedef struct {
	char *slot, *title, *type, *speed, *maker, *part;
	guint64 size;
	gboolean builtin, empty;
} Slot;
static GArray *slots;
static guint64 ram_total;

static const char *jedec(const guint8 *s)
{
	int bank = 0;
	while (bank < 7 && s[bank] == 0x7f)
		bank++;
	guint8 c = s[bank];
	static const struct { int bank; guint8 code; const char *name; } m[] = {
		{0, 0x2c, "Micron"}, {0, 0xce, "Samsung"}, {0, 0xad, "Hynix"}, {0, 0xc1, "Infineon"}, {0, 0xfe, "Elpida"},
		{0, 0x98, "Toshiba"}, {0, 0x1c, "Mitsubishi"}, {0, 0x07, "Hitachi"}, {0, 0x10, "NEC"}, {1, 0x98, "Kingston"},
		{1, 0x4f, "Transcend"}, {2, 0x9e, "Corsair"}, {3, 0x0b, "Nanya"}, {5, 0x9b, "Crucial"}, {5, 0x51, "Qimonda"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(m); i++)
		if (m[i].bank == bank && m[i].code == c)
			return m[i].name;
	return NULL;
}

/* A module's size from its SPD bytes: the density of a rank, times the ranks. */
static guint64 spd_size(const guint8 *s)
{
	int type = s[2];
	if (type != 4 && type != 7 && type != 8)
		return 0;
	int ranks = type == 8 ? (s[5] & 7) + 1 : s[5];
	if (ranks < 1 || ranks > 4)
		ranks = 1;
	const int mb[8] = {1024, 2048, type == 8 ? 4096 : 16, 32, 64, 128, 256, 512};
	guint64 rank = 0;
	int bits = 0;
	for (int i = 0; i < 8; i++)
		if (s[31] & (1 << i)) {
			rank += (guint64)mb[i] << 20;
			bits++;
		}
	if (bits == 1)
		return rank * (guint64)ranks;
	if (bits == 2 && ranks == 2)        /* two ranks of different sizes */
		return rank;
	/* From the geometry: rows and columns, banks, 64 bits wide. */
	int rows = s[3] & 15, cols = s[4] & 15;
	if (rows && cols && s[17])
		return ((guint64)1 << (rows + cols)) * s[17] * 8 * (guint64)ranks;
	return 0;
}

static char *spd_part(const guint8 *s)
{
	char buf[19];
	int n = 0;
	for (int i = 73; i <= 90; i++)
		if (g_ascii_isprint(s[i]))
			buf[n++] = (char)s[i];
		else if (s[i] && s[i] != 0xff)
			return NULL;
	buf[n] = 0;
	char *p = g_strstrip(g_strdup(buf));
	if (!*p)
		g_clear_pointer(&p, g_free);
	return p;
}

static void read_memory(void)
{
	if (slots)
		return;
	slots = g_array_new(FALSE, TRUE, sizeof(Slot));
	g_autofree char *node = NULL;
	g_autoptr(GPtrArray) top = list_dir(DT);
	for (guint i = 0; top && i < top->len && !node; i++)
		if (g_str_has_prefix(top->pdata[i], "memory")) {
			g_autofree char *p = g_build_filename(DT, top->pdata[i], NULL);
			g_autofree char *type = read_strf("%s/device_type", p);
			if (!g_strcmp0(type, "memory"))
				node = g_steal_pointer(&p);
		}
	/* The banks: (address, size) pairs, in the root's cell sizes. */
	GArray *banks = g_array_new(FALSE, TRUE, sizeof(guint64));
	if (node) {
		guint32 ac = 1, sc = 1;
		dt_u32(DT "/#address-cells", &ac);
		dt_u32(DT "/#size-cells", &sc);
		gsize n = 0;
		g_autofree char *reg_path = g_build_filename(node, "reg", NULL);
		g_autofree guint8 *reg = (guint8 *)slurp(reg_path, &n);
		gsize step = (ac + sc) * 4;
		for (gsize o = 0; reg && step && sc && sc <= 2 && o + step <= n; o += step) {
			guint64 size = sc == 2 ? (guint64)be32(reg + o + ac * 4) << 32 | be32(reg + o + ac * 4 + 4) : be32(reg + o + ac * 4);
			if (size) {
				g_array_append_val(banks, size);
				ram_total += size;
			}
		}
	}
	if (!ram_total) {
		g_autofree char *mi = slurp("/proc/meminfo", NULL);
		ram_total = (guint64)kv_num(mi, "MemTotal", ':', 0) * 1024;
	}
	if (!node) {
		g_array_free(banks, TRUE);
		return;
	}
	/* The slots: a mask, then their names; SPD, types and speeds, slot by slot. */
	g_autofree char *names_p = g_build_filename(node, "slot-names", NULL);
	g_autofree char *info_p = g_build_filename(node, "dimm-info", NULL);
	g_autofree char *types_p = g_build_filename(node, "dimm-types", NULL);
	g_autofree char *speeds_p = g_build_filename(node, "dimm-speeds", NULL);
	g_autoptr(GPtrArray) names = dt_strings(names_p, 4);
	g_autoptr(GPtrArray) types = dt_strings(types_p, 0);
	g_autoptr(GPtrArray) speeds = dt_strings(speeds_p, 0);
	gsize info_n = 0;
	g_autofree guint8 *info = (guint8 *)slurp(info_p, &info_n);
	while (names->len && !*(char *)names->pdata[names->len - 1])
		g_ptr_array_remove_index(names, names->len - 1);
	guint n = names->len;
	const char *any_type = NULL, *any_speed = NULL;
	for (guint i = 0; i < types->len && !any_type; i++)
		if (*(char *)types->pdata[i])
			any_type = types->pdata[i];
	for (guint i = 0; i < speeds->len && !any_speed; i++)
		if (*(char *)speeds->pdata[i])
			any_speed = speeds->pdata[i];
	gsize chunk = n ? info_n / n : 0;
	guint64 known = 0;
	int unknown = 0, plain = 0;
	for (guint i = 0; i < n; i++) {
		Slot s = {0};
		s.slot = g_strdup(names->pdata[i]);
		s.builtin = strstr(s.slot, "BUILT-IN") != NULL;
		if (!s.builtin)
			plain++;
		if (info && chunk >= 128) {
			const guint8 *spd = info + i * chunk;
			s.size = spd_size(spd);
			if (s.size) {
				s.maker = g_strdup(jedec(spd + 64));
				s.part = spd_part(spd);
			}
		}
		const char *t = i < types->len ? types->pdata[i] : "", *sp = i < speeds->len ? speeds->pdata[i] : "";
		s.type = g_strdup(*t ? t : any_type);
		s.speed = g_strdup(*sp ? sp : any_speed);
		known += s.size;
		unknown += !s.size;
		g_array_append_val(slots, s);
	}
	/* The SPD can't be trusted when it claims more than the banks hold. */
	if (known > ram_total) {
		for (guint i = 0; i < n; i++)
			g_array_index(slots, Slot, i).size = 0;
		known = 0;
		unknown = (int)n;
	}
	/* Slots with no SPD (built-in memory has none): what the banks hold beyond the
	 * modules that do; or, as many banks as slots, a bank each. */
	guint64 rest = ram_total > known ? ram_total - known : 0;
	if (unknown == 1) {
		for (guint i = 0; i < n; i++) {
			Slot *s = &g_array_index(slots, Slot, i);
			if (!s->size)
				s->size = rest;
		}
	} else if (unknown > 1 && !known && banks->len == n) {
		for (guint i = 0; i < n; i++)
			g_array_index(slots, Slot, i).size = g_array_index(banks, guint64, i);
	} else if (unknown > 1 && rest) {
		/* Built-in first, then the slots in turn, from what is left. */
		for (guint i = 0; i < n && rest; i++) {
			Slot *s = &g_array_index(slots, Slot, i);
			if (!s->size && s->builtin) {
				s->size = rest;
				rest = 0;
			}
		}
	}
	int k = 0;
	for (guint i = 0; i < n; i++) {
		Slot *s = &g_array_index(slots, Slot, i);
		s->empty = !s->size;
		k += !s->builtin;
		if (s->builtin)
			s->title = g_strdup("Built-in");
		else if (strstr(s->slot, "LOWER"))
			s->title = g_strdup("Lower slot");
		else if (strstr(s->slot, "UPPER"))
			s->title = g_strdup("Upper slot");
		else
			s->title = plain > 1 ? g_strdup_printf("Slot %d", k) : g_strdup("Slot");
		if (s->empty) {
			g_clear_pointer(&s->type, g_free);
			g_clear_pointer(&s->speed, g_free);
		}
	}
	g_array_free(banks, TRUE);
}

static const char *memory_type(void)
{
	read_memory();
	for (guint i = 0; i < slots->len; i++)
		if (g_array_index(slots, Slot, i).type)
			return g_array_index(slots, Slot, i).type;
	return NULL;
}

/* ---- The graphics processor ---- */

typedef struct {
	char *sys, *slot, *name, *chip, *vendor, *driver, *model, *rom;
	unsigned vid, did, rev;
	guint64 vram;
	gboolean agp;
} Gpu;
static Gpu gpu;

static guint64 dt_memsize(const char *path)
{
	gsize n = 0;
	g_autofree guint8 *b = (guint8 *)slurp(path, &n);
	guint64 best = 0;
	for (gsize i = 0; b && i + 4 <= n; i += 4) {
		guint32 v = be32(b + i);
		if (v >= 1u << 20 && v <= 1u << 30 && v > best)
			best = v;
	}
	return best;
}

/* "VRAM,memsize", "ATY,memsize", "NVDA,memsize": in the GPU's node or its displays'. */
static guint64 find_vram(const char *dir, int depth)
{
	g_autoptr(GPtrArray) names = list_dir(dir);
	guint64 best = 0;
	for (guint i = 0; names && i < names->len; i++) {
		g_autofree char *p = g_build_filename(dir, names->pdata[i], NULL);
		if (g_str_has_suffix(names->pdata[i], "memsize") && !g_file_test(p, G_FILE_TEST_IS_DIR))
			best = MAX(best, dt_memsize(p));
		else if (depth == 0 && g_file_test(p, G_FILE_TEST_IS_DIR))
			best = MAX(best, find_vram(p, 1));
	}
	return best;
}

static void read_gpu(void)
{
	static gboolean done;
	if (done)
		return;
	done = TRUE;
	g_autoptr(GPtrArray) devs = list_dir("/sys/bus/pci/devices");
	for (guint i = 0; devs && i < devs->len && !gpu.sys; i++)
		if ((read_num(0, "/sys/bus/pci/devices/%s/class", (char *)devs->pdata[i]) >> 16) == 3) {
			gpu.slot = g_strdup(devs->pdata[i]);
			gpu.sys = g_build_filename("/sys/bus/pci/devices", gpu.slot, NULL);
		}
	if (!gpu.sys)
		return;
	gpu.vid = (unsigned)read_num(0, "%s/vendor", gpu.sys);
	gpu.did = (unsigned)read_num(0, "%s/device", gpu.sys);
	gpu.rev = (unsigned)read_num(0, "%s/revision", gpu.sys);
	g_autofree char *vn = NULL, *dn = NULL;
	ids_lookup(&pci_ids, gpu.vid, (int)gpu.did, &vn, &dn);
	gpu.vendor = vendor_short(gpu.vid, vn);
	gpu.chip = dn ? g_strdup(dn) : g_strdup_printf("%04x", gpu.did);
	g_autofree char *market = marketing_name(dn);
	gpu.driver = link_name("%s/driver", gpu.sys);
	g_autofree char *of_link = g_build_filename(gpu.sys, "of_node", NULL);
	char *of = realpath(of_link, NULL);
	if (of) {
		g_autofree char *mp = g_build_filename(of, "model", NULL), *rp = g_build_filename(of, "rom-revision", NULL);
		g_autofree char *parent = g_path_get_dirname(of), *cp = g_build_filename(parent, "compatible", NULL);
		gpu.model = read_str(mp);
		gpu.rom = read_str(rp);
		gpu.vram = find_vram(of, 0);
		g_autofree char *pm = g_build_filename(parent, "model", NULL);
		g_autoptr(GPtrArray) compat = dt_strings(cp, 0);
		g_ptr_array_add(compat, read_str(pm));
		for (guint i = 0; i < compat->len; i++)
			gpu.agp |= compat->pdata[i] && strcasestr(compat->pdata[i], "agp") != NULL;
		free(of);
	}
	/* Or its host bridge says so: "UniNorth 2 AGP" */
	g_autofree char *dom = g_strndup(gpu.slot, strcspn(gpu.slot, ":"));
	for (guint i = 0; devs && i < devs->len && !gpu.agp; i++) {
		const char *slot = devs->pdata[i];
		if (strncmp(slot, dom, strlen(dom)) || slot[strlen(dom)] != ':')
			continue;
		g_autofree char *sys = g_build_filename("/sys/bus/pci/devices", slot, NULL);
		if ((read_num(0, "%s/class", sys) >> 8) == 0x0600) {
			g_autofree char *bn = pci_name(sys, FALSE, NULL);
			gpu.agp = strstr(bn, "AGP") != NULL;
		}
	}
	/* "GeForce FX Go5200 32MB" */
	if (!gpu.vram && gpu.model && g_str_has_suffix(gpu.model, "MB")) {
		const char *sp = strrchr(gpu.model, ' ');
		long long mb;
		if (sp && parse_num(sp + 1, &mb))
			gpu.vram = (guint64)mb << 20;
	}
	if (dn)
		gpu.name = gpu.vendor ? g_strdup_printf("%s %s", gpu.vendor, market) : g_strdup(market);
	else
		gpu.name = g_strdup(gpu.model ? gpu.model : "Graphics processor");
}

/* ---- Temperatures ---- */

typedef struct { char *name; double temp, limit; int rpm, fan; gboolean has_temp, has_limit; } Sensor;

static void sensors_free(GArray *a)
{
	for (guint i = 0; a && i < a->len; i++)
		g_free(g_array_index(a, Sensor, i).name);
	if (a)
		g_array_free(a, TRUE);
}

static int fan_rpm(const char *s)
{
	const char *p = s ? strchr(s, '(') : NULL;
	return p ? atoi(p + 1) : -1;
}

static GArray *read_sensors(void)
{
	GArray *a = g_array_new(FALSE, TRUE, sizeof(Sensor));
	/* The PowerBook's ADT746x: sensorN_location, _temperature, _limit, _fan_speed. */
	for (int i = 1; i <= 9; i++) {
		g_autofree char *loc = read_strf(THERM "/sensor%d_location", i);
		if (!loc)
			continue;
		g_autofree char *fan = read_strf(THERM "/sensor%d_fan_speed", i);
		Sensor s = {nice_case(loc), 0, 0, fan_rpm(fan), fan ? i : 0, FALSE, FALSE};
		long long v;
		g_autofree char *t = read_strf(THERM "/sensor%d_temperature", i), *l = read_strf(THERM "/sensor%d_limit", i);
		/* A failed read on the I2C bus gives 255 (or nonsense): keep the last good one. */
		static double last_good[10];
		if ((s.has_temp = parse_num(t, &v))) {
			if (v >= 10 && v <= 125)
				last_good[i] = (double)v;
			s.temp = last_good[i];
		}
		if ((s.has_limit = parse_num(l, &v)))
			s.limit = (double)v;
		g_array_append_val(a, s);
	}
	if (a->len)
		return a;
	/* Elsewhere: hwmon, in thousandths of a degree. */
	g_autoptr(GPtrArray) hw = list_dir("/sys/class/hwmon");
	for (guint h = 0; hw && h < hw->len; h++) {
		g_autofree char *dir = g_build_filename("/sys/class/hwmon", hw->pdata[h], NULL);
		g_autofree char *chip = read_strf("%s/name", dir);
		for (int i = 1; i <= 16; i++) {
			long long t = read_num(LLONG_MIN, "%s/temp%d_input", dir, i);
			if (t == LLONG_MIN)
				continue;
			g_autofree char *label = read_strf("%s/temp%d_label", dir, i);
			long long lim = read_num(LLONG_MIN, "%s/temp%d_max", dir, i);
			if (lim == LLONG_MIN)
				lim = read_num(LLONG_MIN, "%s/temp%d_crit", dir, i);
			Sensor s = {label ? nice_case(label) : g_strdup_printf("%s %d", chip ? chip : "Sensor", i), t / 1000.0,
				    lim != LLONG_MIN ? lim / 1000.0 : 0, -1, 0, TRUE, lim != LLONG_MIN};
			g_array_append_val(a, s);
		}
		for (int i = 1; i <= 8; i++) {
			long long rpm = read_num(-1, "%s/fan%d_input", dir, i);
			if (rpm < 0)
				continue;
			Sensor s = {g_strdup_printf("Fan %d", i), 0, 0, (int)rpm, i, FALSE, FALSE};
			g_array_append_val(a, s);
		}
	}
	return a;
}

/* ---- Battery ---- */

typedef struct {
	gboolean have, present, ac, charging;
	long long charge, max, current, voltage, secs;
} Battery;

static void read_battery(Battery *b)
{
	*b = (Battery){0};
	g_autofree char *info = slurp("/proc/pmu/info", NULL), *bt = slurp("/proc/pmu/battery_0", NULL);
	if (info)
		b->ac = kv_num(info, "AC Power", ':', 0) != 0;
	if (bt) {
		g_autofree char *flags = kv(bt, "flags", ':');
		unsigned long fl = flags ? strtoul(flags, NULL, 16) : 0;
		b->have = TRUE;
		b->present = fl & 1;
		b->charging = (fl & 2) != 0;
		b->charge = kv_num(bt, "charge", ':', 0);
		b->max = kv_num(bt, "max_charge", ':', 0);
		b->current = kv_num(bt, "current", ':', 0);
		b->voltage = kv_num(bt, "voltage", ':', 0);
		b->secs = kv_num(bt, "time rem.", ':', 0);
		return;
	}
	/* Elsewhere: the power-supply class. */
	g_autoptr(GPtrArray) ps = list_dir("/sys/class/power_supply");
	for (guint i = 0; ps && i < ps->len; i++) {
		g_autofree char *dir = g_build_filename("/sys/class/power_supply", ps->pdata[i], NULL);
		g_autofree char *type = read_strf("%s/type", dir);
		if (!g_strcmp0(type, "Mains"))
			b->ac |= read_num(0, "%s/online", dir) != 0;
		else if (!g_strcmp0(type, "Battery") && !b->have) {
			g_autofree char *status = read_strf("%s/status", dir);
			b->have = TRUE;
			b->present = read_num(1, "%s/present", dir) != 0;
			b->charging = !g_strcmp0(status, "Charging");
			b->charge = read_num(read_num(0, "%s/energy_avg", dir), "%s/energy_now", dir) / 1000;
			b->max = read_num(0, "%s/energy_full", dir) / 1000;
			b->current = -read_num(0, "%s/current_avg", dir) / 1000;
			b->voltage = read_num(read_num(0, "%s/voltage_avg", dir), "%s/voltage_now", dir) / 1000;
			b->secs = read_num(0, "%s/time_to_empty_avg", dir);
		}
	}
}

/* ---- Drawing ---- */

static void set_rgb(cairo_t *cr, guint32 c, double a)
{
	cairo_set_source_rgba(cr, (c >> 16 & 255) / 255.0, (c >> 8 & 255) / 255.0, (c & 255) / 255.0, a);
}

static void rrect(cairo_t *cr, double x, double y, double w, double h, double r)
{
	r = MIN(r, MIN(w, h) / 2);
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
	cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
	cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
	cairo_arc(cr, x + r, y + r, r, G_PI, 1.5 * G_PI);
	cairo_close_path(cr);
}

/* Text in Inter, px pixels high, its top at y; align 0 puts its left at x, .5 its
 * centre, 1 its right. maxw > 0 cuts it short with an ellipsis. Returns its width. */
static double text(GtkWidget *w, cairo_t *cr, const char *s, double x, double y, double px, int weight, guint32 c,
		   double align, double maxw)
{
	if (!s || !*s)
		return 0;
	PangoLayout *l = gtk_widget_create_pango_layout(w, s);
	PangoFontDescription *d = pango_font_description_from_string("Inter");
	pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
	pango_font_description_set_weight(d, (PangoWeight)weight);
	pango_layout_set_font_description(l, d);
	if (maxw > 0) {
		pango_layout_set_width(l, (int)(maxw * PANGO_SCALE));
		pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
	}
	int lw, lh;
	pango_layout_get_pixel_size(l, &lw, &lh);
	set_rgb(cr, c, 1);
	cairo_move_to(cr, round(x - align * lw), round(y));
	pango_cairo_show_layout(cr, l);
	pango_font_description_free(d);
	g_object_unref(l);
	return lw;
}

/* A bar of coloured segments over a light track. */
static void bar(cairo_t *cr, double x, double y, double w, double h, int n, const double *frac, const guint32 *rgb)
{
	cairo_save(cr);
	rrect(cr, x, y, w, h, h / 2);
	cairo_clip_preserve(cr);
	set_rgb(cr, C_TRACK, 1);
	cairo_fill(cr);
	double at = x;
	for (int i = 0; i < n; i++) {
		double sw = w * CLAMP(frac[i], 0, 1);
		if (sw <= 0)
			continue;
		set_rgb(cr, rgb[i], 1);
		cairo_rectangle(cr, at, y, sw, h);
		cairo_fill(cr);
		at += sw;
		if (i < n - 1 && at < x + w - 1) {
			set_rgb(cr, 0xffffff, 1);
			cairo_rectangle(cr, at, y, 1.5, h);
			cairo_fill(cr);
			at += 1.5;
		}
	}
	cairo_restore(cr);
}

static void swatch(cairo_t *cr, double x, double y, double s, guint32 c)
{
	rrect(cr, x, y, s, s, 2.5);
	set_rgb(cr, c, 1);
	cairo_fill(cr);
}

/* A meter: a title and a detail above a segmented bar, and a legend below. */
#define MAXSEG 4
typedef struct {
	char *title, *detail;
	int n;
	double frac[MAXSEG];
	guint32 rgb[MAXSEG];
	char *name[MAXSEG];
	gboolean legend;
} Meter;

static void meter_free(gpointer p)
{
	Meter *m = p;
	g_free(m->title);
	g_free(m->detail);
	for (int i = 0; i < MAXSEG; i++)
		g_free(m->name[i]);
	g_free(m);
}

static gboolean meter_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	Meter *m = u;
	double W = gtk_widget_get_allocated_width(w);
	double tw = text(w, cr, m->title, 0, 0, 13, 600, C_TEXT, 0, W * .55);
	text(w, cr, m->detail, W, 0, 13, 400, C_GREY, 1, W - tw - 16);
	bar(cr, 0, 23, W, 13, m->n, m->frac, m->rgb);
	if (m->legend) {
		double x = 0;
		for (int i = 0; i < m->n; i++) {
			if (!m->name[i])
				continue;
			swatch(cr, x, 47, 10, m->rgb[i]);
			x += 15 + text(w, cr, m->name[i], x + 15, 44, 12, 400, C_GREY, 0, 0) + 18;
		}
	}
	return FALSE;
}

static GtkWidget *meter_new(gboolean legend)
{
	Meter *m = g_new0(Meter, 1);
	m->legend = legend;
	GtkWidget *w = gtk_drawing_area_new();
	gtk_widget_set_size_request(w, 220, legend ? 62 : 40);
	g_object_set_data_full(G_OBJECT(w), "meter", m, meter_free);
	g_signal_connect(w, "draw", G_CALLBACK(meter_draw), m);
	return w;
}

static void meter_set(GtkWidget *w, const char *title, const char *detail, int n)
{
	Meter *m = g_object_get_data(G_OBJECT(w), "meter");
	g_free(m->title);
	g_free(m->detail);
	m->title = g_strdup(title);
	m->detail = g_strdup(detail);
	m->n = MIN(n, MAXSEG);
	gtk_widget_queue_draw(w);
}

static void meter_seg(GtkWidget *w, int i, double frac, guint32 rgb, const char *name)
{
	Meter *m = g_object_get_data(G_OBJECT(w), "meter");
	m->frac[i] = isfinite(frac) ? frac : 0;
	m->rgb[i] = rgb;
	g_free(m->name[i]);
	m->name[i] = g_strdup(name);
}

/* ---- Building pages ---- */

static GtkSizeGroup *keys;      /* the key column of the page being built */

static GtkWidget *label_new(const char *s, const char *cls, float xalign)
{
	GtkWidget *l = gtk_label_new(s ? s : "");
	gtk_label_set_xalign(GTK_LABEL(l), xalign);
	if (cls)
		gtk_style_context_add_class(gtk_widget_get_style_context(l), cls);
	return l;
}

/* A white panel on the page, its heading above it. */
static GtkWidget *card(GtkWidget *page, const char *heading)
{
	if (heading)
		gtk_box_pack_start(GTK_BOX(page), label_new(heading, "heading", 0), FALSE, FALSE, 0);
	GtkWidget *c = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
	gtk_style_context_add_class(gtk_widget_get_style_context(c), "card");
	gtk_box_pack_start(GTK_BOX(page), c, FALSE, FALSE, 0);
	return c;
}

static GtkWidget *grid_new(GtkWidget *box)
{
	GtkWidget *g = gtk_grid_new();
	gtk_grid_set_row_spacing(GTK_GRID(g), 5);
	gtk_grid_set_column_spacing(GTK_GRID(g), 14);
	gtk_box_pack_start(GTK_BOX(box), g, FALSE, FALSE, 0);
	return g;
}

/* "Key   value", the key grey on the right of its column: returns the value. */
static GtkLabel *row(GtkWidget *grid, const char *key, const char *value)
{
	int n = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(grid), "rows"));
	GtkWidget *k = label_new(key, "key", 1), *v = label_new(value && *value ? value : "—", NULL, 0);
	gtk_widget_set_valign(k, GTK_ALIGN_START);
	gtk_label_set_selectable(GTK_LABEL(v), TRUE);
	gtk_widget_set_can_focus(v, FALSE);
	gtk_label_set_line_wrap(GTK_LABEL(v), TRUE);
	gtk_label_set_line_wrap_mode(GTK_LABEL(v), PANGO_WRAP_WORD_CHAR);
	gtk_widget_set_hexpand(v, TRUE);
	if (keys)
		gtk_size_group_add_widget(keys, k);
	gtk_grid_attach(GTK_GRID(grid), k, 0, n, 1, 1);
	gtk_grid_attach(GTK_GRID(grid), v, 1, n, 1, 1);
	g_object_set_data(G_OBJECT(grid), "rows", GINT_TO_POINTER(n + 1));
	return GTK_LABEL(v);
}

/* Only when there is something to say. */
static GtkLabel *row_opt(GtkWidget *grid, const char *key, const char *value)
{
	return value && *value ? row(grid, key, value) : NULL;
}

static void set_text(GtkLabel *l, const char *s)
{
	if (l && g_strcmp0(gtk_label_get_text(l), s && *s ? s : "—"))
		gtk_label_set_text(l, s && *s ? s : "—");
}

static GtkLabel *page_title(GtkWidget *page, const char *title, const char *sub)
{
	gtk_box_pack_start(GTK_BOX(page), label_new(title, "title", 0), FALSE, FALSE, 0);
	GtkWidget *s = label_new(sub, "sub", 0);
	gtk_label_set_line_wrap(GTK_LABEL(s), TRUE);
	gtk_box_pack_start(GTK_BOX(page), s, FALSE, FALSE, 0);
	gtk_widget_set_margin_bottom(s, 4);
	return GTK_LABEL(s);
}

static GtkWidget *drawing(int h, GCallback draw, gpointer data)
{
	GtkWidget *d = gtk_drawing_area_new();
	gtk_widget_set_size_request(d, 200, h);
	g_signal_connect(d, "draw", draw, data);
	return d;
}

/* ---- Overview ---- */

static GtkWidget *ov_mem, *ov_disk;
static void mem_usage_meter(GtkWidget *m, gboolean overview);

/* The volume a directory is on: its label (from udev) and its device. */
static char *volume_label(const char *dir)
{
	struct stat st;
	if (stat(dir, &st))
		return NULL;
	g_autofree char *data = read_strf("/run/udev/data/b%u:%u", major(st.st_dev), minor(st.st_dev));
	return kv(data, "E:ID_FS_LABEL", '=');
}

static gboolean volume_meter(GtkWidget *m, const char *dir, const char *title)
{
	struct statvfs s;
	if (statvfs(dir, &s) || !s.f_blocks)
		return FALSE;
	guint64 total = (guint64)s.f_blocks * s.f_frsize, avail = (guint64)s.f_bavail * s.f_frsize,
		used = (guint64)(s.f_blocks - s.f_bfree) * s.f_frsize;
	g_autofree char *a = fmt_disk(avail), *t = fmt_disk(total), *u = fmt_disk(used), *f = fmt_disk(avail);
	g_autofree char *detail = g_strdup_printf("%s available of %s", a, t);
	g_autofree char *un = g_strdup_printf("Used  %s", u), *fn = g_strdup_printf("Available  %s", f);
	meter_set(m, title, detail, 2);
	meter_seg(m, 0, (double)used / total, C_ACCENT, un);
	meter_seg(m, 1, 0, C_TRACK, fn);
	return TRUE;
}

static void ov_refresh(void)
{
	mem_usage_meter(ov_mem, TRUE);
	g_autofree char *label = volume_label("/");
	g_autofree char *title = g_strdup_printf("Storage — %s", label ? label : "startup disk");
	gtk_widget_set_visible(ov_disk, volume_meter(ov_disk, "/", title));
}

static void ov_build(GtkWidget *page)
{
	read_cpu();
	read_memory();
	read_gpu();
	GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24);
	gtk_widget_set_margin_top(top, 6);
	gtk_box_pack_start(GTK_BOX(page), top, FALSE, FALSE, 0);
	GtkWidget *pic = machine_picture(148);
	gtk_widget_set_valign(pic, GTK_ALIGN_START);
	gtk_box_pack_start(GTK_BOX(top), pic, FALSE, FALSE, 0);
	GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_box_pack_start(GTK_BOX(top), col, TRUE, TRUE, 0);
	gtk_box_pack_start(GTK_BOX(col), label_new(machine.name, "name", 0), FALSE, FALSE, 0);
	GtkWidget *detail = label_new(machine.detail, "sub", 0);
	gtk_widget_set_margin_bottom(detail, 12);
	gtk_box_pack_start(GTK_BOX(col), detail, FALSE, FALSE, 0);
	GtkWidget *g = grid_new(col);
	g_autofree char *speed = cpu.mhz ? fmt_mhz(cpu.mhz) : NULL;
	g_autofree char *proc = speed ? g_strdup_printf("%s %s", speed, cpu.name) : g_strdup(cpu.name);
	g_autofree char *mem = fmt_mem(ram_total);
	const char *type = memory_type();
	g_autofree char *memory = type ? g_strdup_printf("%s %s", mem, type) : g_strdup(mem);
	g_autofree char *vram = gpu.vram ? fmt_mem(gpu.vram) : NULL;
	g_autofree char *graphics = gpu.name && vram ? g_strdup_printf("%s, %s", gpu.name, vram) : g_strdup(gpu.name);
	g_autofree char *serial = serial_number(), *rom = boot_rom(), *os = os_version();
	struct utsname u;
	g_autofree char *kernel = uname(&u) ? NULL : g_strdup_printf("%s %s", u.sysname, u.release);
	row(g, "Processor", proc);
	row(g, "Memory", memory);
	row_opt(g, "Graphics", graphics);
	row_opt(g, "Serial Number", priv(serial));
	row_opt(g, "Boot ROM", rom);
	row(g, "System", os);
	row_opt(g, "Kernel", kernel);

	GtkWidget *c = card(page, NULL);
	gtk_widget_set_margin_top(c, 10);
	ov_disk = meter_new(TRUE);
	ov_mem = meter_new(TRUE);
	gtk_box_pack_start(GTK_BOX(c), ov_disk, FALSE, FALSE, 0);
	gtk_box_pack_start(GTK_BOX(c), ov_mem, FALSE, FALSE, 0);
	gtk_widget_set_no_show_all(ov_disk, TRUE);
	ov_refresh();
}

/* ---- Processor ---- */

static GtkLabel *cpu_cur, *cpu_gov;
static GtkWidget *cpu_meter;

static gboolean cache_box(GtkWidget *w, cairo_t *cr, double x, double y, double bw, double bh, guint32 c, double a,
			  const char *title, const char *size, const char *l1, const char *l2)
{
	rrect(cr, x + .5, y + .5, bw - 1, bh - 1, 9);
	set_rgb(cr, c, a);
	cairo_fill_preserve(cr);
	set_rgb(cr, c, .55);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	double cx = x + bw / 2, ty = y + (bh - (l2 ? 70 : 56)) / 2;
	text(w, cr, title, cx, ty, 11, 600, C_GREY, .5, bw - 8);
	text(w, cr, size, cx, ty + 15, 19, 600, C_TEXT, .5, bw - 8);
	text(w, cr, l1, cx, ty + 40, 11, 400, C_GREY, .5, bw - 8);
	text(w, cr, l2, cx, ty + 54, 11, 400, C_GREY, .5, bw - 8);
	return TRUE;
}

static void arrow(cairo_t *cr, double x1, double x2, double y)
{
	set_rgb(cr, 0xa1a1a6, 1);
	cairo_set_line_width(cr, 1.5);
	cairo_move_to(cr, x1 + 5, y);
	cairo_line_to(cr, x2 - 5, y);
	cairo_stroke(cr);
	for (int s = -1; s <= 1; s += 2) {
		double tip = s > 0 ? x2 - 3 : x1 + 3;
		cairo_move_to(cr, tip, y);
		cairo_line_to(cr, tip - s * 6, y - 4);
		cairo_line_to(cr, tip - s * 6, y + 4);
		cairo_close_path(cr);
		cairo_fill(cr);
	}
}

/* The core and its L1 caches, the L2 (and L3), then memory, side by side. */
static gboolean cache_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w), H = gtk_widget_get_allocated_height(w);
	Cache *outer[4];
	int no = 0;
	for (int i = 0; i < ncaches && no < 3; i++)
		if (caches[i].level >= 2)
			outer[no++] = &caches[i];
	int nbox = no + 1;
	double gap = 30, unit = (W - 2 - gap * nbox) / (1.6 + nbox), x = 1, y = 6, h = H - 12;
	/* The core */
	double cw = unit * 1.6;
	rrect(cr, x + .5, y + .5, cw - 1, h - 1, 11);
	set_rgb(cr, C_ACCENT, .05);
	cairo_fill_preserve(cr);
	set_rgb(cr, C_ACCENT, .45);
	cairo_set_line_width(cr, 1);
	cairo_stroke(cr);
	g_autofree char *core = g_strdup_printf("%s core", cpu.chip && *cpu.chip ? cpu.chip : "G4");
	text(w, cr, core, x + cw / 2, y + 10, 13, 600, C_TEXT, .5, cw - 10);
	g_autofree char *speed = cpu.mhz ? fmt_mhz(cpu.mhz) : NULL;
	g_autofree char *sub = g_strdup_printf("%s%s%s", speed ? speed : "", speed && cpu.altivec ? " · " : "", cpu.altivec ? "AltiVec" : "");
	text(w, cr, sub, x + cw / 2, y + 28, 11, 400, C_GREY, .5, cw - 10);
	Cache *li = cache_level(1, 'I'), *ld = cache_level(1, 'D');
	double iw = (cw - 30) / 2, iy = y + 50, ih = h - 60;
	if (li) {
		g_autofree char *s = fmt_mem(li->size), *wy = li->ways ? g_strdup_printf("%d-way", li->ways) : NULL;
		cache_box(w, cr, x + 10, iy, iw, ih, C_ACCENT, .12, "L1 instruction", s, wy, NULL);
	}
	if (ld) {
		g_autofree char *s = fmt_mem(ld->size), *wy = ld->ways ? g_strdup_printf("%d-way", ld->ways) : NULL;
		cache_box(w, cr, x + 20 + iw, iy, iw, ih, C_ACCENT, .12, "L1 data", s, wy, NULL);
	}
	x += cw;
	for (int i = 0; i < no; i++) {
		arrow(cr, x, x + gap, y + h / 2);
		x += gap;
		Cache *c = outer[i];
		g_autofree char *title = g_strdup_printf("L%d cache", c->level), *s = fmt_mem(c->size);
		g_autofree char *l1 = c->ways ? g_strdup_printf("%s%d-way", c->kind == 'U' ? "unified, " : "", c->ways) : NULL;
		g_autofree char *m = c->mhz ? fmt_mhz(c->mhz) : NULL, *l2 = m ? g_strdup_printf("at %s", m) : NULL;
		cache_box(w, cr, x, y + 10, unit, h - 20, C_ACCENT, i ? .1 : .16, title, s, l1, l2);
		x += unit;
	}
	arrow(cr, x, x + gap, y + h / 2);
	x += gap;
	g_autofree char *mem = fmt_mem(ram_total), *bus = cpu.bus_mhz ? g_strdup_printf("%.0f MHz bus", cpu.bus_mhz) : NULL;
	const char *type = memory_type();
	cache_box(w, cr, x, y + 10, unit, h - 20, 0x8e8e93, .1, "Memory", mem, type, bus);
	return FALSE;
}

static void cpu_refresh(void)
{
	long long cur = read_num(0, CPU0 "/cpufreq/scaling_cur_freq"), max = read_num(0, CPU0 "/cpufreq/cpuinfo_max_freq");
	g_autofree char *gov = read_str(CPU0 "/cpufreq/scaling_governor");
	g_autofree char *c = cur ? g_strdup_printf("%.0f MHz", cur / 1000.0) : NULL;
	set_text(cpu_cur, c);
	g_autofree char *g = gov && !strcmp(gov, "userspace") && exists(POWER_STATE)
		? g_strdup("set by Energy Saver (userspace)") : g_strdup(gov);
	set_text(cpu_gov, g);
	if (cpu_meter && cur && max) {
		g_autofree char *m = g_strdup_printf("%.0f MHz of %.0f MHz", cur / 1000.0, max / 1000.0);
		meter_set(cpu_meter, "Current speed", m, 1);
		meter_seg(cpu_meter, 0, (double)cur / max, C_ACCENT, NULL);
	}
}

static void cpu_build(GtkWidget *page)
{
	read_cpu();
	read_memory();
	g_autofree char *speed = cpu.mhz ? fmt_mhz(cpu.mhz) : NULL;
	g_autofree char *sub = g_strdup_printf("%s%s%s%s", speed ? speed : "", speed ? " " : "", cpu.name, cpu.altivec ? " with AltiVec" : "");
	page_title(page, "Processor", sub);
	GtkWidget *c = card(page, NULL);
	gtk_box_pack_start(GTK_BOX(c), drawing(150, G_CALLBACK(cache_draw), NULL), FALSE, FALSE, 0);
	if (exists(CPU0 "/cpufreq/scaling_cur_freq")) {
		cpu_meter = meter_new(FALSE);
		gtk_widget_set_margin_top(cpu_meter, 6);
		gtk_box_pack_start(GTK_BOX(c), cpu_meter, FALSE, FALSE, 0);
	}

	GtkWidget *g = grid_new(card(page, "Processor"));
	row(g, "Processor Name", cpu.name);
	row_opt(g, "Processor Speed", speed);
	if (cpu.count > 1) {
		g_autofree char *n = g_strdup_printf("%d", cpu.count);
		row(g, "Processors", n);
	}
	row(g, "AltiVec", cpu.altivec ? "Yes (Velocity Engine)" : "No");
	row_opt(g, "Revision", cpu.revision);
	g_autofree char *bus = cpu.bus_mhz ? g_strdup_printf("%.0f MHz", cpu.bus_mhz) : NULL;
	row_opt(g, "Bus Speed", bus);
	g_autofree char *rn = cpu.ratio ? trim0(g_strdup_printf("%.1f", cpu.ratio)) : NULL;
	g_autofree char *ratio = rn ? g_strdup_printf("%s×", rn) : NULL;
	row_opt(g, "Clock Multiplier", ratio);
	g_autofree char *tb = cpu.timebase_mhz ? trim0(g_strdup_printf("%.3f", cpu.timebase_mhz)) : NULL;
	g_autofree char *tbs = tb ? g_strdup_printf("%s MHz", tb) : NULL;
	row_opt(g, "Timebase", tbs);

	g = grid_new(card(page, "Caches"));
	for (int i = 0; i < ncaches; i++) {
		Cache *k = &caches[i];
		g_autofree char *key = g_strdup_printf("L%d %s", k->level, k->kind == 'I' ? "Instruction" : k->kind == 'D' ? "Data" : "Cache");
		g_autofree char *v = cache_text(k, TRUE);
		row(g, key, v);
	}
	if (!ncaches)
		row(g, "Caches", NULL);

	if (exists(CPU0 "/cpufreq")) {
		g = grid_new(card(page, "Speed Stepping"));
		cpu_cur = row(g, "Current Speed", NULL);
		g_autofree char *avail = read_str(CPU0 "/cpufreq/scaling_available_frequencies");
		if (avail) {
			g_auto(GStrv) f = g_strsplit(avail, " ", -1);
			GString *s = g_string_new(NULL);
			for (int i = 0; f[i]; i++)
				if (*f[i])
					g_string_append_printf(s, "%s%.0f MHz", s->len ? ", " : "", g_ascii_strtod(f[i], NULL) / 1000);
			row(g, "Speeds Available", s->str);
			g_string_free(s, TRUE);
		}
		cpu_gov = row(g, "Governor", NULL);
		g_autofree char *drv = read_str(CPU0 "/cpufreq/scaling_driver");
		row_opt(g, "Driver", drv);
	}
	cpu_refresh();
}

/* ---- Memory ---- */

static GtkWidget *mem_meter, *swap_meter;
static GtkLabel *zram_label;
static GtkLabel *mem_sub;

static void meminfo_split(guint64 *total, guint64 *used, guint64 *cache, guint64 *free_, guint64 *swap_total, guint64 *swap_used)
{
	g_autofree char *mi = slurp("/proc/meminfo", NULL);
	guint64 t = (guint64)kv_num(mi, "MemTotal", ':', 0), f = (guint64)kv_num(mi, "MemFree", ':', 0),
		b = (guint64)kv_num(mi, "Buffers", ':', 0), c = (guint64)kv_num(mi, "Cached", ':', 0),
		r = (guint64)kv_num(mi, "SReclaimable", ':', 0);
	*total = t * 1024;
	*free_ = f * 1024;
	*cache = (b + c + r) * 1024;
	*used = t > f + b + c + r ? (t - f - b - c - r) * 1024 : 0;
	if (swap_total) {
		guint64 st = (guint64)kv_num(mi, "SwapTotal", ':', 0), sf = (guint64)kv_num(mi, "SwapFree", ':', 0);
		*swap_total = st * 1024;
		*swap_used = st > sf ? (st - sf) * 1024 : 0;
	}
}

static void mem_usage_meter(GtkWidget *m, gboolean overview)
{
	if (!m)
		return;
	guint64 t, u, c, f;
	meminfo_split(&t, &u, &c, &f, NULL, NULL);
	if (!t)
		return;
	g_autofree char *us = fmt_mem(u), *cs = fmt_mem(c), *fs = fmt_mem(f), *ts = fmt_mem(t);
	g_autofree char *un = g_strdup_printf("Used  %s", us), *cn = g_strdup_printf("Cached  %s", cs), *fn = g_strdup_printf("Free  %s", fs);
	g_autofree char *detail = g_strdup_printf("%s in use of %s", us, ts);
	meter_set(m, overview ? "Memory" : "In use", detail, 3);
	meter_seg(m, 0, (double)u / t, C_ACCENT, un);
	meter_seg(m, 1, (double)c / t, C_LIGHT, cn);
	meter_seg(m, 2, 0, C_TRACK, fn);
}

/* One module, drawn: a green SO-DIMM with its chips and gold edge, or memory soldered
 * to the logic board, or an empty slot's outline. */
static void draw_module(GtkWidget *w, cairo_t *cr, double x, double y, double mw, double mh, const Slot *s)
{
	if (s->empty) {
		rrect(cr, x + .5, y + .5, mw - 1, mh - 1, 5);
		set_rgb(cr, C_LINE, 1);
		double dash[] = {5, 4};
		cairo_set_dash(cr, dash, 2, 0);
		cairo_set_line_width(cr, 1.5);
		cairo_stroke(cr);
		cairo_set_dash(cr, NULL, 0, 0);
		text(w, cr, "Empty", x + mw / 2, y + mh / 2 - 8, 13, 500, 0xa1a1a6, .5, 0);
		return;
	}
	guint32 pcb = s->builtin ? 0x2b5f8a : 0x1f7a4d;
	rrect(cr, x, y, mw, mh, s->builtin ? 6 : 3);
	cairo_pattern_t *p = cairo_pattern_create_linear(0, y, 0, y + mh);
	cairo_pattern_add_color_stop_rgb(p, 0, (pcb >> 16 & 255) / 230.0, (pcb >> 8 & 255) / 230.0, (pcb & 255) / 230.0);
	cairo_pattern_add_color_stop_rgb(p, 1, (pcb >> 16 & 255) / 280.0, (pcb >> 8 & 255) / 280.0, (pcb & 255) / 280.0);
	cairo_set_source(cr, p);
	cairo_fill(cr);
	cairo_pattern_destroy(p);
	if (s->builtin) {
		/* Traces on the logic board */
		set_rgb(cr, 0xffffff, .08);
		cairo_set_line_width(cr, 1);
		for (double tx = x + 8; tx < x + mw - 4; tx += 9) {
			cairo_move_to(cr, tx, y + mh - 4);
			cairo_line_to(cr, tx, y + mh - 12);
			cairo_line_to(cr, tx + 5, y + mh - 17);
		}
		cairo_stroke(cr);
	} else {
		/* Gold contacts along the edge, the notch off centre, the side notches */
		double cy = y + mh - 10;
		set_rgb(cr, 0xd9ad48, 1);
		for (double cx = x + 6; cx < x + mw - 6; cx += 4)
			if (fabs(cx - (x + mw * .42)) > 5)
				cairo_rectangle(cr, cx, cy, 2.4, 8);
		cairo_fill(cr);
		set_rgb(cr, 0xffffff, 1);
		cairo_rectangle(cr, x + mw * .42 - 3, y + mh - 6, 6, 6);
		cairo_fill(cr);
		cairo_arc(cr, x, y + mh * .45, 4, -G_PI / 2, G_PI / 2);
		cairo_arc(cr, x + mw, y + mh * .45, 4, G_PI / 2, 1.5 * G_PI);
		cairo_fill(cr);
	}
	/* The chips */
	int n = mw > 180 ? 4 : 3;
	double gap = 8, cw = (mw - 16 - gap * (n - 1)) / n, ch = mh * .42, cy = y + (s->builtin ? (mh - ch) / 2 - 3 : 7);
	for (int i = 0; i < n; i++) {
		double cx = x + 8 + i * (cw + gap);
		rrect(cr, cx, cy, cw, ch, 2);
		set_rgb(cr, 0x232326, 1);
		cairo_fill(cr);
		set_rgb(cr, 0xffffff, .14);
		cairo_rectangle(cr, cx + 3, cy + 3, cw - 6, 1);
		cairo_fill(cr);
		if (i == 0 && s->maker) {
			cairo_save(cr);
			text(w, cr, s->maker, cx + cw / 2, cy + ch / 2 - 6, 9, 600, 0x8e8e93, .5, cw - 4);
			cairo_restore(cr);
		}
	}
	/* The size, on a label */
	g_autofree char *size = fmt_mem(s->size);
	double lw = 64, lh = 18, lx = x + mw - lw - 8, ly = s->builtin ? y + mh - lh - 4 : cy + ch + 3;
	if (!s->builtin) {
		lx = x + 8;
		ly = cy + ch + 3;
	}
	rrect(cr, lx, ly, lw, lh, 3);
	set_rgb(cr, 0xffffff, .92);
	cairo_fill(cr);
	text(w, cr, size, lx + lw / 2, ly + 2, 11, 700, C_TEXT, .5, lw - 4);
}

static gboolean modules_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w);
	guint n = slots->len;
	if (!n)
		return FALSE;
	double gap = 22, cell = MIN(250, (W - gap * (n - 1)) / n), x = (W - (cell * n + gap * (n - 1))) / 2;
	for (guint i = 0; i < n; i++, x += cell + gap) {
		const Slot *s = &g_array_index(slots, Slot, i);
		draw_module(w, cr, x, 6, cell, 64, s);
		g_autofree char *size = s->empty ? NULL : fmt_mem(s->size);
		g_autofree char *t = size ? g_strdup_printf("%s · %s", s->title, size) : g_strdup(s->title);
		text(w, cr, t, x + cell / 2, 80, 13, 600, C_TEXT, .5, cell);
		g_autofree char *d = s->empty ? g_strdup(s->slot)
			: g_strjoin(" ", s->type ? s->type : "", s->speed ? s->speed : "", NULL);
		text(w, cr, g_strstrip(d), x + cell / 2, 98, 12, 400, C_GREY, .5, cell);
		g_autofree char *m = s->empty ? NULL : g_strjoin(" ", s->maker ? s->maker : "", s->part ? s->part : "", NULL);
		if (m && *g_strstrip(m))
			text(w, cr, m, x + cell / 2, 114, 11, 400, C_GREY, .5, cell);
	}
	return FALSE;
}

static void mem_refresh(void)
{
	mem_usage_meter(mem_meter, FALSE);
	guint64 t, u, c, f, st, su;
	meminfo_split(&t, &u, &c, &f, &st, &su);
	if (swap_meter && st) {
		/* zram first, then the swap file, from /proc/swaps */
		g_autofree char *sw = slurp("/proc/swaps", NULL);
		guint64 zu = 0, ou = 0;
		g_auto(GStrv) lines = g_strsplit(sw ? sw : "", "\n", -1);
		for (int i = 1; lines[i]; i++) {
			char name[256], type[32];
			unsigned long long size, used;
			if (sscanf(lines[i], "%255s %31s %llu %llu", name, type, &size, &used) == 4) {
				if (strstr(name, "zram"))
					zu += used * 1024;
				else
					ou += used * 1024;
			}
		}
		g_autofree char *us = fmt_mem(su), *ts = fmt_mem(st), *zs = fmt_mem(zu), *os = fmt_mem(ou);
		g_autofree char *detail = g_strdup_printf("%s used of %s", us, ts);
		g_autofree char *zn = g_strdup_printf("Compressed (zram)  %s", zs), *on = g_strdup_printf("Swap file  %s", os);
		meter_set(swap_meter, "Swap", detail, 2);
		meter_seg(swap_meter, 0, (double)zu / st, C_PURPLE, zn);
		meter_seg(swap_meter, 1, (double)ou / st, 0xd4a8ee, on);
	}
	if (zram_label) {
		g_autofree char *mm = read_str("/sys/block/zram0/mm_stat");
		unsigned long long orig = 0, compr = 0, total = 0;
		if (mm && sscanf(mm, "%llu %llu %llu", &orig, &compr, &total) == 3) {
			g_autofree char *o = fmt_mem(orig), *cs = fmt_mem(compr), *ts = fmt_mem(total);
			g_autofree char *s = orig ? g_strdup_printf("%s stored in %s (%.1f to 1), using %s", o, cs, compr ? (double)orig / compr : 0.0, ts)
				: g_strdup("Nothing stored yet");
			set_text(zram_label, s);
		}
	}
}

static void mem_build(GtkWidget *page)
{
	read_memory();
	g_autofree char *total = fmt_mem(ram_total);
	const char *type = memory_type();
	guint filled = 0;
	for (guint i = 0; i < slots->len; i++)
		filled += !g_array_index(slots, Slot, i).empty;
	g_autofree char *sub = slots->len
		? g_strdup_printf("%s%s%s in %u of %u slot%s", total, type ? " " : "", type ? type : "", filled, slots->len, slots->len == 1 ? "" : "s")
		: g_strdup_printf("%s%s%s", total, type ? " " : "", type ? type : "");
	mem_sub = page_title(page, "Memory", sub);
	GtkWidget *c;
	if (slots->len) {
		c = card(page, NULL);
		gtk_box_pack_start(GTK_BOX(c), drawing(132, G_CALLBACK(modules_draw), NULL), FALSE, FALSE, 0);
	}
	c = card(page, "Usage");
	mem_meter = meter_new(TRUE);
	gtk_box_pack_start(GTK_BOX(c), mem_meter, FALSE, FALSE, 0);
	guint64 t, u, cc, f, st = 0, su;
	meminfo_split(&t, &u, &cc, &f, &st, &su);
	if (st) {
		swap_meter = meter_new(TRUE);
		gtk_box_pack_start(GTK_BOX(c), swap_meter, FALSE, FALSE, 0);
	}
	GtkWidget *g = grid_new(c);
	g_autofree char *usable = fmt_mem(t);
	row(g, "Installed", total);
	row(g, "Available to Linux", usable);
	g_autofree char *zsize = read_str("/sys/block/zram0/disksize");
	long long zs;
	if (parse_num(zsize, &zs) && zs > 0) {
		g_autofree char *alg = read_str("/sys/block/zram0/comp_algorithm");
		g_autofree char *a = NULL;
		if (alg && strchr(alg, '[')) {
			char *b = strchr(alg, '[') + 1;
			a = g_strndup(b, strcspn(b, "]"));
		}
		g_autofree char *z = fmt_mem((guint64)zs);
		g_autofree char *zt = g_strdup_printf("%s%s%s%s", z, a ? ", " : "", a ? a : "", a ? " compression" : "");
		row(g, "Compressed Swap", zt);
		zram_label = row(g, "Compressed Now", NULL);
	}

	for (guint i = 0; i < slots->len; i++) {
		const Slot *s = &g_array_index(slots, Slot, i);
		g_autofree char *h = g_strdup_printf("%s (%s)", s->title, s->slot);
		g = grid_new(card(page, h));
		if (s->empty) {
			row(g, "Status", "Empty");
			continue;
		}
		g_autofree char *size = fmt_mem(s->size);
		row(g, "Size", size);
		row_opt(g, "Type", s->type);
		row_opt(g, "Speed", s->speed);
		row_opt(g, "Manufacturer", s->maker);
		row_opt(g, "Part Number", s->part);
		row(g, "Status", "OK");
	}
	mem_refresh();
}

/* ---- Storage ---- */

typedef struct {
	char *dev, *name, *fs, *label, *mount, *ptype;
	guint64 start, size;
} Part;

typedef struct {
	char *dev, *model, *kind, *conn, *table;
	guint64 size;
	gboolean optical;
	GPtrArray *parts;       /* Part*; a CD's filesystem is a part spanning it */
} Disk;

typedef struct { unsigned maj, min; char *dir, *type; } Mount;
static GPtrArray *vol_meters;   /* GtkWidget*, with "dir" and "title" */

static gboolean skip_block(const char *n)
{
	return g_str_has_prefix(n, "loop") || g_str_has_prefix(n, "ram") || g_str_has_prefix(n, "zram") ||
		g_str_has_prefix(n, "nbd") || g_str_has_prefix(n, "fd") || g_str_has_prefix(n, "dm-");
}

static GArray *read_mounts(void)
{
	GArray *a = g_array_new(FALSE, TRUE, sizeof(Mount));
	g_autofree char *t = slurp("/proc/self/mounts", NULL);
	g_auto(GStrv) lines = g_strsplit(t ? t : "", "\n", -1);
	for (int i = 0; lines[i]; i++) {
		g_auto(GStrv) f = g_strsplit(lines[i], " ", 4);
		/* Only devices: a network or FUSE mount could keep stat() waiting. */
		if (g_strv_length(f) < 3 || f[0][0] != '/')
			continue;
		g_autofree char *dir = g_strcompress(f[1]);
		struct stat st;
		if (stat(dir, &st))
			continue;
		Mount m = {major(st.st_dev), minor(st.st_dev), g_steal_pointer(&dir), g_strdup(f[2])};
		g_array_append_val(a, m);
	}
	return a;
}

static Part *read_part(const char *sys, const char *dev, GArray *mounts, gboolean whole)
{
	g_autofree char *mm = read_strf("%s/dev", sys);
	unsigned maj = 0, min = 0;
	if (!mm || sscanf(mm, "%u:%u", &maj, &min) != 2)
		return NULL;
	g_autofree char *u = read_strf("/run/udev/data/b%u:%u", maj, min);
	Part *p = g_new0(Part, 1);
	p->dev = g_strdup(dev);
	p->start = whole ? 0 : (guint64)read_num(0, "%s/start", sys);
	p->size = (guint64)read_num(0, "%s/size", sys) * 512;
	p->fs = kv(u, "E:ID_FS_TYPE", '=');
	p->label = kv(u, "E:ID_FS_LABEL", '=');
	p->name = kv(u, "E:ID_PART_ENTRY_NAME", '=');
	p->ptype = kv(u, "E:ID_PART_ENTRY_TYPE", '=');
	for (guint i = 0; mounts && i < mounts->len; i++) {
		Mount *m = &g_array_index(mounts, Mount, i);
		if (m->maj == maj && m->min == min) {
			p->mount = g_strdup(m->dir);
			if (!p->fs)
				p->fs = g_strdup(m->type);
			break;
		}
	}
	return p;
}

static const char *fs_name(const char *fs, const char *ptype)
{
	if (ptype && !strcmp(ptype, "Apple_partition_map"))
		return "Partition map";
	if (ptype && !strcmp(ptype, "Apple_Free"))
		return "Free space";
	if (!fs)
		return ptype && !strcmp(ptype, "Apple_Bootstrap") ? "Bootstrap" : "—";
	static const char *const names[][2] = {
		{"hfs", "Mac OS Standard (HFS)"}, {"hfsplus", "Mac OS Extended (HFS+)"}, {"vfat", "MS-DOS (FAT)"},
		{"exfat", "ExFAT"}, {"ntfs", "NTFS"}, {"iso9660", "ISO 9660"}, {"udf", "UDF"}, {"swap", "Swap"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(names); i++)
		if (!strcmp(fs, names[i][0]))
			return names[i][1];
	return fs;
}

static guint32 fs_colour(const Part *p)
{
	const char *fs = p->fs;
	if (p->ptype && !strcmp(p->ptype, "Apple_partition_map"))
		return 0x8e8e93;
	if (!fs)
		return 0xc7c7cc;
	if (g_str_has_prefix(fs, "ext") || !strcmp(fs, "btrfs") || !strcmp(fs, "xfs"))
		return C_ACCENT;
	if (g_str_has_prefix(fs, "hfs"))
		return C_ORANGE;
	if (!strcmp(fs, "swap"))
		return C_PURPLE;
	if (!strcmp(fs, "iso9660") || !strcmp(fs, "udf"))
		return C_GREEN;
	if (!strcmp(fs, "vfat") || !strcmp(fs, "exfat") || !strcmp(fs, "ntfs"))
		return C_YELLOW;
	return 0x5e5ce6;
}

static char *part_title(const Part *p)
{
	return g_strdup(p->label ? p->label : p->name ? p->name : p->dev);
}

/* The partition map: each partition in proportion, the smallest still visible. */
static gboolean map_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	Disk *d = u;
	double W = gtk_widget_get_allocated_width(w), H = 34, minw = 7, gap = 2;
	guint n = d->parts->len;
	if (!n || !d->size)
		return FALSE;
	double big = 0, room = W - gap * (n - 1);
	for (guint i = 0; i < n; i++) {
		Part *p = d->parts->pdata[i];
		if (room * p->size / d->size >= minw)
			big += p->size;
		else
			room -= minw;
	}
	cairo_save(cr);
	rrect(cr, 0, 0, W, H, 7);
	cairo_clip(cr);
	double x = 0;
	for (guint i = 0; i < n; i++) {
		Part *p = d->parts->pdata[i];
		double pw = W * p->size / d->size >= minw && big > 0 ? room * p->size / big : minw;
		if (i == n - 1)
			pw = W - x;
		set_rgb(cr, fs_colour(p), 1);
		cairo_rectangle(cr, x, 0, pw, H);
		cairo_fill(cr);
		g_autofree char *t = part_title(p), *s = fmt_disk(p->size);
		if (pw > 70) {
			text(w, cr, t, x + 9, 3, 12, 600, 0xffffff, 0, pw - 14);
			text(w, cr, s, x + 9, 18, 11, 400, 0xffffff, 0, pw - 14);
		}
		x += pw + gap;
	}
	cairo_restore(cr);
	return FALSE;
}

static gboolean swatch_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	double h = gtk_widget_get_allocated_height(w);
	swatch(cr, 0, (h - 10) / 2, 10, GPOINTER_TO_UINT(u));
	return FALSE;
}

static GPtrArray *read_disks(void)
{
	GPtrArray *disks = g_ptr_array_new();
	g_autoptr(GPtrArray) blocks = list_dir("/sys/block");
	GArray *mounts = read_mounts();
	g_autofree char *cdinfo = slurp("/proc/sys/dev/cdrom/info", NULL);
	for (guint i = 0; blocks && i < blocks->len; i++) {
		const char *n = blocks->pdata[i];
		if (skip_block(n))
			continue;
		g_autofree char *sys = g_build_filename("/sys/block", n, NULL);
		Disk *d = g_new0(Disk, 1);
		d->dev = g_strdup(n);
		d->size = (guint64)read_num(0, "%s/size", sys) * 512;
		g_autofree char *model = read_strf("%s/device/model", sys), *vendor = read_strf("%s/device/vendor", sys);
		g_autofree char *m = squash(model ? model : n);
		d->model = vendor && strcmp(vendor, "ATA") && !g_str_has_prefix(m, vendor) ? g_strdup_printf("%s %s", vendor, m) : g_strdup(m);
		d->optical = read_num(0, "%s/device/type", sys) == 5 || g_str_has_prefix(n, "sr");
		g_autofree char *dev_link = g_build_filename(sys, "device", NULL);
		char *real = realpath(dev_link, NULL);
		const char *path = real ? real : "";
		d->conn = g_strdup(strstr(path, "/usb") ? "USB" : strstr(path, "/fw") || strstr(path, "firewire") || strstr(path, "sbp") ? "FireWire"
			: strstr(path, "/ata") ? "ATA" : strstr(path, "mmc") ? "SD card" : NULL);
		free(real);
		if (d->optical) {
			g_autofree char *dvdw = kv(cdinfo, "Can write DVD-R", ':'), *dvd = kv(cdinfo, "Can read DVD", ':'),
				*cdrw = kv(cdinfo, "Can write CD-RW", ':');
			gboolean W = dvdw && dvdw[0] == '1', D = dvd && dvd[0] == '1', R = cdrw && cdrw[0] == '1';
			d->kind = g_strdup(W ? "SuperDrive (DVD±RW/CD-RW)" : D && R ? "Combo drive (DVD-ROM/CD-RW)" : R ? "CD-RW drive"
					   : D ? "DVD-ROM drive" : "CD-ROM drive");
		} else {
			gboolean rot = read_num(1, "%s/queue/rotational", sys) != 0;
			d->kind = g_strdup(rot ? "Hard disk" : "Solid-state disk");
		}
		g_autofree char *mm = read_strf("%s/dev", sys);
		unsigned maj = 0, min = 0;
		if (mm && sscanf(mm, "%u:%u", &maj, &min) == 2) {
			g_autofree char *u = read_strf("/run/udev/data/b%u:%u", maj, min);
			g_autofree char *t = kv(u, "E:ID_PART_TABLE_TYPE", '=');
			d->table = g_strdup(!t ? NULL : !strcmp(t, "mac") ? "Apple Partition Map" : !strcmp(t, "dos") ? "Master Boot Record"
					    : !strcmp(t, "gpt") ? "GUID Partition Table" : t);
		}
		d->parts = g_ptr_array_new();
		g_autoptr(GPtrArray) subs = list_dir(sys);
		for (guint j = 0; subs && j < subs->len; j++) {
			const char *s = subs->pdata[j];
			g_autofree char *ps = g_build_filename(sys, s, NULL), *pp = g_build_filename(ps, "partition", NULL);
			if (g_str_has_prefix(s, n) && exists(pp)) {
				Part *p = read_part(ps, s, mounts, FALSE);
				if (p)
					g_ptr_array_add(d->parts, p);
			}
		}
		/* Sorted by where they start */
		for (guint a = 1; a < d->parts->len; a++)
			for (guint b = a; b > 0 && ((Part *)d->parts->pdata[b - 1])->start > ((Part *)d->parts->pdata[b])->start; b--) {
				gpointer t = d->parts->pdata[b];
				d->parts->pdata[b] = d->parts->pdata[b - 1];
				d->parts->pdata[b - 1] = t;
			}
		/* A disc, or a disk with no partitions: its filesystem, if any */
		if (!d->parts->len && d->size) {
			Part *p = read_part(sys, n, mounts, TRUE);
			if (p && p->fs)
				g_ptr_array_add(d->parts, p);
		}
		g_ptr_array_add(disks, d);
	}
	for (guint i = 0; i < mounts->len; i++) {
		g_free(g_array_index(mounts, Mount, i).dir);
		g_free(g_array_index(mounts, Mount, i).type);
	}
	g_array_free(mounts, TRUE);
	return disks;
}

static gboolean has_disks(void)
{
	g_autoptr(GPtrArray) blocks = list_dir("/sys/block");
	for (guint i = 0; blocks && i < blocks->len; i++)
		if (!skip_block(blocks->pdata[i]))
			return TRUE;
	return FALSE;
}

static void storage_refresh(void)
{
	for (guint i = 0; vol_meters && i < vol_meters->len; i++) {
		GtkWidget *m = vol_meters->pdata[i];
		volume_meter(m, g_object_get_data(G_OBJECT(m), "dir"), g_object_get_data(G_OBJECT(m), "title"));
	}
}

static void storage_build(GtkWidget *page)
{
	GPtrArray *disks = read_disks();      /* kept: the maps draw from them */
	vol_meters = g_ptr_array_new();
	int nd = 0, no = 0;
	for (guint i = 0; i < disks->len; i++)
		((Disk *)disks->pdata[i])->optical ? no++ : nd++;
	g_autofree char *sub = g_strdup_printf("%d disk%s%s", nd, nd == 1 ? "" : "s",
					       no ? (no == 1 ? ", 1 optical drive" : ", optical drives") : "");
	page_title(page, "Storage", sub);
	for (guint i = 0; i < disks->len; i++) {
		Disk *d = disks->pdata[i];
		GtkWidget *c = card(page, NULL);
		GtkWidget *head = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
		gtk_box_pack_start(GTK_BOX(c), head, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(head), label_new(d->model, "heading", 0), FALSE, FALSE, 0);
		g_autofree char *size = d->size ? fmt_disk(d->size) : NULL;
		GString *s = g_string_new(NULL);
		if (size && !d->optical)
			g_string_append_printf(s, "%s ", size);
		g_autofree char *low = g_ascii_strdown(d->kind, -1);
		g_string_append(s, d->optical || !size ? d->kind : low);
		if (d->conn)
			g_string_append_printf(s, " · %s", d->conn);
		if (d->table)
			g_string_append_printf(s, " · %s", d->table);
		g_string_append_printf(s, " · /dev/%s", d->dev);
		gtk_box_pack_start(GTK_BOX(head), label_new(s->str, "sub", 0), FALSE, FALSE, 0);
		g_string_free(s, TRUE);
		if (d->optical && !d->parts->len) {
			gtk_box_pack_start(GTK_BOX(c), label_new(d->size ? "A disc with no filesystem Linux knows" : "No disc", "sub", 0), FALSE, FALSE, 0);
			continue;
		}
		if (d->parts->len > 1 || !d->optical)
			gtk_box_pack_start(GTK_BOX(c), drawing(34, G_CALLBACK(map_draw), d), FALSE, FALSE, 0);
		/* The partitions: swatch, name, format, size, where mounted */
		GtkWidget *g = gtk_grid_new();
		gtk_grid_set_column_spacing(GTK_GRID(g), 14);
		gtk_grid_set_row_spacing(GTK_GRID(g), 4);
		gtk_box_pack_start(GTK_BOX(c), g, FALSE, FALSE, 0);
		const char *heads[] = {"", "Name", "Format", "Size", "Mounted At"};
		for (int k = 0; k < 5; k++)
			gtk_grid_attach(GTK_GRID(g), label_new(heads[k], "colhead", k == 3 ? 1 : 0), k, 0, 1, 1);
		for (guint j = 0; j < d->parts->len; j++) {
			Part *p = d->parts->pdata[j];
			gtk_grid_attach(GTK_GRID(g), drawing(10, G_CALLBACK(swatch_draw), GUINT_TO_POINTER(fs_colour(p))), 0, (int)j + 1, 1, 1);
			gtk_widget_set_size_request(gtk_grid_get_child_at(GTK_GRID(g), 0, (int)j + 1), 10, 10);
			g_autofree char *t = part_title(p), *name = g_strdup_printf("%s  (%s)", t, p->dev), *ps = fmt_disk(p->size);
			GtkWidget *nl = label_new(name, NULL, 0);
			gtk_widget_set_hexpand(nl, TRUE);
			gtk_label_set_ellipsize(GTK_LABEL(nl), PANGO_ELLIPSIZE_END);
			gtk_grid_attach(GTK_GRID(g), nl, 1, (int)j + 1, 1, 1);
			gtk_grid_attach(GTK_GRID(g), label_new(fs_name(p->fs, p->ptype), NULL, 0), 2, (int)j + 1, 1, 1);
			gtk_grid_attach(GTK_GRID(g), label_new(ps, NULL, 1), 3, (int)j + 1, 1, 1);
			g_autofree char *mount = priv_path(p->mount);
			gtk_grid_attach(GTK_GRID(g), label_new(mount ? mount : "", NULL, 0), 4, (int)j + 1, 1, 1);
		}
		/* Each mounted volume's space */
		for (guint j = 0; j < d->parts->len; j++) {
			Part *p = d->parts->pdata[j];
			if (!p->mount || (p->fs && !strcmp(p->fs, "swap")))
				continue;
			GtkWidget *m = meter_new(TRUE);
			g_autofree char *t = part_title(p);
			g_object_set_data_full(G_OBJECT(m), "dir", g_strdup(p->mount), g_free);
			g_autofree char *shown = priv_path(p->mount);
			g_object_set_data_full(G_OBJECT(m), "title", g_strdup_printf("%s — %s", t, shown), g_free);
			gtk_widget_set_margin_top(m, 4);
			gtk_box_pack_start(GTK_BOX(c), m, FALSE, FALSE, 0);
			g_ptr_array_add(vol_meters, m);
		}
	}
	storage_refresh();
}

/* ---- Graphics & Displays ---- */

typedef struct { char vendor[4]; char *name, *text, *serial; int w_cm, h_cm, hres, vres; } Edid;

static gboolean parse_edid(const guint8 *e, gsize n, Edid *out)
{
	static const guint8 magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
	*out = (Edid){{0}, NULL, NULL, NULL, 0, 0, 0, 0};
	if (!e || n < 128 || memcmp(e, magic, 8))
		return FALSE;
	unsigned m = (unsigned)e[8] << 8 | e[9];
	out->vendor[0] = (char)('@' + (m >> 10 & 31));
	out->vendor[1] = (char)('@' + (m >> 5 & 31));
	out->vendor[2] = (char)('@' + (m & 31));
	out->w_cm = e[21];
	out->h_cm = e[22];
	for (int i = 54; i <= 108; i += 18) {
		const guint8 *d = e + i;
		if (d[0] || d[1]) {
			if (!out->hres) {
				out->hres = d[2] | (d[4] & 0xf0) << 4;
				out->vres = d[5] | (d[7] & 0xf0) << 4;
			}
			continue;
		}
		char buf[14];
		memcpy(buf, d + 5, 13);
		buf[13] = 0;
		buf[strcspn(buf, "\n")] = 0;
		char *s = g_strstrip(g_strdup(buf));
		char **slot = d[3] == 0xfc ? &out->name : d[3] == 0xfe ? &out->text : d[3] == 0xff ? &out->serial : NULL;
		if (slot && !*slot && *s)
			*slot = s;
		else
			g_free(s);
	}
	return TRUE;
}

static GtkLabel *gfx_core, *gfx_mem, *gfx_temp, *gfx_bright;
static GtkWidget *gfx_gauge;
static double gauge_val, gauge_max, gauge_low;

static gboolean gauge_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w), cx = W / 2, cy = 66, r = 52;
	double a0 = .75 * G_PI, sweep = 1.5 * G_PI;
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_width(cr, 11);
	set_rgb(cr, C_TRACK, 1);
	cairo_arc(cr, cx, cy, r, a0, a0 + sweep);
	cairo_stroke(cr);
	double f = gauge_max > 0 ? CLAMP(gauge_val / gauge_max, 0, 1) : 0;
	if (f > 0) {
		set_rgb(cr, C_ACCENT, 1);
		cairo_arc(cr, cx, cy, r, a0, a0 + sweep * f);
		cairo_stroke(cr);
	}
	/* The slow clock Energy Saver uses, marked */
	if (gauge_low > 0 && gauge_max > 0) {
		double a = a0 + sweep * CLAMP(gauge_low / gauge_max, 0, 1);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
		cairo_set_line_width(cr, 2);
		set_rgb(cr, C_GREY, 1);
		cairo_move_to(cr, cx + cos(a) * (r - 10), cy + sin(a) * (r - 10));
		cairo_line_to(cr, cx + cos(a) * (r + 10), cy + sin(a) * (r + 10));
		cairo_stroke(cr);
	}
	g_autofree char *v = g_strdup_printf("%.0f", gauge_val), *m = g_strdup_printf("of %.0f MHz", gauge_max);
	text(w, cr, v, cx, cy - 20, 26, 600, C_TEXT, .5, 0);
	text(w, cr, "MHz", cx, cy + 12, 11, 500, C_GREY, .5, 0);
	text(w, cr, "Core clock", cx, cy + r + 4, 12, 600, C_TEXT, .5, 0);
	text(w, cr, m, cx, cy + r + 20, 11, 400, C_GREY, .5, 0);
	return FALSE;
}

static void gfx_refresh(void)
{
	g_autofree char *ps = slurp(POWER_STATE, NULL);
	double core = kv_double(ps, "gpu_core_mhz", '=', 0), mem = kv_double(ps, "gpu_memory_mhz", '=', 0);
	double lo = kv_double(ps, "gpu_low_mhz", '=', 0), hi = kv_double(ps, "gpu_high_mhz", '=', 0);
	if (gfx_gauge) {
		gauge_val = core;
		gauge_max = hi > 0 ? MAX(hi, core) : core;
		gauge_low = lo < hi ? lo : 0;
		gtk_widget_queue_draw(gfx_gauge);
	}
	g_autofree char *cn = trim0(g_strdup_printf("%.1f", core)), *mn = trim0(g_strdup_printf("%.1f", mem));
	g_autofree char *c = core > 0 ? g_strdup_printf("%s MHz", cn) : NULL;
	g_autofree char *m = mem > 0 ? g_strdup_printf("%s MHz", mn) : NULL;
	set_text(gfx_core, c);
	set_text(gfx_mem, m);
	if (gfx_temp) {
		GArray *s = read_sensors();
		for (guint i = 0; i < s->len; i++) {
			Sensor *x = &g_array_index(s, Sensor, i);
			if (x->has_temp && x->temp > 0 && strstr(x->name, "GPU")) {
				g_autofree char *t = g_strdup_printf("%.0f °C", x->temp);
				set_text(gfx_temp, t);
				break;
			}
		}
		sensors_free(s);
	}
	if (gfx_bright) {
		g_autoptr(GPtrArray) bl = list_dir("/sys/class/backlight");
		if (bl && bl->len) {
			long long b = read_num(-1, "/sys/class/backlight/%s/actual_brightness", (char *)bl->pdata[0]);
			long long mx = read_num(0, "/sys/class/backlight/%s/max_brightness", (char *)bl->pdata[0]);
			g_autofree char *t = b >= 0 && mx > 0 ? g_strdup_printf("%lld%%", b * 100 / mx) : NULL;
			set_text(gfx_bright, t);
		}
	}
}

static const char *connector_name(const char *type)
{
	static const char *const names[][2] = {
		{"LVDS", "Built-in display"}, {"eDP", "Built-in display"}, {"DVI-I", "DVI"}, {"DVI-D", "DVI"}, {"DVI-A", "DVI"},
		{"VGA", "VGA"}, {"TV", "S-Video (TV out)"}, {"SVIDEO", "S-Video (TV out)"}, {"Composite", "Composite video"},
		{"HDMI-A", "HDMI"}, {"DP", "DisplayPort"}, {"ADC", "ADC"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(names); i++)
		if (!strcmp(type, names[i][0]))
			return names[i][1];
	return type;
}

static const char *pnp_vendor(const char *id)
{
	static const char *const v[][2] = {
		{"APP", "Apple"}, {"LPL", "LG.Philips"}, {"SAM", "Samsung"}, {"DEL", "Dell"}, {"ACR", "Acer"}, {"SNY", "Sony"},
		{"NEC", "NEC"}, {"VSC", "ViewSonic"}, {"HWP", "HP"}, {"LEN", "Lenovo"}, {"BNQ", "BenQ"}, {"GSM", "LG"},
		{"AUO", "AU Optronics"}, {"SHP", "Sharp"}, {"PHL", "Philips"}, {"ENC", "Eizo"}, {"IVM", "Iiyama"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(v); i++)
		if (!strcmp(id, v[i][0]))
			return v[i][1];
	return id;
}

static void display_rows(GtkWidget *g, const char *type, const char *type_full, const Edid *e);

static void display_card(GtkWidget *page, const char *conn, const char *sys)
{
	const char *type_full = strchr(conn, '-') ? strchr(conn, '-') + 1 : conn;
	g_autofree char *type = g_strdup(type_full);
	char *dash = strrchr(type, '-');
	if (dash && g_ascii_isdigit(dash[1]))
		*dash = 0;
	g_autofree char *status = read_strf("%s/status", sys);
	gboolean on = !g_strcmp0(status, "connected");
	gsize en = 0;
	g_autofree char *edid_p = g_build_filename(sys, "edid", NULL);
	g_autofree guint8 *eb = (guint8 *)slurp(edid_p, &en);
	Edid e;
	gboolean have = parse_edid(eb, en, &e);
	const char *title = have && e.name ? e.name : connector_name(type);
	g_autofree char *nice = !strcmp(title, "COLOR LCD") ? g_strdup("Color LCD") : g_strdup(title);
	GtkWidget *g = grid_new(card(page, nice));
	g_autofree char *where = g_strdup_printf("%s (%s)", connector_name(type), type_full);
	row(g, "Connection", where);
	if (!on)
		row(g, "Status", "Not connected");
	else
		display_rows(g, type, type_full, have ? &e : NULL);
	g_free(e.name);
	g_free(e.text);
	g_free(e.serial);
}

static void display_rows(GtkWidget *g, const char *type, const char *type_full, const Edid *e)
{
	gboolean have = e != NULL;
	/* The screen X shows on it */
	GdkDisplay *dpy = gdk_display_get_default();
	GdkMonitor *mon = NULL;
	for (int i = 0; i < gdk_display_get_n_monitors(dpy) && !mon; i++) {
		GdkMonitor *m = gdk_display_get_monitor(dpy, i);
		if (!g_strcmp0(gdk_monitor_get_model(m), type_full))
			mon = m;
	}
	if (!mon && gdk_display_get_n_monitors(dpy) == 1 && (!strcmp(type, "LVDS") || !strcmp(type, "eDP")))
		mon = gdk_display_get_monitor(dpy, 0);
	if (mon) {
		GdkRectangle r;
		gdk_monitor_get_geometry(mon, &r);
		int sc = gdk_monitor_get_scale_factor(mon), hz = gdk_monitor_get_refresh_rate(mon);
		g_autofree char *res = hz > 0 ? g_strdup_printf("%d × %d at %.0f Hz", r.width * sc, r.height * sc, hz / 1000.0)
			: g_strdup_printf("%d × %d", r.width * sc, r.height * sc);
		row(g, "Resolution", res);
	} else if (have && e->hres) {
		g_autofree char *res = g_strdup_printf("%d × %d", e->hres, e->vres);
		row(g, "Native Resolution", res);
	}
	if (have) {
		if (e->hres && mon) {
			g_autofree char *nr = g_strdup_printf("%d × %d", e->hres, e->vres);
			row(g, "Native Resolution", nr);
		}
		if (e->w_cm && e->h_cm) {
			double in = sqrt(e->w_cm * e->w_cm + e->h_cm * e->h_cm) / 2.54;
			g_autofree char *sz = g_strdup_printf("%.0f-inch (%d × %d cm)", in, e->w_cm, e->h_cm);
			row(g, "Size", sz);
		}
		row(g, "Manufacturer", pnp_vendor(e->vendor));
		row_opt(g, "Panel", e->text);
	}
	if (!strcmp(type, "LVDS") && exists("/sys/class/backlight"))
		gfx_bright = row(g, "Brightness", NULL);
}

static gboolean has_gpu(void)
{
	read_gpu();
	return gpu.sys || exists("/sys/class/drm/card0");
}

static void gfx_build(GtkWidget *page)
{
	read_gpu();
	g_autofree char *vram = gpu.vram ? fmt_mem(gpu.vram) : NULL;
	g_autofree char *sub = gpu.name && vram ? g_strdup_printf("%s with %s of video memory", gpu.name, vram) : g_strdup(gpu.name);
	page_title(page, "Graphics & Displays", sub);
	if (gpu.sys) {
		GtkWidget *c = card(page, "Graphics");
		GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
		gtk_box_pack_start(GTK_BOX(c), h, FALSE, FALSE, 0);
		g_autofree char *ps = slurp(POWER_STATE, NULL);
		g_autofree char *core = kv(ps, "gpu_core_mhz", '=');
		if (core) {
			gfx_gauge = drawing(156, G_CALLBACK(gauge_draw), NULL);
			gtk_widget_set_size_request(gfx_gauge, 150, 156);
			gtk_widget_set_valign(gfx_gauge, GTK_ALIGN_START);
			gtk_box_pack_start(GTK_BOX(h), gfx_gauge, FALSE, FALSE, 0);
		}
		GtkWidget *gb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
		gtk_box_pack_start(GTK_BOX(h), gb, TRUE, TRUE, 0);
		GtkWidget *g = grid_new(gb);
		row(g, "Chipset Model", gpu.chip);
		g_autofree char *vid = g_strdup_printf("%s (0x%04x)", gpu.vendor ? gpu.vendor : "—", gpu.vid);
		g_autofree char *did = g_strdup_printf("0x%04x, revision 0x%02x", gpu.did, gpu.rev);
		row(g, "Vendor", vid);
		row(g, "Device ID", did);
		row(g, "Bus", gpu.agp ? "AGP" : "PCI");
		row_opt(g, "Video Memory", vram);
		row_opt(g, "ROM Revision", gpu.rom);
		row_opt(g, "Driver", gpu.driver);
		if (core) {
			gfx_core = row(g, "Core Clock", NULL);
			gfx_mem = row(g, "Memory Clock", NULL);
			double lo = kv_double(ps, "gpu_low_mhz", '=', 0), hi = kv_double(ps, "gpu_high_mhz", '=', 0);
			if (lo > 0 && hi > 0) {
				g_autofree char *range = g_strdup_printf("%.0f–%.0f MHz, set by Energy Saver", lo, hi);
				row(g, "Core Clock Range", range);
			}
		}
		GArray *s = read_sensors();
		for (guint i = 0; i < s->len && !gfx_temp; i++)
			if (g_array_index(s, Sensor, i).has_temp && strstr(g_array_index(s, Sensor, i).name, "GPU"))
				gfx_temp = row(g, "Temperature", NULL);
		sensors_free(s);
	}
	/* Each connector: the built-in panel, DVI or VGA, S-Video */
	g_autoptr(GPtrArray) drm = list_dir("/sys/class/drm");
	for (guint i = 0; drm && i < drm->len; i++) {
		const char *n = drm->pdata[i];
		if (!g_str_has_prefix(n, "card") || !strchr(n, '-'))
			continue;
		g_autofree char *sys = g_build_filename("/sys/class/drm", n, NULL);
		display_card(page, n, sys);
	}
	gfx_refresh();
}

/* ---- Power ---- */

static GtkLabel *pw_charge, *pw_status, *pw_current, *pw_voltage, *pw_watts, *pw_time, *pw_source, *pw_es[6];
static GtkWidget *pw_gauge;
static Battery batt;

static gboolean battery_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double bx = 4, by = 14, bw = 190, bh = 84;
	double pct = batt.max > 0 ? CLAMP((double)batt.charge / batt.max, 0, 1) : 0;
	/* The case and its terminal */
	rrect(cr, bx + 1, by + 1, bw - 2, bh - 2, 14);
	set_rgb(cr, 0x8e8e93, 1);
	cairo_set_line_width(cr, 2.5);
	cairo_stroke(cr);
	rrect(cr, bx + bw + 3, by + bh / 2 - 15, 8, 30, 3);
	cairo_fill(cr);
	guint32 c = !batt.present ? C_LINE : pct > .2 ? C_GREEN : pct > .1 ? C_ORANGE : C_RED;
	if (batt.present && pct > 0) {
		rrect(cr, bx + 7, by + 7, (bw - 14) * MAX(pct, .06), bh - 14, 8);
		set_rgb(cr, c, 1);
		cairo_fill(cr);
	}
	if (batt.ac) {
		/* A lightning bolt: on the adapter */
		double cx = bx + bw / 2, cy = by + bh / 2;
		cairo_move_to(cr, cx + 4, cy - 26);
		cairo_line_to(cr, cx - 13, cy + 4);
		cairo_line_to(cr, cx - 1, cy + 4);
		cairo_line_to(cr, cx - 5, cy + 26);
		cairo_line_to(cr, cx + 13, cy - 5);
		cairo_line_to(cr, cx + 1, cy - 5);
		cairo_close_path(cr);
		set_rgb(cr, 0xffffff, 1);
		cairo_fill_preserve(cr);
		set_rgb(cr, C_TEXT, .55);
		cairo_set_line_width(cr, 1.5);
		cairo_stroke(cr);
	}
	double tx = bx + bw + 34;
	g_autofree char *p = batt.present ? g_strdup_printf("%.0f%%", pct * 100) : g_strdup("No battery");
	text(w, cr, p, tx, by - 6, batt.present ? 40 : 24, 600, C_TEXT, 0, 0);
	const char *state = !batt.present ? "" : batt.charging ? "Charging" : batt.ac ? (pct > .95 ? "Charged" : "On power adapter, not charging")
		: "On battery";
	text(w, cr, state, tx, by + 44, 14, 500, C_TEXT, 0, 0);
	double watts = fabs((double)batt.current) * batt.voltage / 1e6;
	g_autofree char *pw = batt.present ? g_strdup_printf("%.1f W %s", watts, batt.current < 0 ? "drawn" : batt.current > 0 ? "charging" : "")
		: NULL;
	text(w, cr, pw ? g_strstrip(pw) : NULL, tx, by + 64, 13, 400, C_GREY, 0, 0);
	return FALSE;
}

static char *hm(long long secs)
{
	return g_strdup_printf("%lld:%02lld", secs / 3600, secs / 60 % 60);
}

static void power_refresh(void)
{
	read_battery(&batt);
	if (pw_gauge)
		gtk_widget_queue_draw(pw_gauge);
	g_autofree char *ch = batt.present && batt.max ? g_strdup_printf("%lld mAh of %lld mAh", batt.charge, batt.max) : NULL;
	set_text(pw_charge, batt.present ? ch : "No battery");
	set_text(pw_status, !batt.present ? NULL : batt.charging ? "Charging" : batt.ac ? "Not charging" : "Discharging");
	g_autofree char *cu = batt.present ? g_strdup_printf("%lld mA", batt.current) : NULL;
	set_text(pw_current, cu);
	g_autofree char *vo = batt.present ? g_strdup_printf("%.2f V", batt.voltage / 1000.0) : NULL;
	set_text(pw_voltage, vo);
	g_autofree char *wa = batt.present ? g_strdup_printf("%.1f W", fabs((double)batt.current) * batt.voltage / 1e6) : NULL;
	set_text(pw_watts, wa);
	long long secs = batt.secs;
	if (!secs && batt.current < 0 && batt.charge > 0)
		secs = batt.charge * 3600 / -batt.current;
	else if (!secs && batt.charging && batt.current > 0 && batt.max > batt.charge)
		secs = (batt.max - batt.charge) * 3600 / batt.current;
	g_autofree char *t = secs > 0 ? hm(secs) : NULL;
	g_autofree char *ts = t ? g_strdup_printf("%s %s", t, batt.charging ? "until full" : "remaining") : NULL;
	set_text(pw_time, ts ? ts : batt.ac && batt.present ? "On power adapter" : NULL);
	set_text(pw_source, batt.ac ? "Power adapter" : "Battery");
	if (pw_es[0]) {
		g_autofree char *ps = slurp(POWER_STATE, NULL);
		g_autofree char *src = kv(ps, "source", '='), *mode = kv(ps, "mode", '='), *ad = kv(ps, "adapter", '='),
			*bt = kv(ps, "battery", '='), *gov = kv(ps, "cpu_governor", '=');
		long long mhz = kv_num(ps, "cpu_mhz", '=', 0), lo = kv_num(ps, "cpu_min_mhz", '=', 0), hi = kv_num(ps, "cpu_max_mhz", '=', 0);
		g_autofree char *s0 = src ? capital(!strcmp(src, "adapter") ? "power adapter" : src) : NULL;
		g_autofree char *s1 = capital(mode), *s2 = capital(ad), *s3 = capital(bt);
		g_autofree char *s4 = mhz ? g_strdup_printf("%lld MHz", mhz) : NULL;
		g_autofree char *s5 = lo && hi ? g_strdup_printf("%lld–%lld MHz%s%s", lo, hi, gov ? ", " : "", gov ? gov : "") : NULL;
		set_text(pw_es[0], s0);
		set_text(pw_es[1], s1);
		set_text(pw_es[2], s2);
		set_text(pw_es[3], s3);
		set_text(pw_es[4], s4);
		set_text(pw_es[5], s5);
	}
}

static gboolean has_power(void)
{
	Battery b;
	read_battery(&b);
	return b.have || exists("/proc/pmu/info");
}

static void power_build(GtkWidget *page)
{
	read_battery(&batt);
	page_title(page, "Power", batt.have ? "The battery, the power adapter and Energy Saver" : "The power adapter and Energy Saver");
	GtkWidget *c;
	if (batt.have) {
		c = card(page, NULL);
		pw_gauge = drawing(112, G_CALLBACK(battery_draw), NULL);
		gtk_box_pack_start(GTK_BOX(c), pw_gauge, FALSE, FALSE, 0);
		GtkWidget *g = grid_new(card(page, "Battery"));
		pw_charge = row(g, "Charge", NULL);
		pw_status = row(g, "Status", NULL);
		pw_time = row(g, "Time", NULL);
		pw_current = row(g, "Current", NULL);
		pw_voltage = row(g, "Voltage", NULL);
		pw_watts = row(g, "Power", NULL);
		g_autofree char *model = read_str("/sys/class/power_supply/PMU_battery_0/model_name");
		g_autofree char *m = model ? g_strdup_printf("%s battery", model) : NULL;
		row_opt(g, "Type", m);
	}
	GtkWidget *g = grid_new(card(page, "Power Source"));
	pw_source = row(g, "Running On", NULL);
	g_autofree char *pmu = slurp("/proc/pmu/info", NULL);
	g_autofree char *fw = kv(pmu, "PMU firmware version", ':');
	row_opt(g, "PMU Firmware", fw);
	if (exists(POWER_STATE)) {
		g = grid_new(card(page, "Energy Saver"));
		const char *k[] = {"Power Source", "Setting Now", "On Power Adapter", "On Battery", "Processor Speed", "Processor Range"};
		for (int i = 0; i < 6; i++)
			pw_es[i] = row(g, k[i], NULL);
	}
	power_refresh();
}

/* ---- Temperatures & Fans ---- */

static GArray *temps;
static GtkWidget *temp_area;
static GtkLabel *fan_labels[8];
static int nfan_labels;

static gboolean temps_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	double W = gtk_widget_get_allocated_width(w), y = 2;
	for (guint i = 0; temps && i < temps->len; i++) {
		Sensor *s = &g_array_index(temps, Sensor, i);
		if (!s->has_temp)
			continue;
		double lo = 20, hi = MAX(100, MAX(s->limit + 30, s->temp + 10));
		text(w, cr, s->name, 0, y, 13, 600, C_TEXT, 0, W * .6);
		g_autofree char *t = s->temp > 0 ? g_strdup_printf("%.0f °C", s->temp) : g_strdup("—");
		text(w, cr, t, W, y - 2, 16, 600, C_TEXT, 1, 0);
		double by = y + 24, bh = 12;
		cairo_save(cr);
		rrect(cr, 0, by, W, bh, bh / 2);
		cairo_clip_preserve(cr);
		set_rgb(cr, C_TRACK, 1);
		cairo_fill(cr);
		/* Cool to hot along the scale; filled to the temperature */
		cairo_pattern_t *p = cairo_pattern_create_linear(0, 0, W, 0);
		cairo_pattern_add_color_stop_rgb(p, 0, 0x34 / 255.0, 0xc7 / 255.0, 0x59 / 255.0);
		double lf = s->has_limit ? CLAMP((s->limit - lo) / (hi - lo), .1, .9) : .5;
		cairo_pattern_add_color_stop_rgb(p, lf, 1, 0x9f / 255.0, 0x0a / 255.0);
		cairo_pattern_add_color_stop_rgb(p, 1, 1, 0x3b / 255.0, 0x30 / 255.0);
		cairo_rectangle(cr, 0, by, s->temp > 0 ? W * CLAMP((s->temp - lo) / (hi - lo), .02, 1) : 0, bh);
		cairo_set_source(cr, p);
		cairo_fill(cr);
		cairo_pattern_destroy(p);
		cairo_restore(cr);
		if (s->has_limit) {
			double lx = W * CLAMP((s->limit - lo) / (hi - lo), 0, 1);
			set_rgb(cr, C_TEXT, .8);
			cairo_rectangle(cr, lx - 1, by - 4, 2, bh + 8);
			cairo_fill(cr);
			g_autofree char *l = g_strdup_printf("%s %.0f °C", s->fan ? "fan above" : "limit", s->limit);
			text(w, cr, l, CLAMP(lx, 40, W - 40), by + bh + 5, 11, 400, C_GREY, .5, 0);
		}
		y += 68;
	}
	return FALSE;
}

static char *fan_text(int rpm)
{
	return rpm < 0 ? NULL : rpm == 0 ? g_strdup("Off") : g_strdup_printf("%d rpm", rpm);
}

static void temp_refresh(void)
{
	sensors_free(temps);
	temps = read_sensors();
	if (temp_area)
		gtk_widget_queue_draw(temp_area);
	int k = 0;
	for (guint i = 0; i < temps->len && k < nfan_labels; i++) {
		Sensor *s = &g_array_index(temps, Sensor, i);
		if (s->fan) {
			g_autofree char *f = fan_text(s->rpm);
			set_text(fan_labels[k++], f);
		}
	}
}

static gboolean has_sensors(void)
{
	GArray *s = read_sensors();
	gboolean any = s->len > 0;
	sensors_free(s);
	return any;
}

static void temp_build(GtkWidget *page)
{
	temps = read_sensors();
	int nt = 0;
	for (guint i = 0; i < temps->len; i++)
		nt += g_array_index(temps, Sensor, i).has_temp;
	g_autofree char *compat = read_str(THERM "/uevent");
	g_autofree char *chip = kv(compat, "OF_COMPATIBLE_0", '=');
	g_autofree char *up = chip ? g_ascii_strup(chip, -1) : NULL;
	g_autofree char *sub = up ? g_strdup_printf("Read by the %s on the logic board, which runs the fans", up)
		: g_strdup_printf("%d sensor%s", nt, nt == 1 ? "" : "s");
	page_title(page, "Temperatures & Fans", sub);
	GtkWidget *c;
	if (nt) {
		c = card(page, NULL);
		temp_area = drawing(68 * nt, G_CALLBACK(temps_draw), NULL);
		gtk_box_pack_start(GTK_BOX(c), temp_area, FALSE, FALSE, 0);
	}
	gboolean any_fan = FALSE;
	for (guint i = 0; i < temps->len; i++)
		any_fan |= g_array_index(temps, Sensor, i).fan != 0;
	if (any_fan || up) {
		GtkWidget *g = grid_new(card(page, "Fans"));
		for (guint i = 0; i < temps->len && nfan_labels < 8; i++) {
			Sensor *s = &g_array_index(temps, Sensor, i);
			if (!s->fan)
				continue;
			g_autofree char *k = s->has_temp ? g_strdup_printf("Fan %d", s->fan) : g_strdup(s->name);
			fan_labels[nfan_labels++] = row(g, k, NULL);
		}
		long long spec = read_num(-1, THERM "/specified_fan_speed"), adj = read_num(LLONG_MIN, THERM "/limit_adjust");
		g_autofree char *sp = spec >= 0 ? g_strdup_printf("Starts at %lld of 255, faster as it warms", spec) : NULL;
		row_opt(g, "Fan Speed Setting", sp);
		g_autofree char *aj = adj != LLONG_MIN ? g_strdup_printf("%+lld °C", adj) : NULL;
		row_opt(g, "Limit Adjustment", aj);
		if (up) {
			g_autofree char *ch = g_strdup_printf("Analog Devices %s", up);
			row(g, "Controller", ch);
		}
	}
	temp_refresh();
}

/* ---- Network ---- */

typedef struct { char *name; GtkLabel *status, *ipv4, *ipv6, *speed, *signal; GtkWidget *dot; gboolean up; } NetIf;
static GPtrArray *netifs;

static gboolean dot_draw(GtkWidget *w, cairo_t *cr, gpointer u)
{
	NetIf *n = u;
	double h = gtk_widget_get_allocated_height(w);
	cairo_arc(cr, 5, h / 2, 5, 0, 2 * G_PI);
	set_rgb(cr, n->up ? C_GREEN : 0xc7c7cc, 1);
	cairo_fill(cr);
	return FALSE;
}

/* The hardware under a network interface: a PCI or USB device on its path. */
static char *net_hardware(const char *ifname)
{
	g_autofree char *link = g_strdup_printf("/sys/class/net/%s/device", ifname);
	char *real = realpath(link, NULL);
	if (!real)
		return NULL;
	char *r = NULL;
	for (char *p = real; !r && strlen(p) > 12;) {
		g_autofree char *idv = g_strdup_printf("%s/idVendor", p), *pv = g_strdup_printf("%s/class", p),
			*pd = g_strdup_printf("%s/device", p);
		if (exists(idv)) {
			g_autofree char *vs_ = read_strf("%s/idVendor", p), *ps_ = read_strf("%s/idProduct", p);
			unsigned v = vs_ ? (unsigned)strtoul(vs_, NULL, 16) : 0, d = ps_ ? (unsigned)strtoul(ps_, NULL, 16) : 0;
			g_autofree char *vn = NULL, *dn = NULL;
			ids_lookup(&usb_ids, v, (int)d, &vn, &dn);
			g_autofree char *vs = vendor_short(v, vn);
			r = g_strdup_printf("%s %s (USB)", vs ? vs : "", dn ? dn : "");
		} else if (exists(pv) && exists(pd) && strstr(p, "/pci")) {
			const char *base = strrchr(p, '/');
			if (base && strchr(base, ':') && strchr(base, '.'))
				r = pci_name(p, FALSE, NULL);
		}
		char *slash = strrchr(p, '/');
		if (!slash)
			break;
		*slash = 0;
	}
	free(real);
	return r;
}

static void net_refresh(void)
{
	struct ifaddrs *ifa = NULL;
	if (getifaddrs(&ifa))
		ifa = NULL;
	g_autofree char *wl = slurp("/proc/net/wireless", NULL);
	for (guint i = 0; netifs && i < netifs->len; i++) {
		NetIf *n = netifs->pdata[i];
		g_autofree char *oper = read_strf("/sys/class/net/%s/operstate", n->name);
		long long carrier = read_num(0, "/sys/class/net/%s/carrier", n->name);
		long long flags = read_num(0, "/sys/class/net/%s/flags", n->name);
		n->up = !g_strcmp0(oper, "up") || (carrier && (flags & IFF_UP));
		set_text(n->status, n->up ? "Connected" : (flags & IFF_UP) ? "Not connected" : "Off");
		gtk_widget_queue_draw(n->dot);
		GString *v4 = g_string_new(NULL), *v6 = g_string_new(NULL);
		for (struct ifaddrs *a = ifa; a; a = a->ifa_next) {
			if (!a->ifa_addr || strcmp(a->ifa_name, n->name))
				continue;
			char buf[INET6_ADDRSTRLEN];
			int bits = 0;
			if (a->ifa_addr->sa_family == AF_INET) {
				inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)a->ifa_addr)->sin_addr, buf, sizeof buf);
				if (a->ifa_netmask)
					bits = __builtin_popcount(((struct sockaddr_in *)(void *)a->ifa_netmask)->sin_addr.s_addr);
				g_string_append_printf(v4, "%s%s/%d", v4->len ? "\n" : "", buf, bits);
			} else if (a->ifa_addr->sa_family == AF_INET6) {
				struct sockaddr_in6 *s6 = (struct sockaddr_in6 *)(void *)a->ifa_addr;
				inet_ntop(AF_INET6, &s6->sin6_addr, buf, sizeof buf);
				if (a->ifa_netmask)
					for (int b = 0; b < 16; b++)
						bits += __builtin_popcount(((struct sockaddr_in6 *)(void *)a->ifa_netmask)->sin6_addr.s6_addr[b]);
				g_string_append_printf(v6, "%s%s/%d", v6->len ? "\n" : "", buf, bits);
			}
		}
		set_text(n->ipv4, priv(v4->str));
		set_text(n->ipv6, priv(v6->str));
		g_string_free(v4, TRUE);
		g_string_free(v6, TRUE);
		if (n->speed) {
			long long sp = n->up ? read_num(-1, "/sys/class/net/%s/speed", n->name) : -1;
			g_autofree char *dup = read_strf("/sys/class/net/%s/duplex", n->name);
			g_autofree char *s = sp > 0 ? g_strdup_printf("%lld Mb/s%s%s", sp, dup ? ", " : "", dup ? dup : "") : NULL;
			set_text(n->speed, s);
		}
		if (n->signal) {
			g_autofree char *key = g_strdup_printf("%s", n->name);
			g_autofree char *line = kv(wl, key, ':');
			double q = 0, lvl = 0;
			char *s = NULL;
			if (line && n->up && sscanf(line, "%*s %lf %lf", &q, &lvl) == 2)
				s = g_strdup_printf("%.0f dBm (%s)", lvl, lvl >= -55 ? "excellent" : lvl >= -67 ? "good" : lvl >= -75 ? "fair" : "weak");
			set_text(n->signal, s);
			g_free(s);
		}
	}
	if (ifa)
		freeifaddrs(ifa);
}

static gboolean has_net(void)
{
	g_autoptr(GPtrArray) n = list_dir("/sys/class/net");
	for (guint i = 0; n && i < n->len; i++) {
		g_autofree char *d = g_strdup_printf("/sys/class/net/%s/device", (char *)n->pdata[i]);
		if (exists(d))
			return TRUE;
	}
	return FALSE;
}

static void net_build(GtkWidget *page)
{
	page_title(page, "Network", "AirPort, Ethernet and FireWire networking");
	netifs = g_ptr_array_new();
	g_autoptr(GPtrArray) names = list_dir("/sys/class/net");
	for (guint i = 0; names && i < names->len; i++) {
		const char *name = names->pdata[i];
		g_autofree char *dev = g_strdup_printf("/sys/class/net/%s/device", name);
		if (!exists(dev))
			continue;
		g_autofree char *phy = g_strdup_printf("/sys/class/net/%s/phy80211", name), *wdir = g_strdup_printf("/sys/class/net/%s/wireless", name);
		gboolean wifi = exists(phy) || exists(wdir);
		long long type = read_num(1, "/sys/class/net/%s/type", name);
		g_autofree char *drv = link_name("/sys/class/net/%s/device/driver", name);
		g_autofree char *hw = net_hardware(name);
		gboolean usb = hw && g_str_has_suffix(hw, "(USB)");
		const char *kind = wifi ? (usb ? "Wi-Fi" : "AirPort") : type == 24 ? "FireWire" : type == 1 ? "Ethernet" : "Network";
		NetIf *n = g_new0(NetIf, 1);
		n->name = g_strdup(name);
		g_ptr_array_add(netifs, n);
		GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
		n->dot = drawing(10, G_CALLBACK(dot_draw), n);
		gtk_widget_set_size_request(n->dot, 10, 10);
		g_autofree char *t = g_strdup_printf("%s", kind);
		gtk_box_pack_start(GTK_BOX(head), n->dot, FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(head), label_new(t, "heading", 0), FALSE, FALSE, 0);
		gtk_box_pack_start(GTK_BOX(head), label_new(name, "sub", 0), FALSE, FALSE, 0);
		gtk_widget_set_margin_top(head, 4);
		gtk_box_pack_start(GTK_BOX(page), head, FALSE, FALSE, 0);
		GtkWidget *g = grid_new(card(page, NULL));
		n->status = row(g, "Status", NULL);
		row_opt(g, "Hardware", hw);
		row_opt(g, "Driver", drv);
		g_autofree char *mac = read_strf("/sys/class/net/%s/address", name);
		row_opt(g, type == 24 ? "GUID" : "MAC Address", type == 24 ? priv(mac) : priv_mac(mac));
		n->ipv4 = row(g, "IPv4 Address", NULL);
		n->ipv6 = row(g, "IPv6 Address", NULL);
		if (wifi)
			n->signal = row(g, "Signal", NULL);
		else if (type == 1)
			n->speed = row(g, "Speed", NULL);
		g_autofree char *mtu = read_strf("/sys/class/net/%s/mtu", name);
		row_opt(g, "MTU", mtu);
	}
	net_refresh();
}

/* ---- USB ---- */

enum { U_NAME, U_MAKER, U_ID, U_SPEED, U_DRIVER, U_N };
static GtkTreeStore *usb_store;
static GtkWidget *usb_view;
static char *usb_sig;

/* "usb2" -> {2}; "2-1.3" -> {2, 1, 3} */
static int usb_path(const char *n, int *v)
{
	int k = 0;
	if (g_str_has_prefix(n, "usb")) {
		v[k++] = atoi(n + 3);
		return k;
	}
	for (const char *p = n; *p && k < 8;) {
		v[k++] = atoi(p);
		p += strspn(p, "0123456789");
		if (*p)
			p++;
	}
	return k;
}

static int usb_cmp(gconstpointer a, gconstpointer b)
{
	int x[8], y[8], nx = usb_path(*(char *const *)a, x), ny = usb_path(*(char *const *)b, y);
	for (int i = 0; i < nx && i < ny; i++)
		if (x[i] != y[i])
			return x[i] - y[i];
	return nx - ny;
}

static char *usb_speed(const char *s)
{
	if (!s)
		return NULL;
	double v = g_ascii_strtod(s, NULL);
	return v >= 1000 ? g_strdup_printf("%g Gb/s", v / 1000) : g_strdup_printf("%s Mb/s", s);
}

static void usb_fill(void)
{
	g_autoptr(GPtrArray) all = list_dir("/sys/bus/usb/devices");
	GPtrArray *devs = g_ptr_array_new();
	for (guint i = 0; all && i < all->len; i++)
		if (!strchr(all->pdata[i], ':'))
			g_ptr_array_add(devs, all->pdata[i]);
	g_ptr_array_sort(devs, usb_cmp);
	/* Only again when something was plugged in or out */
	GString *sig = g_string_new(NULL);
	for (guint i = 0; i < devs->len; i++) {
		g_autofree char *id = read_strf("/sys/bus/usb/devices/%s/idProduct", (char *)devs->pdata[i]);
		g_string_append_printf(sig, "%s=%s;", (char *)devs->pdata[i], id ? id : "");
	}
	if (!g_strcmp0(sig->str, usb_sig)) {
		g_string_free(sig, TRUE);
		g_ptr_array_free(devs, TRUE);
		return;
	}
	g_free(usb_sig);
	usb_sig = g_string_free(sig, FALSE);
	gtk_tree_store_clear(usb_store);
	GHashTable *iters = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	for (guint i = 0; i < devs->len; i++) {
		const char *n = devs->pdata[i];
		g_autofree char *dir = g_build_filename("/sys/bus/usb/devices", n, NULL);
		g_autofree char *vid = read_strf("%s/idVendor", dir), *pid = read_strf("%s/idProduct", dir);
		g_autofree char *product = read_strf("%s/product", dir), *maker = read_strf("%s/manufacturer", dir);
		g_autofree char *speed_s = read_strf("%s/speed", dir), *speed = usb_speed(speed_s);
		g_autofree char *name = NULL, *who = NULL, *id = NULL, *driver = NULL;
		GtkTreeIter *parent = NULL;
		if (g_str_has_prefix(n, "usb")) {
			/* A bus: its controller, on PCI */
			g_autofree char *link = g_build_filename(dir, "..", NULL);
			char *real = realpath(link, NULL);
			g_autofree char *ctl = NULL, *cv = NULL;
			if (real) {
				ctl = pci_name(real, FALSE, &cv);
				g_autofree char *pv = read_strf("%s/vendor", real), *pd = read_strf("%s/device", real);
				if (pv && pd)
					id = g_strdup_printf("%04lx:%04lx", strtoul(pv, NULL, 16), strtoul(pd, NULL, 16));
				driver = link_name("%s/driver", real);
				free(real);
			}
			gboolean hs = speed_s && g_ascii_strtod(speed_s, NULL) >= 480;
			name = g_strdup_printf("USB %sBus %d%s%s%s", hs ? "High-Speed " : "", atoi(n + 3), ctl ? " — " : "", ctl ? ctl : "", "");
			who = g_strdup(cv);
		} else {
			unsigned v = vid ? (unsigned)strtoul(vid, NULL, 16) : 0, p = pid ? (unsigned)strtoul(pid, NULL, 16) : 0;
			g_autofree char *vn = NULL, *dn = NULL;
			if (!product || !maker)
				ids_lookup(&usb_ids, v, (int)p, &vn, &dn);
			name = g_strdup(product ? product : dn ? dn : "USB device");
			who = maker ? g_strdup(maker) : vendor_short(v, vn);
			id = g_strdup_printf("%s:%s", vid ? vid : "?", pid ? pid : "?");
			/* Drivers of its interfaces */
			GString *ds = g_string_new(NULL);
			for (guint j = 0; all && j < all->len; j++) {
				const char *ifn = all->pdata[j];
				if (!g_str_has_prefix(ifn, n) || ifn[strlen(n)] != ':')
					continue;
				g_autofree char *d = link_name("/sys/bus/usb/devices/%s/driver", ifn);
				if (d && !strstr(ds->str, d))
					g_string_append_printf(ds, "%s%s", ds->len ? ", " : "", d);
			}
			driver = g_string_free(ds, FALSE);
			/* Its hub: "2-1.3" is on "2-1"; "2-1" on "usb2" */
			g_autofree char *up = g_strdup(n);
			char *dot = strrchr(up, '.');
			if (dot)
				*dot = 0;
			else {
				g_free(up);
				up = g_strdup_printf("usb%d", atoi(n));
			}
			parent = g_hash_table_lookup(iters, up);
		}
		GtkTreeIter it;
		gtk_tree_store_append(usb_store, &it, parent);
		gtk_tree_store_set(usb_store, &it, U_NAME, name, U_MAKER, who ? who : "", U_ID, id ? id : "", U_SPEED, speed ? speed : "",
				   U_DRIVER, driver ? driver : "", -1);
		g_hash_table_insert(iters, g_strdup(n), g_memdup2(&it, sizeof it));
	}
	g_hash_table_destroy(iters);
	g_ptr_array_free(devs, TRUE);
	gtk_tree_view_expand_all(GTK_TREE_VIEW(usb_view));
}

/* Fixed widths, the first column taking the rest: long names are cut short rather
 * than widening the window. */
static GtkWidget *tree_view(GtkTreeModel *model, const char *const *cols, const int *widths, int n)
{
	GtkWidget *v = gtk_tree_view_new_with_model(model);
	for (int i = 0; i < n; i++) {
		GtkCellRenderer *r = gtk_cell_renderer_text_new();
		g_object_set(r, "ypad", 3, "xpad", 4, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
		GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(cols[i], r, "text", i, NULL);
		gtk_tree_view_column_set_resizable(c, TRUE);
		gtk_tree_view_column_set_sizing(c, GTK_TREE_VIEW_COLUMN_FIXED);
		gtk_tree_view_column_set_fixed_width(c, widths[i]);
		gtk_tree_view_column_set_expand(c, i == 0);
		gtk_tree_view_append_column(GTK_TREE_VIEW(v), c);
	}
	gtk_tree_view_set_enable_search(GTK_TREE_VIEW(v), FALSE);
	g_object_unref(model);
	return v;
}

static void usb_refresh(void)
{
	usb_fill();
}

static gboolean has_usb(void)
{
	return exists("/sys/bus/usb/devices/usb1");
}

static void usb_build(GtkWidget *page)
{
	page_title(page, "USB", "Each USB bus and what is plugged into it");
	usb_store = gtk_tree_store_new(U_N, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
	const char *cols[] = {"Device", "Manufacturer", "ID", "Speed", "Driver"};
	const int widths[] = {170, 92, 80, 74, 74};
	usb_view = tree_view(GTK_TREE_MODEL(g_object_ref(usb_store)), cols, widths, U_N);
	g_object_unref(usb_store);
	GtkWidget *c = card(page, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(c), "flush");
	gtk_box_pack_start(GTK_BOX(c), usb_view, FALSE, FALSE, 0);
	usb_fill();
}

/* ---- PCI ---- */

static gboolean has_pci(void)
{
	g_autoptr(GPtrArray) d = list_dir("/sys/bus/pci/devices");
	return d && d->len;
}

static void pci_build(GtkWidget *page)
{
	page_title(page, "PCI", "The cards on the AGP and PCI buses, and the Mac's own chips");
	GtkTreeStore *st = gtk_tree_store_new(5, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING);
	g_autoptr(GPtrArray) devs = list_dir("/sys/bus/pci/devices");
	GHashTable *buses = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	/* The host bridges first: each heads its bus */
	for (int pass = 0; pass < 2; pass++)
		for (guint i = 0; devs && i < devs->len; i++) {
			const char *slot = devs->pdata[i];
			g_autofree char *sys = g_build_filename("/sys/bus/pci/devices", slot, NULL);
			unsigned cls = (unsigned)read_num(0, "%s/class", sys);
			gboolean bridge = cls >> 8 == 0x0600;
			if (bridge != (pass == 0))
				continue;
			g_autofree char *dom = g_strndup(slot, strcspn(slot, ":"));
			GtkTreeIter *parent = bridge ? NULL : g_hash_table_lookup(buses, dom);
			g_autofree char *name = pci_name(sys, FALSE, NULL), *cn = pci_class_name(cls);
			g_autofree char *id = g_strdup_printf("%04llx:%04llx", read_num(0, "%s/vendor", sys), read_num(0, "%s/device", sys));
			g_autofree char *drv = link_name("%s/driver", sys);
			GtkTreeIter it;
			gtk_tree_store_append(st, &it, parent);
			/* "0001:00:12.0" -> "00:12.0": the bus it heads shows the domain */
			gtk_tree_store_set(st, &it, 0, name, 1, cn, 2, id, 3, drv ? drv : "", 4, slot + strlen(dom) + 1, -1);
			if (bridge && !g_hash_table_contains(buses, dom))
				g_hash_table_insert(buses, g_strdup(dom), g_memdup2(&it, sizeof it));
		}
	g_hash_table_destroy(buses);
	const char *cols[] = {"Device", "Class", "ID", "Driver", "Slot"};
	const int widths[] = {150, 146, 78, 84, 62};
	GtkWidget *v = tree_view(GTK_TREE_MODEL(st), cols, widths, 5);
	gtk_tree_view_expand_all(GTK_TREE_VIEW(v));
	GtkWidget *c = card(page, NULL);
	gtk_style_context_add_class(gtk_widget_get_style_context(c), "flush");
	gtk_box_pack_start(GTK_BOX(c), v, FALSE, FALSE, 0);
}

/* ---- Audio ---- */

static gboolean has_audio(void)
{
	g_autofree char *c = slurp("/proc/asound/cards", NULL);
	return c && strchr(c, '[');
}

static const char *sound_chip(const char *id)
{
	static const char *const chips[][2] = {
		{"Snapper", "Texas Instruments TAS3004"}, {"Tumbler", "Texas Instruments TAS3001"}, {"Burgundy", "Apple Burgundy"},
		{"Screamer", "Apple Screamer"}, {"AWACS", "Apple AWACS"}, {"DACA", "Philips UDA1341 (DACA)"}, {"Toonie", "Apple Toonie"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(chips); i++)
		if (!g_ascii_strcasecmp(id, chips[i][0]))
			return chips[i][1];
	return NULL;
}

static void audio_build(GtkWidget *page)
{
	page_title(page, "Audio", "Sound cards found by ALSA");
	g_autofree char *cards = slurp("/proc/asound/cards", NULL), *pcm = slurp("/proc/asound/pcm", NULL);
	g_auto(GStrv) lines = g_strsplit(cards ? cards : "", "\n", -1);
	for (int i = 0; lines[i]; i++) {
		int num;
		char id[64], rest[256];
		if (sscanf(lines[i], " %d [%63[^]]]: %255[^\n]", &num, id, rest) != 3)
			continue;
		g_strstrip(id);
		char *sep = strstr(rest, " - ");
		g_autofree char *driver = sep ? g_strndup(rest, (gsize)(sep - rest)) : g_strdup(rest);
		const char *shortname = sep ? sep + 3 : rest;
		g_autofree char *longname = lines[i + 1] ? g_strstrip(g_strdup(lines[i + 1])) : NULL;
		GtkWidget *g = grid_new(card(page, shortname));
		row_opt(g, "Chip", sound_chip(id));
		row(g, "Driver", driver);
		row_opt(g, "Description", longname);
		g_autofree char *cid = g_strdup_printf("%d (%s)", num, id);
		row(g, "Card", cid);
		int play = 0, cap = 0;
		g_auto(GStrv) pl = g_strsplit(pcm ? pcm : "", "\n", -1);
		g_autofree char *pre = g_strdup_printf("%02d-", num);
		for (int j = 0; pl[j]; j++)
			if (g_str_has_prefix(pl[j], pre)) {
				play += strstr(pl[j], "playback") != NULL;
				cap += strstr(pl[j], "capture") != NULL;
			}
		g_autofree char *p = g_strdup_printf("%d output%s, %d input%s", play, play == 1 ? "" : "s", cap, cap == 1 ? "" : "s");
		row(g, "Devices", p);
	}
}

/* ---- The window ---- */

typedef struct {
	const char *id, *title, *group;
	gboolean (*present)(void);
	void (*build)(GtkWidget *page);
	void (*refresh)(void);
	GtkWidget *page;
} Section;

static gboolean always(void) { return TRUE; }
static gboolean has_cpu(void) { return exists("/proc/cpuinfo"); }

static Section sections[] = {
	{"overview", "Overview", NULL, always, ov_build, ov_refresh, NULL},
	{"processor", "Processor", "Hardware", has_cpu, cpu_build, cpu_refresh, NULL},
	{"memory", "Memory", "Hardware", always, mem_build, mem_refresh, NULL},
	{"storage", "Storage", "Hardware", has_disks, storage_build, storage_refresh, NULL},
	{"graphics", "Graphics & Displays", "Hardware", has_gpu, gfx_build, gfx_refresh, NULL},
	{"power", "Power", "Hardware", has_power, power_build, power_refresh, NULL},
	{"temperatures", "Temperatures & Fans", "Hardware", has_sensors, temp_build, temp_refresh, NULL},
	{"audio", "Audio", "Hardware", has_audio, audio_build, NULL, NULL},
	{"usb", "USB", "Hardware", has_usb, usb_build, usb_refresh, NULL},
	{"pci", "PCI", "Hardware", has_pci, pci_build, NULL, NULL},
	{"network", "Network", "Network", has_net, net_build, net_refresh, NULL},
};

static GtkWidget *window, *stack;
static Section *current;

static void show_section(Section *s)
{
	if (!s->page) {
		GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
		gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(sw), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
		GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
		gtk_style_context_add_class(gtk_widget_get_style_context(box), "page");
		gtk_container_add(GTK_CONTAINER(sw), box);
		keys = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
		s->build(box);
		g_clear_object(&keys);
		gtk_widget_show_all(sw);
		gtk_stack_add_named(GTK_STACK(stack), sw, s->id);
		s->page = sw;
	} else if (s->refresh)
		s->refresh();
	gtk_stack_set_visible_child(GTK_STACK(stack), s->page);
	current = s;
}

static void on_row(GtkListBox *box, GtkListBoxRow *row, gpointer u)
{
	(void)box;
	(void)u;
	if (row)
		show_section(g_object_get_data(G_OBJECT(row), "section"));
}

static void header(GtkListBoxRow *row, GtkListBoxRow *before, gpointer u)
{
	(void)u;
	Section *s = g_object_get_data(G_OBJECT(row), "section"), *b = before ? g_object_get_data(G_OBJECT(before), "section") : NULL;
	if (s->group && (!b || g_strcmp0(b->group, s->group))) {
		if (!gtk_list_box_row_get_header(row)) {
			GtkWidget *h = label_new(s->group, "group", 0);
			gtk_list_box_row_set_header(row, h);
		}
	} else
		gtk_list_box_row_set_header(row, NULL);
}

static gboolean tick(gpointer u)
{
	(void)u;
	if (current && current->refresh && gtk_widget_get_mapped(window))
		current->refresh();
	return G_SOURCE_CONTINUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u)
{
	(void)u;
	if ((e->state & GDK_CONTROL_MASK) && (e->keyval == GDK_KEY_w || e->keyval == GDK_KEY_q)) {
		gtk_widget_destroy(w);
		return TRUE;
	}
	return FALSE;
}

/* The pages' background, painted first whatever the theme leaves unpainted. */
static gboolean paint_bg(GtkWidget *w, cairo_t *cr, gpointer u)
{
	(void)u;
	set_rgb(cr, C_BG, 1);
	cairo_rectangle(cr, 0, 0, gtk_widget_get_allocated_width(w), gtk_widget_get_allocated_height(w));
	cairo_fill(cr);
	return FALSE;
}

/* What's drawn by hand takes the theme's colours too (see C_TEXT): read them, and draw again. */
static guint32 rgb_of(const GdkRGBA *c)
{
	return (guint32)(CLAMP(c->red, 0, 1) * 255 + .5) << 16 | (guint32)(CLAMP(c->green, 0, 1) * 255 + .5) << 8 |
	       (guint32)(CLAMP(c->blue, 0, 1) * 255 + .5);
}

static void theme_colours(GtkWidget *w, gpointer u)
{
	(void)u;
	GtkStyleContext *sc = gtk_widget_get_style_context(w);
	struct { const char *name; guint32 *to; } want[] = {
		{"g4_text", &C_TEXT}, {"g4_text_secondary", &C_GREY}, {"g4_trough", &C_TRACK},
		{"g4_separator", &C_LINE}, {"g4_window", &C_BG},
	};
	for (guint i = 0; i < G_N_ELEMENTS(want); i++) {
		GdkRGBA c;
		if (gtk_style_context_lookup_color(sc, want[i].name, &c))
			*want[i].to = rgb_of(&c);
	}
	gtk_widget_queue_draw(w);
}

/* In the theme's colours (g4_*), so it follows Light and Dark, and a switch between them. */
static const char *CSS =
	"window.g4-si { background: @g4_window; }"
	".g4-si label { font-family: Inter; font-size: 13px; color: @g4_text; }"
	".g4-si .side, .g4-si .side list, .g4-si .side viewport { background: @g4_sidebar; border: none; }"
	".g4-si .side { border-right: 1px solid @g4_separator; }"
	".g4-si .side list { padding: 8px 0; }"
	".g4-si .side row { padding: 5px 12px; margin: 1px 8px; border-radius: 6px; background: none; outline: none; box-shadow: none; }"
	".g4-si .side row:hover { background: @g4_hover; }"
	".g4-si .side row:selected { background: @g4_accent; }"
	".g4-si .side row:selected label { color: #ffffff; }"
	".g4-si .side .group { font-size: 11px; font-weight: 600; color: @g4_text_secondary; padding: 12px 20px 3px; }"
	".g4-si stack, .g4-si .page { background-color: @g4_window; }"
	".g4-si .page { padding: 22px; }"
	".g4-si .title { font-size: 21px; font-weight: 600; }"
	".g4-si .name { font-size: 22px; font-weight: 600; }"
	".g4-si .sub, .g4-si .key { color: @g4_text_secondary; }"
	".g4-si .colhead { color: @g4_text_secondary; font-size: 12px; font-weight: 600; }"
	".g4-si .heading { font-weight: 600; margin-top: 6px; }"
	".g4-si .card { background: @g4_content; border: 1px solid @g4_separator; border-radius: 10px; padding: 14px 16px; }"
	".g4-si .card.flush { padding: 4px 0; }"
	".g4-si treeview.view { background: @g4_content; color: @g4_text; font-family: Inter; font-size: 13px; }"
	".g4-si treeview.view:selected { background: @g4_accent; color: #ffffff; }"
	".g4-si treeview.view header button { background: @g4_content; border: none; border-bottom: 1px solid @g4_separator;"
	"  box-shadow: none; padding: 2px 8px; }"
	".g4-si treeview.view header button label { color: @g4_text_secondary; font-size: 12px; font-weight: 600; }"
	".g4-si scrolledwindow, .g4-si viewport { background: @g4_window; border: none; }";

int main(int argc, char **argv)
{
	const char *want = NULL;
	int width = 760, height = 520;
	for (int i = 1; i < argc; i++)
		if (!strcmp(argv[i], "--section") && i + 1 < argc)
			want = argv[++i];
		else if (g_str_has_prefix(argv[i], "--section="))
			want = argv[i] + 10;
		else if (!strcmp(argv[i], "--private"))
			private_mode = TRUE;
		else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
			int w, h;
			if (sscanf(argv[++i], "%dx%d", &w, &h) == 2 && w >= 400 && h >= 300) {
				width = w;
				height = h;
			}
		}
	if (!g_strcmp0(g_getenv("G4_SYSINFO_PRIVATE"), "1"))
		private_mode = TRUE;
	gdk_set_allowed_backends("x11");
	if (!gtk_init_check(&argc, &argv)) {
		g_printerr("g4-sysinfo: no display to show System Information on\n");
		return 1;
	}
	g_set_prgname("g4-sysinfo");
	g_set_application_name("System Information");
	gdk_set_program_class("System Information");
	GtkCssProvider *css = gtk_css_provider_new();
	gtk_css_provider_load_from_data(css, CSS, -1, NULL);
	gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	find_machine();

	window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_title(GTK_WINDOW(window), "System Information");
	gtk_window_set_default_size(GTK_WINDOW(window), width, height);
	gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);
	gtk_window_set_icon_name(GTK_WINDOW(window), g_str_has_prefix(machine.id, "PowerBook") ? "computer-laptop" : "computer");
	gtk_style_context_add_class(gtk_widget_get_style_context(window), "g4-si");
	g_signal_connect(window, "style-updated", G_CALLBACK(theme_colours), NULL);
	g_signal_connect(window, "realize", G_CALLBACK(theme_colours), NULL);
	g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
	g_signal_connect(window, "key-press-event", G_CALLBACK(on_key), NULL);

	GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_container_add(GTK_CONTAINER(window), h);
	GtkWidget *side = gtk_scrolled_window_new(NULL, NULL);
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(side), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
	gtk_widget_set_size_request(side, 186, -1);
	gtk_style_context_add_class(gtk_widget_get_style_context(side), "side");
	gtk_box_pack_start(GTK_BOX(h), side, FALSE, FALSE, 0);
	GtkWidget *list = gtk_list_box_new();
	gtk_list_box_set_header_func(GTK_LIST_BOX(list), header, NULL, NULL);
	gtk_container_add(GTK_CONTAINER(side), list);
	stack = gtk_stack_new();
	g_signal_connect(stack, "draw", G_CALLBACK(paint_bg), NULL);
	gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
	gtk_box_pack_start(GTK_BOX(h), stack, TRUE, TRUE, 0);

	GtkWidget *first = NULL, *chosen = NULL;
	for (guint i = 0; i < G_N_ELEMENTS(sections); i++) {
		Section *s = &sections[i];
		if (!s->present())
			continue;
		GtkWidget *r = gtk_list_box_row_new(), *l = label_new(s->title, NULL, 0);
		gtk_container_add(GTK_CONTAINER(r), l);
		g_object_set_data(G_OBJECT(r), "section", s);
		gtk_list_box_insert(GTK_LIST_BOX(list), r, -1);
		if (!first)
			first = r;
		if (want && (!g_ascii_strcasecmp(want, s->id) || !g_ascii_strncasecmp(want, s->title, strlen(want))))
			chosen = chosen ? chosen : r;
	}
	g_signal_connect(list, "row-selected", G_CALLBACK(on_row), NULL);
	/* The first page built before the window shows, so it opens complete. */
	gtk_list_box_select_row(GTK_LIST_BOX(list), GTK_LIST_BOX_ROW(chosen ? chosen : first));
	gtk_widget_show_all(window);
	g_timeout_add_seconds(2, tick, NULL);
	gtk_main();
	return 0;
}
