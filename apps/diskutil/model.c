/* SPDX-License-Identifier: GPL-2.0-or-later */
/* model.c: the disks and their volumes, from udisks over D-Bus, in the order the sidebar
 * shows them: the Mac's own disks, then external ones (USB sticks and disks, cards,
 * FireWire), disc drives, and disk images. Each says what it is, how big, its partition
 * map and file system, where it's mounted, and whether Disk Utility may change it.
 *
 * Never the disk G4 Linux is running from: a disk with anything mounted where the system
 * keeps itself (/, /boot, /usr, /var, /home, the live disc or stick under /mnt/live), or
 * swap, or encrypted or LVM storage on it, is the system's. All of it is locked, and its
 * bootstrap partition (where Open Firmware starts GRUB) is named as such. The helper
 * checks all of this again for itself before it writes anything. */
#include "diskutil.h"
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static UDisksClient *client;
static GPtrArray *disks;          /* Item* */
static ModelChanged on_changed;
static gpointer on_changed_data;
static guint refresh_id;
#ifdef TEST_HOOKS
static char *test_disc_media;
#endif

static void item_free(gpointer p)
{
	Item *it = p;
	if (!it)
		return;
	char **strs[] = {&it->path, &it->drive_path, &it->device, &it->name, &it->fstype, &it->fsversion, &it->label, &it->uuid,
			 &it->usage, &it->mount, &it->table, &it->ptype, &it->pname, &it->connection, &it->vendor, &it->model,
			 &it->serial, &it->revision, &it->backing, &it->locked, &it->disc};
	for (guint i = 0; i < G_N_ELEMENTS(strs); i++)
		g_free(*strs[i]);
	if (it->kids)
		g_ptr_array_free(it->kids, TRUE);
	g_free(it);
}

/* ---- Small helpers ---- */

static char *dup_nonempty(const char *s)
{
	if (!s)
		return NULL;
	g_autofree char *t = g_strstrip(g_strdup(s));
	return *t ? g_steal_pointer(&t) : NULL;
}

char *fmt_size(guint64 b)
{
	static const char *const units[] = {"bytes", "KB", "MB", "GB", "TB", "PB"};
	if (b < 1000)
		return g_strdup_printf("%" G_GUINT64_FORMAT " bytes", b);
	double v = (double)b;
	int u = 0;
	while (v >= 1000 && u < 5) {
		v /= 1000;
		u++;
	}
	/* Two decimals, as the Mac shows them, without trailing zeros: 16.01 GB, 10.9 GB, 8 GB. */
	char *s = g_strdup_printf("%.2f", v);
	char *dot = strchr(s, '.');
	if (dot) {
		char *e = s + strlen(s) - 1;
		while (e > dot && *e == '0')
			*e-- = 0;
		if (e == dot)
			*e = 0;
	}
	char *r = g_strdup_printf("%s %s", s, units[u]);
	g_free(s);
	return r;
}

const char *fs_name(const char *fs, const char *ver)
{
	if (!fs || !*fs)
		return "No file system";
	if (!strcmp(fs, "vfat")) {
		if (ver && !strcmp(ver, "FAT32"))
			return "MS-DOS (FAT32)";
		if (ver && !strcmp(ver, "FAT16"))
			return "MS-DOS (FAT16)";
		if (ver && !strcmp(ver, "FAT12"))
			return "MS-DOS (FAT12)";
		return "MS-DOS (FAT)";
	}
	static const char *const names[][2] = {
		{"exfat", "ExFAT"}, {"hfsplus", "Mac OS Extended"}, {"hfs", "Mac OS Standard"}, {"ext4", "Linux (ext4)"},
		{"ext3", "Linux (ext3)"}, {"ext2", "Linux (ext2)"}, {"iso9660", "ISO 9660"}, {"udf", "UDF"},
		{"ntfs", "Windows (NTFS)"}, {"swap", "Swap"}, {"btrfs", "Btrfs"}, {"xfs", "XFS"}, {"squashfs", "SquashFS"},
		{"crypto_LUKS", "Encrypted (LUKS)"}, {"apfs", "APFS"}, {"ufs", "UFS"},
	};
	for (guint i = 0; i < G_N_ELEMENTS(names); i++)
		if (!strcmp(fs, names[i][0]))
			return names[i][1];
	return fs;
}

