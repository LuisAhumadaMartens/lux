#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "usage: $0 OUTPUT" >&2
  exit 2
fi

output="$1"
directory="$(dirname "$output")"
name="$(basename "$output")"
ffmpeg_bin="${FFMPEG:-ffmpeg}"
seconds=10
progressive_width=640
progressive_height=360
if [ "${name}" = stamped_h264_aac_10min.mp4 ]; then
  seconds=600
  progressive_width=320
  progressive_height=180
fi
audio="aevalsrc=exprs=0.1*sin(2*PI*1000*t)|0.1*sin(2*PI*2000*t):sample_rate=48000:duration=${seconds}:channel_layout=stereo"
bitexact=(-fflags +bitexact -flags:v +bitexact -flags:a +bitexact -map_metadata -1)

run() {
  "${ffmpeg_bin}" -nostdin -hide_banner -loglevel error -y "$@"
}

stamp() {
  local stream="$1" width="$2" height="$3" rate="$4" picture="$5" label="$6" first="${7:-0}"
  local word="(2147483648+${stream}*16777216+N+${first})"
  local cell="(Y*8+X)"
  local bit="if(lt(${cell},32),mod(floor(${word}/pow(2,31-${cell})),2),1-mod(floor(${word}/pow(2,63-${cell})),2))"
  printf "nullsrc=size=8x8:rate=%s:duration=%s,format=yuv420p,geq=lum='16+219*(%s)':cb=128:cr=128,scale=%s:%s:flags=neighbor[%s_stamp];" \
    "${rate}" "${seconds}" "${bit}" "$((width / 2))" "$((height / 2))" "${label}"
  printf "[%s][%s_stamp]overlay=0:0:eof_action=pass,format=yuv420p[%s];" "${picture}" "${label}" "${label}"
}

background() {
  local width="$1" height="$2" rate="$3" outputs="$4" labels=""
  local index
  for ((index = 0; index < outputs; index++)); do
    labels="${labels}[background${index}]"
  done
  printf "testsrc2=size=%sx%s:rate=%s:duration=%s,format=yuv420p,split=%s%s;" \
    "${width}" "${height}" "${rate}" "${seconds}" "${outputs}" "${labels}"
}

progressive() {
  local rate="$1" gop="$2" bframes="$3" codec="$4" level="$5"
  shift 5
  local graph video_options audio_options
  graph="$(background "${progressive_width}" "${progressive_height}" "${rate}" 1)$(stamp 0 "${progressive_width}" "${progressive_height}" "${rate}" background0 v)"
  graph="${graph%;}"
  if [ "${codec}" = "h264" ]; then
    video_options=(-c:v libx264 -threads 1 -profile:v high -level:v "${level}" -preset medium -crf 18
      -g "${gop}" -keyint_min "${gop}" -bf "${bframes}" -x264-params scenecut=0:open-gop=0)
    audio_options=(-c:a aac -b:a 128k)
  else
    video_options=(-c:v libvpx-vp9 -threads 2 -b:v 0 -crf 24 -g "${gop}" -keyint_min "${gop}"
      -auto-alt-ref 0 -lag-in-frames 0 -deadline good -cpu-used 4)
    audio_options=(-c:a libopus -b:a 128k)
  fi
  run -filter_complex "${graph}" -f lavfi -i "${audio}" \
    -map "[v]" -map 0:a "${video_options[@]}" -pix_fmt yuv420p "${audio_options[@]}" \
    "${bitexact[@]}" "$@" "${output}"
}

audio_languages() {
  local graph alternate
  graph="$(background 320 180 30 1)$(stamp 0 320 180 30 background0 v)"
  alternate="aevalsrc=exprs=0.1*sin(2*PI*1500*t)|0.1*sin(2*PI*2500*t):sample_rate=48000:duration=${seconds}:channel_layout=stereo"
  run -filter_complex "${graph%;}" -f lavfi -i "${audio}" -f lavfi -i "${alternate}" \
    -map '[v]' -map 0:a -map 1:a -metadata:s:a:0 language=en -metadata:s:a:1 language=es \
    -c:v libx264 -threads 1 -profile:v high -level:v 3.0 -preset medium \
    -g 30 -keyint_min 30 -bf 0 -x264-params scenecut=0:open-gop=0 -pix_fmt yuv420p \
    -c:a aac -b:a 128k "${bitexact[@]}" -f dash -seg_duration 2 -use_template 1 -use_timeline 1 \
    -adaptation_sets "id=0,streams=0 id=1,streams=1 id=2,streams=2" "${output}"
}

