#!/usr/bin/env python3
"""Render the fetch to an HTML page, as a terminal would show it.

    preview-html.py INFO.ansi OUT.html

INFO.ansi is fastfetch's output with --logo none; the logo comes from
make-logo.py, so the page shows the real colours and layout.
"""
import html
import pathlib
import re
import subprocess
import sys

here = pathlib.Path(__file__).resolve().parent
logo = subprocess.run([sys.executable, "-I", str(here / "make-logo.py"), "--preview"],
                      capture_output=True, text=True, check=True).stdout.splitlines()
info = [l for l in pathlib.Path(sys.argv[1]).read_text().splitlines() if l.strip()]
SGR = re.compile(r"\x1b\[([0-9;]*)m")


def visible(s):
    return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", s)


def to_html(s):
    s = re.sub(r"\x1b\[[0-9;?]*[A-LN-Za-ln-z]", "", s)  # keep only colour codes
    out, open_span = [], False
    for part in re.split(r"(\x1b\[[0-9;]*m)", s):
        m = SGR.fullmatch(part)
        if not m:
            out.append(html.escape(part))
            continue
        if open_span:
            out.append("</span>")
            open_span = False
        codes = m.group(1).split(";")
        style = []
        if "1" in codes:
            style.append("font-weight:700")
        if "38" in codes and codes[codes.index("38") + 1:codes.index("38") + 2] == ["2"]:
            i = codes.index("38")
            style.append("color:rgb({},{},{})".format(*codes[i + 2:i + 5]))
        if style:
            out.append(f'<span style="{";".join(style)}">')
            open_span = True
    if open_span:
        out.append("</span>")
    return "".join(out)


pad = max(len(visible(l)) for l in logo) + 4
rows = []
for i in range(max(len(logo) + 1, len(info))):
    left = logo[i - 1] if 1 <= i <= len(logo) else ""
    right = info[i] if i < len(info) else ""
    rows.append("  " + to_html(left) + " " * (pad - len(visible(left))) + to_html(right))
pathlib.Path(sys.argv[2]).write_text(f"""<!DOCTYPE html><html><head><meta charset="utf-8"><title>fetch preview</title>
<style>body{{background:#1b1b1f;margin:0;display:grid;place-items:center;min-height:100vh;font-family:-apple-system,sans-serif}}
.term{{background:#101014;border-radius:10px;padding:28px 34px;box-shadow:0 20px 60px #0008}}
pre{{margin:0;color:#d7d7db;font:15px/1.18 Menlo,monospace}}p{{color:#8b8b93;font-size:13px;margin:14px 0 0}}</style></head>
<body><div class="term"><pre>{chr(10).join(rows)}</pre>
<p>Preview from the build VM, so the details on the right are its own. On the PowerBook they show the G4.</p></div></body></html>""")