const char *table_name(const char *t)
{
	if (!t)
		return "None";
	if (!strcmp(t, "dos"))
		return "Master Boot Record";
	if (!strcmp(t, "gpt"))
		return "GUID Partition Map";
	if (!strcmp(t, "mac") || !strcmp(t, "apm"))
		return "Apple Partition Map";
	return t;
}

const char *os_name(void)
{
	static char *name;
	if (!name) {
		g_autofree char *t = NULL;
		if (g_file_get_contents("/etc/os-release", &t, NULL, NULL)) {
			g_auto(GStrv) lines = g_strsplit(t, "\n", -1);
			for (int i = 0; lines[i]; i++)
				if (g_str_has_prefix(lines[i], "PRETTY_NAME=")) {
					char *v = lines[i] + 12;
					name = g_shell_unquote(v, NULL);
				}
		}
		if (!name)
			name = g_strdup("G4 Linux");
	}
	return name;
}

gboolean have_tool(const char *name)
{
	static const char *const dirs[] = {"/usr/sbin", "/usr/bin", "/sbin", "/bin"};
#ifdef TEST_HOOKS
	const char *tb = g_getenv("G4_DISKUTIL_TEST_BIN");
	if (tb) {
		g_autofree char *p = g_build_filename(tb, name, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE))
			return TRUE;
	}
#endif
	for (guint i = 0; i < G_N_ELEMENTS(dirs); i++) {
		g_autofree char *p = g_build_filename(dirs[i], name, NULL);
		if (g_file_test(p, G_FILE_TEST_IS_EXECUTABLE))
			return TRUE;
	}
	return FALSE;
}

void set_proxy_timeout(gpointer proxy)
{
	/* Waiting for a password, or formatting a big disk, can take a while. */
	if (proxy)
		g_dbus_proxy_set_default_timeout(G_DBUS_PROXY(proxy), G_MAXINT);
}

/* ---- What the system uses: mounts, swap, device-mapper ---- */

typedef struct {
	dev_t dev;
	char *dir;
} Mnt;

static void unescape_mount(char *s)
{
	char *o = s;
	for (char *i = s; *i; i++) {
		if (i[0] == '\\' && i[1] >= '0' && i[1] <= '3' && i[2] >= '0' && i[2] <= '7' && i[3] >= '0' && i[3] <= '7') {
			*o++ = (char)((i[1] - '0') * 64 + (i[2] - '0') * 8 + (i[3] - '0'));
			i += 3;
		} else
			*o++ = *i;
	}
	*o = 0;
}

static GArray *read_mounts(void)
{
	GArray *a = g_array_new(FALSE, TRUE, sizeof(Mnt));
	g_autofree char *t = NULL;
	if (!g_file_get_contents("/proc/self/mountinfo", &t, NULL, NULL))
		return a;
	g_auto(GStrv) lines = g_strsplit(t, "\n", -1);
	for (int i = 0; lines[i]; i++) {
		unsigned maj, min;
		char dir[4096];
		if (sscanf(lines[i], "%*u %*u %u:%u %*s %4095s", &maj, &min, dir) != 3)
			continue;
		unescape_mount(dir);
		Mnt m = {makedev(maj, min), g_strdup(dir)};
		g_array_append_val(a, m);
	}
	return a;
}

static void free_mounts(GArray *a)
{
	for (guint i = 0; i < a->len; i++)
		g_free(g_array_index(a, Mnt, i).dir);
	g_array_free(a, TRUE);
}

/* Where the system keeps itself (the live disc or stick is under /mnt/live). */
static gboolean system_place(const char *dir)
{
	static const char *const exact[] = {"/", "/usr", "/var", "/home", "/opt", "/root", "/srv", "/tmp"};
	for (guint i = 0; i < G_N_ELEMENTS(exact); i++)
		if (!strcmp(dir, exact[i]))
			return TRUE;
#ifdef TEST_HOOKS
	const char *ts = g_getenv("G4_DISKUTIL_TEST_SYSTEM");
	if (ts && g_str_has_prefix(dir, ts))
		return TRUE;
#endif
	return !strcmp(dir, "/boot") || g_str_has_prefix(dir, "/boot/") || !strcmp(dir, "/mnt/live") ||
	       g_str_has_prefix(dir, "/mnt/live/");
}

static gboolean media_place(const char *dir)
{
	return g_str_has_prefix(dir, "/run/media/") || g_str_has_prefix(dir, "/media/");
}

