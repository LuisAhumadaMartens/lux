# Text rendering golden tests

Caption image goldens run through the desktop renderer's offscreen SDL GPU path
in `test/antumbra/desktop_ui/` (target `desktop_ui_golden_test`, CTest label
`golden`). The renderer uses the bundled Inter Regular font at
`antumbra/desktop_ui/fonts/Inter-Regular.ttf`; its SIL Open Font License is
next to the font. Each test fixes its viewport, media time and cue data.

## Corpus

Format goldens run input through the production parsers and routing code
before the renderer draws it. The text fixtures are in
`test/antumbra/desktop_ui/captions/`.

- WebVTT sidecar, an HLS WebVTT segment with `X-TIMESTAMP-MAP` after the
  33-bit MPEG-TS timestamp rollover, `wvtt` tracks in progressive and
  fragmented MP4, and a placement sidecar with a top line, a narrow cue that
  wraps at a percentage-based line
  position, and two competing bottom cues, one spanning two lines. The HLS case
  checks fixed media times before, during, and after the mapped cue. Both
  MP4 layouts use the production demuxer and source router. They share one
  reference for the positioned cue and check its start and expiry between
  empty samples.
- SubRip and IMSC text sidecars, and IMSC text `stpp` tracks in progressive
  and fragmented MP4. Both MP4 layouts route the opening sample through the
  production demuxer. They share images for two cue starts and check the
  gap between the cues and the expiry of both cues. The sidecar region
  goldens capture two simultaneous cues at origins set by named styles,
  then the lower cue alone after the upper cue expires.
- ASS sidecars with script-resolution font scaling, event margins, explicit
  positioning, inline colour and size changes, style reset, line breaks, and
  hard spaces. An SSA sidecar covers legacy alignment at three points in a
  fade. A fallback case checks that unsupported karaoke and transform tags
  produce a parser warning and leave the caption visible in its original
  style;
- CEA-608 pop-on, roll-up and paint-on, and CEA-708 windows, decoded from
  `cc_data` bytes by `CeaDecoder` and `CaptionCueTimeline`, including a 608
  pop-on with two indented rows. The timed sequences cover a hidden pop-on
  page before its reveal, a two-row roll-up that scrolls out its oldest line,
  and paint-on text that grows until an erase command clears it. The 708
  sequence places two windows at different anchors. It checks that a hidden
  window stays invisible until shown, that hiding and showing it preserves its
  text, and that deleting the first window leaves the second visible until
  it too is deleted. Each checkpoint checks the active cue text exactly and
  compares the rendered frame with a reference image.
- CEA-608 and CEA-708 carried in H.264 SEI messages in MPEG-TS, progressive
  MP4, and fragmented MP4. The goldens reuse the player conformance fixture
  in `test/umbra/player/`. The production source router demuxes the media
  and builds the `CC1` and `SERVICE1` tracks. The renderer captures each
  track separately at a fixed time when both are active. The enlarged text
  ensures the image comparison detects a missing two-letter caption.

Style goldens draw one cue with one display preference at a time: text colour,
text opacity, background colour, background opacity, window colour, window
opacity, the four edge styles, font size scale, position offset and captions
disabled. The edge goldens enlarge the text to 2.5 times and clear the
background so that the edge is several pixels wide and visible against the
frame. A right-to-left cue covers direction handling.

`tools/conformance/manifest.py` checks the registered cases. Every golden must
exist, be exercised by a test in `caption_golden_test.cc` and be registered, and
the registered style keys must match the vocabulary.

## Regression proof

`OnePixelLayoutShiftFailsWithDiffArtefacts` renders the WebVTT sidecar case with
the cue moved by one pixel. The comparison must fail against the committed
golden, and the actual and difference images must be written. The test removes
them afterwards so CI artefacts only contain real failures.

## Not yet covered

The desktop renderer does not yet draw these, so no golden claims them:

- Caption font family: the renderer paints one font.
- CJK and vertical text: only Inter Regular is bundled and the renderer lays
  out horizontally.
- IMSC image profile: bitmap cues are not drawn.
- Bold, italic and underline: the renderer paints one weight and one slope.
- Right-to-left text in a multi-run cue: words reorder within one run only.
- ASS from a Matroska track, embedded fonts, and animated karaoke and transforms.

Each gap needs a golden when the matching renderer feature lands.

## Stability

Goldens are compared with a tolerance and the text is shaped and rasterised on
the CPU, so Metal and Vulkan runs share references. Before merging a change to
this corpus, run `--gtest_repeat=20` on the target. The twenty-consecutive-CI-run
criterion can only be observed on the hosted runners after the cases have landed
on `main`.

Images are RGB PNG files. A pixel counts as different when any channel differs
by more than 24. A frame fails when more than 0.4 per cent of its pixels exceed
that threshold or when the mean channel difference exceeds 0.5. On failure the
test writes the rendered image and a red-on-black difference image under
`build/debug/test/antumbra/desktop_ui/actual/`. The CI build job uploads these
files with its reports.

To update a reference, inspect the rendered output from a failed test. Run the
focused case with `LUX_UI_GOLDEN_UPDATE=1`, review the changed PNG, and run
the complete `golden` label. Do not update references to make a regression
pass. The conformance manifest records text format, source and style-key
coverage.

Linux address-sanitizer CI keeps the lavapipe driver loaded for GPU tests via
`LUX_LAVAPIPE_LIBRARY`. This retains the driver's process-lifetime state and
its symbols through the leak check; leak detection remains enabled.
