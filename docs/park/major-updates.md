# A year's release in place: Software Update for majors

*18 December 2026. Not committed: for Dylan to read and decide on (the decisions are at the end).*

Dylan's decision (18 December): **27 Tasman is the last clean install.** From Tasman on, every
release, majors included (28 Central in 2028, and after), arrives through Software Update. So
Tasman ships an updater that can carry a Mac from one year's release to the next in place:
package sets that change, programs removed or replaced, settings moved, new defaults that
don't override a person's choices, and a safe way back if anything fails halfway, on Macs with
512 MB–1.25 GB of memory, 30–60 GB disks and Wi-Fi.

This is the design, what's built, how it was tested, and what Dylan must decide.

## In one paragraph

A year's release is **downloaded and checked as the Mac runs, then installed at a restart**,
before the desktop starts and with nothing else running, as the Mac's own big updates are.
Before anything changes, the previous system is **put aside as hard links** (a full copy of
`/usr` that costs almost no space, because Portage puts each new file in place of the old one
rather than writing into it) plus real copies of `/etc` and the package database. The new
system then **starts on trial**: once its login window has stayed up for a minute and it passes
its checks, it is kept. If it doesn't start properly, the next start uses the previous kernel,
and the one after puts the previous system back, swapping each tree in a single atomic step,
so a power cut at any moment leaves a whole system. The person's files are never touched.
`update.json` gains a second format that says **which versions may take each release in place**,
so 2026.12.x Macs are never offered Tasman (they're shown it as a new install, with the
download page), and Tasman Macs are offered 28.

## 1. Channels and eligibility

### update.json, format 2

Software Update reads one file, `releases/latest/download/update.json` on GitHub. As
2026.12.x has it, `g4-update` reads only its top-level `version`, `revision`, `binhost`,
`repos` and `notes`, and offers the release whenever `version` sorts above its own (`sort -V`).
That code is already on every 2026.12.x Mac and can't be changed by a release, so format 2
keeps the top for them and adds what newer clients read:

```json
{
 "version": "2026.12.5", "revision": 0, "binhost": "…/packages-2026.12.5", "repos": "…", "notes": "…",
 "format": 2,
 "releases": [
  {"version": "2028", "revision": 0, "name": "G4 Linux 28 Central", "shown": "28", "from": "2027",
   "binhost": "…/packages-2028", "repos": "…/v2028/repos-2028.tar.xz", "notes": "…",
   "size": {"download": 612000000, "installed": 2600000000}},
  {"version": "2027.3", "…": "…", "from": "2027"},
  {"version": "2026.12.5", "…": "…", "from": "0"}
 ],
 "install": {"version": "2028", "name": "G4 Linux 28 Central", "url": "https://g4linux.com/#download"}
}
```

- **The top is always the 2026.12 line's newest release** (`legacy 2026` in the policy). A
  2026.12.x Mac running today's Software Update sees 2026.12.5 and nothing newer, so it is
  **never offered Tasman or anything after it in place**. A 2026.12.5 hotfix still reaches
  them (the top moves to 2026.12.5 update 1). This was checked against 2026.12.5's actual
  `g4-update` (below).
- **`releases`** lists each year's line once, its newest release, with **`from`**: the oldest
  version that may update to it in place. Tasman's is `2027` (a fresh install only); 28's will
  be `2027`. Old clients ignore the key; they never read it.
- **`install`** names the newest release and the page to get it from, for a Mac that can't
  reach it in place.

Tasman's `g4-update` picks with `installer/g4-update-pick`:

- the newest release that is newer than this Mac (or the same version with a higher revision:
  a package update) and whose `from` this Mac has reached;
- **crossing years needs an explicit `from` in a format-2 entry**: a format-1 file, or an entry
  without `from`, never takes a Mac from 27 to 28 (a safety net against a mis-written file);
- **stepping stones**: if 29 takes only 28's Macs, a 27 Mac is offered 28 first, and isn't
  told to reinstall; only a release no chain of in-place updates reaches is shown as a new
  install;
