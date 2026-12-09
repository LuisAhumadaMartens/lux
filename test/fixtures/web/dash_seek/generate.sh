#!/usr/bin/env bash
set -euo pipefail

output="${1:?usage: generate.sh <output directory>}"
mkdir -p "${output}"

ffmpeg -nostdin -loglevel error -y -f lavfi -i "smptebars=size=160x96:rate=25:duration=12" \
  -c:v libvpx-vp9 -deadline realtime -cpu-used 8 -threads 1 -b:v 0 -crf 35 -g 50 -pix_fmt yuv420p \
  -fflags +bitexact -flags:v +bitexact -f dash -dash_segment_type mp4 -seg_duration 2 \
  -init_seg_name init.mp4 -media_seg_name 'video_$Number$.m4s' "${output}/manifest.mpd"
