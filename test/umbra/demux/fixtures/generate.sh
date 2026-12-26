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
audio_src="sine=frequency=440:sample_rate=44100:duration=2"
x264=(-c:v libx264 -preset veryfast -threads 1 -profile:v main -g 25 -bf 2)
aac=(-c:a aac -b:a 64k)

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" "${aac[@]}" "${bitexact[@]}" "$out/progressive_moov_end.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" "${aac[@]}" "${bitexact[@]}" -output_ts_offset 3600 \
  -flvflags add_keyframe_index "$out/h264_aac_rebased.flv"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" "${aac[@]}" "${bitexact[@]}" -movflags +faststart \
  "$out/progressive_faststart.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$video_src" -f lavfi -i "$audio_src" \
  "${x264[@]}" "${aac[@]}" "${bitexact[@]}" \
  -movflags +frag_keyframe+empty_moov+default_base_moof+global_sidx \
  "$out/fragmented_sidx.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$audio_src" "${aac[@]}" "${bitexact[@]}" \
  -movflags +faststart "$out/audio_priming.m4a"

for container in mp4 mkv; do
  "$ffmpeg" "${quiet[@]}" \
    -f lavfi -i "testsrc=size=64x64:rate=10:duration=1,format=yuv420p" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1" \
    "${x264[@]}" -c:a flac -strict -2 "${bitexact[@]}" \
    "$out/progressive_flac.$container"
done

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=25:duration=4,format=yuv420p" \
  -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=4" \
  -f lavfi -i "sine=frequency=880:sample_rate=48000:duration=4" \
  -f lavfi -i "sine=frequency=660:sample_rate=44100:duration=4" \
  -map 0:v -map 1:a -map 2:a -map 3:a "${x264[@]}" \
  -c:a:0 libopus -c:a:1 libopus -c:a:2 aac -b:a 48k "${bitexact[@]}" \
  -metadata:s:a:0 language=eng -metadata:s:a:1 language=spa \
  -metadata:s:a:2 language=fra "$out/three_audio.mkv"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=64x64:rate=10:duration=1,format=yuv420p" \
  -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=1" \
  -map 0:v -map 0:v -map 0:v -map 1:a -map 1:a -map 1:a \
  -c:v:0 libx265 -x265-params log-level=none:frame-threads=1 -tag:v:0 hvc1 \
  -c:v:1 libvpx-vp9 -deadline realtime -cpu-used 8 -threads 1 \
  -c:v:2 libaom-av1 -cpu-used 8 -threads 1 -row-mt 0 \
  -c:a:0 libopus -b:a:0 64k \
  -c:a:1 ac3 -b:a:1 96k \
  -c:a:2 eac3 -b:a:2 96k \
  "${bitexact[@]}" -strict -2 "$out/multi_codec.mp4"

abr_flags=(-movflags +frag_keyframe+empty_moov+default_base_moof)
abr_x264=(-c:v libx264 -preset veryfast -threads 1 -crf 28 -g 50 -bf 0)

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=25:duration=8,format=yuv420p" \
  "${abr_x264[@]}" -profile:v baseline "${bitexact[@]}" "${abr_flags[@]}" \
  "$out/abr_baseline_160x90.mp4"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=320x180:rate=25:duration=8,format=yuv420p" \
  "${abr_x264[@]}" -profile:v high "${bitexact[@]}" "${abr_flags[@]}" \
  "$out/abr_high_320x180.mp4"

abr_audio_flags=(-movflags +empty_moov+default_base_moof -frag_duration 2000000)

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=9" \
  -c:a aac -b:a 64k -ac 2 -frames:a 375 "${bitexact[@]}" \
  "${abr_audio_flags[@]}" "$out/abr_audio_en.m4a"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=9" \
  -c:a aac -b:a 64k -ac 2 -frames:a 375 "${bitexact[@]}" \
  "${abr_audio_flags[@]}" "$out/abr_audio_es.m4a"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=25:duration=8,format=yuv420p" \
  -c:v libx265 -preset veryfast -crf 28 \
  -x265-params log-level=none:frame-threads=1:keyint=50:min-keyint=50:bframes=0:scenecut=0 \
  -tag:v hvc1 "${bitexact[@]}" "${abr_flags[@]}" "$out/abr_hevc_160x90.mp4"

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=120:duration=2,format=yuv420p" \
  -c:v libx264 -preset veryfast -threads 1 -profile:v baseline -g 120 -bf 0 \
  "${bitexact[@]}" -movflags +faststart "$out/video_120fps.mp4"

