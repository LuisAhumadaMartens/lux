# CEA caption decoding

`umbra::text::CeaDecoder` accepts ATSC `cc_data` triplets in presentation order. Its snapshots identify the
608 channel or 708 service and carry a presentation timestamp. The TS and MP4 demuxers
extract `cc_data` from H.264 and HEVC SEI and emit timed metadata. TS accepts Annex B NAL units; MP4 accepts
length-prefixed NAL units. The source router decodes these into caption tracks, but does not yet reorder the
metadata by presentation time, so B-frame streams can produce incorrect captions.

CEA-608 uses a 32-column by 15-row screen. The decoder handles pop-on, roll-up, paint-on, erase, carriage
return, PAC positioning, tab offsets, special characters and repeated controls. CEA-708 assembles bounded
DTVCC packets, dispatches service blocks, tracks the eight windows and decodes basic characters and window
anchors. Unsupported commands are skipped within their bounded service block.

The decoder returns snapshots rather than modifying a player track. The source router exposes each channel or
service as a separate caption track and translates each snapshot into the text cue model. The current cue
duration is provisional; full edit-based cue lifetime, 608 grid positioning, and styling remain to be implemented.
