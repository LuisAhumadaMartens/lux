#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "usage: $0 OUTPUT_DIRECTORY" >&2
  exit 2
fi

out="$1"
mkdir -p "$out"
ffmpeg="${FFMPEG:-ffmpeg}"
quiet=(-nostdin -hide_banner -loglevel error -y)
bitexact=(-fflags +bitexact -flags:v +bitexact -flags:a +bitexact -map_metadata -1)
video_src="testsrc=size=160x90:rate=25:duration=2,format=yuv420p"
audio_src="sine=frequency=440:sample_rate=48000:duration=2"
x264=(-c:v libx264 -preset veryfast -threads 1 -profile:v main -g 25 -bf 2)

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" -c:a aac -b:a 64k "${bitexact[@]}" -f mpegts "$out/h264_aac.ts"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" -c:a aac -b:a 64k "${bitexact[@]}" -output_ts_offset 3600 \
  -f mpegts "$out/h264_aac_rebased.ts"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  -c:v libx265 -x265-params log-level=none:frame-threads=1:keyint=25:bframes=2 \
  -tag:v hvc1 -c:a ac3 -b:a 96k "${bitexact[@]}" -f mpegts "$out/hevc_ac3.ts"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$audio_src" -f lavfi -i "$audio_src" \
  -map 0:a -map 1:a -c:a:0 mp2 -b:a:0 128k -c:a:1 eac3 -b:a:1 128k \
  "${bitexact[@]}" -f mpegts "$out/mp2_eac3.ts"

for index in 0 1; do
  "$ffmpeg" "${quiet[@]}" -f lavfi -i 'testsrc2=size=128x72:rate=25:duration=4' \
    -an -c:v libx264 -preset ultrafast -tune zerolatency -pix_fmt yuv420p \
    -g 25 -keyint_min 25 -sc_threshold 0 -bf 0 -muxdelay 0 -muxpreload 0 \
    -f mpegts -output_ts_offset "$((index * 4))" "$out/hls_sliding_$index.ts"
done

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i 'testsrc2=size=96x64:rate=25:duration=1.28,format=yuv420p' \
  -c:v libx264 -profile:v baseline -threads 1 -g 16 -sc_threshold 0 -bf 0 -an \
  "${bitexact[@]}" -output_ts_offset 10 -f segment -segment_time 0.64 \
  -segment_format mpegts -segment_format_options mpegts_copyts=1 \
  "$out/hls_packed_video_%d.ts"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$audio_src" -af atrim=end_sample=60416 \
  -c:a aac -b:a 64k "${bitexact[@]}" -f segment -segment_time 0.64 \
  -segment_format adts "$out/hls_packed_audio_%d.aac"

abr_ts_x264=(-c:v libx264 -preset veryfast -threads 1 -crf 28 -g 50 -bf 0)
abr_ts_segment=(-f segment -segment_time 2 -segment_format mpegts)
abr_ts_tmp="$(mktemp -d)"
trap 'rm -rf "$abr_ts_tmp"' EXIT
script_dir="$(cd "$(dirname "$0")" && pwd)"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=25:duration=8,format=yuv420p" \
  "${abr_ts_x264[@]}" -profile:v baseline "${bitexact[@]}" \
  "${abr_ts_segment[@]}" "$out/abr_ts_baseline_160x90_%d.ts"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=320x180:rate=25:duration=8,format=yuv420p" \
  "${abr_ts_x264[@]}" -profile:v high "${bitexact[@]}" \
  "${abr_ts_segment[@]}" "$out/abr_ts_high_320x180_%d.ts"

for rendition in baseline_160x90 high_320x180; do
  cat "$out/abr_ts_${rendition}_"{0,1,2,3}.ts >"$abr_ts_tmp/abr_ts_$rendition.ts"
  python3 "$script_dir/make_golden.py" "$abr_ts_tmp/abr_ts_$rendition.ts"
  mv "$abr_ts_tmp/abr_ts_$rendition.ts.packets" "$out/"
done

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=320x180:rate=25:duration=4,format=yuv420p" \
  "${abr_ts_x264[@]}" -profile:v high "${bitexact[@]}" \
  -f mpegts "$abr_ts_tmp/mid_gop_source.ts"

"$ffmpeg" "${quiet[@]}" -i "$abr_ts_tmp/mid_gop_source.ts" \
  -c copy -ss 1 -copyinkf -output_ts_offset 2 "${bitexact[@]}" \
  -f mpegts "$out/ts_mid_gop_320x180.ts"
