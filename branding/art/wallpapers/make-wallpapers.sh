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
render() {  # SCENE NAME
  "$work/wallpapers" "$1" 1024 768 "${samples}" > "$work/$2.ppm"
  convert "$work/$2.ppm" -quality 94 -sampling-factor 1x1 "$2.jpg"
  echo "$2.jpg"
}
samples="${1:-5}"
render silk  silk
render dawn  southern-alps
render night southern-lights
render dunes dunes
render iris  iris
render six   six-colours
