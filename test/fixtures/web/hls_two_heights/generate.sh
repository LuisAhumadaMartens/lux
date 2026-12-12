#!/usr/bin/env bash
set -euo pipefail

output="${1:?usage: generate.sh <output directory>}"
mkdir -p "${output}"

video() {
  local name="$1" size="$2" bitrate="$3"
  mkdir -p "${output}/${name}"
  ffmpeg -loglevel error -y -f lavfi -i "testsrc2=size=${size}:rate=25:duration=12" \
    -c:v libvpx-vp9 -b:v "${bitrate}" -g 50 -keyint_min 50 -deadline realtime -cpu-used 8 -pix_fmt yuv420p \
    -f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4 \
    -hls_fmp4_init_filename init.mp4 -hls_segment_filename "${output}/${name}/seg_%d.m4s" \
    "${output}/${name}/index.m3u8"
}

video video_low 320x180 80k
video video_high 640x360 200k

cat > "${output}/master.m3u8" <<'PLAYLIST'
#EXTM3U
#EXT-X-VERSION:7
#EXT-X-STREAM-INF:BANDWIDTH=100000,AVERAGE-BANDWIDTH=80000,RESOLUTION=320x180,CODECS="vp09.00.11.08"
video_low/index.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=250000,AVERAGE-BANDWIDTH=200000,RESOLUTION=640x360,CODECS="vp09.00.21.08"
video_high/index.m3u8
PLAYLIST
