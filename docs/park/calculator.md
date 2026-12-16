# Calculator (apps/calculator, g4-calculator): parked 2026-12-17

## Done and verified
- Source: apps/calculator/{calculator.h, number.c, engine.c, window.c, tape.c, main.c, Makefile, g4-calculator.desktop}.
  It follows Pictures' layout: GtkApplication org.g4linux.Calculator (single instance; G4_CALCULATOR_NO_UNIQUE turns that off),
  WM_CLASS ("g4-calculator", "Calculator") (checked with xprop), and --help, --version, --self-test, --basic/--scientific/--programmer.
- Sums are in _Decimal128. Display formatting is written here: 16 significant digits, whole numbers exact up to 20 digits, e-notation past that.
  Transcendental functions run in long double and are rounded back to 18 digits. In degrees, right angles are exact.
- Modes: Basic, Scientific (the Catalina layout; 2nd gives inverses, yˣ, 2ˣ, log_y, log₂; Rad/Deg key with a "Rad" note; memory with an "M" note; brackets),
  Programmer (Hex/Dec/Oct, 8/16/32/64 bits, Signed, AND OR NOR XOR NOT 2's, << >> X<<Y X>>Y, RoL RoR, byte and word flip, mod, FF and 00,
  and a 64-bit view where clicking a bit flips it).
- Look: dark like Catalina (colours sampled from out/reference/catalina): orange operation column, the waiting operation lit white,
  AC/C, thin DejaVu Sans ExtraLight digits that shrink to fit, and an in-window dark menu bar: File/Edit/View/Window.
  There is also a right-click menu on the display. The window can't be resized; mode, angles, tape, separators, base, bits and signed are saved in ~/.config/g4linux/calculator.conf.
- Paper tape window: Clear, Save As… (text) and Print… (GtkPrintOperation). Ctrl-T toggles it. Saving and PDF export are verified through the test hook.
- Keyboard: digits, . , + - * x / = Return Backspace Esc c % ^ ( ) n ! e p s l r q, and in Programmer & | ~ < > and a–f in hex.
  Ctrl/Super-C, -V, -T, -1/2/3, -P, -Shift-S and -W also work. Copy gives "2469" with no separators; pasting "  -3,000.25 " works.
- `--self-test`: all 60 engine checks pass in the x86-64 VM **and** on PPC in the build root (big-endian, IBM long double).
  They include 0.1+0.2=0.3, 0.1+0.2−0.3=0, 2^64 exact, sin 30°=0.5, 1÷0 Error, 0÷0 Not a number, programmer FF→255, 8-bit wrap, NOT, bit flip and byte flip.
- Build root: warning-free with -O2 -mcpu=7450 -maltivec -mabi=altivec (overlay/.shchk/utils/calculator/{sync.sh,build.sh}).
  The VM build is warning-free with -Wall -Wextra too.
- Ebuild: overlay/g4linux/calculator/{calculator-1.ebuild, metadata.xml, Manifest}.
  `ebuild clean test install` in the build root installs /usr/bin/g4-calculator and the .desktop file, and src_test runs the self-test.
  Nothing was merged. The Manifest was written by overlay/.shchk/utils/calculator/packtest.sh from the final sources.
- Through xdotool in the VM with g4-wm: typed sums, mouse clicks on 2nd, Rad and the bits, mode switches, copy and paste, the tape, and the menus.
- Screenshots in out/utils/: calculator-basic, -scientific, -scientific-2nd, -programmer, -tape, -tape-printed (the PDF), -menu, -pending,
  -paste, -sin30, -sum, -bracket-result, -prog-ff-dec.

## In progress
- Last change: the window moves back on screen after growing for Scientific/Programmer (keep_on_screen in window.c).
  It builds warning-free in the VM and on PPC. Checked afterwards: in out/utils/calculator-tape.png (retaken after the fix) Scientific sits wholly on a 1024-wide screen with the tape beside it.
- The menu-colour fix (labels in the dropdowns were near-white) is verified in calculator-menu.png.

## Next steps
1. Done: out/utils/calculator-tape.png shows Scientific wholly on screen with the tape beside it.
   To re-take it: `bin/forge run sh -c 'G4_CALCULATOR_TEST="mode:1 keys:2{pow}64= tape" overlay/.shchk/utils/vm/run.sh calculator start; sleep 4; overlay/.shchk/utils/calculator/vm.sh shot tape Calculator "Paper Tape"'`
2. Optional: View › Decimal Places (not done; the brief had a "?").
3. Optional: g4-wm could draw a dark frame for dark windows. GTK overwrites _GTK_THEME_VARIANT, so a hint from the app doesn't stick.
4. After any source change: overlay/.shchk/utils/calculator/sync.sh, then `bin/forge br .../utils/calculator/build.sh`, then `bin/forge run overlay/.shchk/utils/calculator/packtest.sh` (it rewrites the Manifest).

## Integration still needed (not applied)
- forge/overlay.sh, after the pictures line: `pack g4linux/calculator "g4-calculator-@PV@.tar.gz" "$ROOT/apps" calculator`
- shell/menu.conf [Writing and Pictures]: `Calculator=g4-run apps galculator` → `Calculator=g4-calculator`
- shell/store.conf [Calculator]: `package=g4linux/calculator`, `blurb=G4 Linux's own: basic, scientific or for programmers, with a paper tape, and sums done in decimal so 0.1 + 0.2 is 0.3.`, `icon=g4-calculator`, `open=g4-calculator` (category stays Writing and Pictures)
- branding/desktop/applications/Calculator.desktop: `Exec=g4-run apps galculator` → `Exec=g4-calculator` (Icon=g4-calculator already)
- overlay/g4linux/desktop/desktop-4.ebuild RDEPEND: add `g4linux/calculator`. overlay/g4linux/apps/apps-4.ebuild: drop `sci-calculators/galculator` (bump revisions as the project does).
- scripts/tests/apps-smoke.sh: `calculator|galculator|galculator|60` → `calculator|g4-calculator|g4-calculator|60`
- Build-root packages: none beyond gtk+:3, inter and dejavu (all present).
