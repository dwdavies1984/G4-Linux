# Every G4: the model matrix, and what each model needs

For G4 Linux 27 Tasman (docs/plan-27.md, section 1). Each G4 laptop and the Mac mini G4:
what it is made of, what G4 Linux does with each part today, and what it should do. Written
18 December 2026 from Apple's specifications, the kernel's own tables (Linux 7.3.9:
`arch/powerpc/platforms/powermac/feature.c`, `drivers/gpu/drm/radeon/radeon_combios.c`,
`sound/aoa/fabrics/layout.c`, `drivers/input/mouse/appletouch.c`,
`drivers/macintosh/therm_adt746x.c`), the testers' reports, and what the 12-inch
PowerBook6,2 has shown. Only the PowerBook6,2 and one Mac mini (PowerMac10,1) have run G4
Linux in a Help session so far.

Processors, video memory and screens are as Apple sold each model. A cell marked † is
what the model should have but no G4 Linux tester has shown yet:
`g4-report --facts` (section 7) prints it on the Mac itself. Proposed changes are patches
against HEAD in `out/models/patches/`, one set per model family (section 8); none is
applied. Patches 00 to 50 don't change how the 12-inch PowerBook6,2 runs, each says why
(the one thing it would notice is GRUB keeping its heap higher when it starts a new CD,
section 6). Patches 60 and 61 change its ADB trackpad on purpose, as a Mac behaves (decided
18 December); section 8 says what its owner confirms.

## 1. The matrix

### Chips and screens

