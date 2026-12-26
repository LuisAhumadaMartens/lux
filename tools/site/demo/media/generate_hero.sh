#!/usr/bin/env bash
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
out="${1:-$here/hero}"
mkdir -p "$out"
ffmpeg="${FFMPEG:-ffmpeg}"
quiet=(-nostdin -hide_banner -loglevel error -y)
bitexact=(-fflags +bitexact -flags:v +bitexact -flags:a +bitexact -map_metadata -1)
video_src="testsrc=size=160x90:rate=25:duration=2,format=yuv420p"
audio_src="sine=frequency=440:sample_rate=48000:duration=2"
sources=(-f lavfi -i "$video_src" -f lavfi -i "$audio_src")

"$ffmpeg" "${quiet[@]}" "${sources[@]}" \
  -c:v libvpx -deadline realtime -cpu-used 8 -threads 1 -g 25 \
  -c:a libopus -b:a 64k "${bitexact[@]}" "$out/hero.webm"

"$ffmpeg" "${quiet[@]}" "${sources[@]}" \
  -c:v libx264 -profile:v main -threads 1 -g 25 -keyint_min 25 -sc_threshold 0 \
  -c:a aac -b:a 96k "${bitexact[@]}" \
  -f hls -hls_time 2 -hls_playlist_type vod -hls_segment_type fmp4 \
  -hls_fmp4_init_filename init.mp4 \
  -hls_segment_filename "$out/segment_%d.m4s" "$out/index.m3u8"