- the kind: `major` (another year), `feature` (27.1 to 27.2), `fix` (27.1 to 27.1.1) or
  `packages` (update N); majors install at a restart (`offline`, which a release can also ask
  for within a year).

### Where it's written: forge/update-policy.conf and forge/update-meta.py

```
legacy 2026
from 2026 0
from 2027 2027        # Tasman: fresh install only
#from 2028 2027       # Central, once its in-place test from 27 passes
install https://g4linux.com/#download
```

`forge/release.sh` now writes `update.json` with `forge/update-meta.py`: this release's entry,
the other lines' newest entries carried over from the `update.json` published now (fetched from
`latest/download`, or `G4_PUBLISHED_UPDATE_JSON=file` for a dry run), `from` from the policy,
and the sizes (the system's packages, not the App Store's add-ons, and the installed system from the image's package database, for
the space check). It **refuses** a line the policy doesn't name, and asserts the top is the
legacy line. `release.sh`'s PRETTY_NAME check also accepts "G4 Linux 27 Tasman" now (it
insisted on "G4 Linux 2027", which Tasman's os-release no longer says).

`scripts/publish-release.sh --update` also uploads `update.json` to whichever release is
"latest": after Tasman, a 2026.12.5 hotfix's file (which lists every line) must replace
Tasman's, as Macs read only the latest release's. **Only Dylan publishes**; nothing here
touches GitHub or the site.

### 2026.12.x Macs: "available as a new install"

Today's 2026.12.x Software Update can't show anything new: it only ever says "up to date"
(correctly, now). Tasman's `g4-update` shows the notice (`--check`: "G4 Linux 27 Tasman is
available as a new install: https://g4linux.com/#download"; System Settings: a pane with
"Get It…"). For 2026.12.x Macs to see that notice, they need a 2026.12.5 package update
carrying the new `g4-update` and `g4-update-pick` (and the shell window's small change).
That is a decision for Dylan (below); without it, they hear about Tasman from the site,
the release notes and the community threads.

## 2. A year's release, step by step

```
 as the Mac runs (Software Update: Upgrade Now)          at the restart (g4-update-boot, before the desktop)
 ─────────────────────────────────────────────           ───────────────────────────────────────────────
 none ─prepare─► preparing ─► ready ──restart──► (check still ready) ─► snapshot ─► applying ─► trial
                     │          │ cancel                  │ no: failed (download again; nothing changed)
                     ▼          ▼                         
                 (failed: nothing changed)            trial ─start 1,2: new kernel; 3: previous kernel─► confirmed
                                                        │ start 4, or "as before the update" in GRUB, or an
                                                        │ install that fails twice
                                                        ▼
                                                 restore ─► restored ─(next start)─► rolled-back
 confirmed ─(Put Back the Previous System…, within 14 days)─► restore
 confirmed ─(14 days)─► the previous system's copy is deleted
```

The state lives in `/var/lib/g4linux/major/state` (key=value, written whole, synced, renamed
into place; never half-written, even on a full disk).

### 2.1 Prepare (as the Mac runs; `g4-major prepare`)

Nothing of the running system changes in this step: the new release's package settings are
unpacked into `/var/cache/g4linux/major/` with a Portage configuration of their own
(`PORTAGE_CONFIGROOT`), and the Mac keeps using 27's until the restart. In order:

1. A first look at the space, from what the release says (its packages, and room for the new
   system beside the old), before downloading anything.
2. The release's package settings, **checked against G4 Linux's key**.
3. **What will change**: Portage works it out with the new settings on **a copy of this
   Mac's package database** (`/var/cache/g4linux/major/root`, `ROOT=`), with the release's
   renames (`profiles/updates` "move" lines) applied to the copy (`emaint --fix moveinst`) and
   the list of what the Mac wants as the release names it (renamed, its retired programs left
   out, its adopted sets added). So the plan is exactly the one the installation will follow,
   blockers and all, while the Mac's own records stay as they are until the restart. (A first
   version worked the plan out on the live database with `--package-moves=n`: Portage then
   saw the old set still installed and still wanting the program the new set blocks, and
   refused. The copy is what made the renamed set and the blocker resolve together.) If it
   can't be installed on this Mac as it is, or Portage would leave any update out (it does
   that with only a warning), it says so here, before anything is downloaded, and changes
   nothing. (The staged settings also turn off Gentoo's trust helper, getuto: G4 Linux's
   own keyring checks the packages, and getuto fails on a ROOT without its own /etc/portage.)
