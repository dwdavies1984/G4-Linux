#!/usr/bin/env bash
# Render G4 Linux's wallpapers, 1024x768. Runs in the VM (needs g++ and
# ImageMagick); the pictures are kept in the source tree, so building the
# packages doesn't need it.
#
#   bin/forge run branding/art/wallpapers/make-wallpapers.sh [SAMPLES]
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
work="$HOME/work/walls"
mkdir -p "$work"
g++ -O3 -march=native -ffast-math -fopenmp -Wall -o "$work/wallpapers" wallpapers.cpp
# Each at the 12-inch's 1024x768 (g4/NAME.jpg), and large (g4/large/NAME.jpg,
# 1680x1260) for the bigger screens of the 15- and 17-inch.
render() {  # SCENE NAME
  "$work/wallpapers" "$1" 1024 768 "${samples}" > "$work/$2.ppm"
  convert "$work/$2.ppm" -quality 94 -sampling-factor 1x1 "g4/$2.jpg"
  "$work/wallpapers" "$1" 1680 1260 "${samples}" > "$work/$2-large.ppm"
  mkdir -p g4/large
  convert "$work/$2-large.ppm" -quality 92 -sampling-factor 1x1 "g4/large/$2.jpg"
  echo "$2.jpg"
}
samples="${1:-5}"
render silk  silk
render dawn  southern-alps
render night southern-lights
render dunes dunes
render iris  iris
render six   six-colours
