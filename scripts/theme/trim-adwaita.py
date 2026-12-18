#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""trim-adwaita.py: G4 Linux's own copy of the widget rules GTK 3's Adwaita has, trimmed to what the desktop
uses, so the G4 theme stands alone (branding/desktop/theme/gtk-3.0/widgets.css).

Every GTK 3 program reads its whole theme at start-up and again when the theme changes. The G4 theme used to
import Adwaita's gtk-contained.css whole (172 KB, 962 rules): on a G4 that was 157 ms of the 185 ms a program
spent reading its theme. This keeps the rules for the widgets G4 Linux's programs and GTK's own dialogs use,
as Adwaita has them (so metrics and looks stay the same), and leaves out:
  - widgets and modes nothing on the desktop shows: on-screen-display overlays (.osd: all but the colour
    editor's pop-ups, which GTK's colour chooser shows), header bars' selection mode, in-app notifications,
    GNOME's content views, shortcut windows' keycaps, touch handles and magnifiers, volume buttons'
    popups, GtkAssistant, needs-attention dots, development-build title bars;
  - every :backdrop rule but those of a client-side frame's shadow, a tree view's lines and plain
    buttons: Adwaita's dims a window behind others, and base.css said the focused look again for each one
    (a window behind changes little on the Mac). base.css keeps the few that differ;
  - (given base.css) each declaration base.css sets again for the very same selectors, later: it can
    never take effect.

  trim-adwaita.py ADWAITA.css GTK_VERSION [base.css] > widgets.css
    as G4 Linux makes it: trim-adwaita.py gtk-contained.css 3.24.52 branding/desktop/theme/gtk-3.0/base.css
    ADWAITA.css: gresource extract /usr/lib/libgtk-3.so.0 /org/gtk/libgtk/theme/Adwaita/gtk-contained.css
  trim-adwaita.py --stats ADWAITA.css       what is left out, rule by rule family

Adwaita is GTK's, by the GTK team (LGPL-2.1-or-later); the file this writes says so.
"""
import re, sys

DROP = [  # (why, pattern matched against each selector of a rule)
    ("on-screen displays", r"\.osd\b"),
    ("header bar selection mode", r"\.selection-mode\b"),
    ("in-app notifications", r"\.app-notification\b"),
    ("GNOME content views", r"\.content-view\b"),
    ("shortcut windows", r"\.keycap\b|\bshortcut\b|\bshortcuts-?"),
    ("touch handles, magnifier", r"\.touch-selection\b|\.magnifier\b|\bcursor-handle\b|\btext-handle\b"),
    ("volume button popups", r"\.scale-popup\b"),
    ("GtkAssistant", r"\bassistant\b"),
    ("needs-attention dots", r"\.needs-attention\b"),
    ("development builds", r"\.devel\b"),
    ("behind (:backdrop)", r":backdrop"),
]
DROP_RE = [(why, re.compile(p)) for why, p in DROP]
ASSETS = 'url("resource:///org/gtk/libgtk/theme/Adwaita/assets/'


def split_top(s, sep=","):
    out, depth, cur = [], 0, []
    for ch in s:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == sep and depth == 0:
            out.append("".join(cur))
            cur = []
        else:
            cur.append(ch)
    out.append("".join(cur))
    return [x.strip() for x in out if x.strip()]


def items(css):
    """The stylesheet's top-level items: ('define', text), ('keyframes', name, text), ('rule', sels, body)."""
    css = re.sub(r"/\*.*?\*/", "", css, flags=re.S)
    i, n = 0, len(css)
    while i < n:
        while i < n and css[i] in " \t\r\n":
            i += 1
        if i >= n:
            break
        if css.startswith("@define-color", i) or css.startswith("@import", i):
            j = css.index(";", i)
            yield ("define", css[i:j + 1].strip())
            i = j + 1
            continue
        b = css.index("{", i)
        head = css[i:b].strip()
        depth, j = 1, b + 1
        while depth:
            if css[j] == "{":
                depth += 1
            elif css[j] == "}":
                depth -= 1
            j += 1
        body = css[b + 1:j - 1]
        if head.startswith("@keyframes"):
            yield ("keyframes", head.split()[1], css[i:j].strip())
        else:
            yield ("rule", split_top(head), " ".join(body.split()))
        i = j


# GTK's colour editor (GtkColorChooserDialog's custom colour, which Text opens) draws its little pop-ups as
# .osd grids of labels, an entry and spin buttons: those .osd rules stay.
OSD_KEEP = re.compile(r"^(\.osd|entry|spinbutton|button|label)([.:\[]|$)")
OSD_NOT = re.compile(r"suggested-action|destructive-action|\.flat|\.color|image-button|toolbar|scale|progressbar"
                     r"|\bcheck\b|\bradio\b|popover\.background")


def why_dropped(sel):
    bare = re.sub(r":not\([^()]*\)", "", sel)   # (what a selector rules out isn't what it is)
    for why, rx in DROP_RE:
        if rx.search(bare):
            if why == "on-screen displays" and (
                    "colorchooser" in bare or (OSD_KEEP.match(bare.split()[-1]) and not OSD_NOT.search(bare))):
                continue
            # (a client-side frame's shadow, behind: GTK sizes the frame for the larger of the two shadows, so
            # without it every window that draws its own frame would sit a pixel out)
            if why == "behind (:backdrop)" and re.search(r"\bdecoration:backdrop$", bare):
                continue
            # (a tree view's own rule for behind: its lines' colours. GTK redraws a widget whose window goes
            # behind only if its style changes, and a tree view draws its rows' "behind" look, the selection
            # turning grey, only when it is redrawn: without a difference here the selection stays blue)
            if why == "behind (:backdrop)" and re.match(r"^treeview\.view(:[\w-]+)+$", bare):
                continue
            # (a plain button's, behind: no drop shadow, and a flat one's words in Adwaita's grey; base.css
            # overrides the rest of them as it always did)
            if why == "behind (:backdrop)" and re.match(
                    r"^(button|notebook > header > tabs > arrow)(:backdrop|\.flat|:active|:checked|:disabled|:hover)+$",
                    bare):
                continue
            return why
    return None


