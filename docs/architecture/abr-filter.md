# Rendition filtering

`umbra::abr` applies rendition filtering before the hybrid ABR rules choose a
candidate. `QueryRenditionCapabilities` translates manifest video tracks into
`CapabilityRequest` values. Penumbra's `CapabilityProvider` reports support,
smoothness, and preferred output mode for each track. The request includes the
video codec string, dimensions, frame rate, bitrate, MIME type, and HDR range.
Query errors propagate to the caller.

## When the source asks

`AdaptiveSource` asks the port's `CapabilityProvider` about the renditions it may
choose automatically. `SourceRouter` hands it the provider through
`AdaptiveSourceConfig::capabilities`. A source built without a provider treats
every rendition as eligible.

- The source asks at the first automatic decision that sees a rendition, for the
  renditions that have no answer yet, and keeps each answer by track identifier.
  A rendition is asked about once per presentation, not at every decision.
- A presentation update keeps answers for candidates whose decoding inputs
  are unchanged. It asks about new or changed candidates at the next decision,
  including a candidate with a reused track identifier and a different codec.
- A track without an identifiable video codec stays eligible. The web MSE port
  uses the browser's MIME type support for eligibility because its synchronous
  query has no separate playback smoothness measurement.
- A failed query leaves the capability list empty for that decision, so every
  rendition stays eligible as before. The source logs the failure once and does
  not ask again until the presentation changes.
- If the port rejects every rendition of the set, the filter returns no
  candidates and the source keeps its current rendition. The decoder reports the
  failure when it cannot open the stream, as before.

## Filter inputs and output

`FilterRenditions` is pure and deterministic. It receives generic rendition
descriptors, capability results and a value policy. Its eligible indices
identify the only descriptors the ABR policy may consider. Its excluded entries
carry the descriptor identifier and one reason: unsupported, not smooth, manual
selection, maximum height, maximum bitrate, data saver, CMSD, decode-drop cap,
viewport, or output mode. If the filter excludes every descriptor, the policy
returns those reasons alongside its `kNoCandidates` decision.

If a supported rendition in the switching set uses punch-out output, the
filter excludes texture renditions before applying the viewport cap. On the web,
this gives Media Source Extensions priority and limits automatic switches to its
renditions.
Renditions whose output mode is unknown remain eligible under the other checks.

The policy converts its candidates to descriptors and passes the filter result
to its selection rules. CMSD and decode-drop limits are part of the filter
policy, so their exclusions are returned with the other reasons.
`AbrDecision::excluded_renditions` preserves the filter's exclusions for the
caller. The filter and policy do not read platform or playback state while
deciding.

The limits are intersected:

- `abr.max_height` and `abr.max_bitrate_bps` use zero for no limit;
- data-saver and CMSD bitrate caps and a decode-drop height cap can be supplied
  by the policy input;
- when `abr.cap_to_viewport` is true, the cap is the smallest supported and
  smooth rendition height at least as large as the viewport in device pixels;
- if all available renditions are shorter than the viewport, the tallest
  supported and smooth rendition is the viewport cap;
- a manual selection keeps only the selected track after capability checks.

## Settings timing

The schema marks `abr.max_height` and `abr.max_bitrate_bps` as `next_load`.
The caller takes one settings snapshot when a load starts and uses that snapshot
for every ABR decision during that load. New values apply to the next load.
`abr.cap_to_viewport` is `live`; the caller supplies its current value and the
current viewport height on each decision. Resizing therefore recalculates the
eligible indices without replacing the load snapshot. The filter itself only
receives values and does not access the settings store.

The viewport height and the decode-drop cap come from
[adaptation limits](adaptation-limits.md): the port reports its display box and
the height at which its dropped-frame trigger fired, the source pulls both with
the live preferences at each decision, and `ApplyOutputCaps` writes
`cap_to_viewport`, `viewport_height_pixels` and `decode_drop_max_height` before
the filter runs. `AdaptiveSource` does this at every automatic decision, with the
settings snapshot that `SourceRouter` takes for the load supplying `abr.max_height`
and `abr.max_bitrate_bps`.

The presentation model supplies frame rate, bit depth and video range. The
capability query includes frame rate and range; codec profile and bit depth
travel in the codec string as defined by ADR-0029.