| Model id | Mac | Processor | Graphics (kernel family) | Video memory | Screen |
|---|---|---|---|---|---|
| PowerBook3,2 | Titanium, Jan 2001 | 400/500 MHz 7410 | Rage 128 Mobility M3 (aty128fb) | 8 MB | 15.2" 1152x768 |
| PowerBook3,3 | Titanium Gigabit, Oct 2001 | 550 MHz 7410, 667 MHz 7455 | Mobility Radeon M6 (RV100) | 16 MB | 15.2" 1152x768; VGA out |
| PowerBook3,4 | Titanium DVI, Apr 2002 | 667/800 MHz 7455 | Mobility Radeon 7500 (RV200) | 32 MB | 15.2" 1152x768; DVI (Radeon's own TMDS) |
| PowerBook3,5 | Titanium, Nov 2002 | 867 MHz/1 GHz 7455 | Mobility Radeon 9000 (RV250) | 32/64 MB | 15.2" 1280x854; DVI (own TMDS) |
| PowerBook6,1 | 12", Jan 2003 | 867 MHz 7455 | GeForce4 420 Go (NV17) | 32 MB | 12.1" 1024x768 |
| PowerBook6,2 | 12", Sep 2003 (Dylan's) | 1 GHz 7447A | GeForce FX Go5200 (NV34) | 32 MB | 12.1" 1024x768 |
| PowerBook6,4 | 12", Apr 2004 | 1.33 GHz 7447 | GeForce FX Go5200 (NV34) | 32 MB | 12.1" 1024x768 |
| PowerBook6,8 | 12", Jan 2005 (Retro Mike's) | 1.5 GHz 7447A | GeForce FX Go5200 (NV34) | 64 MB | 12.1" 1024x768 |
| PowerBook5,1 | 17", Jan 2003 | 1 GHz 7455 | GeForce4 440 Go (NV17) | 64 MB | 17" 1440x900 |
| PowerBook5,2 | 15", Sep 2003 | 1/1.25 GHz 7455 | Mobility Radeon 9600 (RV350) | 64 MB | 15.2" 1280x854; DVI (SiI164) |
| PowerBook5,3 | 17", Sep 2003 | 1.33 GHz 7455 | Mobility Radeon 9600 (RV350) | 64 MB | 17" 1440x900; DVI (SiI164) |
| PowerBook5,4 | 15", Apr 2004 (Hughmac's, by his "2004" †) | 1.33/1.5 GHz 7447 | Mobility Radeon 9700 (RV350) | 64 MB | 15.2" 1280x854; DVI (SiI164) |
| PowerBook5,5 | 17", Apr 2004 | 1.5 GHz 7447 | Mobility Radeon 9700 (RV350) | 64 MB | 17" 1440x900; DVI (SiI164) |
| PowerBook5,6 | 15", Jan 2005 | 1.5/1.67 GHz 7447A | Mobility Radeon 9700 (RV350) | 64/128 MB | 15.2" 1280x854; DVI |
| PowerBook5,7 | 17", Jan 2005 | 1.67 GHz 7447A | Mobility Radeon 9700 (RV350) | 128 MB | 17" 1440x900; DVI (dual link) |
| PowerBook5,8 | 15" hi-res, Oct 2005 | 1.67 GHz 7447A | Mobility Radeon 9700 (RV350) | 128 MB | 15.2" 1440x960; DVI (dual link) |
| PowerBook5,9 | 17" hi-res, Oct 2005 | 1.67 GHz 7447A | Mobility Radeon 9700 (RV350) | 128 MB | 17" 1680x1050; DVI (dual link) |
| PowerBook6,3 | iBook G4, Oct 2003 | 800/933 MHz 7455 | Mobility Radeon 9200 (RV280) | 32 MB | 12.1"/14.1" 1024x768; VGA out |
| PowerBook6,5 | iBook G4, 2004 (axizhe's 14") | 1-1.33 GHz 7447(A) | Mobility Radeon 9200 (RV280) | 32 MB | 12.1"/14.1" 1024x768; VGA out |
| PowerBook6,7 | iBook G4, Jul 2005 | 1.33/1.42 GHz 7447A | Mobility Radeon 9550 (RV350) | 32 MB | 12.1"/14.1" 1024x768; VGA out |
| PowerMac10,1 | Mac mini, Jan 2005 (ervus'; the Help mini) | 1.25/1.42 GHz 7447A | Radeon 9200 (RV280) | 32 MB | DVI-I: digital through the Radeon's own TMDS, VGA by adapter |
| PowerMac10,2 | Mac mini, late 2005 | 1.33/1.5 GHz 7447A | Radeon 9200 (RV280) | 64 MB | DVI-I: digital through an SiI164 |

Where the DVI column says SiI164 or dual link, that is the transmitter the kernel's table
assumes for the model (`radeon_get_legacy_connector_info_from_table`: Titanium 3,4 and 3,5
and the first mini "internal tmds", aluminium PowerBooks and the late mini "external tmds").

### Everything else

| Model id | Trackpad | Fan controller | Keyboard light | Sound | Wi-Fi | FireWire | Sleep in the kernel's table |
|---|---|---|---|---|---|---|---|
| PowerBook3,2 | ADB | none (PMU) † | no | snd-powermac † | original AirPort (Lucent): no driver | 400 | may sleep; aty128fb says it can wake |
| PowerBook3,3 | ADB | none (PMU) † | no | snd-powermac † | original AirPort: no driver | 400 | may sleep |
| PowerBook3,4 | ADB | none (PMU) † | no | snd-powermac (TAS) † | original AirPort: no driver | 400 | may sleep |
| PowerBook3,5 | ADB | none (PMU) † | no | snd-powermac (TAS) † | original AirPort: no driver | 400 | may sleep |
| PowerBook6,1 | ADB | ADT746x † | no | snd-aoa tas (device-id 31) | AirPort Extreme (b43) | 400 | may sleep |
| PowerBook6,2 | ADB | ADT746x (working) | no | snd-powermac, TAS3004 (device-id 40) | AirPort Extreme BCM4306 (b43) | 400 | may sleep |
| PowerBook6,4 | ADB | ADT746x † | no | TAS3004 † | AirPort Extreme | 400 | may sleep |
| PowerBook6,8 | USB, appletouch (Fountain family) † | ADT746x † | no | snd-aoa tas (layout 72) | AirPort Extreme † | 400 | may sleep |
| PowerBook5,1 | ADB | ADT746x † | yes (LMU) | † | AirPort Extreme | 800 + 400 | **no**: not "may sleep" |
| PowerBook5,2 | ADB | ADT746x, two fans † | yes (LMU) | snd-aoa tas | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,3 | ADB | ADT746x, two fans † | yes (LMU) | † | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,4 | ADB | ADT746x, two fans † | yes (LMU) | snd-aoa tas (layout 51) | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,5 | ADB | ADT746x, two fans † | yes (LMU) | † | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,6 | USB, appletouch (Fountain) | ADT746x, two fans † | yes (LMU) | snd-aoa tas (layout 70) | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,7 | USB, appletouch (Fountain/Geyser 1, 17" sensors) | ADT746x, two fans † | yes (LMU) | snd-aoa onyx + topaz (64/65) | AirPort Extreme | 800 + 400 | may sleep |
| PowerBook5,8 | USB, appletouch (Geyser 2, 05ac:0214-0216) | ADT746x, two fans † | yes (LMU) | snd-aoa onyx + topaz (82) | AirPort Extreme | 800 + 400 | may sleep; no FireWire power control |
| PowerBook5,9 | USB, appletouch (Geyser 2) | ADT746x, two fans † | yes (LMU) | snd-aoa onyx + topaz (84) | AirPort Extreme | 800 + 400 | may sleep; no FireWire power control |
| PowerBook6,3 | ADB | ADT746x, one fan † | no | TAS † | AirPort Extreme (option) | 400 | may sleep |
| PowerBook6,5 | ADB | ADT746x, one fan † | no | snd-aoa tas (device-id 44) | AirPort Extreme (option) | 400 | may sleep |
| PowerBook6,7 | USB, appletouch (trackpad only, 05ac:030a/030b) † | ADT746x, one fan † | no | snd-aoa tas (layouts 80, 92) | AirPort Extreme | 400 | may sleep |
| PowerMac10,1 | none | † | no | snd-aoa toonie (layout 58) (working) | AirPort Extreme (option) | 400 | may sleep |
| PowerMac10,2 | none | † | no | snd-aoa toonie † | AirPort Extreme (option) | 400 | may sleep |

Notes on the columns:

- **Trackpad.** Every G4 laptop before 2005 has an ADB trackpad on the PMU (adbhid): to
  libinput a plain mouse, its tapping set inside the trackpad by pbbuttonsd (`TPMode`). The
  2005 models (PowerBook5,6 to 5,9, the 12-inch 6,8 and the iBook 6,7) have a USB one,
  driven by appletouch (built into G4 Linux's kernel). Their USB ids, from the kernel:
  05ac:020e/020f keyboard and trackpad (February 2005), 0214-0216 (October 2005),
  030a/030b a trackpad alone beside an ADB keyboard. Which 2005 model has which is †.
- **Fan controller.** therm_adt746x binds an ADT7460 (two fans) or ADT7467 (one) that Open
  Firmware describes with `hwsensor-params-version`; its own help text names the iBook G4
  and the aluminium PowerBooks. Whether the Titaniums and the mini have one is †: the
  Titaniums' fans are believed to be run by the PMU alone.
- **Keyboard light.** The 15- and 17-inch aluminium PowerBooks light their keyboard
  through the LMU (`lmu-controller` or `lmu-micro` on I2C), which pbbuttonsd drives through
  `/dev/i2c-*`: it needs the i2c-dev module, which nothing loaded. Patch 62 loads it as
  pbbuttonsd starts, only where Open Firmware describes an LMU.
- **Sound.** From snd-aoa's layout table, and g4-sound.initd for snd-powermac. The 12-inch
  6,2's TAS3004 is the one taken by snd-powermac.
- **Wi-Fi.** The Titaniums' original AirPort card (Lucent, 802.11b) has had no driver since
  Linux removed orinoco: a USB stick or Ethernet (00-powerbook6_2.config says so).
- **Sleep.** Every model but the first 17-inch is "may sleep" in the kernel's table, which
  becomes "can sleep" only when the graphics driver says it can bring the chip back
  (kernel/patches/sleep). The motion sensor (SENSORS_AMS) is in the 2005 models.

## 2. Trackpads

### What libinput does with each

| Trackpads | Driver | libinput sees | Tap to click | Scrolling | Typing pauses it |
|---|---|---|---|---|---|
| ADB (all before 2005) | adbhid | a mouse (relative) | inside the pad: pbbuttonsd `TPMode` (its own default, `drag`); System Settings sets it (patch 60) | none (one button, no scroll) | pbbuttonsd `NoTapTyping` (on with patch 61) |
| Fountain, Geyser 1 (Feb 2005) | appletouch | a touchpad (single position, finger count) | libinput `Tapping` (on, 20-g4-input.conf) | two fingers | libinput disable-while-typing, **if it knows the keyboard is built in** |
| Geyser 2 (Oct 2005) | appletouch | the same | the same | the same | the same |

Mac OS X's trackpad settings, for comparison: Clicking (tap) off by default, Dragging and
Drag Lock off, "Ignore accidental trackpad input" on, two-finger scrolling on (2005 pads),
no natural scrolling. G4 Linux turns tapping on (a choice made for the 12-inch) and
natural scrolling off.

**Proposal (patch 20, the 2005 models): pause the trackpad while typing.** libinput's
disable-while-typing pairs a trackpad only with a keyboard it knows is built in. Its own
quirk for Apple's internal keyboards matches by the name later Macs give it; appletouch's
pads are USB, which libinput takes for internal, but the 2005 PowerBooks' USB keyboard
(the same USB device, 05ac:020e/020f/0214-0216) matches nothing, so it counts as
external, and palms on the pad move the pointer and tap. `60-g4linux-trackpads.quirks`
marks those keyboards internal by their USB ids, and the ADB keyboard internal on the two
models that may pair it with a USB pad (PowerBook6,7 and 6,8, by `MatchDeviceTree`). It
is Mac OS X's "Ignore accidental trackpad input". Checked with libinput's own validator
(`libinput quirks validate`, in the build root): valid, and a broken file fails. Nothing
in it can match the 12-inch 6,2: it has no USB keyboard or pad, and the ADB sections are
limited to 6,7 and 6,8.

**The ADB pads (patches 60 and 61; they change the 12-inch 6,2, as decided on 18
December).** System Settings' "Tap to click" set libinput's property, which an ADB pad
doesn't have: on every pre-2005 G4 the switch was greyed out, and tapping was whatever
pbbuttonsd's `TPMode=drag` said (tap, and drag after a tap).
- **Patch 60:** where the kernel has an ADB mouse and pbbuttonsd says its trackpad isn't
  USB (`pbbcmd query SYSINFO TPMode NoTapTyping`), Settings and g4-settingsd read and set
  `TPMode` through pbbcmd: off is `notap` (0), on is `drag` (2, tap and drag, pbbuttonsd's
  own default and libinput's tapping's equal). Only a change is sent (tap, drag and drag
  lock all count as on), and nothing at all until someone has used the switch, so a Mac
  whose owner never touched it keeps pbbuttonsd's own. pbbuttonsd takes these from any
  user (it guards only what could give root); they last until it restarts, and
  g4-settingsd sets them again at each login. The pane's switch is usable on ADB pads, and
  its note says when taps are ignored while typing. Tested in the VM with a stand-in
  pbbcmd: scripts/tests/settings-adb-trackpad.sh 8/8 (HEAD's build fails the two changes).
- **Patch 61:** `NoTapTyping=true` in /etc/pbbuttonsd.cnf (g4-setup, at install and each
  update): pbbuttonsd turns tapping off at a key and back on when the pointer next moves,
  Mac OS X's "Ignore accidental trackpad input" for these pads.
- **To confirm on the 12-inch:** the switch turns tapping off and on at once; with it on,
  a tap still clicks and tap-and-drag still drags; after typing, a stray tap is ignored and
  the next pointer movement brings tapping back; nothing lags as keys are typed (each
  first key after a pause sends one ADB write to the trackpad).

### Retro Mike's jitter (12-inch 1.5 GHz, PowerBook6,8)

What he saw: the pointer "a bit jittery", a "dither" that came back after every start of G4
Linux, but not under Sorbet Leopard (Mac OS X 10.5) on the same Mac; worse since he had the
top case off (new fan, re-pasted CPU and GPU, an mSATA caddy). It ran hot ("it has really
exercised my replacement fan").

What the driver does (appletouch.c, 7.3.9): each report is two rows of capacitive sensors;
the driver keeps each sensor's change since the finger came down, counts fingers by the
humps above `threshold` (default 5, a module parameter writable at run time), and since
2014 (commit 739204bc, "implement sensor data smoothing", written on later MacBooks' pads)
computes the position from **every** sensor, smoothed, however little it reads. Before
2014 the sensors below the threshold were left out. The kernel's own notes on this driver
say the sensors "are very sensitive to heat, and will generate a lot of noise when the
temperature changes". So on a warm Fountain pad, sensors far from the finger that drift
a few counts now pull the position about, and as they come and go the pointer jitters;
a sensor that drifts past the threshold also adds a phantom finger, and the pointer jumps
or scrolls. Fountain and Geyser 1 also report a fuzz of 16 (the driver's table), which
libinput uses as its hysteresis (about 1.7 mm with libinput's size hint for Apple pads),
so the small wobble left is filtered: what gets through is the larger pull of the noise.

The fix, in order, all in a Help session with Mike (he has the Help app):
1. **Look, without changing anything:** `g4-report --facts` (the pad's USB id, whether it
   is Fountain, the driver's threshold, "17\" model detected" if noise fooled the size
   check); then `libinput debug-events --device /dev/input/eventN` while he holds a finger
   still and then moves slowly: jitter with one finger, or BTN_TOOL_DOUBLETAP flickering.
   `echo 1 > /sys/module/appletouch/parameters/debug` logs invalid samples.
2. **The threshold, live:** `echo 7 > /sys/module/appletouch/parameters/threshold`, then 9.
   This removes phantom fingers but, today, not the pull on the position.
3. **The kernel patch to test** (kernel/patches/to-test/0012, patch 21): sensors below the
   threshold left out of the position on the Geyser 1/2-handled pads (all the G4 ones;
   the MacBooks' Geyser 3/4 untouched). Compiled against 7.3.9 with G4 Linux's
   configuration, warnings on. Then step 2 again, cold and after half an hour's work.
4. **Keep what works** for his Mac: `appletouch.threshold=N` on the kernel's command line
   (appletouch is built in, so modprobe.d can't set it): GRUB_CMDLINE_LINUX in
   /etc/default/grub, then grub-mkconfig. If several 2005 Macs settle on the same value,
   it goes into the kernel's command line for them all.
5. If none of that helps, it is the pad's hardware (its flex cable seated or grounded
   differently since the top case came off): the same drift would show in `debug` output
   with no finger on the pad.

### Feel: pointer speed

libinput has no resolution for appletouch, so it uses its quirk's size hint for USB Apple
pads (104 x 75 mm) on every model, though the 12-inch's pad is smaller and the 17-inch's
reports more sensors: the pointer speed differs between them. `libinput measure
touchpad-size` (in the build root's libinput tools) on each 2005 model gives the real
size for a per-model `AttrSizeHint` (a later addition to the same quirks file, by
`MatchDeviceTree`). The ADB pads are relative mice: libinput's adaptive acceleration at
System Settings' speed; nothing per model.

## 3. Fans and temperatures

### What the driver does (therm_adt746x.c, 7.3.9)

- It takes the fans over from the chip at once ("force manual control to start the fan
  quieter"): fans off below the limits, then from `fan_speed` (64 of 255) at a sensor's
  limit, plus 27 for each further degree, so full speed about 8°C over. It looks at the first sensor
  (sensor1, usually the CPU) and then the second (sensor2); the chip's own sensor only for
  its last resort. Its limits: sensor1 50°C, sensor2 70°C.
- It writes the chip's last-resort (THERM) limits too: 65°C for sensor1, 80°C for the
  others ("set sensor1 limit higher to avoid powerdowns"), where Open Firmware had set
  higher ones ("Lowering max temperatures from 73, 80, 109 to 70, 50, 70" on one Mac in the
  driver's history; G4 Linux's modules-load.conf notes 80°C CPU and 109°C GPU on the
  12-inch 6,2).
- `limit_adjust` (writable at run time, /sys/devices/platform/temperatures/limit_adjust)
  moves all of its limits, the chip's with them, by N degrees. On unload it puts Open
  Firmware's limits back and returns the chip to its own automatic control.

### What Mac OS X did

No Apple document gives the numbers, and a search found no Darwin source for the
PowerBooks' fan control. What there is:
- The driver's author (Colin Leroy, 2004): Mac OS X starts the fans "same as us (+/- 4
  degrees)".
- A 12-inch 1.5 GHz (PowerBook6,8) owner, 2007: "without the therm_adt746x module, fan
  management seems to be exactly like under OS X": that is, Mac OS X leaves the chip as
  Open Firmware set it up. Under Mac OS X his CPU topped out at about 69°C; under Linux
  without the module, 76°C; and "when the CPU temp stays above 70-72 Celsius for some time
  the Powerbook just stops hard".
- A 15-inch 1.67 GHz owner with iStat Menus, under Mac OS X: fans at 0 rpm "until my
  computer gets to 60 C", then both fast, off again at about 40°C ("all or nothing").
- Hughmac (our tester), with G4FanControl on a 15-inch 1.5 GHz: "The Apple default temps
  for the fans to fully kick in": 75°C CPU underside, 76°C CPU top, 82°C power supply.
- On the 15- and 17-inch the two "fans" are the left and right exhaust, and the sensor the
  driver calls the GPU's is the power supply's or the north bridge's (debian-powerpc,
  2004); the iBooks have one fan.

So on the 15-inch Linux starts the fans about 10°C sooner than Mac OS X and has them at
full speed about 17°C sooner: noisier, never hotter.

### Per model

| Models | Driver's own | Proposal (patch 30) | Why |
|---|---|---|---|
| 15" and 17" aluminium, Radeon (PowerBook5,2-5,9) | fans from 50°C, full at 58°C; chip's last-resort limits 65°C (CPU sensor), 80°C (its own), 80°C (second sensor) | `limit_adjust` +5: fans from 55°C, full at 63°C; chip's 70, 85 and 85°C | halfway to Mac OS X's 60°C start, with the chip's CPU limit still under Open Firmware's 80°C. +10 would match Mac OS X's start but put the chip's own-sensor limit at 90°C against 73°C, so not until a tester's Mac shows Apple's settings |
| 17" GeForce (PowerBook5,1) | as above | none yet | its controller is †; no data |
| 12" (PowerBook6,x) | as above | none | the 6,8 has been seen to stop outright at 70-72°C sustained: it gets no less cooling. The 6,2 stays exactly as it is |
| iBook G4 (PowerBook6,3-6,7) | as above | none yet | no data; one fan |
| Mac mini, Titaniums | (no controller †) | none | |

The patch is a small script, `/usr/libexec/g4linux/g4-thermal`, run first by the g4-power
service: it writes `limit_adjust` for the models in its table and does nothing on the
others (for the 6,2 it exits before touching anything; tested with a pretend sysfs:
6,2, 6,8, 5,1 and the mini untouched, 5,4 and 5,9 at 5, an override file, a bad value,
and no controller). `/etc/g4linux/fans` (LIMIT_ADJUST=N) sets it for one Mac.

**To settle it, from a tester's 15- or 17-inch** (section 7): the kernel's "Lowering max
temperatures from ..." line (Open Firmware's limits), and with i2c-dev loaded,
`g4-report --facts` reads the chip's own automatic settings, which the driver never
changes: Tmin (registers 0x67-0x69, the temperature each fan starts at), the ranges
(0x5f-0x61), the minimum duty (0x64-0x66). Those are Apple's numbers; `limit_adjust` is
then set so that the driver starts where Tmin says.

## 4. The Mac mini's DVI screen

### What is known

- ervus (MacRumors, 14 December): on a Mac mini G4, booted from a USB stick, "after the OF
  boot command ... I just get a blank screen"; "seems fine with a VGA cable (instead of
  DVI)". Model (10,1 or 10,2) and screen not yet known.
- The mini in the Help session of 15 December (PowerMac10,1, a 7448 upgrade) drove a Dell
  at 1920x1080 through Apple's DVI-to-VGA adapter: the EDID was read over the port's DDC
  lines, so the connector is found and its monitor detected.
- The kernel (radeon_combios.c) has a connector table for each mini: PowerMac10,1 is "mini
  internal tmds" (table 7: DVI-I-1 with DFP1 on the RV280's own TMDS transmitter and CRT2
  on the TV DAC, DDC on GPIO 0x6c; an S-video connector on the same TV DAC), PowerMac10,2
  "mini external tmds" (table 6: DFP2 through an SiI164 on the DVO port, set up by radeon
  over I2C).
- A Mac's Radeon has no PC BIOS ("No TMDS info found in BIOS"), so radeon programs the
  internal transmitter's PLL from `default_tmds_pll[]`, a PC card's values. radeonfb, which
  drove these Macs before KMS, never wrote that register: Open Firmware's setting stayed.
  In 2007, X's radeon driver also left a mini's DVI dark, and the cure then was to let the
  framebuffer driver set the mode (debian-powerpc).
- DVI-I: radeon decides digital or analog from the EDID's digital bit; with no EDID it
  tries the analog side by load detection. `video=DVI-I-1:D` forces the digital side on
  (radeon_dvi_force: DRM_FORCE_ON_DIGITAL); `radeon.tv=0` removes the S-video connector
  that shares the analog converter.

### What to do

1. **Today, for ervus:** GRUB's Graphics menu, "Safe graphics": Open Firmware's own
   picture on the DVI screen (no 3D, no effects).
2. **Patch 10 (boot menu):** a "Mac mini: a DVI screen that stays dark" entry in the CD's
   Graphics submenu, and on installed Macs only when the model is PowerMac10,x
   (41_g4linux): `video=DVI-I-1:D radeon.tv=0`. It cures the case where the digital
   screen isn't recognised. graphics-modes.sh extended: 21 of 21 pass, including the mini's
   fourth entry and the 12-inch's submenu identical to before.
3. **Patch 11 (kernel, to test):** when Open Firmware has the internal transmitter running
   as radeon starts (a digital screen on DVI at the chime), keep its PLL setting for every
   clock, as radeonfb did. Only Macs whose digital output is the Radeon's own transmitter:
   the 10,1, the DVI Titaniums. Compiled against 7.3.9, warnings on.
4. **In a Help session with the mini and a digital screen** (over the network, so a dark
   screen doesn't matter; X stopped first so nothing loses its screen):
   - start with Safe graphics; `g4-report --facts` reads the Radeon's display registers
     as Open Firmware left them (FP_GEN_CNTL, TMDS_PLL_CNTL, TMDS_TRANSMITTER_CNTL,
     FP2_GEN_CNTL, ...), the device tree's own EDID and display-type, and the model;
   - `modprobe radeon` and read the same again, with `dmesg` (Connector Table, DFP1 or
     DFP2), `/sys/class/drm/card0-DVI-I-1/{status,modes,edid}`;
   - `modprobe -r radeon`, then `modprobe radeon` with each of: nothing (baseline);
     `connector_table=6` on a 10,1 (in case it has the external transmitter);
     the patched kernel's module; and with `video=DVI-I-1:1280x1024@60D` if the screen's
     preferred mode is a high clock the internal transmitter can't reach.
   - whichever gives a picture becomes the mini's default: a kernel patch, or a model-gated
     argument in 41_g4linux and the CD's default entry.

## 5. Graphics, chip by chip

What `branding/system/g4-graphics` picks (read from the script, and its tests), and what
the compositor's memory budget allows at each model's own screen (g4-compositor.c: all
effects when 6 screens' worth fits in 85% of video memory, light ones at 5, none below).

| Chip (models) | Kernel driver | X driver | 3D | Effects at the built-in screen | Effects default: today, proposed |
|---|---|---|---|---|---|
| Rage 128 M3 (3,2) | aty128fb | fbdev on /dev/fb0 | software only | none: 8 MB, and the compositor stops on a software renderer | off; stays off |
| Radeon M6 RV100 (3,3) | radeon | radeon, DRI2 | Mesa Amber r100 | none: 16 MB at 1152x768 | off; stays off |
| Radeon 7500 RV200 (3,4) | radeon | radeon, DRI2 | Amber r100 | all (32 MB; needs 20) | off; off until a tester |
| Radeon 9000 RV250 (3,5) | radeon | radeon, DRI2 | Amber r200 | all (32 MB; needs 25 at 1280x854) | off; off until a tester |
| GeForce4 420/440 Go NV17 (6,1; 5,1) | nouveau | nouveau, DRI2 | Amber nouveau_vieux | all | off; off until a tester |
| GeForce FX Go5200 NV34 (6,2; 6,4; 6,8) | nouveau | nouveau, DRI3, no page flips | today's Mesa nv30 | all | on (proven on 6,2; gpu_proven's 10de:03xx already turns it on for the 6,4 and 6,8) |
| Radeon 9200 RV280 (iBook 6,3, 6,5) | radeon | radeon, DRI2 | Amber r200 | all (32 MB; needs 18) | off; on once measured (radeon-compositing.md predicts it fits) |
| Radeon 9200 RV280 (mini 10,1, 10,2) | radeon | radeon, DRI2 | Amber r200 | 32 MB: all to 1152x864, light to 1280x1024, none at 1680x1050 or 1920x1080; 64 MB: all at 1920x1080 | off; the compositor already stops itself where it can't fit |
| Radeon 9600/9700 RV350 (5,2-5,9) | radeon | radeon (EXA), DRI3 | today's Mesa r300 | all (64/128 MB) | off; on once one has run the effects at 30 fps (add RV350 to gpu_proven) |
| Radeon 9550 RV350 (iBook 6,7) | radeon | radeon, DRI3 | today's Mesa r300 | all (32 MB; needs 18) | off; with the other RV350s |

- **The Titanium with the Rage 128 already runs uncomposited on the safe 2D driver**:
  aty128fb is built in, g4-graphics maps it to fbdev on /dev/fb0 (graphics-detect.sh tests
  it), gpu_proven trusts only the GeForce FX so g4-session doesn't start the compositor,
  and if Smooth Effects is turned on by hand, g4-compositor exits on a software renderer
  ("no OpenGL hardware"). Nothing to change. xf86-video-r128 (2D acceleration, in the build
  root) could be tried later on a tester's Titanium; fbdev stays the default.
- **Patch 40 (every Radeon before the 9500): the family from the PCI id.** g4-graphics
  learns a Radeon's family from the kernel's "initializing kernel modesetting" line. If
  that line has left the kernel's log, an RV280 got today's Mesa (no driver for it:
  software drawing). The patch falls back to the PCI id (drm_pciids.h's R100-RS300 lists)
  for the radeon driver only. graphics-detect.sh extended: 14 of 14 with the patch; HEAD
  fails the two new no-log-line Radeon cases; the 12-inch's cases are unchanged.
- **AGP.** Every Radeon runs `radeon.agpmode=-1` (PCI GART). radeon-compositing.md's plan
  stands: try `agpmode=4`, 2, 1 on an RV280 and an RV350 tester's Mac, per model, never for
  everyone at once.

## 6. Starting up: Boot ROM 4.8.7f1 (the iBook G4 fix)

axizhe's iBook G4 14" 1.33 GHz (PowerBook6,5) stops in Open Firmware before Linux:
"Invalid memory access at %SRR0: 00100b04" (photo in GitHub discussion #2). The staged
patch (forge/portage/patches-proposed/sys-boot/grub/macrisc-no-low-claim.patch) sets
GRUB's existing `GRUB_IEEE1275_FLAG_NO_PRE1_5M_CLAIM` (made for QEMU's pSeries firmware)
on every MacRISC machine, so GRUB claims nothing below 1.5 MiB.

**Tested in the emulated G4** (QEMU 10.0 mac99, OpenBIOS: a MacRISC machine to GRUB, so it
takes the patched branch), GRUB 2.16 cross-built twice outside the build root, with G4
Linux's existing ppc32-kernel-start.patch, and once with the staged patch as well; each
made into a CD with grub-mkrescue holding 2026.12.5's kernel and initramfs:

| | GRUB's heap at its menu (walked from `grub_mm_base`) | Linux |
|---|---|---|
| Without | 32 KiB after its image; **0x4000-0x1fffe0 (2031 KiB: the page at 0x100000 inside it)**; 30703 KiB at 0x22e240 | starts, initramfs runs |
| With | 32 KiB after its image; **0x180000-0x1fffe0 (511 KiB)**; 32223 KiB at 0x22e240 | starts, initramfs runs |

With 256 MB and 512 MB of memory (a small Titanium or iBook), the patched GRUB also
loaded both and Linux ran its initramfs ("Memory: 236912K/262144K available", "Run
/init as init process").

**Safe for every model:** the flag only removes 0 to 1.5 MiB from the memory GRUB may
claim for its heap and for the kernel and initramfs it loads (relocator.c); every G4 has at
least 128 MB above it, and GRUB's own image already sits at 2 MiB. The kernel copies itself
to 0 after GRUB has gone, as before. Only GRUB's start-up changes: on a Mac already
installed it changes nothing until GRUB is installed again (g4-install's grub-install; a
Tasman install, since Tasman is a fresh install only), and on the CD it is the CD's GRUB.
For the 12-inch 6,2 the difference is where GRUB keeps its heap: one CD start with Dylan
confirms it, the first time he tries a Tasman CD.

**Patch 00 moves it into the build** (forge/portage/patches/sys-boot/grub/), with the test
recorded in its header. Then: rebuild sys-boot/grub in the build root (the CD's
grub-mkrescue and the installer's grub-install both take it from there), and ask axizhe to
try the next test CD (a CD-R fits: Tasman's disc is under 700 MiB).

## 7. A Help session with a new model: ten minutes

Only with the coordinator arranging access and the owner watching. Nothing below changes
the Mac, except where it says so and the owner agrees.

| Minute | What | How |
|---|---|---|
| 0 | Hello, and what we'll do | `note info` in g4-remote; ask the model, the screen (and for a mini, DVI or VGA) |
| 0-2 | The facts | `g4-report --facts` (read only). Compare with this file's row; every † that it settles goes into the matrix |
| 2 | The full report | `g4-report --web` (the owner's Help app sends it), for the kernel log and X's log |
| 2-4 | Graphics | as the logged-in user (`su - USER -c 'DISPLAY=:0 glxinfo -B'`): `glxinfo -B` (renderer: r200, r300, nv30, nouveau_vieux; llvmpipe means no 3D); X's log for "DRI3 enabled"/AIGLX; `/etc/X11/xorg.conf.d/10-g4-graphics.conf`; the compositor's own "video memory ... effects need" line if it runs |
| 4-6 | Trackpad | ADB: ask about tapping (pbbuttonsd's `TPMode`). USB: `libinput debug-events` for 30 s with a still finger, a slow move, two fingers, and typing with a palm on the pad (does it pause?) |
| 6-8 | Fans | temperatures and fan speed idle (`/sys/devices/platform/temperatures/*`); with the owner's OK, `modprobe i2c-dev` (harmless; also lets pbbuttonsd reach the 15/17-inch keyboard light) and `g4-report --facts` again for the chip's own Tmin and limits; then a minute's load (`timeout 60 sh -c 'while :; do :; done'`) and the fan's start temperature |
| 8-9 | Keys, sound, light | brightness and volume keys; one short sound with the owner's OK; keyboard light keys (15/17-inch, after i2c-dev) |
| 9-10 | Network, sleep | `iwctl device list`, the b43 lines; `cat /sys/power/mem_sleep` (read only: no sleep tests in ten minutes, they can hang a Mac) |
| 10 | Thank you | `note found/fixed` for what we learnt; the facts go into this file |

Per family, also:
- **Mac mini:** section 4's DVI steps, if the owner has a digital screen and time.
- **Titanium:** confirm fbdev on aty128fb (3,2) or radeon with Amber (3,3-3,5); Wi-Fi by
  USB stick or Ethernet only; the 3,2 is the one model whose kernel may already offer
  "deep" sleep (aty128fb, built in, tells the platform it can wake): read
  `/sys/power/mem_sleep`, don't try it.
- **2005 models:** the trackpad's USB id; "17\" model detected" in dmesg on a 15-inch
  would be noise fooling the size check; the motion sensor (`ams`).
- **iBook G4 2004 (4.8.7f1):** the Boot ROM version (`BootROM-version` in the facts), and
  whether the CD started without the Open Firmware workaround.

`g4-report --facts` (patch 50) prints, read only: model and name, Open Firmware and Boot
ROM versions, processor, memory, cpufreq; the graphics chip (PCI and subsystem ids,
driver), the kernel's lines for the family, video memory and connector table; each DRM
connector (status, modes) and its EDID (screen name, digital or analog, preferred mode),
Open Firmware's own EDID and display-type; X's driver as g4-graphics wrote it; on a Radeon,
its display registers through the 64 KiB register aperture (mapped read only); input
devices, Apple USB ids, appletouch's parameters, the kernel's ADB and trackpad lines,
pbbuttonsd's trackpad settings, libinput's view; the fan controller's device-tree node
and sensor names, the driver's lines and sysfs values, and with i2c-dev loaded the chip's
own settings (SMBus byte reads only); the LMU, i2c-dev, the motion sensor; sound, Wi-Fi,
Ethernet, FireWire and Bluetooth lines; sleep states, the PMU's information and battery.
The same section opens the full report. Smoke-tested in the forge VM (a PC: everything
missing, no errors) and against a pretend 15-inch device tree (Boot ROM, fan node and
sensor names, an Open Firmware EDID decoded).

## 8. The patches

All in `out/models/patches/`. Patches 00 to 90 were made against 89e9e49 and are in
7e69f64; 60 to 62 and 69 (this file's update) are against 7e69f64. Each was checked with
`git apply --check` alone and all together.

| Patch | Models | What | 12-inch 6,2 | Tested |
|---|---|---|---|---|
| 00-every-mac-grub-no-low-claim | every Mac (fixes 4.8.7f1 iBooks) | GRUB's low-claim patch from patches-proposed into the build | GRUB's heap moves above 1.5 MiB on a CD start; installed GRUB unchanged until reinstalled | QEMU A/B (section 6) |
| 10-mac-mini-dvi-boot-menu | Mac mini | Graphics menu entry for a dark DVI screen; CD and (mini only) installed | the same three entries (tested) | graphics-modes.sh 21/21 |
| 11-mac-mini-dvi-kernel-tmds-pll | Mac mini 10,1, DVI Titaniums | kernel/patches/to-test/0011: Open Firmware's TMDS PLL kept | untouched (nouveau) | compiles (W=1) |
| 20-usb-trackpads-2005-libinput | 5,6-5,9, 6,7, 6,8 | libinput quirks: their keyboard is built in, so typing pauses the pad | no device can match | libinput quirks validate |
| 21-usb-trackpads-2005-kernel-noise-gate | 5,6-5,9, 6,7, 6,8 | kernel/patches/to-test/0012: quiet sensors out of the position | untouched (ADB) | compiles (W=1) |
| 30-fans-aluminium-15-17 | 5,2-5,9 | g4-thermal: limit_adjust +5 at g4-power's start | the script exits at once | pretend-sysfs cases |
| 40-radeon-family-from-pci-id | every Radeon before the 9500 | g4-graphics' fallback to the PCI id | runs only for radeon | graphics-detect.sh 14/14 (HEAD 12/14) |
| 50-g4-report-model-facts | every Mac | g4-report --facts, and the section in every report | a longer report; nothing changed | VM and pretend device tree |
| 90-plan-27-status | (plan) | the plan's rows for trackpads, fans, mini DVI, and the Boot ROM row | | |
| 60-adb-trackpads-tap-to-click | every pre-2005 laptop (ADB trackpad) | System Settings' Tap to click through pbbuttonsd (pbbcmd) | **changes it** (only once the switch is used); confirm | VM: settings-adb-trackpad.sh 8/8, HEAD 6/8; builds without warnings; the pane itself not seen (its window would not map on a bare Xvfb) |
| 61-adb-trackpads-no-taps-while-typing | every pre-2005 laptop | NoTapTyping=true in pbbuttonsd.cnf | **changes it**; confirm the feel | the edit on the build root's own pbbuttonsd.cnf |
| 62-keyboard-light-i2c-dev | 15" and 17" aluminium (where Open Firmware has an LMU) | /etc/conf.d/pbbuttonsd loads i2c-dev before pbbuttonsd starts | nothing loaded (no LMU), tested | pretend device trees: lmu-controller, lmu-micro, a 12-inch's, none |

Patches 20 and 30 added a line each to the branding ebuild (branding-14 in 7e69f64).
Patch 62 adds pbbuttonsd.confd to branding-14's list: bump it to branding-15. Patch 60
changes System Settings and g4-settingsd: bump g4linux/settings.
Patches 11 and 21 each add a paragraph to kernel/patches/to-test/README (21 at its top, 11
at its end), so they apply in either order. Kernel patches are GPL-2.0-only,
everything else GPL-2.0-or-later.

## 9. What needs a tester

| Who | Model | What for |
|---|---|---|
| Retro Mike | PowerBook6,8 (12" 1.5 GHz) | trackpad jitter (section 2: look, threshold live, then the to-test kernel); the pad's USB id; its fan chip and Open Firmware's limits (he runs hot: no change proposed for the 12-inch until seen); sleep hang on lid close (already known: lid blanks the screen now) |
| ervus | Mac mini (10,1 or 10,2) | DVI on a digital screen: section 4, step by step; Safe graphics meanwhile |
| Hughmac | 15" ("2004": PowerBook5,4 †; his 2014 fan readings were on a 1.5 GHz A1106) | the fan chip's Apple settings (Tmin) and Open Firmware's limits, to settle the +5; the RV350's effects at 30 fps (to add it to gpu_proven); DRI3 on EXA ("DRI3 enabled", renderer r300); keyboard light with i2c-dev loaded. His dual boot (GRUB offered no Leopard on 2026.12.4) is answered by 3d009b5 (an Open Firmware menu before GRUB: press X for Mac OS X): a fresh Tasman install on his dual-boot disk confirms it |
| axizhe | PowerBook6,5 (iBook G4 14", Boot ROM 4.8.7f1) | the next test CD with patch 00 starts without the Open Firmware workaround |
| Smithwick's | iBook G4 2004 (installed) | Boot ROM version (did it need the workaround?); RV280 effects at 1024x768 |
| anyone | Titanium, 17-inch, 2005 15", iBook mid 2005, late mini | the † cells, by `g4-report --facts` in ten minutes |
| Dylan | PowerBook6,2 | one start from a Tasman test CD with patch 00 (GRUB's heap moved); patches 60 and 61 on his trackpad (section 2's list); that i2c-dev stays unloaded (`lsmod`) |

Decided on 18 December, as a Mac does it, and now patches 60 to 62: System Settings' Tap
to click on ADB trackpads through pbbuttonsd; taps ignored while typing on them; and i2c-dev
loaded where Open Firmware has an LMU, so pbbuttonsd's keyboard light and ambient light
work on the 15- and 17-inch (a tester's 15- or 17-inch confirms the light keys; on the
October 2005 models pbbuttonsd reads the ambient light from the PMU instead).

## Sources

- Linux 7.3.9 source, as above; kernel commits 739204bc9577 (appletouch smoothing),
  703e148875c8 (appletouch fuzz), 05e882f89003 (finger detection), 1496e89ae2a0 and
  0512a9a8e277 (therm_adt746x PWM invert), d20c507f28db (sensor locations);
  Documentation/input/devices/appletouch.rst ("Fuzz problems").
- libinput 1.31.3: evdev-mt-touchpad.c (tp_init_hysteresis, tp_want_dwt, evdev_tag_touchpad),
  quirks/50-system-apple.quirks, quirks.c (MatchDeviceTree); pbbuttonsd 0.8.1a
  (module_pmac.c: TPMode, LMU through i2c-dev).
- GRUB 2.16: grub-core/kern/ieee1275/cmain.c, init.c, lib/ieee1275/relocator.c.
- debian-powerpc: 2004/10 msg00417 (Colin Leroy, Michael Schmitz: fans), 2004/09 msg00401
  (exhaust fans, sensor placement), 2005/04 msg00581, 2007/05 msg00174 (12" 1.5 GHz, fans
  without the module), 2007/09 msg00119 (Mac mini DVI and X's radeon driver), 2015/05
  msg00073 (a mini's "Connector Table: 7 (mini internal tmds)").
- MacRumors: G4 Linux's thread (ervus, Retro Mike, Hughmac, Smithwick's), "PowerBook G4 15"
  getting hot" (iStat, fans from 60°C), "PowerBook G4 slow fans" (Hughmac's G4FanControl
  readings).
- GitHub discussion #2 (axizhe's iBook G4: the Open Firmware error).