/* The whole disk a device (MAJ:MIN) is on. */
static dev_t whole_of(dev_t d)
{
	g_autofree char *link = g_strdup_printf("/sys/dev/block/%u:%u", major(d), minor(d));
	char *real = realpath(link, NULL);
	if (!real)
		return d;
	g_autofree char *pf = g_build_filename(real, "partition", NULL);
	dev_t r = d;
	if (g_file_test(pf, G_FILE_TEST_EXISTS)) {
		g_autofree char *parent = g_path_get_dirname(real);
		g_autofree char *devf = g_build_filename(parent, "dev", NULL), *txt = NULL;
		unsigned maj, min;
		if (g_file_get_contents(devf, &txt, NULL, NULL) && sscanf(txt, "%u:%u", &maj, &min) == 2)
			r = makedev(maj, min);
	}
	free(real);
	return r;
}

static gboolean held(const char *sysdir)
{
	g_autofree char *h = g_build_filename(sysdir, "holders", NULL);
	GDir *d = g_dir_open(h, 0, NULL);
	if (!d)
		return FALSE;
	gboolean any = g_dir_read_name(d) != NULL;
	g_dir_close(d);
	return any;
}

/* ---- Building the list ---- */

static char *bytestring(const char *s) { return s && *s ? g_strdup(s) : NULL; }

static const char *const hidden_types[] = {"Apple_partition_map", "Apple_Free", "Apple_Void", "Apple_Driver",
					   "Apple_Driver43", "Apple_Driver43_CD", "Apple_Driver_ATA", "Apple_Driver_ATAPI",
					   "Apple_Driver_IOKit", "Apple_FWDriver", "Apple_Patches"};

static void fill_volume(Item *v, UDisksObject *o, GArray *mounts)
{
	UDisksBlock *b = udisks_object_peek_block(o);
	v->path = g_strdup(g_dbus_object_get_object_path(G_DBUS_OBJECT(o)));
	v->device = g_strdup(udisks_block_get_device(b));
	v->size = udisks_block_get_size(b);
	v->read_only = udisks_block_get_read_only(b);
	v->fstype = dup_nonempty(udisks_block_get_id_type(b));
	v->fsversion = dup_nonempty(udisks_block_get_id_version(b));
	v->label = dup_nonempty(udisks_block_get_id_label(b));
	v->uuid = dup_nonempty(udisks_block_get_id_uuid(b));
	v->usage = dup_nonempty(udisks_block_get_id_usage(b));
	UDisksPartition *p = udisks_object_peek_partition(o);
	if (p) {
		v->offset = udisks_partition_get_offset(p);
		v->pnumber = (int)udisks_partition_get_number(p);
		v->ptype = dup_nonempty(udisks_partition_get_type_(p));
		v->pname = dup_nonempty(udisks_partition_get_name(p));
		if (udisks_partition_get_is_container(p))
			v->hidden = TRUE;
		for (guint i = 0; v->ptype && i < G_N_ELEMENTS(hidden_types); i++)
			if (!strcmp(v->ptype, hidden_types[i]))
				v->hidden = TRUE;
	}
	UDisksFilesystem *fs = udisks_object_peek_filesystem(o);
	if (fs) {
		const char *const *mp = udisks_filesystem_get_mount_points(fs);
		if (mp && mp[0])
			v->mount = g_strdup(mp[0]);
	}
	/* udisks may not know a mount yet: the kernel's list says too. */
	if (!v->mount && mounts) {
		dev_t d = (dev_t)udisks_block_get_device_number(b);
		for (guint i = 0; i < mounts->len; i++)
			if (g_array_index(mounts, Mnt, i).dev == d) {
				v->mount = g_strdup(g_array_index(mounts, Mnt, i).dir);
				break;
			}
	}
	if (v->mount) {
		struct statvfs sv;
		if (!statvfs(v->mount, &sv) && sv.f_blocks) {
			guint64 total = (guint64)sv.f_blocks * sv.f_frsize;
			v->avail = (guint64)sv.f_bavail * sv.f_frsize;
			v->used = total - (guint64)sv.f_bfree * sv.f_frsize;
			v->have_usage = TRUE;
		}
	}
	const char *base = strrchr(v->device, '/');
	if (v->label)
		v->name = g_strdup(v->label);
	else if (v->pname && v->fstype)
		v->name = g_strdup(v->pname);
	else if (v->fstype && strcmp(v->fstype, "swap"))
		v->name = g_strdup("Untitled");
	else
		v->name = g_strdup(base ? base + 1 : v->device);
}

