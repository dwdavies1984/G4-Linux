/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Activity Monitor: G4 Linux's view of what the Mac is doing, after the Mac's own.
 *
 * Every process, with how much of the processor, memory, energy and disk it uses, in a
 * table that can be sorted and searched; below it, the whole Mac's processor load,
 * memory, energy (battery, Energy Saver, clocks), disk and network. A process can be
 * inspected (its memory, open files, environment) and quit; another person's processes
 * are quit through pkexec and a tiny helper that only signals a process it has checked
 * (g4-activity-signal).
 *
 *   procs.c    the processes, from /proc, sampled cheaply
 *   system.c   the Mac as a whole: processor, memory, power, disks, network
 *   window.c   the window: toolbar, table, settings
 *   cell.c     the table's cells, drawn cheaply
 *   panels.c   the panels and graphs under the table
 *   inspect.c  the Inspect window
 *   quit.c     quitting and signalling processes
 *   altivec.c  how hard AltiVec is working, from the processor's counters (through
 *              g4-activity-altivec, only while the window is on screen)
 *
 * A G4 has little processor to spare, so it looks every 5 seconds (as the Mac's
 * "Normally"; 1 or 2 if chosen),
 * reads only a few small files a process, and redraws only what is on show. */
#pragma once

#include <gtk/gtk.h>
#include <sys/types.h>

#define ACT_APP_ID "org.g4linux.ActivityMonitor"
#define ACT_VERSION "1.0"
#ifndef ACT_HELPER
#define ACT_HELPER "/usr/libexec/g4linux/g4-activity-signal"
#endif

#define CMD_MASK (GDK_CONTROL_MASK | GDK_MOD4_MASK | GDK_SUPER_MASK)

extern GtkApplication *act_app;

/* ---- Processes: procs.c ---- */

typedef struct Proc Proc;
struct Proc {
	int pid, ppid;
	unsigned long long start;   /* when it started, in clock ticks after boot: with the PID, which process it is */
	uid_t uid;
	uid_t owner;                /* its /proc files' owner (root for one that can't be dumped) */
	char *name;                 /* as shown: the program's own name where it has one ("Terminal") */
	char *comm;                 /* the kernel's name for it ("g4-terminal") */
	char *key;                  /* the name folded to lower case, to sort by */
	char *user;                 /* not owned: the users cache's */
	char *icon;                 /* an icon name or file, or NULL (daemons have none, as on the Mac) */
	char state;
	long nice, priority;
	int threads;
	unsigned long long ticks;   /* processor time used, user and system, in clock ticks */
	unsigned long minflt, majflt;
	double cpu;                 /* % of one processor over the last interval */
	guint64 rss, shared, vsize; /* bytes */
	gint64 rd, wr;              /* bytes read from and written to disk; -1: not permitted */
	double io_rate;             /* bytes a second, read and written */
	double energy, avg_energy;  /* the estimate, now and over about a minute */
	double altivec;             /* AltiVec's share of the processor in this process, % of one processor */
	gboolean io_denied, kthread;
	gboolean io_fresh;          /* io was read last sample too, so a rate can be had */
	int statfd;                 /* /proc/PID/stat, kept open: read again with pread() */
	guint seen;                 /* the sample it was last seen in */
	gpointer row;               /* the table's: its row, if it has one */
};

typedef struct {
	int processes, threads, kthreads;   /* processes are not kernel threads */
	double energy;                      /* the energy impact of every process */
	double interval;                    /* seconds since the sample before */
} ProcTotals;

extern ProcTotals proc_totals;
extern long proc_hz;

/* What a sample reads beyond each process's stat: only what the view on show needs. */
enum {
	NEED_MEMORY = 1,            /* each process's shared memory (/proc/PID/statm) */
	NEED_IO = 2,                /* each process's disk reads and writes (/proc/PID/io) */
	NEED_POWER = 4,             /* the battery and Energy Saver */
	NEED_ALL = 7
};
extern int act_needs;

void procs_init(void);
void procs_sample(void);
void procs_read_extras(void);
GHashTable *procs_table(void);                  /* pid -> Proc */
Proc *procs_find(int pid, unsigned long long start);
/* Called before a process that has gone is forgotten. */
extern void (*procs_gone)(Proc *p);
/* Its user's name. */
const char *user_name(uid_t uid);
/* An icon and name for the program PROG (a file's name), from the programs' .desktop files. */
gboolean app_for(const char *prog, const char **name, const char **icon);
/* Is the process PID that started at START still running (and not a zombie)? */
gboolean proc_alive(int pid, unsigned long long start);

