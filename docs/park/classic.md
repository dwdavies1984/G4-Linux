# Classic: old Mac software on G4 Linux, at the G4's own speed

Research for a future "Classic" app, 18 December. It is parked for after Tasman (27). Nothing
here is on a real Mac yet: everything was built in the forge's PowerPC build root and run
in QEMU, and section 11 lists what needs Dylan's PowerBook and his own Mac OS CD.

**The goal (Dylan's):** "it just works". Download anything from the classic Mac archives
(68k and PowerPC Classic applications, early Mac OS X applications, games) and run it,
at close to native speed. A G4 Mac's processor is the very PowerPC that software was
written for, so it doesn't need emulating: it can run the code itself. G4 Linux never
ships Apple's ROM or system software. People bring their own (an install CD, or the
"Mac OS ROM" file).

## 1. The verdicts

| Route | Runs | Speed on a G4 | State in December 2026 | Verdict |
|---|---|---|---|---|
| **SheepShaver, native mode** | Mac OS 7.5.2 to 9.0.4, and with it every 68k program those run (through the ROM's own 68k emulator, as on a real Power Mac) | Native: PowerPC code (AltiVec included) runs directly on the G4 | Builds today on our toolchain (tested); runs on modern Linux on a real iBook G3 (upstream, May 2026) | **The first engine.** Proven and cheap. Ceiling: 9.0.4, no Mac OS X |
| **QEMU mac99 with KVM (PR)** | Mac OS X 10.3–10.5 run under KVM PR on 64-bit hosts; on a G4 host, 10.2 reached its installer (2023). Mac OS 9.2.2 hangs at boot so far | Native for user code; every trap of the guest's kernel costs a few microseconds | Kernel code still there in 7.3.9 and compiles; a bug that newer kernels brought found and a fix drafted (section 3); QEMU 10.1.x is the last that builds for a 32-bit PowerPC host | **The second engine, for Mac OS X.** Real work and real uncertainty; worth it for 10.4 and 10.5 |
| QEMU mac99, TCG (no KVM) | Everything, Mac OS 9.2.2 included | Several times slower than native: a G4 at 1 GHz runs a guest roughly like a 100–200 MHz Mac | QEMU 10.1.x (10.2 dropped TCG on 32-bit PowerPC hosts) | A fallback for the few programs that need 9.1–9.2.2 |
| **Basilisk II** | 68k Macs: a Mac Classic (System 0.x–7.5, black and white) or a Mac II series (7.0–8.1), by the user's ROM | Interpreted (no JIT exists for a PowerPC host): about a 68040 at 25–40 MHz (to measure) | Builds today for PowerPC (tested); needs only SDL2, which is already on the disc | **For System 6/7-only titles.** Small, cheap |
| Mac-on-Linux (MOL) | Mac OS 9, OS X to 10.4 | Native | Dead since 2007 (0.9.72.1) | **Don't revive.** KVM PR is its successor in mainline |

The plan, in one line: **ship SheepShaver native first (Mac OS 9 and 68k at full speed),
add a 3D bridge for games, keep Basilisk II for the oldest titles, and bring up KVM for
Mac OS X 10.4/10.5 alongside.** Section 10 has the stages and estimates.

### 1.1 The proposed architecture, checked

| Proposal | Holds? | Correction |
|---|---|---|
| QEMU mac99 + KVM PR as the primary engine, for Mac OS 9.2.2 and OS X 10.4/10.5 | **Half** | Right for OS X. Wrong for Mac OS 9: KVM PR has never booted Mac OS 9 on any host (it hangs in the nanokernel or at the grey screen; G4 Mac mini, 2023). SheepShaver native runs Mac OS 9.0.4 at full speed today, so it is the Mac OS 9 engine; 9.2.2 under KVM becomes a later research item. QEMU must also stay at 10.1.x for good: 10.2 dropped 32-bit PowerPC hosts and 11.0 every 32-bit host |
| Revive book3s_32 KVM in our kernel if it has rotted | **Yes** | It had rotted: two bugs, each of which alone stops any guest (a host crash, and a System Reset on every entry). Both are fixed in drafts and shown in the emulated G4 (section 3.2); one real-mode MMIO issue is still open. Estimate in 3.6 |
| A paravirtual 3D bridge: OS 9 GL, RAVE, QuickDraw 3D on the host GPU through Mesa | **Yes, and most of the guest side already exists** | Not virtio-gpu/virgl, which needs GL 3.3 on the host. Instead, the PVMAC v2 GL stream with QemuMacDrivers PR #6's OpenGLLibrary and RAVE engine, a host executor of our own on Mesa GL 1.x, and a second transport for SheepShaver (section 7) |
| A Glide wrapper for 3dfx titles | Later | It works (a guest Glide shim over the same stream, with OpenGLide in the executor), but most Mac Glide games also have RAVE or OpenGL |
| virtio-gpu kext for OS X 10.4 guests | **No, not soon** | 3D in OS X needs an IOAccelerator and a private OpenGL renderer bundle, or an emulated Radeon (Ptolemy's months of work). 2D modes through qemu_vga.ndrv, and software GL |
| Basilisk II for System 6/7-only 68k titles | **Yes** | Builds as is. Most 68k software runs faster under Mac OS 9's own 68k emulator in SheepShaver, so Basilisk II is only for what needs System 6/7 |
| Double-click .sit/.hqx/.img/.dsk/.toast/.bin+.cue into the right guest | **Yes** | Archive Utility now reads StuffIt 1.5 to 5, Compact Pro, BinHex, MacBinary and HFS disk images itself, keeping resource forks as AppleDouble "._" files. StuffIt Expander in the guest is still the answer for StuffIt X. NDIF images are mounted by the guest's Disk Copy. .bin+.cue goes to Basilisk II/QEMU directly, or to SheepShaver as a data track (section 8.4) |
| Shared folder, sound, networking, controllers, full screen, snapshots | **Yes, per engine** | Controllers: USB passthrough under QEMU; key mapping under SheepShaver, which has no USB. Snapshots: real ones only under QEMU. Sound: SheepShaver's native mode has OSS only, so it needs an ALSA back end (section 8.3) |

## 2. What was built and tested here

All in the forge, never on a real Mac. Scripts in overlay/.shchk/classic/; logs and the
draft patches (two for the kernel, one for macemu) in out/classic/. Both are git-ignored.

| What | Result |
|---|---|
| Linux 7.3.9 (our config) with `CONFIG_VIRTUALIZATION=y`, `CONFIG_KVM_BOOK3S_32=m` | Builds clean, no warnings. kvm.ko 254 KB (68 KB xz). vmlinux grows by 15.8 KB of text and 0.4 KB of data (section 3.4) |
| Reading the book3s_32 KVM code against 7.3.9 | A real regression: the guest-exit path restores only segments 0xC–0xF, so the modules segment (and on our layout the linear map at 0x9–0xB) keeps the guest's values (section 3.2) |
| **A raw KVM test in the emulated G4** (QEMU TCG, 7450): our KVM kernel boots, `kvm.ko` loads, and a small program (overlay/.shchk/classic/kvmraw/kvmtest.c) drives `/dev/kvm` directly with a tiny real-mode guest, while a module prints all 16 segment registers before and after | **Unpatched 7.3.9: the host crashes.** The guest is sent to 0x100 at once (fix 2 below), and when `KVM_RUN` returns the host Oopses: "kernel tried to execute user page (0)", then "Bad page map" with pfn 0, then it hangs. That is host memory read through the guest's segments (log: out/classic/kvmraw-kvm-test-run2.log) |
| Fix 1: save and restore every host kernel segment (out/classic/0001-kvm-book3s32-restore-all-host-kernel-segments.patch) | **The host survives**, and segments 8–15 after a guest run are exactly as before (`20000888 30000999 … 30000fff`, NX bits kept). Builds clean |
| Fix 2: a second bug the raw test exposed: on every guest entry with nothing pending, KVM injected a **System Reset** (out/classic/0002-kvm-book3s-no-ffs-of-empty-pending-mask.patch) | `kvmppc_core_prepare_to_enter()` calls `__ffs(0)`, which is undefined. powerpc's `__ffs` is now `__builtin_ctzl`, so GCC assumes a result of 0–31, turns the loop's bound check into a signed compare, and folds the impossible −1 into the System Reset case (`li r4,256` and `inject_interrupt`, read in the disassembly). One line fixes it. With both fixes the guest runs its own code and makes its first MMIO exit |
| Still open from the raw test | After that first exit, a *real-mode* guest's MMIO store is reported one page off (0x101000 for 0x100000) and doesn't complete. Real guests run with the MMU on, so this may only touch firmware; it's next on the list to trace (log: out/classic/kvmraw-kvm-sr-both-fixes.log) |
| QEMU 10.2.4, `qemu-system-ppc` with KVM and TCG, built **for** the G4 (ppc32) in the build root | Configures ("host CPU: ppc", KVM YES, TCG YES, a "DEPRECATED HOST CPU" warning), then **fails to compile**: tcg/ppc says "Expecting 64-bit host architecture". 10.2 dropped 32-bit PowerPC hosts (section 3.3) |
| QEMU 10.1.5 (the last for 32-bit PowerPC), same options: KVM, TCG, GTK 3, ALSA, slirp | **Builds** (15 minutes over distcc): `qemu-system-ppc` lists both accelerators, tcg and kvm, and the 7400 models. It links GTK 3, ALSA, pixman, GLib and X11 (all on the disc), GCC's libatomic, and libslirp from QEMU's own bundled subproject (0.7 MB), which the add-on carries. 14.8 MB stripped |
| Nested KVM: the emulated G4 (QEMU TCG) runs our 7.3.9 kernel with KVM and both fixes, which runs our ppc32 QEMU 10.1.5 with `-M mac99,via=pmu,accel=kvm -cpu g4`, to boot our ordinary kernel | QEMU starts and creates its KVM machine with no complaint (one missing ROM file, `vgabios-stdvga.bin`, added on the second try). In 14 minutes OpenBIOS printed nothing, and the host stayed healthy. That fits the open real-mode MMIO issue above, since firmware starts with the MMU off and pokes devices at once, so tracing it is the next step (log: out/classic/nest-kvm-sr.log; harness overlay/.shchk/classic/nest.sh) |
| SheepShaver (kanjitalk755/macemu at 734d56f, 14 Dec 2026), native mode, built in the build root (GCC 16.2.1, glibc 2.43, 64-bit time) | Builds after one fix: a June 2026 "typo" sweep renamed Xlib's `requestor` field to `requester` in the X11 clipboard code, which only non-SDL builds (native mode's) compile. 684 KB; needs only libX11, libXext, libXxf86vm, libSM, libICE and libstdc++, all on the disc |
| SheepShaver under qemu-user | Opens the X display, starts its signal checks, then stops: qemu-user refuses its thread library's `clone(CLONE_VM)` without `CLONE_THREAD`. A qemu-user limit, not a kernel one |
| SheepShaver on our own 7.3.9 kernel, in the emulated G4 (mac99, 7450; X over TCP to the forge's Xvfb; as an ordinary user) | Detects the 7450 and **passes its paranoia checks**: sheepthreads' threads, SIGUSR2 on the alternate stack, its r1/r2 handling. With `vm.mmap_min_addr=4096` it stops at "Cannot map Low Memory Globals: Operation not permitted". With 0 it goes on to "Cannot open ROM file", as far as it can without a ROM. The kernel notes it "started with executable stack". Log: out/classic/ss-native-run.log |
| Basilisk II (same tree), for PowerPC | Builds: SDL2 video and sound, .bin/.cue CD images, IEEE FPU core, direct addressing, no JIT. 1.3 MB |

What can't be tested without real hardware and Apple software: booting any Mac OS (no
ROM or CD may be downloaded), sound and video on the real chips, and KVM on a real 7447A
(QEMU's TCG emulates the G4's MMU faithfully, but not its timing or every quirk).

## 3. KVM on a 32-bit Book3S host

### 3.1 Is it still in Linux?

Yes. `KVM_BOOK3S_32` (KVM "PR": the guest runs in user mode and its privileged
instructions trap and are emulated) is in 7.3.9's arch/powerpc/kvm/Kconfig, needing
`PPC_BOOK3S_32 && !SMP && !PTE_64BIT && !CONTEXT_TRACKING_USER`. Our config meets all
four: G4 Linux is uniprocessor, has no 36-bit physical addressing, and uses NO_HZ_IDLE.

It nearly went. Arnd Bergmann's December 2024 series "KVM: drop 32-bit host support on all
architectures" included "powerpc: kvm: drop 32-bit book3s". Anna Wilcox (Adélie) objected
("32-bit Power however serves actual purposes", wanting Mac OS 9 and AmigaOS guests on
Power Macs), and J. Neuschäfer seconded, planning Mac OS 9 on an e300 board. It wasn't
merged for book3s_32. But nobody maintains it ("orphaned since 2023"), and nobody in that
thread reported it working. Expect another removal attempt; if we use it, we should say so
on linuxppc-dev (with Dylan's go-ahead: it's outward-facing).

History that matters:
- **2019:** Mark Cave-Ayland found hard lockups on a G4 Mac mini booting an OS X installer.
  The fix (MSR FE0/FE1 back in `__giveup_fpu()`, "powerpc: fix 32-bit KVM-PR lockup and
  panic with MacOS guest") is in 7.3.9.
- **January 2023:** Mark's results on a G4 Mac mini (host kernel 5.1-rc2, QEMU of July
  2022): OS X 10.2 boots to its installer (mac99 with via=pmu, and g3beige); Debian 9
  hangs in yaboot; **Mac OS 9 hangs at nanokernel initialisation (via=cuda) or at the grey
  screen (via=pmu, with `vga-ndrv?=false`)**.
- **On 64-bit hosts (G5, POWER9), KVM PR runs Mac OS X 10.3–10.5 well** (Cameron Kaiser,
  Talospace, 2018–2020: Geekbench 1733 for Tiger in KVM-PR against 580 for a real 1 GHz
  iMac G4) but has never booted Mac OS 9 ("gets mostly through the nanokernel startup",
  then an MMIO failure).

So no one has run a G4 host on a kernel newer than 5.1 with KVM, and Mac OS 9 has never
booted under KVM PR anywhere.

### 3.2 The bit-rot found: host segment registers after a guest exit

On the way out of a guest, book3s_32_sr.S (`LOAD_HOST_SEGMENTS`) reloads segments
0xC–0xF with fixed values (`0x20000000 | 0x111 * n`), then calls `switch_mmu_context()`
for the user segments. That matched 2010, when user space ended at 0xC0000000.

Since then:
- book3s/32 puts kernel modules in a segment of their own below the kernel (0xB in
  upstream's layout).
- `switch_mmu_context()` only updates segments below `TASK_SIZE`.
- `mmu_mark_initmem_nx()` sets the no-execute bit on the kernel's segments after boot.

So after the first guest exit:
- the modules segment keeps the guest's shadow VSID, and kvm.ko's own code lives there;
- on G4 Linux's layout (`PAGE_OFFSET=0x90000000`, `TASK_SIZE=0x80000000`), segments
  0x8–0xB are left as the guest's: the modules, then the linear map past what the BATs
  cover;
- 0xC–0xF lose their NX bit.

The hash-fault handler reads the current segment register, so the host limps on
for a while with page-table entries under the guest's VSID. But those alias the guest's
address space, so the host reads guest memory as its own. In the emulated G4 that is just
what happened: on the first return from `KVM_RUN` the host jumped to address 0 (caught by
KUEP) and then corrupted its page tables (section 2).

The fix saves every segment from `NUM_USER_SEGMENTS` to 15, exactly as it is, before
loading the guest's, and puts them back on exit. It replaces the fixed loop and keeps the NX
bits (it is about 40 lines: 16 guest `mtsr`s plus 8 host ones for our layout). With it the
host survives the same test, with its segments unchanged. It is
out/classic/0001-kvm-book3s32-restore-all-host-kernel-segments.patch, and it goes upstream
once it's proven on hardware (Dylan's call).

**The second bug: a System Reset on every guest entry.** `kvmppc_core_prepare_to_enter()`
picks the guest's next interrupt with `priority = __ffs(*pending)`, even when nothing is
pending.
- `__ffs(0)` is undefined, and since powerpc's `__ffs` became `__builtin_ctzl`, GCC (15.3
  here) assumes the result is 0–31. It then checks `priority < BOOK3S_IRQPRIO_MAX` with a
  *signed* compare, so −1 passes.