4. **Everything downloaded**, the plan's packages exactly, into the Mac's own package
   cache (`/var/cache/binpkgs`), each checked against the release's index (size, SHA-1,
   MD5); a download cut short is taken up where it stopped (`curl -C -`). (Not Portage's
   own fetch: it keeps a binhost's packages in that binhost's cache, which the installation
   at the restart, `--usepkgonly` with no network, doesn't read. Found in the tests.)
5. **Every package's signature checked** against G4 Linux's key, now (Portage checks again as
   it installs).
6. **The exact space**: each package's installed size while the one it replaces is still kept
   for the previous system, the copies of `/etc` and the package database, and 500 MB to spare.
7. 64 MB kept aside (`/var/lib/g4linux/major/spare`), given up if the disk fills, so the way
   back always has room to work and write down where it is.
8. Ready: "G4 Linux 28 Central is ready to install. It takes about N minutes, at the next
   restart; the Mac restarts twice."

On battery under 40%, it asks for the power adapter. The daily automatic update
(`g4-update --yes --auto`) never prepares a year's release by itself: it is for the person to
choose.

### 2.2 The restart: install (`g4-major boot`, in the boot runlevel)

`g4-update-boot`, an OpenRC service in the boot runlevel (after the filesystems, swap and
zram; before elogind, D-Bus, graphics and the display manager), runs `g4-major boot` at every
start. Usually it has nothing to do. With an update ready, as the boot screen (g4-splash, now
filled by the update's progress through `/run/g4linux/update-progress`) shows "Installing…":

1. **Still ready?** Portage checks, with only the downloaded packages, that the installation
   can go ahead (a program installed since the download can change what's needed). If not,
   nothing is touched: "needs downloading again".
2. **The previous system aside** (`/.g4linux-previous`): hard links to every file of `/usr`,
   `/Applications` and `/opt`; real copies of `/etc`, `/var/db/pkg`, `/var/lib/portage`,
   `/var/cache/edb` and the migration records; `/boot`'s kernels linked and GRUB's menu
   copied. Made as `.partial` and renamed whole, so a cut copy is simply made again.
3. **Its package settings in place** (`/var/db/repos`, the previous ones kept as `.old`), the
   binhost and the profile.
4. **What the Mac wants, renamed**: Portage's global updates (the release's
   `profiles/updates`, e.g. `move g4linux/desktop g4linux/minerale`) applied to the package
   database and the wanted list; the release's `metadata/g4linux-major.conf` rules
   (`retire=`: off the wanted list, for programs it replaces that a person had installed
   themselves; `adopt=`: new sets); the running kernel kept in its own slot, as every update does.
5. **The packages**, from the downloaded ones only (`--usepkgonly`: no network needed), with
   `--rebuilt-binaries`, so the Mac ends with exactly the release's builds (a year's release
   rebuilds everything against its new toolchain; a same-version package with a newer build
   is installed too). **Blockers** in the new sets (`!app-arch/xarchiver`) take replaced
   programs away as they go. If emerge fails, it is tried once more; then the previous
   system comes back.
6. **Tidying**: depclean (programs the new sets dropped), `@preserved-rebuild`, and `/etc`:
   G4 Linux's branding wins over a package's plain default (as today); **a file the person
   changed stays theirs**, the new one beside it (`._cfg…`), noted in the log.
7. **Settings**: `g4-setup --update`, then `g4-migrate --system` (below).
8. **Caches**: the linker's, the desktop files', MIME, GSettings schemas, GdkPixbuf loaders,
   GIO modules, every icon theme's, fontconfig's, and the Applications folder
   (`g4-applications-sync`).
9. **The new system, on trial**: GRUB's menu written for it; restart.

Each step is recorded as it finishes; a start-up after a power cut picks up at the step it
was on (Portage itself resumes a half-done emerge: the package it was installing is
installed again).

### 2.3 The new system's first starts: trial, confirm, or back

Nothing can be written at the moment a start fails, so **each start arms the next before it
can fail**:

- **Start 1 and 2**: the new kernel. `g4-major boot` counts the start, rewrites GRUB's menu,
  and starts a check beside the start-up (`g4-major watch`): once the login window (or a
  desktop) has stayed up for a minute, and the checks pass (the release is the new one, no
  half-installed package, everything wanted is installed, the X server, shell, login window
  and Python have all their libraries), the new system is **kept**. If nothing works within
  15 minutes and nobody is logged in, it restarts to try the next way.
- **Start 3**: GRUB's default is the **previous kernel** with the new system. Kept this way, it
  stays on that kernel (GRUB keeps it the default until an update brings a newer kernel), and
  Software Update says so.
- **Start 4**: the **previous system comes back** by itself.

While on trial, GRUB's menu shows for 10 seconds with "G4 Linux 28 Central with the previous
kernel" and **"G4 Linux 27, as before the update"** (`g4linux.restore=1`), for the one case
Linux can't catch: a new kernel that panics before anything runs. GRUB on Open Firmware could
count starts itself (`save_env`), but writing to the disk through Apple's Open Firmware is
untested on real Macs, and a write that silently fails would leave GRUB choosing the same entry
forever, so it isn't used (a decision for Dylan, below).

### 2.4 Putting the previous system back

Automatically (an install that fails twice, the fourth start, a full disk), from GRUB's menu,
or by the person: **System Settings > Software Update > Advanced… > Put Back the Previous
System…**, for 14 days after the update. At the next start, before anything else runs, each
tree is **swapped with its copy in one step** (`renameat2(RENAME_EXCHANGE)`): `/usr`, `/etc`,
`/Applications`, the package database… Every moment leaves a whole tree in each place, and
each tree carries a marker once it's back, so a start after a power cut finishes the rest. Trees
the update created are moved aside; the package settings, the kernels and GRUB's menu go back;
the replaced system is deleted at the next start (at once on a full disk). Software Update then
says: "The last update didn't finish on this Mac, so it was put back as it was. Nothing of yours
was changed."

### 2.5 The person's files, always

Nothing under `/home` (or `/root`) is ever written by any of this, before, during or after,
and a restore never touches it. What is swapped is the system only: `/usr`, `/etc`,
`/Applications`, `/opt`, the package database and Portage's state. Settings in a home are
changed only by that person's own migration scripts, at their own login, and only by copying
forward (below).

## 3. Settings: migrations and new defaults

`g4-migrate` runs each migration script once:

- **`/usr/libexec/g4linux/migrate.d/2028-10-name.sh`**: as root, after the installation (and
  at each start until it succeeds), recorded in `/var/lib/g4linux/migrated/`;
- **`/usr/libexec/g4linux/migrate.d/user/2028-10-name.sh`**: as each person, at their login
  (`g4-session`), recorded in `~/.config/g4linux/migrated/`.

Rules for a script: named for the release that brings it (they run in version order); **safe
to run again** (a power cut can stop it); **copy forward, don't delete**: the old setting stays
where the previous release reads it, so a Mac put back finds it; a script that fails is tried
again next time and doesn't stop the others. Scripts ship in the installer package (source:
`installer/migrate.d/`), so each release carries every year's scripts.