/* ---- The Mac as a whole: system.c ---- */

#define HIST 120

typedef struct {
	char name[16];
	guint64 rx, tx;             /* bytes so far */
	double rx_s, tx_s;          /* bytes a second */
	gboolean seen;
} NetIf;

typedef struct {
	/* Processor: % of all the time there was */
	double user, system, idle;
	double load[3];
	int all_threads;            /* every thread the kernel runs (/proc/loadavg) */
	int cpus;
	/* Memory, in bytes */
	guint64 mem_total, mem_used, mem_avail, cached, buffers, app, kernel, swap_total, swap_used;
	guint64 zram_stored, zram_used; /* what compressed memory holds, and what it takes */
	gboolean have_zram, psi;
	double pressure;            /* 0-100 */
	/* Disks */
	guint64 rd_ops, wr_ops, rd_bytes, wr_bytes;
	double rd_ops_s, wr_ops_s, rd_s, wr_s;
	/* Network */
	guint64 rx_pkts, tx_pkts, rx_bytes, tx_bytes;
	double rx_pkts_s, tx_pkts_s, rx_s, tx_s;
	NetIf ifs[8];
	int n_ifs;
	/* Power (g4-power's /run/g4linux/power and the PMU's battery) */
	gboolean have_power, adapter, have_battery, charging;
	double battery_pc, watts;   /* -1: not known */
	long minutes_left;          /* -1: not known */
	char mode[16], adapter_mode[16], battery_mode[16], governor[24];
	double cpu_mhz, cpu_min_mhz, cpu_max_mhz, gpu_core, gpu_mem;
	/* AltiVec (altivec.c): known only while the window is on screen */
	gboolean have_altivec;
	double altivec;             /* the share of all the processor's work that was AltiVec, 0-100 */
	double altivec_share;       /* % of the instructions that were AltiVec */
	double altivec_rate;        /* AltiVec instructions a second */
	gboolean altivec_own;       /* the person's own processes only (the helper hasn't its capability) */
	char altivec_why[96];       /* why there are no numbers, if there aren't */
} Sys;

extern Sys sys;

/* History for the graphs, oldest first: k = 0 .. hist_count - 1. */
typedef enum { H_USER, H_SYSTEM, H_PRESSURE, H_ENERGY, H_RD, H_WR, H_RX, H_TX, H_ALTIVEC, N_H } HistKind;
extern int hist_count;
double hist_at(HistKind h, int k);

void sys_init(void);
void sys_sample(double interval);

/* ---- AltiVec: altivec.c ---- */

/* The helper started (the window is on screen) or stopped (it isn't). */
void altivec_start(void);
void altivec_stop(void);
/* Its counts since the last sample (after the processor's load is known). */
void altivec_sample(void);

/* ---- The window: window.c ---- */

void act_present(void);
void act_startup(void);
gboolean act_has_window(void);
/* The interval between samples, in seconds. */
int act_interval(void);
/* Bytes as "12.3 MB". */
char *format_bytes(double b);
/* Seconds of processor time as "1:02.34". */
char *format_time(double s);
void act_add_class(GtkWidget *w, const char *c);
GdkPixbuf *act_icon(const char *name, int size);

/* ---- The table's cells: cell.c ---- */

#define ACT_TYPE_CELL (act_cell_get_type())
G_DECLARE_FINAL_TYPE(ActCell, act_cell, ACT, CELL, GtkCellRenderer)
/* XALIGN 0 or 1; WITH_ICON: room for a 16-pixel icon first (the name column). */
GtkCellRenderer *act_cell_new(GtkWidget *tree, double xalign, gboolean with_icon, gboolean ellipsize);
/* What the next row's cell shows (from the column's data function). */
void act_cell_set(GtkCellRenderer *r, const char *text, GdkPixbuf *icon, gboolean odd);

/* ---- Panels: panels.c ---- */

enum { TAB_CPU, TAB_MEMORY, TAB_ENERGY, TAB_DISK, TAB_NETWORK, N_TABS };
GtkWidget *panels_new(void);
void panels_show(int tab);
void panels_update(void);

/* ---- Inspect: inspect.c ---- */

void inspect_open(GtkWindow *parent, int pid, unsigned long long start);
void inspect_update(void);

/* ---- Quitting: quit.c ---- */

void quit_ask(GtkWindow *parent, int pid, unsigned long long start);
void quit_force(GtkWindow *parent, int pid, unsigned long long start);
void signal_ask(GtkWindow *parent, int pid, unsigned long long start);