packager="${PACKAGER:-packager}"
"$ffmpeg" "${quiet[@]}" -display_rotation 90 -noautorotate -f lavfi \
  -i "testsrc=size=160x90:rate=25:duration=0.4,format=yuv420p" \
  "${x264[@]}" "${bitexact[@]}" "$out/rotated_270.mp4"

protection_dir="$(mktemp -d)"
trap 'rm -rf "$protection_dir"' EXIT
protection_key=(--enable_raw_key_encryption
  --keys label=:key_id=a7e61c373e219033c21091fa607bf3b8:key=76a6c65c5ea762046bd749a2e632ccbb
  --segment_duration 2 --fragment_duration 1)

"$ffmpeg" "${quiet[@]}" \
  -f lavfi -i "testsrc=size=160x90:rate=25:duration=4,format=yuv420p" \
  -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=4" \
  "${x264[@]}" "${aac[@]}" "${bitexact[@]}" "$protection_dir/clear.mp4"

"$packager" --quiet \
  "in=$protection_dir/clear.mp4,stream=video,output=$out/cenc_video.mp4" \
  "${protection_key[@]}" --protection_scheme cenc --clear_lead 0

"$packager" --quiet \
  "in=$protection_dir/clear.mp4,stream=video,output=$out/cbcs_video.mp4" \
  "in=$protection_dir/clear.mp4,stream=audio,output=$out/cbcs_audio.m4a" \
  "${protection_key[@]}" --protection_scheme cbcs --clear_lead 1

"$packager" --quiet \
  "in=$protection_dir/clear.mp4,stream=video,output=$out/key_rotation_video.mp4" \
  "${protection_key[@]}" --protection_scheme cenc --clear_lead 0 \
  --crypto_period_duration 1

colour_src="testsrc=size=64x64:rate=10:duration=1"
hdr_x265="log-level=none:frame-threads=1:keyint=10:bframes=0:repeat-headers=0"
colour_fixture="$(dirname "$0")/make_colour_fixture.py"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$colour_src,format=yuv420p" \
  -c:v libx264 -preset veryfast -threads 1 -g 10 -bf 0 \
  -color_primaries bt709 -color_trc bt709 -colorspace bt709 -color_range tv \
  "${bitexact[@]}" "$out/colour_sdr_bt709.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$colour_src,format=yuv420p10le" \
  -c:v libx265 -tag:v hvc1 \
  -x265-params "$hdr_x265:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc:master-display=G(13250,34500)B(7500,3000)R(34000,16000)WP(15635,16450)L(10000000,1):max-cll=1000,400" \
  -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc \
  "${bitexact[@]}" "$protection_dir/pq.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$colour_src,format=yuv420p10le" \
  -c:v libx265 -tag:v hvc1 \
  -x265-params "$hdr_x265:colorprim=bt2020:transfer=arib-std-b67:colormatrix=bt2020nc" \
  -color_primaries bt2020 -color_trc arib-std-b67 -colorspace bt2020nc \
  "${bitexact[@]}" "$out/colour_hlg.mp4"

python3 "$colour_fixture" "$protection_dir/pq.mp4" "$out/colour_hdr10.mp4" \
  --mdcv --clli 1000,400
python3 "$colour_fixture" "$protection_dir/pq.mp4" "$out/colour_dv_p5.mp4" \
  --sample-entry dvh1 --dolby-vision 5,6,0
python3 "$colour_fixture" "$protection_dir/pq.mp4" "$out/colour_dv_p81.mp4" \
  --mdcv --clli 1000,400 --dolby-vision 8,6,1
python3 "$colour_fixture" "$out/colour_hlg.mp4" "$out/colour_dv_p84.mp4" \
  --dolby-vision 8,6,4
python3 "$colour_fixture" "$protection_dir/pq.mp4" \
  "$out/colour_hdr10_sei.mp4"

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$colour_src,format=yuv420p" \
  -c:v libx264 -preset veryfast -threads 1 -g 10 -bf 0 \
  "${bitexact[@]}" "$protection_dir/unspecified.mp4"
python3 "$colour_fixture" "$protection_dir/unspecified.mp4" \
  "$out/colour_colr_only.mp4" --colr 1,1,1,0

"$ffmpeg" "${quiet[@]}" -f lavfi -i "$colour_src,format=yuv420p" \
  -c:v libx264 -preset veryfast -threads 1 -g 10 -bf 0 \
  -x264-params "colorprim=bt709:transfer=bt709:colormatrix=bt709" \
  "${bitexact[@]}" "$protection_dir/vui_bt709.mp4"
python3 "$colour_fixture" "$protection_dir/vui_bt709.mp4" \
  "$out/colour_colr_conflict.mp4" --colr 9,16,9,1