- In the switch that follows, it folds that impossible value into case 0, System Reset.
- So every guest entry delivers a System Reset (vector 0x100) to the guest. The raw test
  saw exactly that: with a marker at each vector, the guest kept arriving at 0x100, with
  SRR0 0x100 and then 0x108 (the marker's own loop).
- Where the compiler emits `cnttzd` (POWER9 and later), ctz(0) is 64 and the loop is
  skipped, which may be why 64-bit hosts have been spared. It may also be the bug Anna
  Wilcox meant when she said one "affects all targets lower than Power7".
- The fix is one line: `priority = *pending ? __ffs(*pending) : BOOK3S_IRQPRIO_MAX;`
  (out/classic/0002-kvm-book3s-no-ffs-of-empty-pending-mask.patch). The disassembly then
  tests for zero first.
- These two bugs alone mean **KVM PR on a G4 cannot work on any recent kernel as it
  stands**, which fits the silence since 2023.

**Still open:** with both fixes, a guest in *real mode* (MMU off) that stores to a device
gets its first MMIO exit with the address one page off (0x101000 for 0x100000), and the
store never completes. Real guests switch the MMU on early, but OpenBIOS runs in real mode
for a while, so this is next to trace (section 11, and in the emulator first).

Other things to watch, read but not seen failing:
- **KUAP and KUEP:** user segments come back through `switch_mmu_context()` with
  `mm->context.sr0`, which carries the KUEP and KUAP bits, so they're right. Test with
  and without `nokuap`/`nokuep` while bringing it up.
- **VMAP_STACK:** the real-mode guest entry and exit code never touches the stack through
  r1, so the vmalloc'd stacks are fine.
- **High BATs (745x):** KVM clears BATs 0–3 only while the guest runs. The kernel's BATs
  are supervisor-only, and the guest always runs in problem state, so the high BATs can't
  match guest accesses.
- **MMIO emulation:** it covers ordinary, byte-reversed, FP and AltiVec loads and stores,
  and ignores cache operations. It doesn't cover `lmw`/`stmw` or the string
  instructions: a guest driver using them on a device gets EMULATE_FAIL. That's one guess
  at the Mac OS 9 "MMIO failure" seen on POWER9, to check first when tracing.
- **SPRs:** the 750/7400 set (HIDs, BATs, L2CR, ICTC, THRM, PMCs, MSSSR0) is emulated.
  If the guest is told it's a 745x, its extra SPRs (L3CR, MSSCR0, LDSTCR, ICTRL) aren't.
  Give guests a 7400 ("G4") model to start with.

### 3.3 QEMU's side

- **QEMU 11.0 removed all 32-bit host support** (docs/about/removed-features.rst: "QEMU
  dropped all support for all 32-bit host systems"). Its meson.build stops a system
  emulator build on a 32-bit host, and Gentoo keywords qemu-11.x `-ppc`.
- **For PowerPC it ended sooner: 10.2 removed 32-bit PowerPC hosts** ("32-bit PPC (since
  10.2): The QEMU project no longer supports 32-bit host builds"). Found by building
  10.2.4 here: its meson.build still lists `cpu == 'ppc'` for KVM and configures happily,
  but tcg/ppc stops with "Expecting 64-bit host architecture".
- **10.1.x is the last** (Gentoo has qemu-10.1.5, ~ppc). So the Classic add-on pins 10.1.x
  in our overlay and carries its own fixes. That's acceptable for a VM that
  runs the user's own old software, but it's ours to maintain, security fixes included.
- QEMU's ppc KVM code handles book3s_32 (segment and BAT state through sregs); mac99 asks
  for a PR VM (`core99_kvm_type`).
- The usual command:
  `qemu-system-ppc -M mac99,via=pmu,accel=kvm -cpu g4 -m 512 -drive ... -device usb-tablet`
  (via=pmu is closest to a real G4, and Mac OS 9 needs it).
- What upstream QEMU still lacks for Mac OS:
  - **Screamer audio:** no sound device for mac99 upstream. Mark Cave-Ayland's out-of-tree
    Screamer, as the community builds and ClassicMac carry, or a USB audio device.
  - Clipboard sharing.
  - Mac OS 9 resolution changes: QemuMacDrivers' qemu_vga.ndrv is in pc-bios already.
  - Shared folders for Mac OS 9: classicvirtio's 9P driver, MIT.

### 3.4 What turning it on costs

`CONFIG_VIRTUALIZATION=y`, `CONFIG_KVM_BOOK3S_32=m`:
- **Always:** `KVM_BOOK3S_32_HANDLER` is built in. Every exception vector branches to a
  trampoline that checks "is a guest running?" (about ten instructions: a load, a compare,
  SPRG and CR moves) and goes back. That's roughly 10–20 ns per interrupt, page fault or
  system call on a 1 GHz G4: a few percent of a null system call, nothing a desktop can
  measure. vmlinux grows by 15.8 KB.
- **Only when Classic runs:** kvm.ko (254 KB, 68 KB compressed), loaded on demand.
- The module must match the kernel, so it ships in g4linux-kernel's modules, not in the
  add-on. The Classic add-on only loads it, through a udev rule giving /dev/kvm to a
  `kvm` group.
- The kernel flag is cheap enough to turn on whenever this work starts. It touches every
  Mac's kernel, so it goes in a kernel revision tested like any other.

### 3.5 Speed to expect

- **User-mode code** runs natively: OS X applications, and as much of Mac OS 9 as runs
  outside its nanokernel (to confirm by tracing: the nanokernel's own work all traps).
- **Every guest-kernel operation traps:** `mtmsr`, `rfi`, segment and BAT loads, `tlbie`,
  SPR access, and page faults (the shadow page table is filled one fault at a time). Each
  trap is an exception plus 16 segment loads and BAT changes each way, a few microseconds
  on a G4.
- So compute-heavy programs come close to native, while anything kernel-heavy (OS X's
  WindowServer messages, paging, disk) is slower. Talospace found TCG sometimes smoother
  than KVM-PR for installers and disk-heavy work.
- **Memory:** a 12-inch has 1.25 GB. Tiger is comfortable in 512 MB, and Leopard wants
  768 MB; the host desktop needs about 200 MB plus QEMU's own.

### 3.6 Reviving it: the estimate

| Step | Effort | Confidence |
|---|---|---|
| The two fixes (done in draft), the real-mode MMIO issue, then a Linux guest booting under KVM: in the emulated G4 first, then on the PowerBook | 3–7 days, plus a session with Dylan (netconsole or the serial console) | Good |
| OS X 10.4 and 10.5 installing and running (10.2 reached its installer in 2023) | 1–2 weeks | Fair |
| QEMU 10.1.x pinned in the overlay, Screamer, the 9P driver, qemu_vga.ndrv modes, USB tablet | 1 week | Good |
| Mac OS 9.2.2 under KVM PR (nanokernel init / grey screen): trace with QEMU's `-d` and KVM's tracepoints, find the instruction or SPR that fails | 2–8 weeks | **Unknown**: nobody has done it on any host |
| Upstreaming the fix, and arguing to keep book3s_32 KVM | small, ongoing | needs Dylan's go-ahead |

## 4. SheepShaver's native mode

### 4.1 How it works

SheepShaver runs Mac OS 7.5.2–9.0.4 as an ordinary Linux process. On a PowerPC host it
doesn't emulate the processor at all:
- Mac OS's PowerPC code, the ROM's 68k emulator and the applications run directly on the
  G4, AltiVec included.
- SheepShaver replaces the parts that would need supervisor mode: the nanokernel, the
  MMU, the hardware drivers.
- Calls into SheepShaver are illegal instructions (`EMUL_OP`), caught as SIGILL.
- Interrupts arrive as SIGUSR2 from a tick thread.
- Low-memory and hardware accesses are fixed up in the SIGSEGV handler.
- The ROM is patched in memory as it loads (rom_patches.cpp). For a New World "Mac OS
  ROM", it unpacks the image and replaces its nanokernel and drivers.

Its ceiling is Mac OS 9.0.4. With no MMU emulation, 9.1–9.2.2 won't start, and Mac OS X
never will.

### 4.2 Proof it still works on today's Linux

Dave Vasilevsky's pull request #302 ("Re-add support for running on a real PowerPC",
merged into kanjitalk755/macemu in May 2026):
- He fixed native mode for modern compilers and headers, and runs SheepShaver on ArchPOWER
  on an iBook G3.
- "Pretty much all features work, as long as they don't need SDL: sound, networking,
  sparsebundles are all fine."
- Known faults: "occasional mysterious X11 protocol disconnections", and the window doesn't
  close on shutdown.
- His package builds with `--disable-sdl-audio --disable-sdl-video --without-gtk
  --enable-vosf`: X11 video, OSS sound.

### 4.3 What native mode needs from the system, and what breaks

- **Page 0.** Mac OS's low-memory globals sit at absolute addresses 0x0–0x3000, so
  SheepShaver maps them there (or maps RAM from address 0). Linux refuses below
  `vm.mmap_min_addr` (4096 on G4 Linux) unless the process has CAP_SYS_RAWIO. Two options:
  - Shown on our kernel (section 2): as an ordinary user with the default 4096, it stops
    with "Cannot map Low Memory Globals: Operation not permitted"; root gets through,
    because it has CAP_SYS_RAWIO.
  - **Recommended:** the SheepShaver binary gets `cap_sys_rawio` as a file capability and
    drops it, with every other capability, right after mapping page 0. That's a 20-line
    patch, in the spirit of ping's old raw-socket capability.
  - Setting `vm.mmap_min_addr=0` system-wide also works. Our kernel has KUEP (the kernel
    won't execute user pages) and KUAP, which blunt the old NULL-pointer exploits, but it
    is still a system-wide weakening for one program, so not by default.
- **r2.** On 32-bit PowerPC Linux, glibc keeps the thread pointer in r2. Mac code uses r2
  as its table-of-contents pointer.
  - SheepShaver restores Linux's r2 in each signal handler.
  - Gentoo's stack protector reads its canary through r2 in a function's prologue, before
    that restore. Upstream already marks the three handlers `no_stack_protector` (November
    2025); the ebuild must keep it so.
- **Threads.** Native mode replaces pthreads with its own small "sheepthreads": `clone()`
  without TLS, written for LinuxThreads, whose `pthread_self()` broke on Mac stacks. With
  today's glibc its threads share the main thread's TLS, so errno, malloc's per-thread
  cache and stdio's lock owner are shared.
  - That may well explain Dave's "mysterious X11 disconnections" (Xlib from more than one
    thread).
  - It's why SDL, which makes threads of its own, can't be used. ALSA and Mesa make threads
    too.
  - The real fix: drop sheepthreads and use glibc's own threads. Real threads, with the
    host's r2 put back at every way in from Mac code: the signal handlers, plus the
    `EmulOp` and `Execute68k` paths. glibc's threads key on r2, not on the stack pointer,
    so Mac stacks don't bother them. That's 1–2 weeks of careful work, and worth giving
    upstream.
- **Sound.** Native mode has OSS (/dev/dsp) only. snd-pcm-oss is a module in our kernel,
  but OSS bypasses dmix and takes the device. Write a small ALSA back end, or (simpler
  while sheepthreads remain) hand the sound to a helper process over shared memory.
- **Video.** X11 with VOSF (dirty tracking by page faults) and XF86VidMode for full screen.
  On the PowerBook, full screen at 640x480 means a RandR mode change with the panel
  scaling.
- **Networking.** SheepShaver's built-in slirp (its own copy: no libslirp), or TAP.
- **Files.** "extfs" shows a Linux folder as a Mac volume. Resource forks go in `.rsrc/`
  and Finder information in `.finf/`; Files must hide both. Archive Utility writes
  AppleDouble "._" files instead (as macOS, unar and netatalk do), so extfs should learn
  to read and write those: a small patch, and one copy of each fork, not two.
- **Upstream rot found by building it:** the X11 clipboard code (`clip_unix.cpp`) was broken
  by a codespell commit in June 2026 (76971954, requestor to requester). The fix (11 field
  accesses put back) is out/classic/macemu-0001-x11-clipboard-requestor.patch, and it
  should go back upstream.
- **Executable stack.** The kernel logs "started with executable stack" (from its assembly
  objects, which lack a `.note.GNU-stack` section). It's harmless, but the ebuild should
  add the notes so that only the Mac's own memory is writable and executable.
- **qemu-user can't run it** (the clone flags above), so it can only be tested on full-system
  QEMU or a real G4.

### 4.4 Gentoo

No SheepShaver or Basilisk II in Gentoo at all. We write the ebuilds, pinned to a
kanjitalk755/macemu commit, with our patches.

## 5. Basilisk II, and the oldest Macs

- Builds for PowerPC as it is (SDL2 video and sound, CD images in .bin/.cue). SDL2 is
  already in the disc's closure, so it brings no new library. An X11 build is possible too.
- No JIT: Basilisk II's JIT emits x86 code only. On PowerPC it uses the interpreting UAE
  core. The host's big-endian byte order spares it the byte swapping it does on a PC.
- The one data point (2005, on an unknown host) puts the interpreter at about twice a
  Quadra 650 in Speedometer. On a 1 GHz G4, expect roughly Quadra 650 class: a 33 MHz
  68040. That's to measure, with Speedometer, on the PowerBook.
- That's plenty for System 7 productivity and most 68k games, which were written for
  25–40 MHz machines.
- It emulates a Mac Classic (System 0.x–7.5, black and white) or a Mac II-series machine
  (System 7.x–8.1, colour), depending on the ROM. The user supplies the ROM, as with
  Apple's system software: a Mac Classic ROM, or a Mac II/Quadra one (1 MB).
- **When to use it rather than Mac OS 9:** most 68k software runs under Mac OS 9's own 68k
  emulator, at native speed, in SheepShaver. Basilisk II is for what doesn't: software that
  needs System 6 or 7 (24-bit clean issues, old INITs), touches 68k hardware, or depends
  on 68k timing.
- **Mini vMac** (68000, a Mac Plus) is even smaller and more exact for the
  black-and-white era. It's only worth adding if Basilisk II's Mac Classic mode falls
  short.

## 6. Mac-on-Linux (MOL)

- **What it was:** Samuel Rydh's Mac-on-Linux ran Mac OS 9 and OS X (to 10.4) natively on
  PowerPC Linux. A kernel module ran the guest's supervisor code in user mode, the same
  idea as KVM PR.
- **How it ended:** Joseph Jezak kept it going after Samuel. The last release was
  0.9.72.1, on 14 March 2007, and the SourceForge page was last touched in 2013.
- **Why it died:** the module lived outside the kernel and leaned on its internals. Jezak
  hoped to upstream it "to help stop the breakage that seems to occur every other release",
  which never happened. With Apple's move to Intel (2006), its users drifted away, and
  KVM PR (2009–2010) later took over the idea in mainline.
- **Reviving it:**
  - It would mean porting a 2007 out-of-tree module across nearly twenty years of kernel
    changes (the 32-bit exception entry was rewritten, KUAP, KUEP, VMAP_STACK, the modules
    segment).
  - Then maintaining it alone, out of tree.
  - KVM PR is the same technique, already in mainline, with QEMU's devices on top.
  - **Not sane.** Its knowledge is still useful: MOL booted Mac OS 9 under this technique,
    so its sources show what the nanokernel needs. Read them when debugging OS 9 on KVM.

## 7. 3D for games

### 7.1 What exists (much of it from the last few weeks)

- **QemuMacDrivers PR #6 plus utmapp/qemu PR #36** (Bruno Castello, opened 27 November
  2026): a paravirtual OpenGL path for Mac OS 9 on QEMU.
  - The guest gets a replacement OpenGLLibrary (OpenGL 1.2 and AGL, 474 exports, so games
    work unchanged) and a QuickDraw 3D RAVE engine built on it.
  - Calls are encoded as a byte stream ("PVMAC v2", on QEMU's VGA device) and executed by a
    host GL library.
  - Reported on Apple silicon: GLQuake about 130 fps, Quake III 40–60 fps, Nanosaur, Blokz.
  - The host side is `#ifdef __APPLE__`, using VirtualIntelMac's executor (MIT).
  - Guest side GPL-2 (QemuMacDrivers), encoders MIT.
  - **This is the design G4 Linux wants;** see 7.2.
- **utmapp/qemu PR #35 and ClassicMac/RetroBoot:** an emulated ATI Radeon 7000 (R100), so
  ATI's own Mac OS 9 drivers run. It does transform and lighting on the host CPU. On a G4
  the host CPU *is* the guest's CPU, so this is the wrong trade for us.
- **Ptolemy** (GPL-2, Apple silicon only):
  - Emulates a Radeon 9000/9700 and a 3dfx Voodoo 5 on Metal.
  - Mac OS 9.2.2 games (Unreal, Unreal Tournament, Tomb Raider) and OS X ones (Halo, Doom 3).
  - It proves Apple's and 3dfx's own drivers can be served by an emulated card, but its
    GPU back end is Metal.
- **SheepRazor** (GPL-2, a SheepShaver fork):
  - A guest RAVE engine and OpenGLLibrary calling straight into the emulator.
  - It draws through SDL's GPU API (Vulkan, Metal, D3D12) or a CPU rasteriser, and does
    OpenGL 1.1's geometry on the CPU.
  - Our GPUs have no Vulkan, but its guest-side ideas apply to SheepShaver.
- **virtio-gpu/virgl: not possible here.** virglrenderer needs OpenGL 3.3 (or GLES 3) on the
  host and has no ppc keywords. The GeForce FX does OpenGL 1.5 (NV34, Mesa 26.2.7, seen
  on the 12-inch), the Radeon 9000/9200 does 1.3 (r200, Mesa Amber), and the Radeon
  9600/9700 does 2.1 (r300).
- **DingusPPC:** an interpreter with 2D video models; no 3D, and far too slow on a G4.
- **classicvirtio** (Elliot Nunn, MIT): virtio drivers for Mac OS 9 on QEMU (tablet, a 9P
  shared folder that can even boot). Its virtio-gpu driver was 2D only and has been
  removed; the README says it "might be brought back as a 3D coprocessor". No virtio 3D
  for Mac OS exists today.
- **Upstream SheepShaver:** no 3D.

### 7.2 The bridge for G4 Linux

Mac OS 9 games ask for OpenGL 1.2 (Apple's OpenGL 1.2.x) or RAVE. The G4's own GPU does
OpenGL 1.3–2.1 with hardware transform and lighting. A pass-through therefore costs almost
nothing: the guest's calls become the host's calls, on the same kind of chip these games
were written for.

```
 Mac OS 9 game ──> OpenGLLibrary (ours, PEF) ──┐            ┌─> Mesa (nouveau nv30 / r200 / r300)
 RAVE game ──────> RAVE engine over GL ────────┤ PVMAC v2   │
 Glide game ─────> Glide shim (later) ─────────┘  stream ───┤ g4-classic-gl: decode, call GL,
                                                            │ present into the Classic window
            SheepShaver: ring in Mac RAM (shared memfd), one EMUL_OP per batch
            QEMU:        vga-pci's PVMAC block (utmapp/qemu#36), MMIO doorbell
```

- **One executor, two transports.**
  - g4-classic-gl decodes the PVMAC v2 stream into Mesa GL 1.x.
  - Under SheepShaver it's a **separate process**. In-process Mesa would bring its own
    threads into native mode (4.3), and a separate process keeps a GPU fault from taking
    the Mac down.
  - Mac RAM is mapped from a memfd shared with it, so the command ring needs no copy.
    The doorbell is one EMUL_OP trap per batch, never per call.
  - Under QEMU the same code loads in-process, as utmapp/qemu#36 does.
- **Presenting.**
  - The fast path is a child X window over the game's area, drawn by the GPU directly with
    no read-back.
  - Clipped or windowed GL falls back to `glReadPixels` into the Mac frame buffer. That's
    1.2 MB at 640x480: a few milliseconds over AGP 4x.
- **Byte order.** The guest encoders are big-endian. So is the G4, so our decoder must not
  swap where a little-endian host's does. Check every field when porting the wire subset.
- **Guest side:** take PR #6's OpenGLLibrary and RAVE engine (GPL-2), with a SheepShaver
  transport beside the QEMU one. RAVE over GL also covers QuickDraw 3D games.
- **Glide (3dfx) titles, later:**
  - A guest library with the 3dfx Mac Glide exports, forwarding over the same stream.
  - The executor would carry OpenGLide (LGPL-2.1, Glide 2 to OpenGL 1.x).
  - Most Mac games that support Glide also support RAVE or OpenGL, so it's low priority.
- **Mac OS X guests:** no realistic 3D path soon. Quartz Extreme and games need an
  IOAccelerator kext and an OpenGL renderer bundle (private interfaces), or a whole
  emulated Radeon as Ptolemy does, which is months of work and heavy for a G4.
  - OS X guests get 2D (qemu_vga.ndrv works in OS X too, for resolutions) and Apple's
    software OpenGL.
- **Effort:** 3–5 weeks to GLQuake and Nanosaur on the PowerBook, mostly the executor (the
  wire subset generated from the encoder lists) and the SheepShaver transport.

## 8. The Classic app

### 8.1 Shape

- **g4-classic:** GTK 3, our look, one window listing "Macs". Each Mac is a folder bundle,
  `~/Classic/NAME.classic`: its disk image, its ROM (the user's), its settings and an icon.
  - Engines underneath: SheepShaver (Mac OS 9), Basilisk II (System 7), QEMU (Mac OS X).
  - The user sees Macs and their programs, never emulator settings.
- **Minimal libraries:**
  - SheepShaver needs only X11 libraries already on the disc.
  - Basilisk II needs SDL2, already in the disc's closure.
  - The front end is GTK 3, GLib and cairo.
  - QEMU 10.1 brings only libslirp, which it builds from its own bundled subproject, so it
    ships inside the add-on. libfdt is linked in. GTK 3, ALSA, pixman and GLib are on the
    disc.
  - StuffIt and the other old formats need nothing more: Archive Utility reads them (8.4).
- **Disc impact: none.** "Classic" is an App Store add-on (`g4linux/classic`, plus
  `g4linux/classic-osx` for the QEMU part later):
  - about 3 MB for SheepShaver, Basilisk II and the front end;
  - about 17 MB for QEMU's ppc system emulator (14.8 MB stripped), libslirp and OpenBIOS.
  - The only system change is the kernel option and kvm.ko (section 3.4), when the KVM
    stage starts.

### 8.2 Setting up a Mac from the user's own CD

1. Insert the Mac OS CD, or choose an image of one (.iso, .toast, .cdr, .dmg of a CD).
2. g4-classic reads the CD's HFS volume itself. hfsutils is on the disc already; Linux's
   own HFS driver also works.
3. It finds `System Folder/Mac OS ROM` (New World) and checks it is one SheepShaver can
   use.
   - SheepShaver patches New World ROM files and the 4 MB Old World ROMs of the beige
     Power Macs.
   - Users report that ROM files from discs after 9.0.4 don't work: to confirm with
     Dylan's disc.
   - It copies the ROM into the Mac's bundle.
4. It creates the disk image (sparse, HFS+ or HFS via hfsutils' `hformat`).
5. It starts the Mac from the CD, and Apple's installer installs Mac OS onto it.
6. **For Mac OS X:**
   - Same steps with QEMU.
   - OpenBIOS boots the install disc itself, so no separate ROM is needed.
   - Install under KVM once it's proven; TCG until then (slow, but it's one evening).
   - A model-specific grey disc may refuse a mac99 "computer". Retail discs don't.
7. **For a 68k Mac:** Basilisk II needs a 68k ROM file, which the user supplies (say, from
   their own Quadra), and a System 7.x disk or installer.

### 8.3 Living with it

- **Shared folder: "Classic" in Home.** The same folder in every Mac, shown in Files.
  - SheepShaver: extfs.
  - QEMU with Mac OS 9: classicvirtio's 9P driver (resource forks as `.rdump`).
  - QEMU with OS X: an HFS+ transfer disk hot-plugged as USB storage, as ClassicMac does,
    or AFP later.
- **Sound** through ALSA (an ALSA back end or helper for SheepShaver; QEMU's ALSA audio
  with Screamer).
- **Network:** slirp: outbound, no setup. QEMU's needs libslirp; SheepShaver has its own.
- **Controllers:**
  - QEMU: USB passthrough of the pad (`-device usb-host`; libusb is on the disc), so Mac
    OS's own HID or InputSprocket drivers see it.
  - SheepShaver has no USB, so the front end maps pad buttons to keys (per game, saved in
    the Mac's bundle).
- **Full screen** at the game's resolution: a RandR mode change with the panel scaling,
  restored when the game leaves. This follows the plan's own full-screen work for SDL
  games.
- **Snapshots:**
  - QEMU: qcow2 internal snapshots (`savevm`) where KVM PR state saves correctly (to test).
    Otherwise snapshots of a stopped Mac.
  - SheepShaver: a copy of the disk image while stopped. Cheap: the images are sparse.
- **Clipboard:** SheepShaver's X11 clipboard (with the requestor fix). QEMU has none
  without patches.

### 8.4 Opening downloads

Double-clicking an old Mac file opens it in the right Mac.

**Disk images** are mounted in the Mac as disks:

| Type | How it's recognised | What happens |
|---|---|---|
| .img/.dsk/.image, DiskCopy 4.2 | 84-byte header, then HFS (`BD` at 0x400+84) or MFS | Mounted after the header: macemu skips it (macos_util.cpp, any image 84 bytes past a 512-byte multiple); QEMU with a raw `offset=84` |
| .img/.dsk, raw HFS or HFS+ | `BD`/`H+` at 0x400, or an Apple partition map (`ER`) | Mounted as a disk |
| .img/.smi, NDIF (DiskCopy 6) | resource fork or MacBinary with `bcem` | Copied to the shared folder, and Disk Copy in Mac OS 9 mounts it (Linux has no good NDIF reader) |
| .toast/.iso/.cdr | HFS or ISO hybrid | Attached as a CD |
| .bin+.cue | the cue sheet | macemu's own .bin/.cue reader (`--with-bincue`) mounts it in Basilisk II and SheepShaver. Audio tracks need SDL audio, so they play in Basilisk II only (and in SheepShaver after stage 5). QEMU takes the data track (bchunk, in Gentoo, splits it) |
| .dmg (UDIF) | `koly` trailer | OS X Mac, or 7-Zip (already on the disc) to unpack |

**Archives** (.sit, .sea, .cpt, .hqx, MacBinary .bin): Archive Utility expands them on
the host (since 18 December: apps/archive/macarc.c and macdecomp.c, plain C, nothing new
to depend on).
- It reads StuffIt 1.5 to 4 and StuffIt 5 with methods 0 to 3, 13 and 15 (Arsenic),
  Compact Pro (RLE and LZH), BinHex, MacBinary I to III, AppleSingle, and HFS disk images
  (raw, DiskCopy 4.2, partitioned).
- Each file's resource fork and type and creator go into an AppleDouble "._" file beside
  it, byte for byte what unar writes.
- It is tested on files made from scratch and checked against unar, on Stephan Sokolow's
  CC0 StuffIt 4.5 and 7 test archives (the same output as unar), damaged copies under
  AddressSanitizer, and built big-endian for the G4.
- Only StuffIt X (.sitx) still needs The Unarchiver's unar, or StuffIt Expander in a
  Mac. Gentoo keywords unar amd64 only.
- So the Classic app can expand on the host and hand the files to a Mac through the
  shared folder. A guest "Inbox" helper that asks the Finder to open what arrives is
  still worth having, for StuffIt X and Disk Copy 6 images.

**Which Mac:**
- The resource fork decides. A `cfrg` resource (PowerPC code) or a 68k-only `CODE` means
  Mac OS 9.
- A small list of titles known to need System 6/7 means Basilisk II.
- Mach-O, `.app` bundles, `.pkg` and UDIF disk images mean the OS X Mac.
- When no suitable Mac exists yet, the app offers to set one up.

## 9. Legal, plainly

- **G4 Linux ships no Apple ROM, no Apple system software and no Apple drivers.** The
  person brings their own: an install CD they own, or the ROM from their own Mac.
  - SheepShaver, Basilisk II, QEMU, OpenBIOS and the guest drivers we'd use are all
    open-source (GPL-2, MIT).
  - Our own guest-side pieces (OpenGLLibrary replacement, RAVE engine, Inbox helper) are
    ours or GPL-2 and contain no Apple code.
- **The add-on never downloads Apple software, and our website and App Store never link
  to any.**
- **Abandonware sites** (Macintosh Garden, Macintosh Repository and the like) are a grey
  area:
  - Much of what they host is still under copyright, even when nobody sells it.
  - We neither bundle nor link them.
  - Our tools open the file formats the classic Mac used (StuffIt, BinHex, DiskCopy,
    Toast), as any archive tool does, wherever the files come from.
  - What a person downloads, and whether they may, is between them and the rights holder.
- **3dfx Glide:** the API is open (3dfx released Glide's source in 1999). OpenGLide is
  LGPL. 3dfx's own Mac drivers would be the user's, as with Apple's.

## 10. The staged plan: what gets 80% fastest

Most of what the classic archives hold is Mac OS 9 and 68k software that runs on 9.0.4.
SheepShaver runs all of that at the G4's own speed today, so it comes first.

| Stage | What | Effort | Gets |
|---|---|---|---|
| 1 | **Classic with SheepShaver:** ebuild pinned to macemu with our patches (clipboard, page-0 capability drop, no stack protector in handlers, AppleDouble in extfs); the GTK front end; setup from the user's CD; shared folder; slirp; sound through ALSA; double-click for disk images and archives (Archive Utility on the host; StuffIt Expander in the guest for StuffIt X) | 2–3 weeks | Mac OS 9.0.4 and nearly all 68k and PowerPC Classic software, 2D games, at native speed. **The 80%** |
| 2 | **3D bridge:** g4-classic-gl, the SheepShaver transport, PR #6's OpenGLLibrary and RAVE engine | 3–5 weeks | OpenGL, RAVE and QuickDraw 3D games on the G4's own GPU |
| 3 | **Basilisk II** in the same front end | 3–5 days | System 6/7-only titles |
| 4 | **KVM:** kernel option plus the two fixes (and the real-mode MMIO issue); QEMU 10.1.x pinned (Screamer, 9P, ndrv); Mac OS X 10.4/10.5 Macs | 3–5 weeks, more if KVM has further rot | Early Mac OS X software, near native for user code |
| 5 | **Real threads in SheepShaver** (sheepthreads out), upstreamed | 1–2 weeks | Fixes the X11 races; allows SDL and in-process libraries |
| 6 | Mac OS 9.2.2 under KVM; Glide; controllers; snapshots; polish | open-ended | The long tail |

Stages 1 and 3 need nothing new on the disc and nothing from the kernel. Stage 4 needs the
kernel option, so it waits for a kernel revision and a session at the PowerBook.

## 11. To test on Dylan's PowerBook, with his own Mac OS CD

First, which discs does Dylan have?
- A retail Mac OS 8.6–9.0.4 CD is what SheepShaver needs.
- The 12-inch PowerBook's own grey discs carry Mac OS X 10.2/10.3 and a 9.2.2 that runs
  only as Classic. Its ROM may not suit SheepShaver, and a model-specific installer may
  refuse a mac99.
- A retail Mac OS X 10.4 or 10.5 DVD is what the KVM stage needs.

**SheepShaver (no kernel change):**
1. The add-on's test build, launched from a terminal:
   - Does page 0 map (with the capability drop, and with `vm.mmap_min_addr=0` as a
     control)?
   - Does Mac OS 9 boot to the Finder?
2. Time a few things against what a real G4 under Mac OS 9 would do: the Finder, an AltiVec
   program, a 68k application.
3. Sound (OSS through snd-pcm-oss to start), networking (slirp: a web page in Classilla),
   the shared folder, the clipboard, full screen at 640x480.
4. Watch for the "X11 disconnections" Dave saw, and note how long it runs before one.
5. A StuffIt archive and a DiskCopy image, double-clicked.

**Basilisk II:**
6. With his 68k ROM, if he has one (from a 68k Mac he owns): System 7.5 boots; Speedometer
   score.

**KVM (needs a test kernel with the option and the fix):**
7. Boot the test kernel; `modprobe kvm`; check dmesg. Nothing should change for the desktop
   (the per-exception cost is tiny; confirm with a quick `perf bench sched pipe` or a
   build).
8. The raw test (kvmtest, from overlay/.shchk/classic/kvmraw/) on the real 7447A, with and
   without each fix: on hardware the segment bug may show differently than in TCG. Then a
   Linux guest (`qemu-system-ppc -M mac99,via=pmu,accel=kvm -cpu g4`, our own kernel and an
   initramfs), many times over, for stability.
9. Mac OS X 10.4 from his DVD: install, boot, use for an hour. Then 10.5.
10. Mac OS 9.2.2 from a CD that boots a mac99: record exactly where it stops, with QEMU's
    `-d int,unimp` and `trace-cmd record -e kvm` (or the kvm_pr tracepoints), for the
    stage 6 work.
