#!/usr/bin/env bash
set -euo pipefail

output="${1:?usage: generate.sh <output directory>}"
mkdir -p "${output}"

video() {
  local name="$1" size="$2" bitrate="$3"
  mkdir -p "${output}/${name}"
  ffmpeg -loglevel error -y -f lavfi -i "testsrc2=size=${size}:rate=25:duration=12" \
    -c:v libvpx-vp9 -b:v "${bitrate}" -g 25 -keyint_min 25 -sc_threshold 0 -deadline realtime -cpu-used 8 -pix_fmt yuv420p \
    -f hls -hls_time 1 -hls_playlist_type vod -hls_segment_type fmp4 \
    -hls_fmp4_init_filename init.mp4 -hls_segment_filename "${output}/${name}/seg_%d.m4s" \
    "${output}/${name}/index.m3u8"
}

audio() {
  local name="$1" frequency="$2"
  mkdir -p "${output}/${name}"
  ffmpeg -loglevel error -y -f lavfi -i "sine=frequency=${frequency}:duration=12:sample_rate=48000" \
    -c:a libopus -b:a 24k \
    -f hls -hls_time 1 -hls_playlist_type vod -hls_segment_type fmp4 \
    -hls_fmp4_init_filename init.mp4 -hls_segment_filename "${output}/${name}/seg_%d.m4s" \
    "${output}/${name}/index.m3u8"
}

video video_low 160x90 60k
video video_high 320x180 120k
audio audio_en 440
audio audio_es 660

cat > "${output}/master.m3u8" <<'PLAYLIST'
#EXTM3U
#EXT-X-VERSION:7
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="English",LANGUAGE="en",DEFAULT=YES,AUTOSELECT=YES,URI="audio_en/index.m3u8"
#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="Espanol",LANGUAGE="es",DEFAULT=NO,AUTOSELECT=YES,URI="audio_es/index.m3u8"
#EXT-X-STREAM-INF:BANDWIDTH=100000,AVERAGE-BANDWIDTH=90000,RESOLUTION=160x90,CODECS="vp09.00.10.08,opus",AUDIO="aud"
video_low/index.m3u8
#EXT-X-STREAM-INF:BANDWIDTH=200000,AVERAGE-BANDWIDTH=170000,RESOLUTION=320x180,CODECS="vp09.00.11.08,opus",AUDIO="aud"
video_high/index.m3u8
PLAYLIST
