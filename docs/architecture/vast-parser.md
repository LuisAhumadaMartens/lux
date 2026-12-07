# VAST parser and wrapper resolution

`umbra::ads` parses a VAST response into its own value types. The types retain
the ad id, sequence and ad type; inline media files and mezzanine files;
universal ad ids; verification resources; tracking and click URLs; and raw XML
for extension elements. The `sequence` value remains on each ad so the AdManager
can form pods without making this parser depend on the ad-break model.

The parser accepts VAST 4.x and compatible 2.0 and 3.0 responses. It does not
load a schema or another XML library. It rejects DTD declarations, unsupported
entity references, malformed XML, input over the configured byte limit,
elements deeper than the configured nesting limit and documents over the
configured element count. XML external resources are never resolved.

`ResolveVastWrappers` accepts a fetch callback. The callback receives the
wrapper URI and its timeout budget; the resolver applies the response-size and
depth limits, detects repeated wrapper URIs, and merges impression, error,
tracking, click, verification and extension data into the inline ad. A failed
fetch maps to VAST error 301, a depth overrun to 302 and a response with no ads
to 303. The caller supplies the fetch callback so the provider integration can
use the platform HTTP stack and the AdManager lifecycle.

Verification tracking URLs are read from `Verification/TrackingEvents` and
only `verificationNotExecuted` events are retained. The tracking session sends
them once on ad start with `[REASON]` set to 2, because the built-in path does
not execute verification resources. Wrapper verification events are included
after resolution. Connecting the tracking session to ad playback remains
follow-up work.

The settings schema defines the wrapper depth, request timeout and response
size. Their defaults are five wrappers, 5000 ms and 1 MiB. The parser and
resolver accept explicit options so tests can exercise limits without changing
global settings.

`ExpandVastMacros` substitutes bracketed names from an explicit value map.
Unknown and incomplete tokens remain unchanged, so callers can expand only the
macros they have values for without damaging a URL.

## Linear media selection

Media files with malformed or unrepresentable numeric dimensions or bitrates
are excluded rather than passed to capability checks with truncated values.
Missing metadata retains its existing unknown-value behaviour.

The built-in selector skips mezzanine files, VPAID files, files with an unsupported delivery type, and MIME types that are not video or a supported streaming playlist. It queries the Penumbra capability provider for each remaining file and keeps only files marked supported and smooth. The ad media bitrate cap and estimated bandwidth are hard limits. Among eligible files, selection prefers the configured delivery, then the dimensions nearest the player viewport, then the highest bitrate. If no file remains, selection returns VAST error 403.

The VAST `bitrate` attribute is expressed in kilobits per second. Parsed media files store it in bits per second so selection can compare it with the capability query and bandwidth estimate. `ads.media.max_bitrate_kbps` converts to bits per second when the setting snapshot is read.

For inline schedules, creative duration and clock or percentage skip offsets
are converted to ad times. A percentage requires a valid creative duration.
The built-in provider reports skip availability at the offset and rejects early
skip requests. Playback and UI integration still need to supply ad progress.

## VMAP schedule parsing

The VMAP parser uses the same bounded XML reader. It converts linear breaks to
the scheduler model, retains inline VAST data and AdTagURI metadata, records
break tracking URIs and expands repeatAfter intervals. A malformed document is
rejected as a whole; a malformed individual break is recorded and skipped so
the remaining schedule remains usable. `ParseAdSchedule` recognises VMAP and
also wraps a single VAST response as one pre-roll.
