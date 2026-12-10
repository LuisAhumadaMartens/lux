#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 1 ]; then
  exit 2
fi

output="$1"
name="${output##*/}"
use_template=1
use_timeline=0
segment_duration=1
single_file=0
global_sidx=0

if [ "$name" = "segment-timeline.mpd" ]; then
  use_timeline=1
  segment_duration=2.1
elif [ "$name" = "segment-list.mpd" ]; then
  use_template=0
elif [ "$name" = "segment-base.mpd" ]; then
  use_template=0
  single_file=1
  global_sidx=1
fi

"${FFMPEG:-ffmpeg}" -nostdin -hide_banner -loglevel error -y \
  -f lavfi -i "testsrc=size=160x90:rate=10:duration=2,format=yuv420p" \
  -f lavfi -i "sine=frequency=1000:sample_rate=48000:duration=2" \
  -map 0:v -map 1:a \
  -c:v libx264 -threads 1 -profile:v baseline -level:v 3.0 -g 10 -bf 0 \
  -x264-params scenecut=0 -c:a aac -b:a 64k \
  -fflags +bitexact -flags:v +bitexact -map_metadata -1 \
  -f dash -seg_duration "$segment_duration" -use_template "$use_template" \
  -use_timeline "$use_timeline" -single_file "$single_file" \
  -global_sidx "$global_sidx" "$output"

if [ "$name" = "segment-list.mpd" ]; then
  python3 - "$output" <<'PY'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
text = text.replace('urn:mpeg:dash:profile:isoff-live:2011',
                    'urn:mpeg:dash:profile:isoff-on-demand:2011')
path.write_text(text, encoding="utf-8")
PY
elif [ "$name" = "segment-base.mpd" ]; then
  python3 - "$output" <<'PY'
import pathlib
import struct
import sys
import xml.etree.ElementTree as ET

namespace = "urn:mpeg:dash:schema:mpd:2011"
ET.register_namespace("", namespace)
ET.register_namespace("xsi", "http://www.w3.org/2001/XMLSchema-instance")

def tag(name):
    return f"{{{namespace}}}{name}"

def index_range(media):
    offset = 0
    while offset + 8 <= len(media):
        size, kind = struct.unpack_from(">I4s", media, offset)
        if size < 8 or offset + size > len(media):
            break
        if kind == b"sidx":
            return offset, offset + size - 1
        offset += size
    raise ValueError("FFmpeg did not write a global SIDX box")

path = pathlib.Path(sys.argv[1])
document = ET.parse(path)
root = document.getroot()
root.set("profiles", "urn:mpeg:dash:profile:isoff-on-demand:2011")
for representation in root.iter(tag("Representation")):
    media = path.with_name(representation.findtext(tag("BaseURL")))
    start, end = index_range(media.read_bytes())
    representation.remove(representation.find(tag("SegmentList")))
    base = ET.SubElement(representation, tag("SegmentBase"),
                         indexRange=f"{start}-{end}", indexRangeExact="true")
    ET.SubElement(base, tag("Initialization"), range=f"0-{start - 1}")
ET.indent(document)
document.write(path, encoding="utf-8", xml_declaration=True)
PY
fi
