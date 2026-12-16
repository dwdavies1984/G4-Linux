# Activity Monitor (apps/activity, g4-activity): parked 2026-12-17

## Done and verified
- Sources in apps/activity: activity.h, main.c, procs.c, system.c, window.c, panels.c, inspect.c,
  quit.c, pidsig.h, g4-activity-signal.c (the root helper), org.g4linux.activity.policy,
  g4-activity.desktop, Makefile (installs bin, helper to /usr/libexec/g4linux/, policy, .desktop).
- Builds in the forge VM (x86-64) at -O1 -g and -O2 with -Wall -Wextra: **0 warnings**.
- Runs in Xvfb under g4-wm. Verified by screenshot: Catalina layout (Stop / Inspect / gear buttons,
  CPU|Memory|Energy|Disk|Network segmented control with dark selected segment, Search entry,
  zebra table with icons and app names from .desktop files, boxed panel with graph under it).
  CPU and Memory views look right; title "Activity Monitor (My Processes)"; sort arrow points down
  for biggest-first; a busy `yes` showed 99.6 % CPU, so CPU % updates through the kept-open
  /proc/PID/stat handles (pread).
- Screenshots so far: out/utils/activity-raw.png (Memory view), out/utils/activity-cpu-test.png (CPU view).
- Cost (VM, x86-64, ~120 processes + ~160 kernel threads, other agents loading the VM, so noisy):
  `g4-activity --bench 30` = ~1.8 ms processor per sample for the CPU view (stat only),
  ~2.9 ms with everything (statm + io + power) = 0.09–0.15 % of one CPU at the 2 s default.
  `G4_ACTIVITY_BENCH_NEEDS=7` measures the worst case.
- Fixes found on the way: Adwaita styles a `.bottom` class (it left a 40 px grey band over the
  table): the panel area's class is now `under-table`. GtkStack replaced by a plain box.

## In progress (code written, not yet exercised)
- SIGUSR1 table dump (G4_ACTIVITY_DEBUG=1) for checking sorting/search as text: builds, untested.
- Inspect window, Quit/Force Quit/“hasn't quit” dialogs, Send Signal dialog, pkexec path,
  Energy/Disk/Network panels: built, not yet opened or screenshotted.

## Exact next steps
1. `bin/forge run overlay/.shchk/utils/vm/run.sh activity build`, then start with
   `G4_ACTIVITY_DEBUG=1` and a fresh config (`rm /tmp/g4u-activity/config/g4linux/activity.conf`;
   put `interval=1` in [Activity] and run ~60 s of load so the graphs fill).
2. Energy screenshot with test data: G4_ACTIVITY_POWER_FILE (source=battery, mode=automatic,
   adapter=highest, battery=automatic, cpu_mhz=1000, cpu_min_mhz=667, cpu_max_mhz=1333,
   cpu_governor=userspace, gpu_core_mhz=100.0, gpu_memory_mhz=200.0) and G4_ACTIVITY_PMU_DIR
   with `info` (AC Power : 0) and `battery_0` (flags : 00000011, charge : 1938, max_charge : 2258,
   current : -1340, voltage : 12474, time rem. : 8040).
3. Screenshots to out/utils/: activity-cpu.png, -memory.png, -energy.png, -disk.png (dd with
   oflag=direct for activity), -network.png, -inspect.png (double-click a row), -quit.png.
   Delete activity-raw.png and activity-cpu-test.png after.
4. Tests: click each header + SIGUSR1 dump to check sort order; type in Search; gear menu →
   All / Other Users' Processes (title changes); Quit a `cp /bin/sleep /tmp/sleepy; setsid /tmp/sleepy 1000`;
   force quit a `/tmp/stubborn` script that traps TERM (expect the “hasn't quit” dialog after 4 s);
   another user's process: `sudo -n setsid /tmp/sleepy 1000` with G4_ACTIVITY_PKEXEC=a stub that logs
   its argv and runs `sudo -n "$@"`, G4_ACTIVITY_HELPER=/tmp/g4u-activity/build/g4-activity-signal.
5. Helper validation from the command line (expect exit 2/3/4 with a message): bad signal, PID 1,
   non-numeric PID, wrong start time, a kernel thread (e.g. PID 2's child), and a correct call on
   own process (exit 0). Also under qemu-user in the build root.
6. GUI's own CPU over 60 s, All Processes, 2 s: utime+stime from /proc/PID/stat before/after.
7. Build root (PPC): write overlay/.shchk/utils/activity/{sync.sh,build.sh} after
   overlay/.shchk/pictures/, CFLAGS="-O2 -pipe -mcpu=7450 -maltivec -mabi=altivec", check 0 warnings;
   run `g4-activity --bench 20` there (qemu-user: an upper bound).
8. Ebuild: overlay/g4linux/activity/{activity-1.ebuild, metadata.xml} after terminal-1.ebuild
   (DEPEND x11-libs/gtk+:3[X]; RDEPEND + sys-auth/polkit, media-fonts/inter); pack the tarball like
   overlay/.shchk/pictures/packtest.sh (writes Manifest), `ebuild activity-1.ebuild clean install` only.

## Integration still needed (not applied)
- forge/overlay.sh: `pack g4linux/activity "g4-activity-@PV@.tar.gz" "$ROOT/apps" activity`
- shell/menu.conf, [System]: replace `Activity (htop)=g4-terminal --title=Activity --geometry=100x30 -x htop`
  with `Activity Monitor=g4-activity`
- shell/store.conf: replace the [Activity] (htop) entry with
  `[Activity Monitor]` / `package=g4linux/activity` / `category=System` /
  `blurb=G4 Linux's own: every process, and how hard the processor, memory, disks and network are working.` /
  `icon=g4-activity` / `open=g4-activity`
- overlay/g4linux/desktop/desktop-4.ebuild RDEPEND: add `g4linux/activity` (htop stays in system-3).
- branding/desktop/applications/Utilities/Activity.desktop: Name=Activity Monitor,
  Comment=See what this Mac is doing, Exec=g4-activity, Icon=g4-activity (rename the file to
  "Activity Monitor.desktop").
- apps/polkit/g4-polkit-agent.c: PROGRAMS add `{"g4-activity-signal", "Activity Monitor"}`;
  CALLERS add `{"g4-activity", "Activity Monitor"}`.
- shell/stats.h, the menu bar's Activity popover (on_stats): put an "Open Activity Monitor" button
  beside "System Information…":
  ```c
  static void on_stats_open(GtkButton *b, gpointer u)
  {
  	(void)b; (void)u;
  	gtk_widget_hide(stats_pop);
  	run("g4-activity");
  }
  ...
  		GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  		GtkWidget *open = gtk_button_new_with_label("Open Activity Monitor");
  		g_signal_connect(open, "clicked", G_CALLBACK(on_stats_open), NULL);
  		GtkWidget *more = gtk_button_new_with_label("System Information…");
  		g_signal_connect(more, "clicked", G_CALLBACK(on_stats_more), NULL);
  		gtk_box_pack_end(GTK_BOX(buttons), more, FALSE, FALSE, 0);
  		gtk_box_pack_end(GTK_BOX(buttons), open, FALSE, FALSE, 0);
  		gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 6);
  ```
  (replacing the three lines that make and pack `more` alone).
- Packages for the build root: none new (gtk+ 3.24.52 and polkit 126 are there).
