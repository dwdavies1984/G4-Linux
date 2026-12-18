#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# The browser's Reader, checked in the forge VM (x86, its own WebKitGTK) on local pages:
#   bin/forge run scripts/tests/browser-reader.sh
# 1. "Open Link in Reader" (g4-reader:ADDRESS opened directly): the page is fetched once,
#    its script never runs, and its lazy picture (data-src, which only Reader resolves) shows;
# 2. Reader on a loaded article (Ctrl+Shift+R): from the HTML already loaded, not fetched again;
# 3. a front page (summaries in boxes of pictures and links): Reader isn't offered;
# 4. Light and Dark, as Settings sets them (_G4_APPEARANCE on the root window).
# Prints PASS or FAIL lines; exit status 1 on any FAIL.
set -u
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
T=$(mktemp -d /tmp/browser-reader.XXXXXX)
D=${DISPLAY_NUM:-:158}
PORT=${PORT:-8766}
fail=0
trap 'kill $server $xvfb 2>/dev/null; pkill -f "$T/g4-browser" 2>/dev/null; rm -rf $T' EXIT

mkdir -p $T/www
para() {
	echo "<p>Paragraph $1 of the story: the kauri, Aotearoa's great forest giants, are dying of a soil-borne disease, and the rangers who look after the Waitākere Ranges say walkers' boots, which carry the spores from track to track, are the main way it spreads, so the tracks are being boarded over, the cleaning stations at every entrance are being rebuilt, and people are asked, again, to scrub their soles before they walk in.</p>"
}
{
	echo '<!doctype html><html><head><meta charset="utf-8"><title>Kauri dieback found in Waitākere - Test News</title>'
	echo '<meta property="og:type" content="article"><meta property="og:site_name" content="Test News">'
	echo '<meta name="author" content="Aroha Smith"></head><body>'
	echo '<nav class="menu"><a href="/">Home</a> <a href="/nz">New Zealand</a> <a href="/world">World</a></nav>'
	echo '<main><article><h1>Kauri dieback found in Waitākere</h1><p class="byline">By Aroha Smith</p>'
	echo '<figure><img src="data:image/gif;base64,R0lGODlhAQABAAAAACw=" data-src="/lazy.png" alt="A kauri"><figcaption>A kauri in the ranges.</figcaption></figure>'
	for i in 1 2 3 4 5 6 7 8; do para $i; done
	echo '<div class="share-tools"><a href="/share">Share</a></div></article>'
	echo '<aside class="sidebar"><h2>Most read</h2><ul><li><a href="/a">One</a></li><li><a href="/b">Two</a></li></ul></aside></main>'
	echo '<script>fetch("/ran")</script></body></html>'
} > $T/www/article.html
{
	echo '<!doctype html><html><head><meta charset="utf-8"><title>Test News</title><meta property="og:type" content="website"></head><body>'
	for i in $(seq 1 12); do
		echo "<div class=\"card\"><a href=\"/story$i\"><img data-src=\"/lazy-front.png\" src=\"data:image/gif;base64,R0lGODlhAQABAAAAACw=\" alt=\"\"></a>"
		echo "<h2><a href=\"/story$i\">Story $i</a></h2><div class=\"meta\"><span>2 hours ago</span> <a href=\"/nz\">New Zealand</a></div>"
		echo "<p>A summary of story $i, long enough to read like a paragraph of prose, as front pages' summaries can be: a sentence or two about what happened, where, and to whom, and why it matters to readers today.</p></div>"
		printf '<div class="ad-slot" style="min-height:250px"><!-- %0800d --></div>\n' 0
	done
	echo '</body></html>'
} > $T/www/front.html
python3 - <<'EOF' "$T/www"
import base64, sys
# a 2x2 PNG for the lazy pictures
png = base64.b64decode("iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAYAAABytg0kAAAAEklEQVR4nGNgYGD4z8DAwMDAAAAOAAHi8yHAAAAAAElFTkSuQmCC")
for n in ("lazy.png", "lazy-front.png"):
    open(sys.argv[1] + "/" + n, "wb").write(png)