`/usr/libexec/g4linux/migrate-lib.sh` gives scripts:

- `move_setting FROM GROUP KEY TO GROUP KEY`: copy a setting to its new place, unless it's
  there already;
- **`new_default FILE GROUP KEY OLD NEW`**: a new default that **doesn't override a choice**:
  the setting becomes NEW only where it is OLD (the default before, so not something the person
  chose); where it was never written, the program's own default (now NEW) applies already;
  anything else is the person's choice, and stays;
- `kf_get`, `kf_set`, and `for_each_home` (for the rare system script that must reach homes).

A new year's release also clears two caches in each home at the next login (what Software
Update last found, and the launcher index), never files.

## 4. What people see

**System Settings > Software Update** (apps/settings/pane-update.c) now reads `g4-update
--status` (a key file) and shows:

| | Title | Button |
|---|---|---|
| a year's release | "G4 Linux 28 Central is available"; it downloads now (size), installs as the Mac restarts (about an hour on a G4); files stay, the previous system is kept | **Upgrade Now** |
| downloading | "Downloading G4 Linux 28 Central…", a bar: downloading n of N, checking every signature, checking the space | |
| ready | "G4 Linux 28 Central is ready to install": about N minutes, restarts twice | **Restart and Install**, Cancel Update… |
| at the restart | the boot screen's G4 fills with the installation; Esc shows its words | |
| afterwards | "Your Mac is up to date — G4 Linux 28 Central"; "G4 Linux 27 Tasman can be put back until 1 January (Advanced…)"; on the previous kernel, says so | |
| put back | "The last update didn't finish on this Mac, so it was put back as it was. Nothing of yours was changed." | |
| can't come in place | "G4 Linux 28 Central is available as a new install": install it from its disc after copying your files somewhere safe | **Get It…** (the download page) |

