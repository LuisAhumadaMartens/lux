#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
  echo "usage: $0 OUTPUT_DIR" >&2
  exit 2
fi

out="$1"
ffmpeg_bin="${FFMPEG:-ffmpeg}"
mkdir -p "${out}"

run() {
  "${ffmpeg_bin}" -nostdin -hide_banner -loglevel error -y "$@"
}

stream=3
width=192
height=128
frames=50
rate=25

word="(2147483648+${stream}*16777216+N)"
cell="(floor(16*Y/H)*8+floor(16*X/W))"
bit="if(lt(${cell},32),mod(floor(${word}/pow(2,31-${cell})),2),1-mod(floor(${word}/pow(2,63-${cell})),2))"
inside="lt(X,W/2)*lt(Y,H/2)"
filter="geq=lum='if(${inside},16+219*(${bit}),lum(X,Y))':cb='if(${inside},128,cb(X,Y))':cr='if(${inside},128,cr(X,Y))'"
source="testsrc2=size=${width}x${height}:rate=${rate}:duration=2,format=yuv420p,${filter}"
bitexact="-fflags +bitexact -flags:v +bitexact -map_metadata -1"

run -f lavfi -i "${source}" -frames:v "${frames}" \
  -c:v libsvtav1 -preset 8 -crf 18 -g 25 -svtav1-params "scd=0:keyint=25" \
  ${bitexact} -movflags +faststart "${out}/stamped_av1.mp4"

manifest="${out}/manifest.txt"
: > "${manifest}"

extract() {
  local name="$1" index="$2" scale="$3" size="$4"
  run -i "${out}/stamped_av1.mp4" -vf "select=eq(n\,${index}),${scale}format=gray" \
    -frames:v 1 -f rawvideo "${out}/${name}.y"
  printf '%s %s 0x%08x\n' "${name}.y" "${size}" \
    "$((2147483648 + stream * 16777216 + index))" >> "${manifest}"
}

for index in 0 7 25 49; do
  extract "full_${index}" "${index}" "" "${width}x${height}"
done
for index in 0 25; do
  extract "half_${index}" "${index}" "scale=$((width / 2)):$((height / 2)):flags=bicubic," \
    "$((width / 2))x$((height / 2))"
done

run -f lavfi -i "testsrc2=size=${width}x${height}:rate=${rate}:duration=1,format=gray" \
  -frames:v 1 -f rawvideo "${out}/unstamped.y"
printf 'unstamped.y %sx%s none\n' "${width}" "${height}" >> "${manifest}"
