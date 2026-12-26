# HLS blocking reload and delta updates

Low-latency HLS replaces playlist polling with delivery directives: query
parameters that a server defines in RFC 8216bis section 6.2.5. This page
describes how `umbra::manifest` uses them. The component is `HlsDeliveryState`
in `umbra/manifest/hls_delivery.h`, driven by `HlsMediaPlaylistRefresher`.

## One state per playlist

Each media playlist the refresher polls owns one `HlsDeliveryState`. It holds
the last full playlist as text, a summary of it and the time it arrived. The
state is a value type. The refresher copies it into each request's receiver,
the receiver merges and parses on the transport thread, and the updated copy
returns to the refresher's sequence with the parsed result. Nothing is shared
between threads.

`SummarizeHlsPlaylist` scans a playlist for the few fields the state needs:
the media sequence number, the number of complete segments, the number of
`EXT-X-PART` tags after the last segment, `EXT-X-SKIP`, `EXT-X-ENDLIST`,
`PART-INF`, the target duration and `EXT-X-SERVER-CONTROL`. It does not build a
presentation. The regular parser still parses every playlist that is
delivered.

## Request rules

`NextRequest` returns the URI for the next reload. A first request can carry
directives from a rendition report. A request after a resync uses the plain
playlist URI.

| Condition | Directive |
| --- | --- |
| `CAN-BLOCK-RELOAD=YES` and `hls.ll.blocking_reload` | `_HLS_msn` is the sequence number after the last complete segment. `_HLS_part` is the number of trailing parts, or 0, and is sent only when `PART-INF` is present. |
| `CAN-SKIP-UNTIL` and `hls.ll.delta_updates`, and the held playlist is no older than half the skip boundary | `_HLS_skip=YES`, or `v2` when `CAN-SKIP-DATERANGES=YES`. |
| Held playlist has `EXT-X-ENDLIST` | None. |

Directives are appended in the order msn, part, skip. Before appending, the
state removes any `_HLS_msn`, `_HLS_part` and `_HLS_skip` parameters from the
playlist URI, so a redirected final URI never carries a stale directive into
the next request. Other query parameters, including `_HLS_pathway` and
`_HLS_throughput` from content steering, are kept.

While blocking reload is advertised the refresher schedules the next request
as soon as a reply changes the playlist text, because the server holds the
request until something new exists. Parts alone change the text, although they
do not change the segment index. A reply that changes nothing falls back to the
regular polling delay, which prevents a hot loop against a server that answers
at once.

## Timeout

A blocking request cannot rely on the transport's idle timer, because the
server holds it on purpose. For a playlist with a known target duration, the
blocking reload timeout is `hls.ll.blocking_reload_timeout_factor` target
durations. Servers answer 503 after about three target durations, so the
default of 4.0 lets the server answer first. The refresher yields earlier if
another playlist becomes due before the timeout. When the timeout fires, the
refresher cancels the request and reloads in full, without directives.

## Delta merge

`MergeHlsDeltaPlaylist` rebuilds the full playlist from the held one and a
delta reply. The server replaced the oldest segments with `EXT-X-SKIP`, so the
merge takes the segments the tag stands for from the held playlist and leaves
every other line of the reply in place.

1. The held playlist is split into a header, one block per complete segment
   and the tail. A block is every line from the end of the previous segment up
   to and including the segment URI. `EXT-X-DATERANGE` lines belong to no
   block.
2. The reply's media sequence number minus the held one gives the offset of the
   first skipped segment. The merge needs `offset + SKIPPED-SEGMENTS` blocks.
   If the held playlist does not start early enough or ends too soon, the
   outcome is `kNeedsFullReload`.
3. The state a skipped segment relied on can be declared before it. The merge
   replays the `EXT-X-KEY` and `EXT-X-MAP` lines of the dropped leading blocks
   and puts the surviving ones, keys first, in front of the first spliced
   block. It skips any declaration that block makes again.
4. With `RECENTLY-REMOVED-DATERANGES` present (a `v2` reply), held date ranges
   that the reply does not repeat and does not list as removed are kept.

The result is the playlist a full reload would have returned. A property test
checks this over 300 random windows with changing keys, maps and
discontinuities.

## Failures