The menu bar's Software Update window (g4-shell.c) knows a prepared release ("… is ready to
install", Restart…); the App Store's Updates reads the same finding as before.

## 5. What a year's release must do (the checklist)

1. `forge/update-policy.conf`: `from 2028 2027`.
2. Renamed packages and sets: a `profiles/updates/<quarter>` file in the overlay
   (`move g4linux/desktop g4linux/minerale`), **and every package that names the old one
   rebuilt in the release naming the new one** (apps, media and web depend on the desktop
   set). Portage renames what's installed, not the release's ready-built packages: the
   first fake 28 here kept 27's apps/media/web packages, and Portage left them out of the
   plan with only a warning, so g4-major now refuses any plan that leaves an update out.
3. Replaced programs: a blocker in the new set (`!app-arch/xarchiver`), and in
   `overlay/metadata/g4linux-major.conf`, `retire=` the ones people may have installed themselves.
4. Settings that move: scripts in `installer/migrate.d/` (system) and `installer/migrate.d/user/`.
5. A new release key? Ship it in branding **in an update signed with the old key, before it's
   used** (`g4-setup` now trusts every key in G4 Linux's keyring, not only the first).
6. Before publishing: `scripts/tests/major-update-e2e.sh` against the real previous release
   and the real new one (make-world.sh takes `G4_MAJOR_RELEASE=out/release/2027` and builds
   its fake from that; for the real thing, point the mirror at the release itself), then
   testers' Macs through Help sessions.
7. 2026.12.x hotfixes after Tasman: release them with main's `release.sh` (it writes the
   format-2 file with every line), never the stable branch's.

## 6. Tests

(See "Test results" below for what ran and passed.)

