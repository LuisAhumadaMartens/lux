#!/usr/bin/env bash
set -euo pipefail

output="${1:?usage: generate.sh <output directory>}"
mkdir -p "${output}"

source_video() {
  local stream="$1" width="$2" height="$3"
  local word="(2147483648+${stream}*16777216+N)"
  local cell="(floor(16*Y/H)*8+floor(16*X/W))"
  local bit="if(lt(${cell},32),mod(floor(${word}/pow(2,31-${cell})),2),1-mod(floor(${word}/pow(2,63-${cell})),2))"
  local inside="lt(X,W/2)*lt(Y,H/2)"
  printf '%s' "smptebars=size=${width}x${height}:rate=25:duration=12,format=yuv420p,geq=lum='if(${inside},16+219*(${bit}),lum(X,Y))':cb='if(${inside},128,cb(X,Y))':cr='if(${inside},128,cr(X,Y))'"
}

"${FFMPEG:-ffmpeg}" -nostdin -loglevel error -y \
  -f lavfi -i "$(source_video 1 160 96)" -f lavfi -i "$(source_video 2 320 192)" \
  -map 0:v -map 1:v -c:v libx264 -threads:v 1 -preset fast -b:v:0 80k -b:v:1 160k \
  -g 50 -keyint_min 50 -sc_threshold 0 -bf 0 -pix_fmt yuv420p \
  -fflags +bitexact -flags:v +bitexact -map_metadata -1 -f dash -seg_duration 2 \
  -adaptation_sets 'id=0,streams=v' -init_seg_name 'init_$RepresentationID$.mp4' \
  -media_seg_name 'video_$RepresentationID$_$Number$.m4s' "${output}/manifest.mpd"