EOF
cat > $T/server.py <<'EOF'
import http.server, os, sys
os.chdir(sys.argv[1])
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *a):
        print(self.command, self.path, "UA=" + self.headers.get("User-Agent", ""), flush=True)
    def do_GET(self):
        if self.path == "/ran":
            self.send_response(204); self.end_headers(); return
        super().do_GET()
http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[2])), H).serve_forever()
EOF

cd "$ROOT/browser"
gcc -O2 -std=gnu11 -Wall -DFILTERS="\"$T/no-filters\"" -o $T/g4-browser g4-browser.c reader.c \
	$(pkg-config --cflags --libs webkit2gtk-4.1 gtk+-3.0 libsoup-3.0 libxml-2.0) -lm || exit 1
Xvfb $D -screen 0 1024x768x24 -nolisten tcp >/dev/null 2>&1 & xvfb=$!
python3 $T/server.py $T/www $PORT > $T/server.log 2>&1 & server=$!
sleep 2
export DISPLAY=$D NO_AT_BRIDGE=1 GIO_USE_VFS=local

start() {  # URL: the browser, in a new profile
	pkill -f "$T/g4-browser" 2>/dev/null; sleep 0.5
	rm -rf $T/home; mkdir -p $T/home/config/gtk-3.0
	: > $T/server.log
	HOME=$T/home XDG_CONFIG_HOME=$T/home/config XDG_DATA_HOME=$T/home/data XDG_CACHE_HOME=$T/home/cache \
		dbus-run-session -- $T/g4-browser "$1" > $T/browser.log 2>&1 &
	sleep "${2:-7}"
}
key() {  # KEYS: to the browser's window
	w=$(xdotool search --sync --onlyvisible --class g4-browser | head -1)
	xdotool windowfocus --sync "$w" 2>/dev/null; sleep 0.3
	xdotool key --clearmodifiers "$1"; sleep "${2:-4}"
}
count() { grep -a -c -- "$1" $T/server.log; }
title() { xdotool getwindowname "$(xdotool search --onlyvisible --class g4-browser | head -1)"; }
check() {  # NAME WHAT GOT WANT
	if [ "$3" = "$4" ]; then echo "PASS $1: $2"; else echo "FAIL $1: $2 (got $3, wanted $4)"; fail=1; fi
}
background() {  # a pixel of the page's margin: light or dark
	import -window root $T/shot.png
	python3 -c "
from PIL import Image
r, g, b = Image.open('$T/shot.png').convert('RGB').getpixel((920, 600))
print('dark' if (r + g + b) / 3 < 100 else 'light')"
}

URL=http://127.0.0.1:$PORT
start "g4-reader:$URL/article.html" 8
check link "the article was fetched once" "$(count 'GET /article.html')" 1
check link "with the browser's own User-Agent" "$(grep -a 'GET /article.html' $T/server.log | grep -c 'X11; Linux')" 1
check link "its script never ran" "$(count 'GET /ran')" 0
check link "its lazy picture shows" "$(count 'GET /lazy.png')" 1
check light "Reader is light in Light" "$(background)" light

start "$URL/article.html" 7
check loaded "the page ran its script" "$(count 'GET /ran')" 1
check loaded "Reader is offered" "$(title)" "Kauri dieback found in Waitākere - Test News"
key ctrl+shift+r
check loaded "Reader shows it (its title, without the site's)" "$(title)" "Kauri dieback found in Waitākere"
check loaded "with its lazy picture" "$(count 'GET /lazy.png')" 1
check loaded "from the page already loaded, not fetched again" "$(count 'GET /article.html')" 1
key ctrl+shift+r 3
check loaded "Ctrl+Shift+R again: back to the page" "$(title)" "Kauri dieback found in Waitākere - Test News"

start "$URL/front.html" 7
key ctrl+shift+r
check front "Reader isn't offered on a front page" "$(count 'GET /lazy-front.png')" 0
check front "(the page stays)" "$(title)" "Test News"

xprop -root -f _G4_APPEARANCE 8u -set _G4_APPEARANCE "dark accent=#0a84ff mode=dark"
start "g4-reader:$URL/article.html" 8
check dark "Reader is dark in Dark" "$(background)" dark
xprop -root -remove _G4_APPEARANCE
exit $fail