- `scripts/tests/update-pick-test.py` (anywhere): 33 cases: who is offered what (including a
  re-implementation of 2026.12.5's own check), and the files `forge/update-meta.py` writes
  from the one published now (Tasman's, a 2026.12.5 hotfix after it, 27.1, and 28 refused
  until the policy names it).
- `scripts/tests/major-update/make-world.sh` (forge VM): a throwaway **test** signing key
  (never the release key: nothing made here could be taken by a real Mac), the fake 28 from
  today's tree and the 2026.12.5 release, a local mirror on 127.0.0.1 only, and a Tasman
  stand-in (the 2026.12.5 image as 27, with this tree's Software Update, two people with files
  and settings).
- `scripts/tests/major-update-e2e.sh` (forge VM, chroot under QEMU): eligibility, the whole
  update and a put-back compared file for file, the power cut (copy, install, restore), the
  network cut (and the download taken up again), the full disk (refused; and filled during the
  install), and the start-up ladder with GRUB's menus. `G4_MAJOR_PORT=8098` and so on run
  scenarios side by side (each needs ~4 GB of the forge's disk; it checks for 12 GB first).
- `scripts/tests/major-update/boot-test.sh [--cut]` (forge VM, an emulated G4 booting a copy of
  an installed disk): the restarts for real: GRUB, the boot service, the start-up check
  against the real login window, a power cut by killing the emulator, the restore at a real
  start, and the reboot into 27.
- `scripts/tests/major-update/pane-shots.sh`: System Settings' pane in each stage, photographed.
- `scripts/tests/major-update/stop.sh`: stops all of these, and only these.

## Test results

Run on 18 December in the forge VM, against the real 2026.12.5 release and image (as "27"),
with the fake 28 from make-world.sh (765 packages in its index, 21 of them new or rebuilt:
the renamed set, the apps, media and web sets rebuilt to name it, branding with VERSION_ID
2028, the installer with the migrations, and 15 rebuilt core packages: bash, coreutils,
Python, Portage, GLib, GTK, cairo, Pango, HarfBuzz, the X server, Mesa, util-linux, curl,
G4 Linux's shell and Files).

- **Who is offered what, and the files release.sh writes** (`update-pick-test.py`): 33 of 33.
- **Eligibility, end to end** (`major-update-e2e.sh eligibility`): 6 of 6. 2026.12.5's own
  Software Update (the script as it shipped) says "up to date" against a file listing 27 and
  28; today's shows a 2026.12.5 Mac "G4 Linux 28 Central is available as a new install" with
  the download page; a 27 Mac is offered 28 as a major, to install at a restart; the daily
  automatic update leaves it alone.
- **System Settings' pane** (`major-update/pane-shots.sh`, the real pane built for the forge's
  GTK with a stand-in g4-update): every stage drawn, out/screens/major-update/ (major,
  downloading, ready, kept, back, newinstall).

- **The power cut** (`power`, 7 of 7): a half-made copy of the previous system made again,
  whole; the installation killed dead after 3 of its 6 packages (stage applying), then taken
  up at the next "start" and finished, with no half-installed package; a restore cut after
  its first tree was swapped back (/usr 27's, /etc 28's) finished at the next start; and
  then every file of every package, the package database and /etc exactly as before.
- **The start-up ladder and GRUB's menus** (`ladder`, 6 of 6): first start on the new kernel
  with "with the previous kernel" and "as before the update" in a 10-second menu; after the
  second start without success, the previous kernel is the default; kept on the previous
  kernel, GRUB stays on it; kept on its own, the menu is as usual; three starts without a
  working login window are counted, and the fourth puts the previous system back by itself.
- **The full disk** (`diskfull`, 5 of 5): too little room refused before anything changed
  ("needs about 4.6 GB free on the disk, and there is 1.1 GB"); with room to prepare, the
  disk filled completely (0 bytes left) as the installation began: the installation failed,
  was tried once more, and 27 came back by itself, exactly as before, the log saying why.
- **The whole update and a put-back** (`happy`, 29 of 30; the one left is the "not
  settled" item below): prepared in 12 minutes emulated, changing nothing of the system;
  installed at the "restart" with the mirror gone (no network), in 30 minutes emulated;
  VERSION_ID 2028; g4linux/desktop renamed to g4linux/minerale in the package database and
  the wanted list; Xarchiver (blocked by the new set, retired from the list the person had put
  it on) and picom (dropped from the set) gone; the system migration moved AUTO_UPDATE and
  recorded it, the old line kept; the person's files untouched; the previous system kept
  aside; the start-up check kept the new system once its (stand-in) login window had stayed
  up; at each person's login, kiwi's Dock size moved to its new place and the old default
  magnification (75) became the new one (80), while tui's chosen 100 stayed, each migration
  once, the old file untouched, and the stale Software Update finding cleared; then put back on
  request at the next start: 27's sets and programs back, the package database, the wanted
  list and /etc exactly as before, **every file of every package as it was before the
  update**, the person's files untouched, the replaced system deleted at the start after, and
  `--status --local` saying `major_stage=rolled-back`.
- **The network cut** (`network`, 5 of 5): the mirror at 50 KB/s, cut with 512 KB of the
  largest package (the release's branding, 7.8 MB) downloaded: prepare stopped and nothing of
  the system changed; online again, it carried on and got ready, **taking the cut package up
  from byte 524,288** (a range request, as GitHub serves them), and fetched no finished
  package twice.
- **On an emulated G4** (`major-update/boot-test.sh --cut`: QEMU's mac99 with OpenBIOS,
  booting a copy of a disk G4 Linux's installer made, with the Tasman stand-in on it;
  prepared and installed in a chroot of that disk first): the new system **started through
  Open Firmware, GRUB and OpenRC** (`MAJORTEST boot 1 version=2028 ... stage=trial`); the
  emulator was **killed** during that first start (a power cut: ext4 replayed its journal at
  the next); the second start counted itself (`trial=2`) and **the start-up check kept the
  new system once the real login window (WDM's, in this 2026.12.5-based stand-in) had stayed
  up**; Software Update was asked for the previous system, and at the next real start the
  boot service said "Putting back G4 Linux 27 Tasman...", swapped the trees back and
  restarted into 27 (`stage=rolled-back`). 49 minutes of emulated restarts. Afterwards,
  read through a fresh loop device with the journal replayed: the package database, its
  build times and the wanted list exactly as before the update, every file in /home as it
  was, and the state record complete (prepared, installed, trial 1 and 2 on their kernels,
  confirmed, restored). (The script's own last check read the disk through a loop device
  left attached in the forge VM, whose cache predated the emulator's writes, and reported a
  difference: the script now uses a loop device of its own each time.) One oddity: the lines
  g4-major wrote to /var/log/g4-update.log during the emulated starts weren't on the disk
  afterwards, though its state record (written and synced) was; each log line is now synced
  as it's written, to be confirmed on the next run.

**Found and fixed by these tests**, each now in the code: the plan has to be worked out on
a copy of the package database (renames applied) or Portage refuses the renamed set and the
blocker together; a release that renames a set must rebuild the packages naming it, and a
plan Portage leaves an update out of must be refused, not half-installed; Gentoo's trust
helper (getuto) must stay out of the staged settings; Portage's own binhost downloads aren't
usable offline, so g4-major downloads into the package cache itself; GRUB's menu written by
grub-mkconfig from a chroot named the disk image's path as the root device, and the emulated
Mac's kernel panicked (so g4-major now never replaces a menu with one whose kernels don't
name a real root device: /dev/..., UUID= or PARTUUID=); a disk image formatted while still
mounted, and parallel stand-ins filling the forge's disk (the tests now check for room
first).

**Not settled: same-version rebuilds.** The fake 28 carried 15 core packages rebuilt at the
same versions (newer build times). Portage didn't take them, even with `--rebuilt-binaries`
and newer ebuilds masked, so a Mac would keep the older builds of packages a release
rebuilds without a version change (after a toolchain change, say). A real year's release
moves almost every version, so this matters for a minority of packages, but it must be
understood before 28: bump the revision of anything rebuilt for a reason, or find why
Portage passes them over here.

## 7. Limits, honestly

- **A kernel that panics before anything runs** isn't caught automatically: GRUB's menu offers
  the way back (10 s, while on trial), and every kernel is tried on each G4 model before a
  release. See decision 3.
- `/var/lib` (Wi-Fi networks, service state) isn't put back by a restore: it's data the
  previous release reads as well, normally. A password changed while on trial is reset by a
  restore (`/etc/shadow` comes back).
- A person's settings migrated forward stay migrated after a restore (the old ones were kept,
  so 27 reads them as they were).
- The installation's time on a real G4 isn't measured yet: about 8 s a package is a guess
  (a year's release installs ~760). The emulated runs here are far slower than a G4 in some
  steps and faster in others.
- The restarts were tested on an emulated G4 (OpenBIOS, GRUB, OpenRC, a real reboot, a power
  cut) with a 2026.12.5-based stand-in, not yet on a real Mac, and not with Tasman's own
  login window (g4-login, which the start-up check also watches); the installation itself
  ran in a chroot there, as Portage working out a whole system under full emulation takes
  hours a pass.
- **Portage works out the whole system several times** (the plan, the download, the check at
  the restart, the installation, depclean, preserved-rebuild): on a G4 each is a few minutes.
  And the release's package settings make the Mac **regenerate ebuild metadata** (the
  g4linux overlay has no metadata cache, `cache-formats =`, and some gentoo entries are stale
  after the forge's own changes): `ebuild.sh depend` runs on the Mac for each, at about a
  second apiece on a G4. That costs today's in-year updates too. Recommended: `egencache
  --update` for both repositories in `forge/release.sh` before packing them, and
  `cache-formats = md5-dict` in the overlay's `layout.conf`. Later, the plan worked out as
  the Mac runs could be kept and followed at the restart (the merge list, in order), saving
  two of those passes at the restart; it isn't yet, so that blockers are always resolved by
  Portage itself against the Mac as it is at that moment.

## 8. Decisions for Dylan

1. **Ship a 2026.12.5 package update so 2026.12.x Macs see "Tasman: available as a new
   install"?** It would carry the new `g4-update`, `g4-update-pick` and the shell window's
   change, built on stable/2026.12.5. Without it, those Macs only ever say "up to date".
2. **The grace period** for putting the previous system back: 14 days (the copy costs only the
   replaced files' space, ~2–3 GB after a year's release). Shorter on small disks?
3. **GRUB counting starts itself** (`save_env`), which would catch a kernel that panics before
   anything runs: needs a test on a real Mac that Open Firmware writes to the disk correctly.
   Worth a Help session?
4. **Automatic updates and a year's release**: today it's announced, never downloaded by
   itself. Download in the background (ready to install, never installed by itself) instead?
5. **The download page** for "new install": `https://g4linux.com/#download` today; a
   dedicated page with "copy your files first" words would be better, and only Dylan publishes
   the site.
6. **Where migration scripts live**: in the installer package (`installer/migrate.d/`), as
   built here, or a package of their own.
7. **Same-version rebuilds** (see "Not settled"): until it's understood why Portage passed
   over them, bump a package's revision whenever a release rebuilds it for a reason, so every
   Mac takes it.
8. **Metadata caches** in the release's package settings (`egencache`, and
   `cache-formats = md5-dict` for the overlay): minutes saved on every update, in-year ones
   too.
9. The installer package's ebuild (installer-9) gained the new files: it needs a revision
   bump when committed, and the branding package (g4-setup, g4-session) and settings, shell
   and splash packages too. The kernel-flavours builder's patch
   (out/smp/patches/41-kernel-flavours-update-on-major-updates.patch) goes on top of this one:
   it routes the kernel step in g4-update and g4-major through its g4-kernel-flavour helper.

## Files

New: `installer/g4-update-pick`, `installer/g4-major`, `installer/g4-migrate`,
`installer/migrate-lib.sh`, `installer/g4-update-boot.initd`, `installer/45_g4linux_update`,
`forge/update-meta.py`, `forge/update-policy.conf`, `scripts/tests/update-pick-test.py`,
`scripts/tests/major-update-e2e.sh`, `scripts/tests/major-update/` (make-world.sh, serve.py,
the fake 28's migrations, rules and policy).

Changed: `installer/g4-update` (format 2, `--status`, `--auto`, `--cancel`,
`--restore-previous`, majors at a restart, migrations after in-year updates),
`apps/settings/pane-update.c`, `apps/settings/g4-auto-update.cron`, `shell/g4-shell.c`
(Software Update window), `splash/g4-splash.c` (the update's progress), `branding/system/g4-setup`
(g4-update-boot started at boot; every release key trusted), `branding/desktop/g4-session`
(migrations at login), `overlay/g4linux/installer/installer-9.ebuild`, `forge/release.sh`,
`scripts/publish-release.sh`, `scripts/tests/check-image.sh`.
