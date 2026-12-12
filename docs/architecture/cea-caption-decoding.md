# CEA caption decoding

`umbra::text::CeaDecoder` accepts ATSC `cc_data` triplets in presentation order. Its snapshots identify the
608 channel or 708 service and carry a presentation timestamp. The TS and MP4 demuxers
extract `cc_data` from H.264 and HEVC SEI and emit timed metadata. TS accepts Annex B NAL units; MP4 accepts
length-prefixed NAL units. The source router decodes these into caption tracks.

SEI payloads travel with their frame, so they are extracted in decode order, while the decoder needs them in
presentation order. Each demuxer therefore passes the payloads of a video track through a
`umbra::demux::CaptionReorderQueue` that sorts them by presentation time. A payload is held until a sample is
demuxed whose decode time is at or after the payload's presentation time. Presentation time never precedes
decode time, so no later payload can sort before a released one. Every video sample advances this watermark,
including frames without captions, so sparse captions are not delayed. Payloads with equal presentation times
keep their arrival order. The queue drains at the end of the stream and before a sample that is marked
discontinuous, because timestamps may restart there. A seek or restart drops the held payloads, since the
router resets the decoder at a seek. A backlog of more than 64 payloads releases the earliest, which bounds
memory for streams with unusual timestamps. A stream whose composition offsets make presentation time precede
decode time can release payloads slightly early, but it never loses any.

CEA-608 uses a 32-column by 15-row screen. The decoder handles pop-on, roll-up, paint-on, erase, carriage
return, PAC positioning, tab offsets, special characters and repeated controls. CEA-708 assembles bounded
DTVCC packets, dispatches service blocks, tracks the eight windows and decodes basic characters, the G1
Latin-1 set, window anchors, and defined G2 characters from EXT1. Reserved G2 values and unsupported G3 characters are ignored;
the G3 CC-logo has no faithful Unicode mapping here and is not substituted with a visually different glyph.
The G2 transparent-space and non-breaking transparent-space characters are approximated as U+0020 and U+00A0;
their special transparency semantics are not preserved. Unsupported C0/C1 commands and extended C2/C3
commands skip their specified parameters within the service block; effects of C2/C3 commands are not decoded.

708 SPA (two bytes) and SPC (three bytes) update the current window pen for subsequent characters.
Snapshots retain their raw parameters per styled run, including background, edge, font, size and offset;
previous characters keep their existing style. Truncated commands are discarded. Clear preserves the pen;
delete and reset discard it. Defining a window selects it; reset selects window zero. Predefined pen styles are
not applied. Window and pen state are separate for each service.
The cue adapter maps explicit italic, underline and foreground colour to the cue model; other
pen fields are not yet represented there. Foreground 2-bit RGB components expand to 8 bits, and opacity
maps to opaque, half-transparent or transparent. Flashing is approximated as opaque; this approximation is
provisional and reversible pending a rendering decision.

For 708 snapshots, `row` and `column` retain the raw vertical and horizontal window anchors.
`relative_positioning` distinguishes relative coordinates (0–99) from absolute coordinates
(vertical 0–74, horizontal 0–209); `anchor_point` retains the DefineWindow anchor-point nibble
(0–8 for the top/middle/bottom by left/center/right positions). Window dimensions are cell counts.
The cue adapter converts the anchors to per cent of the frame: absolute coordinates use a 210 by 75 grid, which
assumes a 16:9 picture, and relative coordinates are already per cent. The anchor point becomes the cue's line and
position alignment, so the coordinate names the corner or edge of the box that it anchors. The adapter clamps
out-of-range anchors to the frame.

The 608 transparent space is represented as a non-breaking space in plain-text snapshots; transparency
and other cell styling are not preserved.

608 backspace and delete-to-end edit the non-displayed memory in pop-on mode and the displayed memory in
paint-on and roll-up modes. Visible edits emit snapshots immediately; editing pop-on memory leaves the
displayed caption unchanged until the next end-of-caption swap.

The decoder returns snapshots rather than modifying a player track. The source router exposes each channel or
service as a separate caption track and translates each snapshot into the text cue model. Each screen or
window snapshot replaces its preceding cue at the snapshot time, and remains visible until another snapshot
clears or replaces it. Snapshots at the same time collapse to the last state per window. Seek and source close
clear generated caption cues and reset the decoder. Cue insertion failures are logged. Out-of-order snapshots
are inserted into the cue timeline, but their text still reflects decoder arrival order; the demuxers deliver
the metadata in presentation order, so this only matters for sources that bypass them. Each window retains at most 4096 edit boundaries; updates before its retained
history are rejected with a warning. Cue-budget eviction also limits retrospective updates to retained history.
For 608 snapshots, `row` is the first screen row that holds text and `column` is the smallest indent among the
rows that hold text. The snapshot text drops that common indent, keeps each row's extra indent as leading
spaces, and omits empty rows. The adapter places the cue at that row of 15 and that column of 32. Full edit-based
layout and styling remain to be implemented.

## Default caption selection

Lux selects one default in-band caption track after the viewer explicitly enables `text.enabled` in
the user layer. An integrator default or a platform preference alone does not select a track.
`text.auto_select=none` turns off automatic selection.

A 608 track matches when its channel equals `text.cea608.default_channel`. A 708 service matches
when it pairs with that channel. Service 1 pairs with CC1 and CC2, and service 2 pairs with CC3 and CC4.
When both formats match, `text.cea708.prefer_over_608` chooses which one to show. If only one format
matches, Lux shows that track. When no track matches, Lux shows no default captions.

Lux considers candidates as it decodes captions and updates the default when the settings change.
It preserves a different track that the viewer is already showing. If the viewer turns off the
automatic track, discovery of a preferred track leaves captions off for the current media load.

In adaptive streams, each CEA channel or service keeps its track and cue timeline across video
rendition changes, including changes to the demux track ID. Closing the source removes the text
tracks it added to the player. Tracks added by the app stay in the list.
