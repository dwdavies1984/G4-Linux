# The stand-alone G4 theme and the fast Light/Dark switch (speed), 2026-12-17: done, not committed

## What changed
- **branding/desktop/theme/gtk-3.0/widgets.css** (new, generated): GTK 3.24.52's Adwaita widget rules
  (byte-identical in the VM's 3.24.49), trimmed to what G4 Linux uses: 103 KB instead of 172 KB. base.css imports
  it instead of GTK's resource, so the theme stands alone. Made by **scripts/theme/trim-adwaita.py** (new):
  `trim-adwaita.py gtk-contained.css 3.24.52 branding/desktop/theme/gtk-3.0/base.css`; its docstring lists what
  is left out (unused widget families, most :backdrop rules, declarations base.css always sets again) and why.
- **base.css**: imports widgets.css; spin buttons stay flat behind.
- **libg4-appearance** (apps/settings/appearance-module.c, new; built and installed by the settings package to
  /usr/lib*/gtk-3.0/modules): a GTK 3 module g4-settingsd names in Gtk/Modules, so every GTK 3 program loads it.
  At a Light/Dark/accent switch g4-settingsd keeps the theme's name (so no program reads its theme again),
  rewrites the theme's files in place (for programs started later) and says the new colours in Gtk/ColorScheme
  (GTK ignores it since 3.8): the module lays those ~2 kB of colours over the theme at
  GTK_STYLE_PROVIDER_PRIORITY_SETTINGS + 1 (GTK 3 puts the theme at the settings' priority). Without the module
  installed, g4-settingsd switches theme names as before. `G4_APPEARANCE_DEBUG=1` makes it say what it does.
- **apps/settings**: appearance.c `appearance_colours_css()`; settingsd.c the module mode (Gtk/Modules with the
  person's own gtk-modules after it, Gtk/ColorScheme); Makefile builds and installs the module (LIBDIR).
- **Apps**: Disk Utility, Files, Mail and Text also redraw their own drawn parts on `notify::gtk-color-scheme`.
  Fallback colours (`g4_colour_fallback()`, the theme's colors-light.css at the lowest priority) in Music, Text,
  Terminal, Calculator, Disk Utility, Activity Monitor, Mail, Settings, and now Files and Pictures.
- **Ebuilds**: branding-11 LICENSE adds LGPL-2.1+ (widgets.css); settings-1 passes LIBDIR="/usr/$(get_libdir)"
  to build and install, so the module lands where GTK looks and g4-settingsd looks for it.
- Builds: all warning-free natively and for PowerPC (the twelve apps, g4-settingsd and the module).

## Looks (pixel-diffed, out/speed/looks/{before,final,diff-final}; out/speed/switch)
- 58 scenes, before against the final theme: identical except Activity Monitor's live list, Files' free-space
  figure, the factory's pulsing bar and a slider's state, and the factory behind GTK's colour chooser (the old
  theme's Adwaita light leftovers in Dark there, now dark).
- Each app switched while open (to Dark, Dark/orange, Light/green) against the same started fresh: identical,
  but Activity Monitor (live) and System Settings (its General pane shows what it read when shown).
- A switch reads no theme: Text, traced across two switches, opened widgets.css and base.css 0 times.

## Measured
Theme read (best of 7): stand-in (qemu 7447A, one core) 192 -> 126 ms (-34%); natively 15 -> 11 ms.

Start-up, fully drawn, themes in turn (5 each, medians): natively 1.85 -> 1.79 s for all twelve (-3%);
stand-in 29.1 -> 28.0 s (-4%, ~90 ms a program; per program -15%..+8%, within the stand-in's noise).
The module's own start-up cost, natively, with/without in turn: +4 ms median (-5..+11), i.e. noise.

| Light/Dark switch: all windows repainted (first repaint) | Native before | after (trim) | final (module) | Stand-in before | after (trim) | final (module) |
|---|---|---|---|---|---|---|
| Text open | 95 ms (46) | 88 ms (40) | 77 ms (29) | 592 ms (295) | 531 ms (240) | 364 ms (94) |
| Files, Mail, Text, Settings open | 95 ms (54) | 93 ms (50) | 76 ms (36) | 1855 ms (1516) | 1594 ms (1258) | 904 ms (602) |

Stand-in four-app "before/after" are 8 and 6 samples (a harness bug, now fixed, lost Files' window); the
module's are 10 (861-1009 ms). Text alone is mostly Text re-colouring its text (first repaint at 94 ms).

## Next
- Measure on the PowerBook (scripts/perf): the stand-in is shared and noisy, and the PowerBook parses CSS
  slower than it, so the start-up gain there should be larger (Adwaita was 212-513 ms of each start).
- Further start-up cuts would need a per-widget check of which rules ever take effect (GtkStyleContext
  sections), not pattern trimming: base.css overrides most of Adwaita through other selectors.
- GTK 2 programs read Gtk/Modules too and will say once that they can't find g4-appearance: harmless.