| Event | Action |
| --- | --- |
| Reply has `EXT-X-SKIP` and the merge needs history the state lacks | One full reload with no directives. The next reply, a full playlist, restores normal requests. The refresher reports no failure. |
| Reply has `EXT-X-SKIP` but the request had no `_HLS_skip` | Invalid manifest. |
| HTTP 400 to a blocking or delta request | Resync: the next request has no directives. Not reported as a failure. |
| HTTP 503 to a blocking request | Retry after 500 ms, doubling to a cap of 4 s, reset by the next playlist. Reported through the refresh update so the recovery policy of [ADR-0018](../adr/0018-error-model-and-recovery.md) sees it. |
| Blocking request exceeds its timeout | Resync as for 400. |
| Any other status | The existing failure path. |

A 400 to a plain reload is an ordinary failure, because it cannot be a
directive problem.

## Rendition reports

A low-latency server lists its other renditions in `EXT-X-RENDITION-REPORT`
tags, each with the playlist `URI` and the `LAST-MSN` and `LAST-PART` of that
rendition. The refresher can use them when the player switches rendition to
start the new playlist at the live edge without a tune-in request.

- When rendition reports are enabled, the refresher remembers reports with a
  `LAST-MSN` from video or alternate audio playlists that advertised
  `CAN-BLOCK-RELOAD`. A new report for the same playlist replaces the older
  one.
- When a selection change adds a playlist the refresher has not polled, it
  looks for a report no older than 10 seconds with the same URI after
  dot-segment normalisation. If blocking reloads are enabled and no other
  playlist is due, the first request carries `_HLS_msn=LAST-MSN` and, when the
  report has it, `_HLS_part=LAST-PART`. The part already exists, so the server
  can answer at once. This request has no playlist-derived timeout because
  the refresher has yet to receive the new playlist's target duration. The
  refresher can yield when another playlist becomes due, and an HTTP 400 reply
  falls back to a plain reload.
- Every later request of that playlist follows the ordinary rules, driven by
  the playlist that came back.
- A report is used once. Reports older than 10 seconds are discarded, and a
  report is never used with `hls.ll.blocking_reload` off.

For a live stream, the subtitle loader waits for the selected audio and video
playlists and for the subtitle track to be enabled. It uses the same report
cache and delivery directives for the first request.
If the cache has no matching report or the directed request fails, the loader
requests the plain playlist.
Subtitle requests run independently of the audio and video refresh schedule. If
any of the settings for rendition reports, low-latency mode or blocking reloads
are off, subtitle playlists load as soon as the source opens. With all three
settings on, on-demand streams load subtitle playlists once the player
identifies the presentation as static.

## Subtitle playlist reloads

A subtitle playlist without `EXT-X-ENDLIST` is reloaded with a plain request.
The next request follows one target duration after a playlist that added a
segment, and half a target duration after one that did not (RFC 8216, section
6.3.4). Only segments with a new media sequence number are fetched, and a failed
segment is fetched again after the next reload. A failed or unreadable reload
of a live playlist is retried after 1, 2, 4, 8 and 16 seconds, then every
30 seconds. A subtitle failure never fails playback. Reloads stop at
`EXT-X-ENDLIST` and while the track is disabled, and resume when the
application enables it.

## Subtitle timing

Playback of a multivariant playlist rebases audio and video onto the
presentation timeline, which starts at zero whatever the first container
timestamp is. A WebVTT segment with `X-TIMESTAMP-MAP` is timed on the container
clock, so its cues take the same shift as the video of the same discontinuity.
The loader holds such a segment until the first sample of that discontinuity
has fixed the shift. Other segments start where their media segment starts: on
a live stream the loader matches it to the video playlist by
`EXT-X-PROGRAM-DATE-TIME`, or by media sequence number without one.

A cue repeated in the next segment is stored once. A cue that begins before the
presentation timeline is clipped to it.

Which rendition to switch to, and when, stays with the ABR rules. Switching
only at `INDEPENDENT=YES` part boundaries needs part fetching, which belongs to
#222.

## Settings

| Key | Default | Meaning |
| --- | --- | --- |
| `hls.ll.enabled` | `true` | Play a low-latency playlist at its `PART-HOLD-BACK` latency. When false, or when the server fails the profile check, the playlist plays at regular latency. |
| `hls.ll.blocking_reload` | `true` | Use blocking reload when the server advertises it. Requires `hls.ll.enabled`. |
| `hls.ll.delta_updates` | `true` | Ask for delta updates when the server advertises them. |
| `hls.ll.blocking_reload_timeout_factor` | `4.0` | Client timeout of a blocking request in target durations, from 1.0 to 6.0. |
| `hls.ll.use_rendition_reports` | `true` | Start a newly selected playlist with a directed blocking reload built from a rendition report. |