static const char *sysfs_conn(const char *dev)
{
	const char *base = strrchr(dev, '/');
	g_autofree char *link = g_strdup_printf("/sys/block/%s/device", base ? base + 1 : dev);
	char *real = realpath(link, NULL);
	const char *c = NULL;
	if (real) {
		c = strstr(real, "/usb") ? "USB" : strstr(real, "/firewire") || strstr(real, "/fw") ? "FireWire"
		  : strstr(real, "/mmc") ? "SD card" : strstr(real, "/ata") ? "ATA" : strstr(real, "virtio") ? "VirtIO" : "SCSI";
		free(real);
	}
	return c;
}

static void fill_disk(Item *d, UDisksObject *o)
{
	UDisksBlock *b = udisks_object_peek_block(o);
	d->is_disk = TRUE;
	d->path = g_strdup(g_dbus_object_get_object_path(G_DBUS_OBJECT(o)));
	d->device = g_strdup(udisks_block_get_device(b));
	d->size = udisks_block_get_size(b);
	d->read_only = udisks_block_get_read_only(b);
	d->has_media = d->size > 0;
	UDisksPartitionTable *pt = udisks_object_peek_partition_table(o);
	if (pt)
		d->table = dup_nonempty(udisks_partition_table_get_type_(pt));
	const char *base = strrchr(d->device, '/');
	base = base ? base + 1 : d->device;
	UDisksLoop *lp = udisks_object_peek_loop(o);
	UDisksObject *dro = udisks_client_get_object(client, udisks_block_get_drive(b));
	UDisksDrive *dr = dro ? udisks_object_peek_drive(dro) : NULL;
	if (lp) {
		d->loop = TRUE;
		d->media = MEDIA_IMAGE;
		d->section = SEC_IMAGES;
		d->backing = bytestring(udisks_loop_get_backing_file(lp));
		g_autofree char *bn = d->backing ? g_path_get_basename(d->backing) : NULL;
		d->name = g_strdup(bn ? bn : base);
		d->connection = g_strdup("Disk image");
		d->ejectable = TRUE;
		d->removable = TRUE;
	} else if (dr) {
		d->drive_path = g_strdup(g_dbus_object_get_object_path(G_DBUS_OBJECT(dro)));
		d->vendor = dup_nonempty(udisks_drive_get_vendor(dr));
		d->model = dup_nonempty(udisks_drive_get_model(dr));
		d->serial = dup_nonempty(udisks_drive_get_serial(dr));
		d->revision = dup_nonempty(udisks_drive_get_revision(dr));
		d->removable = udisks_drive_get_removable(dr);
		d->ejectable = udisks_drive_get_ejectable(dr);
		d->can_poweroff = udisks_drive_get_can_power_off(dr);
		d->optical = udisks_drive_get_optical(dr) || g_str_has_prefix(base, "sr");
		d->has_media = udisks_drive_get_media_available(dr) && d->size > 0;
		d->rotational = udisks_drive_get_rotation_rate(dr) != 0;
		const char *bus = udisks_drive_get_connection_bus(dr);
		const char *media = udisks_drive_get_media(dr);
		gboolean media_removable = udisks_drive_get_media_removable(dr);
		const char *const *compat = udisks_drive_get_media_compatibility(dr);
		for (int i = 0; compat && compat[i]; i++)
			if (g_str_has_prefix(compat[i], "optical"))
				d->optical = TRUE;
		if (d->optical) {
			d->media = MEDIA_OPTICAL;
			d->section = SEC_DISC;
			/* A blank disc has no size yet, but it's there. */
			d->has_media = udisks_drive_get_media_available(dr);
			static const char *const discs[][2] = {
				{"optical_cd", "CD-ROM"}, {"optical_cd_r", "CD-R"}, {"optical_cd_rw", "CD-RW"}, {"optical_dvd", "DVD-ROM"},
				{"optical_dvd_r", "DVD-R"}, {"optical_dvd_rw", "DVD-RW"}, {"optical_dvd_ram", "DVD-RAM"},
				{"optical_dvd_plus_r", "DVD+R"}, {"optical_dvd_plus_rw", "DVD+RW"}, {"optical_dvd_plus_r_dl", "DVD+R DL"},
				{"optical_dvd_plus_rw_dl", "DVD+RW DL"}, {"optical_bd", "BD-ROM"}, {"optical_bd_r", "BD-R"}, {"optical_bd_re", "BD-RE"},
			};
			for (guint i = 0; d->has_media && media && i < G_N_ELEMENTS(discs); i++)
				if (!strcmp(media, discs[i][0]))
					d->disc = g_strdup_printf("%s%s", discs[i][1], udisks_drive_get_optical_blank(dr) ? ", blank" : "");
			if (d->has_media && !d->disc)
				d->disc = g_strdup(udisks_drive_get_optical_blank(dr) ? "Blank disc" : "Disc");
		} else if (!g_strcmp0(bus, "sdio") || g_str_has_prefix(base, "mmcblk") || g_str_has_prefix(media ? media : "", "flash_sd") ||
			   g_str_has_prefix(media ? media : "", "flash_cf") || g_str_has_prefix(media ? media : "", "flash_ms")) {
			d->media = MEDIA_CARD;
			d->section = SEC_EXTERNAL;
		} else if (!g_strcmp0(bus, "usb")) {
			d->media = media_removable ? MEDIA_STICK : MEDIA_EXTERNAL;
			d->section = SEC_EXTERNAL;
		} else if (!g_strcmp0(bus, "ieee1394") || d->removable) {
			d->media = MEDIA_EXTERNAL;
			d->section = SEC_EXTERNAL;
		} else {
			d->media = MEDIA_INTERNAL;
			d->section = SEC_INTERNAL;
		}
		const char *conn = !g_strcmp0(bus, "usb") ? "USB" : !g_strcmp0(bus, "ieee1394") ? "FireWire"
				 : !g_strcmp0(bus, "sdio") ? "SD card" : NULL;
		d->connection = g_strdup(conn ? conn : sysfs_conn(d->device));
		if (d->vendor && d->model && !g_str_has_prefix(d->model, d->vendor))
			d->name = g_strdup_printf("%s %s", d->vendor, d->model);
		else
			d->name = g_strdup(d->model ? d->model : d->vendor ? d->vendor : base);
		UDisksDriveAta *ata = udisks_object_peek_drive_ata(dro);
		if (ata) {
			if (!udisks_drive_ata_get_smart_supported(ata))
				d->smart = SMART_UNSUPPORTED;
			else if (!udisks_drive_ata_get_smart_updated(ata))
				d->smart = SMART_UNREAD;
			else {
				d->smart = udisks_drive_ata_get_smart_failing(ata) ? SMART_FAILING : SMART_OK;
				d->smart_temp_mk = (gint64)(udisks_drive_ata_get_smart_temperature(ata) * 1000);
				d->smart_hours = udisks_drive_ata_get_smart_power_on_seconds(ata) / 3600;
			}
		}
	} else {
		d->name = g_strdup(base);
		d->media = MEDIA_INTERNAL;
		d->section = SEC_INTERNAL;
		d->connection = g_strdup(sysfs_conn(d->device));
	}
	g_clear_object(&dro);
	d->kids = g_ptr_array_new_with_free_func(item_free);
}

