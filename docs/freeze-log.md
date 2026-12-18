# A log that survives a freeze

When a G4 freezes, the kernel's last words go with it: the screen stops, and the log in
memory is lost once someone holds the power button. This is how G4 Linux keeps them, as
far as the hardware allows. Plan item "A log that survives a freeze" (docs/plan-27.md).

## What a PowerBook G4 has to keep a log in

| Where | Size | Kept across | For a log? |
|---|---|---|---|
| The PMU's memory (the clock, a few bytes of PRAM) | bytes | power off | No: too small. |
| NVRAM (`nvram@fff04000`) | 8 KB | power off | No. It holds Open Firmware's settings (its "common" partition, boot-device), it's flash on these Macs, and Linux has no pstore writer for the PowerMac's NVRAM, only for IBM's servers. A bad write could stop the Mac from starting. |
| RAM | 1.25 GB on the 12-inch | a warm restart (if Open Firmware leaves it alone); not a power-off | Yes: pstore's ramoops, in a slice kept from the kernel. |
| The network | – | everything, if it got out | Yes: netconsole (Ethernet only), or Help's own connection. |

## pstore/ramoops: the last boot's log in RAM

The kernel writes its console, any oops and a panic into a slice of RAM that it doesn't
otherwise use. After the Mac is restarted (Control-Command-Power on a PowerBook, or the
kernel's own restart after a panic: `CONFIG_PANIC_TIMEOUT=180`), the next kernel finds
them and shows them in `/sys/fs/pstore` (`console-ramoops-0`, `dmesg-ramoops-N`,
`pmsg-ramoops-0`).

**Kernel config:** done in `kernel/config/50-diagnostics.config`: `CONFIG_PSTORE`, `CONFIG_PSTORE_RAM`, `CONFIG_PSTORE_CONSOLE`
(the whole console, not only oopses: a freeze without a panic says nothing else),
`CONFIG_PSTORE_PMSG` (`/dev/pmsg0`, for programs: the compositor could log its last
frame there). Checked against 7.3.9 (`kernel/check-config.sh`: every setting lands; the
only other change is Reed-Solomon, for ramoops' ECC). It does nothing until the kernel's
command line gives it a slice. There's no new kernel build and no reboot yet.

**The slice on the 12-inch (PowerBook6,2):** RAM is at 0x00000000–0x10000000 and
0x10000000–0x50000000 (`/proc/device-tree/memory@0/reg`). Open Firmware's own claims
at start-up are all below 0x035f8000 (`memory@0/available`: everything from there to
the top is free for Linux), so the top MiB is the candidate:

    mem=1279M ramoops.mem_address=0x4ff00000 ramoops.mem_size=0x100000 ramoops.mem_type=1
    ramoops.console_size=0x80000 ramoops.pmsg_size=0x10000 ramoops.record_size=0x10000 ramoops.ecc=16

- `mem=1279M` keeps the kernel out of the top MiB, so the slice isn't in its own
  memory map. That costs 1 MB of 1.25 GB.
- `mem_type=1` maps the slice uncached. Each line reaches RAM at once, not sitting in the
  G4's cache when the reset comes.
- The slice is split as: 512 KB of console, 64 KB for `/dev/pmsg0`, and seven 64 KB oops or panic
  records. `ecc=16` corrects a few flipped bits.

**What has to be proven on the Mac:** that the top MiB survives a warm restart.
Open Firmware's start-up and GRUB mustn't write there, and the PMU's reset must keep the RAM refreshed. A
forced power-off (holding the power button) loses it whatever we do. The test needs
reboots, so it waits for the coordinator's OK:

1. Start with the line above added to GRUB's kernel arguments (by hand in GRUB, with `e`).
2. `ls /sys/fs/pstore` (mounted: `mount -t pstore pstore /sys/fs/pstore`), empty at first.
3. `echo "before the restart" > /dev/pmsg0`, then `echo b > /proc/sysrq-trigger` (restarts
   at once, as after a freeze).
4. After the start: `/sys/fs/pstore/pmsg-ramoops-0` must say it, and `console-ramoops-0`
   must hold the last boot's console.
5. Again with Control-Command-Power instead of step 3: the case after a real freeze.

If the top MiB is cleared, try 0x40000000 (the middle of the second bank), then report
ramoops as not possible on that model.

**Afterwards, in the system:**
- At start-up, g4-setup mounts pstore, moves what it finds into
  `/var/log/pstore/DATE/`, and removes it, so the slice is free again. Help's
  report then sends it with the rest.
- GRUB gets the line per model (`/etc/default/grub`, written by g4-setup from the
  model and the memory map), once that model is proven. Other G4s have other memory maps.

## netconsole: the log as it's written, over the network

**Already built:** `CONFIG_NETCONSOLE=m` and `CONFIG_NETCONSOLE_DYNAMIC=y` (set up at run time
through configfs). It sends each kernel message as a UDP packet the moment it's written,
so it gets out even if the next moment is a freeze.

**Limits:**
- It needs a network driver that can send from inside the kernel's own
  printing (netpoll). The PowerBooks' and iBooks' Ethernet (sungem) can; AirPort (b43,
  through mac80211) can't. So it works only with an Ethernet cable plugged in.
- It sends to one IP address and MAC (a machine on the same network, or the
  router's MAC for one further away).
- The help server (g4linux.com, on Vercel) only speaks HTTPS, so it can't be the
  target.

**While Help runs, two ways:**
1. **Ethernet, and a team machine on the same network** (Dylan's iMac is on his):
   ```
   modprobe netconsole
   mkdir /sys/kernel/config/netconsole/help && cd $_
   echo eth0 > dev_name; echo 192.168.1.20 > remote_ip; echo 6666 > remote_port
   echo aa:bb:cc:dd:ee:ff > remote_mac          # the target's (from: ip neigh)
   dmesg -n 8                                    # every level, not just quiet's
   echo 1 > enabled
   ```
   On the team's machine: `nc -ul 6666 | tee powerbook-console.log`. `rmdir` the
   directory to stop.
2. **Wi-Fi, or no team machine nearby:** g4-help-agent reads `/dev/kmsg` and sends
   new lines with each poll, over the HTTPS connection it already has (every 3 s). The
   help builder's part, no kernel change. It misses only what the kernel says in the last
   moment, which ramoops keeps.

## What's done and what's next

- Done: the pstore/ramoops kernel settings (in `kernel/config/`, checked, not built), and this
  write-up. netconsole was already in the kernel.
- Next, with the coordinator's OK for reboots: the ramoops test on the 12-inch above; then
  g4-setup's part (mount, move, the GRUB line per proven model); the help builder's
  `/dev/kmsg` stream and netconsole set-up in g4-help-agent.
