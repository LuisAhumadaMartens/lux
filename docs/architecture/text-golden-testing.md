# Text rendering golden tests

Caption image goldens run through the desktop renderer's offscreen SDL GPU path
in `test/antumbra/desktop_ui/` (target `desktop_ui_golden_test`, CTest label
`golden`). The renderer uses the bundled Inter Regular font at
`antumbra/desktop_ui/fonts/Inter-Regular.ttf`; its SIL Open Font License is
next to the font. Each test fixes its viewport, media time and cue data.

## Corpus

Format goldens run real input through the production parsers and routing code
before the renderer draws it, so a parser or routing regression changes the
image. The sources are in `test/antumbra/desktop_ui/captions/`:

- WebVTT sidecar, an HLS WebVTT segment with `X-TIMESTAMP-MAP`, and a `wvtt`
  MP4 sample;
- SubRip, ASS subset and IMSC text sidecars, and an IMSC text `stpp` MP4
  sample;
- CEA-608 pop-on, roll-up and paint-on, and a CEA-708 window, decoded from
  `cc_data` bytes by `CeaDecoder` and `CaptionCueTimeline`.

Style goldens draw one cue with one display preference at a time: text colour,
text opacity, background colour, background opacity, font size scale, position
offset and captions disabled. A right-to-left cue covers direction handling.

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

- Caption edge style, window colour and opacity, and font family: the renderer
  paints one scrim and one font.
- CJK and vertical text: only Inter Regular is bundled and the renderer lays
  out horizontally.
- IMSC image profile: bitmap cues are not drawn.
- Bold, italic and underline, and multi-line cues: runs paint on one line, and
  a line break draws as a missing glyph.
- CEA row and column placement: the cue model carries the CEA column as its
  `position`, which the desktop layout reads as a vertical line. CEA goldens
  therefore set the default cue position, so they pin text and timing but not
  placement.
- ASS from a Matroska track, and ASS karaoke, transforms, and embedded fonts.

Each gap needs a golden when the matching renderer feature lands. Remove the
manual position override from the CEA cases when the placement mapping is
fixed.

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