#ifdef TEST_HOOKS
/* A test build: loop devices on files in G4_DISKUTIL_TEST_STICKS stand in for USB
 * sticks, named for their files ("SanDisk Cruzer.img" is "SanDisk Cruzer"). */
static gboolean test_stick(Item *d)
{
	const char *dir = g_getenv("G4_DISKUTIL_TEST_STICKS");
	if (!dir || !d->loop || !d->backing || !g_str_has_prefix(d->backing, dir))
		return FALSE;
	g_free(d->name);
	g_autofree char *bn = g_path_get_basename(d->backing);
	char *dot = strrchr(bn, '.');
	if (dot)
		*dot = 0;
	d->name = g_strdup(bn);
	d->media = strstr(bn, "Card") || strstr(bn, "SD") ? MEDIA_CARD : MEDIA_STICK;
	d->section = SEC_EXTERNAL;
	g_free(d->connection);
	d->connection = g_strdup(d->media == MEDIA_CARD ? "SD card" : "USB");
	d->test = TRUE;
	return TRUE;
}

void model_test_disc(const char *media)
{
	g_free(test_disc_media);
	test_disc_media = g_strdup(media);
	model_refresh();
}
#endif

static gint by_offset(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	return x->offset < y->offset ? -1 : x->offset > y->offset;
}