ladder() {
  local protocol="$1" segments="${2:-}" audio_layout="${3:-muxed}"
  local widths=(320 480 640) heights=(180 270 360) bitrates=(400 900 1800)
  local profiles=(high high high)
  if [ "${segments}" = "fmp4" ] && [ "${audio_layout}" = "separate" ]; then
    widths[1]="${widths[0]}"
    heights[1]="${heights[0]}"
    profiles[0]=baseline
  fi
  local graph index map=() video_options=()
  graph="$(background 640 360 30 3)"
  for index in 0 1 2; do
    graph="${graph}[background${index}]scale=${widths[index]}:${heights[index]}:flags=bicubic[picture${index}];"
    graph="${graph}$(stamp "${index}" "${widths[index]}" "${heights[index]}" 30 "picture${index}" "v${index}")"
    map+=(-map "[v${index}]")
    video_options+=("-c:v:${index}" libx264 "-profile:v:${index}" "${profiles[index]}"
      "-b:v:${index}" "${bitrates[index]}k" "-maxrate:v:${index}" "${bitrates[index]}k"
      "-bufsize:v:${index}" "$((bitrates[index] * 2))k")
  done
  graph="${graph%;}"
  local inputs=(-f lavfi -i "${audio}")
  if [ "${protocol}" = "dash" ]; then
    run -filter_complex "${graph}" "${inputs[@]}" "${map[@]}" -map 0:a \
      -threads 1 -level:v 3.0 -preset medium -g 30 -keyint_min 30 -bf 0 \
      -x264-params scenecut=0:open-gop=0 "${video_options[@]}" -pix_fmt yuv420p -c:a aac -b:a 128k \
      "${bitexact[@]}" -f dash -seg_duration 2 -use_template 1 -use_timeline 1 \
      -adaptation_sets "id=0,streams=0,1,2 id=1,streams=3" "${output}"
    return
  fi
  local base="${name%.m3u8}"
  local audio_map=(-map 0:a -map 0:a -map 0:a)
  local stream_map="v:0,a:0 v:1,a:1 v:2,a:2"
  if [ "${audio_layout}" = "separate" ]; then
    audio_map=(-map 0:a)
    if [ "${segments}" = "ts" ]; then
      audio_map+=(-af 'asetpts=PTS+1024/SR/TB')
    fi
    stream_map="v:0,agroup:audio v:1,agroup:audio v:2,agroup:audio a:0,agroup:audio,default:yes"
  fi
  local hls_options=(-f hls -hls_time 2 -hls_list_size 0 -hls_playlist_type vod -master_pl_name "${name}"
    -var_stream_map "${stream_map}")
  if [ "${segments}" = "fmp4" ]; then
    hls_options+=(-hls_segment_type fmp4 -hls_fmp4_init_filename "${base}_%v_init.mp4"
      -hls_segment_filename "${directory}/${base}_%v_%03d.m4s")
  else
    hls_options+=(-muxdelay 0 -muxpreload 0 -hls_segment_filename "${directory}/${base}_%v_%03d.ts")
  fi
  run -filter_complex "${graph}" "${inputs[@]}" "${map[@]}" "${audio_map[@]}" \
    -threads 1 -level:v 3.0 -preset medium -g 30 -keyint_min 30 -bf 0 \
    -x264-params scenecut=0:open-gop=0 "${video_options[@]}" -pix_fmt yuv420p -c:a aac -b:a 128k \
    "${bitexact[@]}" "${hls_options[@]}" "${directory}/${base}_%v.m3u8"
}

rebase() {
  local base="${name%.m3u8}" part parts=(a b) seconds_of=(6 4) first_of=(0 180) offset_of=(0 3600)
  local index graph tone
  for index in 0 1; do
    part="${parts[index]}"
    seconds="${seconds_of[index]}"
    graph="$(background 640 360 30 1)$(stamp 0 640 360 30 background0 v "${first_of[index]}")"
    graph="${graph%;}"
    tone="aevalsrc=exprs=0.1*sin(2*PI*1000*(t+${first_of[index]}/30))|0.1*sin(2*PI*2000*(t+${first_of[index]}/30)):sample_rate=48000:duration=${seconds}:channel_layout=stereo"
    run -filter_complex "${graph}" -f lavfi -i "${tone}" -map "[v]" -map 0:a \
      -c:v libx264 -threads 1 -profile:v high -level:v 3.0 -preset medium -crf 18 \
      -g 30 -keyint_min 30 -bf 0 -x264-params scenecut=0:open-gop=0 -pix_fmt yuv420p \
      -c:a aac -b:a 128k "${bitexact[@]}" -muxdelay 0 -muxpreload 0 \
      -output_ts_offset "${offset_of[index]}" \
      -f hls -hls_time 2 -hls_list_size 0 -hls_playlist_type vod \
      -hls_segment_filename "${directory}/${base}_${part}_%03d.ts" "${directory}/${base}_${part}.m3u8"
  done
  {
    grep -v '^#EXT-X-ENDLIST' "${directory}/${base}_a.m3u8"
    printf '#EXT-X-DISCONTINUITY\n'
    grep -v -e '^#EXTM3U' -e '^#EXT-X-VERSION' -e '^#EXT-X-TARGETDURATION' \
      -e '^#EXT-X-MEDIA-SEQUENCE' -e '^#EXT-X-PLAYLIST-TYPE' "${directory}/${base}_b.m3u8"
  } > "${output}"
}

case "${name}" in
  stamped_rebase_hls_ts.m3u8)
    rebase ;;
  stamped_h264_aac.mp4)
    progressive 30 30 0 h264 3.0 -movflags +faststart ;;
  stamped_h264_aac_10min.mp4)
    progressive 25 25 0 h264 3.0 -movflags +faststart ;;
  stamped_h264_aac.ts)
    progressive 30 30 0 h264 3.0 -f mpegts -muxdelay 0 -muxpreload 0 ;;
  stamped_vp9_opus.webm)
    progressive 30 30 0 vp9 0 -f webm ;;
  stamped_h264_aac_60fps.mp4)
    progressive 60 60 0 h264 3.1 -movflags +faststart ;;
  stamped_h264_aac_bframes.mp4)
    progressive 30 30 3 h264 3.0 -movflags +faststart ;;
  stamped_ladder_hls_ts.m3u8)
    ladder hls ts ;;
  stamped_ladder_hls_fmp4.m3u8)
    ladder hls fmp4 ;;
  stamped_ladder_separate_hls_ts.m3u8)
    ladder hls ts separate ;;
  stamped_ladder_separate_hls_fmp4.m3u8)
    ladder hls fmp4 separate ;;
  stamped_ladder_dash.mpd)
    ladder dash ;;
  stamped_audio_languages_dash.mpd)
    audio_languages ;;
  *)
    echo "unknown stamped clip: ${name}" >&2
    exit 2 ;;
esac
