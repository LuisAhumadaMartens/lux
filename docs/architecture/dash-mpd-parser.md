# DASH MPD parser

`ParseDashMpd` converts an MPD string into the shared presentation model. It
accepts a caller supplied byte limit, defaults to 16 MiB, and rejects input
larger than that limit. Its XML reader is non-validating and does not resolve
external resources. A leading UTF-8 byte order mark is skipped; one anywhere
else is an error. DTD declarations and entity references other than the five
predefined XML references are rejected. Element nesting is limited to 64 and
the parser limits the document to 200,000 elements.

The parser maps MPD type and duration, live metadata, Period ids, starts and
durations, AdaptationSet ids and media types, Representation ids, bandwidth,
and RFC 6381 codec lists. A Period without an id is identified by its position,
and an AdaptationSet without an id by `#` and its position within the Period;
a Representation must still declare an id. The media type of an AdaptationSet comes from its own `contentType` or
`mimeType`, then from a `ContentComponent`, then from the first Representation that declares either, and last from the
codec family of its `codecs` (`mp4a`, `ec-3`, `opus` and the like are audio; `wvtt` and `stpp` are text). A set that
declares nothing is video, so the DASH-IF vectors that place `mimeType` on the Representation keep their audio. A Period-level `SupplementalProperty` or `EssentialProperty` with the
scheme `urn:mpeg:dash:period-continuity:2015` or `urn:mpeg:dash:period-connectivity:2015` lists the ids of the Periods
that the Period continues or connects to, separated by commas or white space, and the model keeps them as
`continuous_with` and `connected_with`. The descriptors are not required to name the preceding Period, and ids that match
no Period are kept without effect. BaseURL alternatives are resolved through each
hierarchy level in declaration order and retained on the track. SegmentTemplate
and SegmentList become resolved indexes; SegmentBase and SIDX locations remain
deferred. Relative base paths retain unresolved parent segments. The adaptive
playback path does not yet resolve nonempty relative base URLs against the
manifest URL. Base URL inheritance preserves authorities in absolute and
network-path references. SegmentTimeline runs remain compact, including
bounded negative repeats. For a dynamic MPD, a template index is bounded by `publishTime`
and `availabilityTimeOffset`; explicitly listed future segments beyond that
horizon are excluded until a later refresh.
An open negative repeat uses that horizon when the final period has no known
duration. If the publish horizon precedes the final period, its duration-based
and open-repeat indexes remain empty until segments become available, including
any finite availability offset. Duration-based templates retain a final segment
that starts before a fractional period end. Tick conversions avoid intermediate
multiplication overflow while rejecting results outside the representable range.
`endNumber` limits timeline and duration-based templates before the segment
limit is checked. Earlier timeline runs consume their share of the numbered
range; a final open repeat still needs a finite period or publish horizon.
For dynamic MPDs, known period durations limit generated runs independently
of the publish horizon, so an availability offset cannot extend a
duration-based template beyond the period. Without a usable publish horizon,
a known period duration still bounds its dynamic template.

When a dynamic MPD has a timed period without a duration followed by periods
without determinable starts, the parser omits that early-available tail from
the presentation until a refresh supplies timing. The last timed period
remains open-ended and uses the publish horizon for its index. An untimed
period followed by a timed period is rejected, as is an indeterminate
non-initial start in a static MPD. Period starts must be strictly increasing,
including when durations are explicitly supplied. The parser still assumes a
zero start for an initial dynamic period without `start`; it does not retain
or prefetch initialisation data from omitted early-available periods.

SegmentList tick advancement and presentation-time offset subtraction are
checked for signed overflow, as are EventStream offsets and Period ends.
Overflowing values and Period timing outside the finite media-time range
return an invalid-manifest error rather than wrapping or saturating.

SegmentTemplate initialisation URLs expand representation identifiers,
bandwidth and escaped dollar signs per representation before URL resolution.
Segment number and time identifiers are invalid in an initialisation template.
For SegmentTemplate, SegmentList and SegmentBase, an `Initialization` element
without `sourceURL` uses the resolved base URL; its optional byte range is
preserved and validated. An explicit SegmentTemplate `initialization` attribute
takes precedence over the element.
SegmentList entries without a `media` attribute also use the resolved base URL,
including its query, and retain their `mediaRange`.
For a final open SegmentList timeline repeat without a finite period end, the
number of listed segment URLs bounds the repeat. A finite period end still
limits the timeline, and a list with more URLs than timeline entries is rejected.
The `ffmpeg-static.mpd` parser fixture was generated from
`test/umbra/demux/fixtures/progressive_faststart.mp4` with
`ffmpeg -i progressive_faststart.mp4 -c copy -f dash -seg_duration 1 index.mpd`.

Role, Accessibility, AudioChannelConfiguration, ContentProtection,
EssentialProperty, SupplementalProperty, `UTCTiming`, `Location`,
`PatchLocation`, and EventStream data are mapped into the shared presentation
model. UTC synchronisation, availability and refresh are described in the
[live DASH architecture](dash-live.md). Unknown
EssentialProperty schemes exclude the containing AdaptationSet or
Representation and produce a warning. A fractional `xs:duration` second keeps at most
six digits and truncates the rest, so `PT653.781333333S` reads as 653.781333
seconds. Calendar components in `xs:duration`
are measured from availabilityStartTime. When that attribute is absent, the
Unix epoch is the deterministic calendar anchor for static presentations.

ContentProtection records `cenc` or `cbcs`, a single UUID default key ID,
known Widevine, PlayReady, FairPlay and W3C Common system IDs, complete
base64-decoded version 0 or 1 PSSH boxes, and a DASH-IF `Laurl` licence URL.
UUIDs are stored as bytes irrespective of letter case. Invalid PSSH boxes,
mismatched system IDs and unknown systems are ignored with a warning. Licence
URLs are retained without resolving relative URLs. XML text is joined across
comments and trimmed of surrounding whitespace. The XML reader matches local
names rather than namespace URIs.
PlayReady `pro` objects are not retained because the model cannot distinguish
them from PSSH data. Protection is currently stored on the switching set:
representation-level declarations are combined there, so differing keys or
licence URLs across representations cannot be represented independently. The
model retains only one default key ID and licence URL. It defaults to `cenc`
when the scheme is absent. The `mp4protection` value may include a colon and
one to eight hexadecimal version digits. Unsupported or malformed values are
rejected.