static gint by_section(gconstpointer a, gconstpointer b)
{
	const Item *x = *(Item *const *)a, *y = *(Item *const *)b;
	if (x->section != y->section)
		return (int)x->section - (int)y->section;
	return g_strcmp0(x->device, y->device);
}

/* Which disks are the system's, and why each locked thing is locked. */
static void classify(Item *d, GArray *mounts, GHashTable *swaps)
{
	dev_t me = 0;
	UDisksObject *o = udisks_client_peek_object(client, d->path);
	UDisksBlock *b = o ? udisks_object_peek_block(o) : NULL;
	if (!b)
		return;
	me = (dev_t)udisks_block_get_device_number(b);
	const char *sys_at = NULL, *other_at = NULL;
	for (guint i = 0; i < mounts->len; i++) {
		Mnt *m = &g_array_index(mounts, Mnt, i);
		if (whole_of(m->dev) != me)
			continue;
		if (system_place(m->dir))
			sys_at = sys_at ? sys_at : m->dir;
		else if (!media_place(m->dir))
			other_at = other_at ? other_at : m->dir;
	}
	gboolean swap = FALSE;
	GHashTableIter hi;
	gpointer key;
	g_hash_table_iter_init(&hi, swaps);
	while (g_hash_table_iter_next(&hi, &key, NULL))
		if (whole_of((dev_t)GPOINTER_TO_SIZE(key)) == me)
			swap = TRUE;
	const char *base = strrchr(d->device, '/');
	g_autofree char *sysdir = g_strdup_printf("/sys/block/%s", base ? base + 1 : d->device);
	gboolean dm = held(sysdir);
	for (guint i = 0; i < d->kids->len; i++) {
		Item *v = d->kids->pdata[i];
		const char *vb = strrchr(v->device, '/');
		g_autofree char *vs = g_strdup_printf("%s/%s", sysdir, vb ? vb + 1 : v->device);
		if (!v->whole_fs && held(vs))
			dm = TRUE;
	}
	if (sys_at || swap || dm) {
		d->system = TRUE;
		d->locked = g_strdup(dm ? "This disk holds encrypted or LVM storage the system is using, so Disk Utility won't "
					  "erase, partition or write to it."
				    : "G4 Linux is running from this disk, so Disk Utility won't erase, partition or write to it.");
		for (guint i = 0; i < d->kids->len; i++) {
			Item *v = d->kids->pdata[i];
			v->system = TRUE;
			v->root = v->mount && !strcmp(v->mount, "/");
			gboolean boot = (v->ptype && !strcmp(v->ptype, "Apple_Bootstrap")) ||
					(v->pname && !g_ascii_strcasecmp(v->pname, "bootstrap") && !g_strcmp0(d->table, "mac"));
			v->bootstrap = boot;
			if (boot)
				v->locked = g_strdup("This is G4 Linux's bootstrap partition: Open Firmware starts GRUB from it when "
						     "the Mac starts up, so Disk Utility won't change it.");
			else if (v->mount && system_place(v->mount))
				v->locked = g_strdup_printf("G4 Linux is running from this volume (it's mounted at %s), so Disk "
							    "Utility won't erase or change it.", v->mount);
			else
				v->locked = g_strdup("This volume is on the disk G4 Linux is running from, so Disk Utility won't "
						     "erase or change it.");
		}
		return;
	}
	if (other_at) {
		d->locked = g_strdup_printf("Something on this disk is mounted at %s, outside Disk Utility. Unmount it there "
					    "before erasing or partitioning the disk.", other_at);
		for (guint i = 0; i < d->kids->len; i++) {
			Item *v = d->kids->pdata[i];
			if (v->mount && !media_place(v->mount))
				v->locked = g_strdup_printf("This volume is mounted at %s, outside Disk Utility. Unmount it there "
							    "first.", v->mount);
		}
	}
}