## Low-latency mode

`DecideHlsLowLatency` in `umbra/manifest/hls_low_latency.h` decides whether a
live HLS presentation plays in low-latency mode. The live timeline builder asks
it on every refresh, and `AdaptiveSource` asks it to log the reason.

A playlist without `EXT-X-PART-INF` is a regular live playlist. It gets no
reason, because nothing was refused. For a playlist with `EXT-X-PART-INF` the
decision follows these rules in order.

1. `hls.ll.enabled` false: regular latency, reason `hls.ll.enabled is false`.
2. No `PART-HOLD-BACK`, or one shorter than two `PART-TARGET` durations, which
   the playlist rules forbid: regular latency.
3. A `PART-HOLD-BACK` of at least two target durations is low-latency mode.
   The client is not closer to the live edge than a regular client would be, so
   it needs no profile.
4. A closer `PART-HOLD-BACK` needs the server profile. The playlist must carry
   `CAN-BLOCK-RELOAD=YES` and at least one `EXT-X-PROGRAM-DATE-TIME`. If either is
   missing the player stays at regular latency and logs the reason at info level
   in the manifest category, once per change.

Low-latency mode makes the timeline target `PART-HOLD-BACK`, and it keeps
blocking reloads on. When it is refused the target is `HOLD-BACK` (or three
target durations) and blocking reloads follow `hls.ll.enabled` alone.

The profile also asks for HTTP/2 or HTTP/3. The port contract does not report
the protocol version of a response, so Umbra cannot check it yet and does not
treat its absence as a failure.

## Preload hints

The parser keeps the first `EXT-X-PRELOAD-HINT` of type `PART` and the first of
type `MAP` as `HlsPresentationExtension::part_preload_hint` and
`map_preload_hint`. Hints of any other type, and later hints of a known type,
are ignored. A `BYTERANGE-START` without `BYTERANGE-LENGTH` is an open-ended
range. A zero or negative value is a parse error.

## Scripted origin

`tools/conformance/ll_hls_origin.py` is a low-latency HLS origin for tests. It serves a live playlist
over loopback HTTP from the four `abr_ts_baseline_160x90` segments, preceded by six history segments that
repeat the first one behind an `EXT-X-DISCONTINUITY`. The history makes the window long enough for a delta
update to skip segments. Each segment is cut into four parts of half a second, and the playlist lists the
published parts, the preload hint for the next one and, once every part is published, `EXT-X-ENDLIST`.

- **Publication.** The test publishes parts itself, or starts a pacer that publishes one part per interval.
- **Blocking reload.** A request with `_HLS_msn` and `_HLS_part` waits until that part or segment exists, answers
  400 when the request is beyond the advance limit, and answers 503 after a block timeout.
- **Delta updates.** A request with `_HLS_skip=YES` receives an `EXT-X-SKIP` tag for every segment older than
  `CAN-SKIP-UNTIL`.
- **Longer streams.** `discontinuity_every` puts an `EXT-X-DISCONTINUITY` before every nth segment, so a test can
  repeat the fixtures for as long as it needs. `pad_transport_stream` adds null packets to give a rendition the size
  its bitrate calls for.
- **Shaped link.** A `Link` carries every response at the rate its schedule sets for the time since it started, so a
  test can step the bandwidth down and up. Each chunk of a response is timed from the moment the one before it was due,
  not from the moment the sending thread woke, so a host with coarse timers does not turn late wake-ups into a slower
  link. A link that has been idle saves no capacity for later.
- **Faults.** A `Fault` answers the nth blocking request with a chosen status. It can hold the response while
  the origin publishes more parts. A delta fault inflates the skipped count of the nth delta reply so that
  the merge needs history the player does not hold.
- **Parts.** `part_hold_back_seconds` sets the advertised `PART-HOLD-BACK`. The default, three part durations, is
  closer to the edge than two target durations, which a player may only use against a server that meets the
  low-latency profile; the origin speaks HTTP/1.1 and does not. Four seconds or more lets a player fetch parts from
  it. A request for the hinted part is answered 404 until the part is published, or held until then when
  `hold_hinted_parts` is set.