def trim(css):
    kept, stats, used_frames = [], {}, set()
    for it in items(css):
        if it[0] != "rule":
            kept.append(it)
            continue
        sels, body = it[1], it[2]
        keep = []
        for s in sels:
            w = why_dropped(s)
            if w:
                st = stats.setdefault(w, [0, 0])
                st[0] += 1
            else:
                keep.append(s)
        if not keep:
            st = stats.setdefault("(whole rules gone)", [0, 0])
            st[1] += 1
            continue
        for m in re.finditer(r"animation(?:-name)?:\s*([\w-]+)", body):
            used_frames.add(m.group(1))
        kept.append(("rule", keep, body.replace('url("assets/', ASSETS)))
    # @keyframes no kept rule names are left out too
    kept = [k for k in kept if k[0] != "keyframes" or k[1] in used_frames]
    return kept, stats


# Shorthands, and the properties each sets (for "base.css sets it again")
SHORT = {
    "background": ["background-color", "background-image", "background-clip", "background-origin", "background-size",
                   "background-position", "background-repeat", "background-blend-mode"],
    "border": ["border-color", "border-style", "border-width"] + ["border-%s-%s" % (s, p) for s in
               ("top", "right", "bottom", "left") for p in ("color", "style", "width")],
    "border-color": ["border-%s-color" % s for s in ("top", "right", "bottom", "left")],
    "border-style": ["border-%s-style" % s for s in ("top", "right", "bottom", "left")],
    "border-width": ["border-%s-width" % s for s in ("top", "right", "bottom", "left")],
    "border-radius": ["border-%s-radius" % c for c in ("top-left", "top-right", "bottom-right", "bottom-left")],
    "padding": ["padding-%s" % s for s in ("top", "right", "bottom", "left")],
    "margin": ["margin-%s" % s for s in ("top", "right", "bottom", "left")],
    "outline": ["outline-color", "outline-style", "outline-width", "outline-offset"],
    "font": ["font-family", "font-size", "font-style", "font-variant", "font-weight", "font-stretch"],
}
for _k in ("border-top", "border-right", "border-bottom", "border-left"):
    SHORT[_k] = [_k + "-color", _k + "-style", _k + "-width"]


def decls(body):
    out = []
    for d in split_top(body, ";"):
        if ":" in d:
            k, v = d.split(":", 1)
            out.append((k.strip(), v.strip()))
    return out


def overridden(base_css):
    """For each selector in base.css (G4's rules, after these): the properties it sets, shorthands spread out."""
    out = {}
    for it in items(base_css):
        if it[0] != "rule":
            continue
        props = set()
        for k, _ in decls(it[2]):
            props.add(k)
            props.update(SHORT.get(k, []))
        for sel in it[1]:
            out.setdefault(" ".join(sel.split()), set()).update(props)
    return out


def without_overridden(kept, base_css):
    """Each rule's declarations that base.css sets again for every one of the rule's selectors (later, and as
    specific: the same selector) can never take effect: they go. A rule left with none goes too."""
    over = overridden(base_css)
    out, gone = [], 0
    for k in kept:
        if k[0] != "rule":
            out.append(k)
            continue
        sets = [over.get(" ".join(sel.split()), set()) for sel in k[1]]
        keep = []
        for name, value in decls(k[2]):
            if all(name in p for p in sets):
                gone += 1
            else:
                keep.append("%s: %s" % (name, value))
        if keep:
            out.append(("rule", k[1], "; ".join(keep) + ";"))
    return out, gone


def write(kept, version):
    out = ["/* widgets.css: GTK 3's Adwaita widget rules (gtk-contained.css, GTK %s), by the GTK team," % version,
           " * LGPL-2.1-or-later; trimmed for G4 Linux by scripts/theme/trim-adwaita.py (see there for what was",
           " * left out and why). Generated: change the script, not this. base.css (G4 Linux's look) comes after. */"]
    for k in kept:
        if k[0] == "rule":
            out.append(", ".join(k[1]) + " { " + k[2] + " }")
        elif k[0] == "keyframes":
            out.append(" ".join(k[2].split()))
        else:
            out.append(k[1])
    return "\n".join(out) + "\n"


if __name__ == "__main__":
    if sys.argv[1] == "--stats":
        css = open(sys.argv[2]).read()
        kept, stats = trim(css)
        total = sum(1 for i in items(css) if i[0] == "rule")
        for w, (sels, rules) in sorted(stats.items()):
            print("%-28s %5d selectors" % (w, sels) if sels else "%-28s %5d rules" % (w, rules))
        n = sum(1 for k in kept if k[0] == "rule")
        print("rules: %d of %d kept; %d bytes" % (n, total, len(write(kept, "?"))))
    else:
        kept = trim(open(sys.argv[1]).read())[0]
        if len(sys.argv) > 3:   # base.css: what it always sets again goes from here
            kept, gone = without_overridden(kept, open(sys.argv[3]).read())
            sys.stderr.write("%d declarations base.css always sets again left out\n" % gone)
        sys.stdout.write(write(kept, sys.argv[2]))