static void rebuild(void)
{
	GPtrArray *list = g_ptr_array_new_with_free_func(item_free);
	GArray *mounts = read_mounts();
	GHashTable *swaps = g_hash_table_new(g_direct_hash, g_direct_equal);
	g_autofree char *sw = NULL;
	if (g_file_get_contents("/proc/swaps", &sw, NULL, NULL)) {
		g_auto(GStrv) lines = g_strsplit(sw, "\n", -1);
		for (int i = 1; lines[i]; i++) {
			char path[4096];
			struct stat st;
			if (sscanf(lines[i], "%4095s", path) == 1 && !stat(path, &st))
				g_hash_table_add(swaps, GSIZE_TO_POINTER((gsize)(S_ISBLK(st.st_mode) ? st.st_rdev : st.st_dev)));
		}
	}
	GDBusObjectManager *om = udisks_client_get_object_manager(client);
	GList *objs = g_dbus_object_manager_get_objects(om);
	/* The disks first: blocks that aren't partitions */
	GHashTable *by_path = g_hash_table_new(g_str_hash, g_str_equal);
	for (GList *l = objs; l; l = l->next) {
		UDisksObject *o = UDISKS_OBJECT(l->data);
		UDisksBlock *b = udisks_object_peek_block(o);
		if (!b || udisks_object_peek_partition(o))
			continue;
		const char *dev = udisks_block_get_device(b);
		UDisksLoop *lp = udisks_object_peek_loop(o);
		gboolean has_drive = g_strcmp0(udisks_block_get_drive(b), "/") != 0;
		if (!has_drive && !lp)
			continue;      /* device-mapper, RAID, zram: not disks of their own here */
		if (udisks_block_get_hint_ignore(b) && !lp)
			continue;
		if (lp) {
			/* Disk images: the ones the person opened (the system's own, such as the live
			 * disc's, aren't theirs to eject) */
			if (!udisks_block_get_size(b) || !*udisks_loop_get_backing_file(lp))
				continue;
			gboolean mine = udisks_loop_get_setup_by_uid(lp) == getuid();
#ifdef TEST_HOOKS
			const char *dir = g_getenv("G4_DISKUTIL_TEST_STICKS");
			if (dir && g_str_has_prefix(udisks_loop_get_backing_file(lp), dir))
				mine = TRUE;
#endif
			if (!mine)
				continue;
		}
		Item *d = g_new0(Item, 1);
		fill_disk(d, o);
#ifdef TEST_HOOKS
		test_stick(d);
#endif
		(void)dev;
		g_ptr_array_add(list, d);
		g_hash_table_insert(by_path, d->path, d);
	}
	/* Their volumes: partitions, or a file system across the whole disk */
	for (GList *l = objs; l; l = l->next) {
		UDisksObject *o = UDISKS_OBJECT(l->data);
		UDisksPartition *p = udisks_object_peek_partition(o);
		if (!p || !udisks_object_peek_block(o))
			continue;
		Item *d = g_hash_table_lookup(by_path, udisks_partition_get_table(p));
		if (!d)
			continue;
		Item *v = g_new0(Item, 1);
		fill_volume(v, o, mounts);
		v->parent = d;
		v->media = d->media;
		v->section = d->section;
		v->connection = g_strdup(d->connection);
		v->test = d->test;
		g_ptr_array_add(d->kids, v);
	}
	for (guint i = 0; i < list->len; i++) {
		Item *d = list->pdata[i];
		if (!d->kids->len && !d->table && d->has_media) {
			UDisksObject *o = udisks_client_peek_object(client, d->path);
			UDisksBlock *b = o ? udisks_object_peek_block(o) : NULL;
			const char *use = b ? udisks_block_get_id_usage(b) : NULL;
			if (b && use && (!strcmp(use, "filesystem") || !strcmp(use, "other") || !strcmp(use, "crypto"))) {
				Item *v = g_new0(Item, 1);
				fill_volume(v, o, mounts);
				v->parent = d;
				v->whole_fs = TRUE;
				v->media = d->media;
				v->section = d->section;
				v->connection = g_strdup(d->connection);
				v->test = d->test;
				g_ptr_array_add(d->kids, v);
			}
		}
		g_ptr_array_sort(d->kids, by_offset);
		classify(d, mounts, swaps);
	}
#ifdef TEST_HOOKS
	/* A stand-in disc drive: a file the test helper burns into. */
	const char *disc = g_getenv("G4_DISKUTIL_TEST_DISC");
	if (disc) {
		Item *d = g_new0(Item, 1);
		d->is_disk = TRUE;
		d->test = TRUE;
		d->path = g_strdup("");
		d->device = g_strdup(disc);
		d->name = g_strdup("CD-RW Combo Drive");
		d->media = MEDIA_OPTICAL;
		d->section = SEC_DISC;
		d->optical = TRUE;
		d->removable = d->ejectable = TRUE;
		d->connection = g_strdup("ATA");
		d->vendor = g_strdup("MATSHITA");
		d->model = g_strdup("CD-RW CW-8124");
		d->disc = g_strdup(test_disc_media);
		d->has_media = test_disc_media != NULL;
		d->kids = g_ptr_array_new_with_free_func(item_free);
		g_ptr_array_add(list, d);
	}
#endif
	g_ptr_array_sort(list, by_section);
	g_list_free_full(objs, g_object_unref);
	g_hash_table_destroy(by_path);
	g_hash_table_destroy(swaps);
	free_mounts(mounts);
	if (disks)
		g_ptr_array_free(disks, TRUE);
	disks = list;
}

