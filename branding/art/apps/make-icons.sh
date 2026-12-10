#!/usr/bin/env bash
# Turn the icons' SVGs into PNGs. Runs in the VM (needs rsvg-convert).
#   dock/   52 pixels, the Dock's size, with the margins the Mac's icons have
#   128/    for the menus and window lists
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
mkdir -p dock 128
for f in *.svg; do
  n="${f%.svg}"
  rsvg-convert -w 47 -h 47 "$f" | convert - -background none -gravity center -extent 52x52 "dock/$n.png"
  rsvg-convert -w 128 -h 128 "$f" -o "128/$n.png"
done
rsvg-convert -h 200 ../menu-g4.svg -o ../welcome-g4.png
rsvg-convert -h 416 ../menu-g4.svg -o ../menu-g4.png
convert ../menu-g4.png -filter Box -resize x13 -modulate 106,112 ../menu-g4.png
# A sheet of them all, to look at.
mkdir -p ../../../out/screens/ui
montage 128/*.png -background '#7f8aa0' -geometry 96x96+10+10 -tile 7x ../../../out/screens/ui/icons.png
montage dock/*.png -background '#7f8aa0' -geometry 52x52+4+4 -tile 14x ../../../out/screens/ui/icons-dock.png
