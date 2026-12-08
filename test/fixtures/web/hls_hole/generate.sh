#!/usr/bin/env bash
set -euo pipefail

output="${1:?usage: generate.sh <output directory>}"
mkdir -p "${output}"

ffmpeg -loglevel error -y -f lavfi -i "testsrc2=size=160x90:rate=25:duration=14" \
  -c:v libvpx-vp9 -b:v 60k -g 50 -deadline realtime -cpu-used 8 -pix_fmt yuv420p \
  -f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4 \
  -hls_fmp4_init_filename video_init.mp4 -hls_segment_filename "${output}/video_%d.m4s" \
  "${output}/video_full.m3u8"

ffmpeg -loglevel error -y -f lavfi -i "sine=frequency=440:duration=14:sample_rate=48000" \
  -c:a libopus -b:a 24k \
  -f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4 \
  -hls_fmp4_init_filename audio_init.mp4 -hls_segment_filename "${output}/audio_%d.m4s" \
  "${output}/audio.m3u8"

awk '
  /^#EXTINF/ { pending = $0; next }
  pending != "" {
    match($0, /[0-9]+/)
    index_of = substr($0, RSTART, RLENGTH) + 0
    if (index_of >= 2 && index_of <= 4) { pending = ""; next }
    print pending
    pending = ""
  }
  { print }
' "${output}/video_full.m3u8" > "${output}/video.m3u8"

rm -f "${output}/video_full.m3u8" "${output}/video_2.m4s" "${output}/video_3.m4s" "${output}/video_4.m4s"