- **Request log.** Every request is recorded with its query, response status, arrival and response times, and
  whether it asked for the part that was only hinted at that moment. The response timestamp marks when the origin
  starts replying. The timestamps use the same monotonic clock as the `lux-cli` evidence log. On macOS, the origin
  uses `CLOCK_MONOTONIC_RAW` to match the C++ steady clock.

`test/antumbra/apps/cli_ll_hls_test.py` plays the origin through `lux-cli --headless` and checks the log. The
CTest names are `lux_cli_ll_hls_<scenario>`:

| Scenario | What the log must show |
| --- | --- |
| `blocking-reload` | Every playlist request after the first blocking one carries `_HLS_msn`, so nothing polls. The requests name each part once, in order. |
| `polling` | With `hls.ll.blocking_reload` off, no request carries a blocking directive. |
| `delta-updates` | Requests carry `_HLS_skip=YES` and the merged playlists deliver every segment once. |
| `no-delta-updates` | With `hls.ll.delta_updates` off, no request carries `_HLS_skip`. |
| `missing-history` | A delta reply that skips unknown history causes exactly one request without directives, after which blocking requests resume. |
| `bad-request` | A 400 reply causes exactly one successful request without directives during low-latency playback. |
| `unavailable` | The origin publishes two more parts before replying with 503. The player retries the same part after the back-off. |
| `parts` | With a four-second part hold back and held hints, parts are fetched once each, at least one is requested while it is only hinted, none fails, and no segment is fetched whole after its parts. |
| `failing-hints` | When the origin refuses hinted requests, playback goes on and every refused part is fetched once the playlist lists it. |
| `no-preload-hints` | With `hls.ll.preload_hints` off, parts are still fetched but none is requested while it is only hinted. |
| `bandwidth-step` | Two renditions over a link that steps from 5 to 1.25 Mbit/s and back. The player switches up, down and up again, never reports `waiting` after it starts, stays within a second of the four-second target, ends within half a second of it, and asks for no playlist without directives after the first load. |

Every scenario must end with exit status zero. The first five play at regular latency and must fetch each live
segment exactly once. The `parts`, `failing-hints` and `no-preload-hints` scenarios require the player to fetch a
segment whole only if it hasn't already fetched its parts. Once `EXT-X-ENDLIST` arrives, the player can fetch the
final segment whole after fetching its parts
([ADR-0062](../adr/0062-deliver-ll-hls-parts-as-chunks-of-their-parent-segment.md)). The recovery tests require the
fault and successful reload to occur between `playing` and `ended`, with no `waiting` event in that interval.
After the reload, the player must request another part that the origin answers with HTTP 200, and present another
video frame. The recovery tests allow at most one whole request per live segment. These tests cover single
scripted faults with a four-second part hold-back. `bandwidth-step` has no history segments, so it joins at the
start of the timeline; a join further in shows no video until the port clock reaches it
([#1980](https://github.com/LuisAhumadaMartens/Lux/issues/1980)). It sets `abr.ll.estimator=request` because
successful media responses carry already published bytes. The estimate includes time between body chunks,
including late sender wake-ups, so the scenario measures the shaped link across each response.
The lower rendition carries approximately 760 kbit/s against its advertised 800 kbit/s, giving its short
responses enough data to measure the recovered link when the sender wakes late.
The stall limit that [D-13](https://github.com/LuisAhumadaMartens/Lux/issues/13) leaves to
[#223](https://github.com/LuisAhumadaMartens/Lux/issues/223) is zero: a 400 or 503 reply to a blocking reload
recovers only if playback never reports `waiting`. Pending decision 149 records the limit. A longer allowance
needs a stall measurement that the tests do not have. The tests in
`tools/conformance/test_ll_hls_origin.py` cover the origin itself.

## Not yet covered

Parts and hinted parts are fetched as
[ADR-0062](../adr/0062-deliver-ll-hls-parts-as-chunks-of-their-parent-segment.md) describes. Still open on #222:

- `TYPE=MAP` preload hints are parsed but not requested ahead;
- no run plays closer to the edge than two target durations, because that needs an origin that speaks HTTP/2 or
  HTTP/3, such as mediamtx;
- the latency reached against a real origin is not measured.
