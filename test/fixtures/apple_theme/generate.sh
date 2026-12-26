#!/bin/sh
set -eu
cd "$(dirname "$0")"
ffmpeg -hide_banner -loglevel error -y -f lavfi -i testsrc=size=96x96:rate=25:duration=1 \
  -c:v libx264 -profile:v high -bf 0 -pix_fmt yuv420p -map_metadata -1 -fflags +bitexact \
  -flags:v +bitexact -movflags +faststart square.mp4