static gboolean do_refresh(gpointer u)
{
	(void)u;
	refresh_id = 0;
	rebuild();
	if (on_changed)
		on_changed(on_changed_data);
	return G_SOURCE_REMOVE;
}

void model_refresh(void)
{
	if (!refresh_id)
		refresh_id = g_timeout_add(120, do_refresh, NULL);
}

static void on_client_changed(UDisksClient *c, gpointer u)
{
	(void)c;
	(void)u;
	model_refresh();
}

void model_init(ModelChanged changed, gpointer data)
{
	on_changed = changed;
	on_changed_data = data;
	g_autoptr(GError) e = NULL;
	client = udisks_client_new_sync(NULL, &e);
	if (!client) {
		g_printerr("g4-diskutil: can't reach udisks: %s\n", e ? e->message : "?");
		disks = g_ptr_array_new_with_free_func(item_free);
		return;
	}
	g_signal_connect(client, "changed", G_CALLBACK(on_client_changed), NULL);
	rebuild();
}

GPtrArray *model_disks(void) { return disks; }
UDisksClient *model_client(void) { return client; }

Item *model_find(const char *device)
{
	if (!device || !disks)
		return NULL;
	for (guint i = 0; i < disks->len; i++) {
		Item *d = disks->pdata[i];
		if (!g_strcmp0(d->device, device))
			return d;
		for (guint j = 0; j < d->kids->len; j++) {
			Item *v = d->kids->pdata[j];
			if (!g_strcmp0(v->device, device) && !v->whole_fs)
				return v;
		}
	}
	/* A whole-disk volume shares its disk's device: its own name is "DEVICE#fs". */
	if (g_str_has_suffix(device, "#fs")) {
		g_autofree char *dev = g_strndup(device, strlen(device) - 3);
		Item *d = model_find(dev);
		if (d && d->is_disk && d->kids->len && ((Item *)d->kids->pdata[0])->whole_fs)
			return d->kids->pdata[0];
	}
	return NULL;
}

/* ---- Items to udisks ---- */

UDisksObject *item_object(const Item *it)
{
	return it && client && it->path && *it->path ? udisks_client_peek_object(client, it->path) : NULL;
}

UDisksBlock *item_block(const Item *it)
{
	UDisksObject *o = item_object(it);
	return o ? udisks_object_peek_block(o) : NULL;
}

UDisksFilesystem *item_fs(const Item *it)
{
	UDisksObject *o = item_object(it);
	return o ? udisks_object_peek_filesystem(o) : NULL;
}

UDisksPartition *item_partition(const Item *it)
{
	UDisksObject *o = item_object(it);
	return o ? udisks_object_peek_partition(o) : NULL;
}

UDisksPartitionTable *item_table(const Item *it)
{
	UDisksObject *o = item_object(it);
	return o ? udisks_object_peek_partition_table(o) : NULL;
}

UDisksLoop *item_loop(const Item *it)
{
	UDisksObject *o = item_object(it);
	return o ? udisks_object_peek_loop(o) : NULL;
}

UDisksDrive *item_drive(const Item *it)
{
	if (!it || !it->drive_path || !client)
		return NULL;
	UDisksObject *o = udisks_client_peek_object(client, it->drive_path);
	return o ? udisks_object_peek_drive(o) : NULL;
}

const Item *item_disk(const Item *it)
{
	return it && !it->is_disk && it->parent ? it->parent : it;
}

gboolean item_mountable(const Item *it)
{
	return it && !it->is_disk && it->fstype && it->usage && !strcmp(it->usage, "filesystem") && item_fs(it) != NULL;
}

char *item_key(const Item *it)
{
	return it->whole_fs ? g_strdup_printf("%s#fs", it->device) : g_strdup(it->device);
}

char *item_title(const Item *it)
{
	return g_strdup_printf("“%s”", it && it->name ? it->name : "Untitled");
}
