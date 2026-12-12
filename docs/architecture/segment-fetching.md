# Segment fetching

`umbra::fetch` (`umbra/fetch/`, namespace `umbra::fetch`) decides what each active stream downloads next and issues
every request through the HTTP transport of the [port contract](port-contract.md). It follows the split of Shaka's
`StreamingEngine` and Media3's `LoadControl`: a policy says whether to load, and the loaders decide how. The module
is engine-internal. Its headers are in `umbra/fetch/internal_include/umbra/fetch/` and are not installed, and it
includes no platform header. It depends on `umbra::base`, `umbra::manifest`, `umbra::source` (URL resolution and CMCD)
and the Penumbra interface, so it builds and tests against the fake transport and needs no libcurl.

Retries, backoff and failover belong to the error ladder of [ADR-0018](../adr/0018-error-model-and-recovery.md),
described in [error recovery](error-recovery.md). The fetcher reports a failure and stops that stream until `Retry`,
`Seek` or a new track selection. Every failure status carries a `FetchFailure` payload (`fetch_failure.h`) with the
request URL, request class, HTTP status and a valid `Retry-After`, which the ladder reads.

## Shape

| Header | Contents |
|--------|----------|
| `fetch_types.h` | `FetchConfig`, `LoaderState`, `LoadWindow` and `LoadPolicy`, `SegmentSink`, `TransferTimingSink`, `IndexResolver` |
| `init_cache.h` | `InitCache`: least recently used map keyed by URL and byte range |
| `segment_fetcher.h` | `SegmentFetcher`, `StreamSelection`, `FetcherDependencies` |

One `SegmentFetcher` owns a loader per `StreamKind` (video and audio; text joins in M3). Every method must run on the
control sequence ([ADR-0015](../adr/0015-threading-and-task-runners.md)). The transport may call back from any
thread, so the callbacks only post a task to the control sequence, and nothing blocks. A callback for a request that
was cancelled finds no request and is dropped.

## Loader states

| State | Meaning |
|-------|---------|
| `kIdle` | Nothing queued: the buffer goal is reached, or the stream ended, or no track is selected |
| `kLoadingIndex` | A deferred index (HLS media playlist, DASH `sidx`) is being fetched |
| `kLoadingInit` | The oldest undelivered item is an initialisation segment |
| `kLoadingMedia` | The oldest undelivered item is a media segment |
| `kWaitingForAvailability` | A dynamic presentation has no segment past the frontier yet |
| `kError` | A request failed; the sink has been told. `Retry` or `Seek` resumes |

## What a loader queues

Each stream keeps an ordered queue of items: an index, an HLS key, an init segment or a media segment. Planning runs whenever
something changes (a completion, `Seek`, `SelectTrack`, `UpdateTrack`, `OnBufferChanged`):

1. The frontier is the presentation time at which loading continues. After a seek it is the target. Afterwards it is
   the end of the last queued segment. `LocateNext` finds the segment that holds it, the first one after a gap, or
   the first one when the frontier lies before the window. Segments flagged as gaps are skipped without requests.
   In a dynamic playlist a gap beyond the prefetch window is not consumed, so a refresh can fill it before loading
   reaches it. Static gaps are skipped even beyond the window, allowing a trailing gap to reach end of stream.
   Refreshing a track does not revoke media items already queued or in flight if they later become gaps.
   Choosing by time, not sequence number, keeps an ABR switch correct when the tracks number their segments
   differently.
2. The `LoadPolicy` returns a `LoadWindow` for the stream. Planning stops at the first segment that starts at or
   after `prefetch_until`, except for static gaps, and when the estimated bytes of the queue would exceed
   `byte_budget`. The estimate is the byte range length if there is one, otherwise `bandwidth * duration`. The first
   queued segment is always allowed,
   which keeps the goal at no less than one segment ([ADR-0034](../adr/0034-buffer-model-and-memory-budgets.md)).
   The buffer manager (#124) implements `LoadPolicy` and calls `OnBufferChanged` when the buffer drains.
3. A segment whose `init_index` names a section that differs from the last queued one is preceded by an init item.
   This handles an HLS `EXT-X-MAP` change and a track switch with the same code. A cached init segment is queued as
   already complete.
4. An HLS key item precedes every init or media item that needs it. Keys use `kManifest` requests. Requests for the
   same resolved URI and key tag share one fetch across streams; a changed tag creates a new cache entry, including
   when the URI is reused. Media and init requests wait until their key is available.
5. At most `max_queued_segments_per_stream` media items wait in a queue.

Index URLs and URLs from an already resolved track use `StreamSelection::base_url`, which the caller sets to the final
URL of the manifest after redirects (RFC 3986 section 5). Deferred HLS playlists instead supply the base for their
own segment, init and key URLs. A byte range becomes a `Range` request and must be
answered with 206 and exactly that many bytes. A body of the wrong size is `DataLoss`. Other statuses map to
`PermissionDenied`, `NotFound`, `DeadlineExceeded`, `Unavailable` or `InvalidArgument`.

AES-128 HLS keys must use `KEYFORMAT="identity"` and contain exactly 16 bytes. A playlist over HTTPS cannot fetch a
key over HTTP unless `hls.keys.allow_insecure_key_uri` is enabled. The explicit IV is used when present; otherwise
the media sequence number is encoded as a 16-octet, big-endian value. The port's optional crypto provider receives
ciphertext as HTTP chunks, retains the final block and validates PKCS#7 padding at completion. A sink that opts into
streaming media receives plaintext chunks as soon as the provider releases them and receives a completion callback
only after padding validates. A bad key or padding failure carries the `MediaCorrupt` detail. Key bytes are never
written to logs or traces. `SAMPLE-AES`, `SAMPLE-AES-CTR` and non-identity key formats fail as unsupported.
The settings runtime maps `hls.keys.allow_insecure_key_uri` to `FetchConfig::allow_insecure_key_uri`.

## Request classes and caps

The class of a media item is decided when it is dispatched, not when it is queued. A segment that starts before
`demand_until` is `kMedia`. A later one inside the goal is `kPrefetch` and becomes `kMedia` once the playhead
approaches. An index and HLS key are `kManifest` requests and an init segment is `kInit`. Dispatch orders candidates by class (manifest,
init, media, prefetch), then by segment start time, then by stream. A request starts only when all of these hold:

| Limit | Default | Range |
|-------|---------|-------|
| Total requests in flight | 6 | 1 to 16 |
| Requests per host (authority of the URL) | 6 | 1 to 8 |
| Per class: manifest, init, media, prefetch | 2, 2, 4, 2 | at least 1 |
| Media requests per stream (`max_media_requests_per_stream`) | 1 | at least 1 |

A request that is blocked by a cap stays queued while a lower-ranked candidate of another class may start. The per-stream
limit counts only `kMedia` requests, so the next segment of a stream starts when the previous one completes, an ABR decision
applies to the next segment, and audio and video still fetch in parallel. Initialisation segments, keys, indexes and
prefetches do not count against it ([ABR decisions](abr-decisions.md)). When a media request completes and the fetcher has a
timing sink, the stream's next media request waits for one task on the fetcher's runner. The sink posts its rendition
decision from the completion callbacks, which run first, so the decision applies before the next segment is committed
to a rendition. Delivery to the sink, other streams and the other classes do not wait. Priority
hints follow the class: prefetch is `kLow`, media `kNormal`, the rest `kHigh`. `ValidateFetchConfig` checks the
ranges. The defaults are starting values. The settings keys `streaming.fetch.max_concurrent_requests`,
`streaming.fetch.max_concurrent_requests_per_host` and `streaming.init_cache.max_entries` map onto `FetchConfig`
when the player wires the engine; the fetcher takes a plain struct and reads no settings itself.

## CMCD

When `network.cmcd.enabled` is set, a random session identifier is assigned per
load (by the source router, or by the adaptive source when it is created
directly) and CMCD is sent on HLS deferred media-playlist index,
encryption-key, initialisation and media segment requests, DASH SegmentBase deferred index requests, live DASH MPD refresh
requests and the initial manifest request. `network.cmcd.mode` selects headers or a query argument. A refresh carries `ot=m`, `sf=d` and the same
session identifier as its segments. The segment request
includes the streaming format, session identifier and, for media, the declared
bitrate and playback duration when known. Bitrate is rounded to the nearest
kilobit per second and duration to the nearest millisecond. Either is omitted
when it cannot be represented as a CMCD integer.
Segment requests also identify the presentation as live
(`st=l`) or VOD (`st=v`) using the selected track's current presentation type;
live DASH refreshes carry `st=l`. A presentation update from dynamic to static
changes the value on subsequent segment requests. DASH video and audio requests
identify their object type; HLS video requests omit it because the selected
variant can be multiplexed.
Refreshing an HLS presentation while a steering clone is active can revert
the fetcher to primary URLs; clone indexes are not refreshed yet.
Initialisation requests use the initialisation object type. HLS encryption-key
requests use `ot=k`, omit segment bitrate, and share the segment session identifier
and current live/VOD classification. The key cache and shared-request identity
retain the original URL; query injection affects only the outgoing request.
DASH SegmentBase index requests use `ot=o` for the binary index, while HLS
media-playlist index requests use `ot=m`; both omit bitrate and other unavailable
metrics. They share the session identifier and current live/VOD classification,
while remaining `kManifest` requests. For HLS indexes, the resolver and subsequent
relative media, initialisation and key references use the final playlist URL.
Query mode removes the injected CMCD value from that URL before using it as a base;
if it cannot be identified safely, the fetch fails. DASH index resolution retains
the original URL and byte-range identity. Existing URL query arguments and
fragments are preserved, and query mode rejects an existing CMCD parameter.

### Playback state keys

The fetcher asks the adaptive source for a `CmcdPlaybackState` each time it
starts a request, so a long-running request never reports stale state. The
adaptive source answers from the queues it already keeps:

- `bl` is the media buffered for the requested stream beyond the playback
  position, rounded to 100 ms by the serialiser. Before the sink reports a
  position, the seek or initial position is used, so the first requests carry
  `bl=0`. It is sent only on audio, video and muxed objects, as CMCD v1
  requires.
- `su` is sent on every request, including initialisation, key and index
  requests, from load or a seek until the primary stream (video when present)
  has buffered `buffer.start_threshold_ms`. It is then withheld until the next
  seek.
- `mtp` is the bandwidth estimator's current estimate in kilobits per second,
  rounded to 100 kbps, and only once the estimator has measured at least one
  transfer. It is sent only on media objects.
- `tb` is the highest declared peak bitrate in the requested stream's active
  switching set, so a video request reports the top video bitrate and an audio
  request the top audio bitrate. It is sent only on media objects.
- `cid` is sent only when `network.cmcd.content_id` is not empty, on every
  request and on DASH MPD refreshes. A value longer than 64 characters or
  containing anything other than printable ASCII fails the load when CMCD is
  enabled, as a malformed value would otherwise fail every request.
- `pr` is the playback rate: `0` while the element is paused (which includes
  the start-up requests of a load that has not played yet) and the playback
  rate otherwise. As CTA-5004 recommends it is omitted when the rate is
  exactly 1. It is serialised as a decimal with at most three fractional
  digits and is sent on every request.
- `dl` is the object deadline: the buffered media beyond the playback position
  divided by the playback rate, rounded to 100 ms by the serialiser. It is sent
  only on audio, video and muxed objects, and is withheld while the rate is `0`.
- `bs` marks buffer starvation. The playback state machine records an
  underflow that drops readiness below `HAVE_FUTURE_DATA` during playback and
  hands it over once: the next request carries `bs` and the flag is cleared. A
  seek into unbuffered media, a pause and a source change are not starvation.

The adaptive source reads `pr`, `dl` and `bs` through `SampleSink::PlaybackRate`
and `SampleSink::TakeBufferStarvation`, which answer only for the current seek
ticket, so a sink that does not override them leaves the keys out.

A playback state value that cannot be represented as a CMCD integer is omitted.
The serialiser supports every CMCD v1 key, including `nor`, `nrr` and `rtp`, but
the fetcher never sends the next-object keys `nor` and `nrr`, because the issue
and ADR-0020 forbid transmitting URLs, nor `rtp`, because the ABR controller has
no requested-throughput signal. HLS video requests omit `ot`, so they also omit
the object-specific keys above.

The serialiser's tests include the complete CTA-5004 request example in header
and query mode, which exercises all 17 version 1 keys, and the CTA-5004-B
request-mode examples that are valid in v1 form: the manifest start-up request,
the standard audio segment request and the minimal request, each in both modes,
without the version-2 `v`, `sta` and inner-list syntax.

### Initial manifest request

The source router annotates the first manifest request of a load, with `ot=m`,
`su`, the streaming format, the content identifier and the session identifier
that the adaptive source then reuses for the load's segments and refreshes. The
stream type is omitted because it is unknown until the manifest is parsed.

The source type is not known until the response is sniffed, so the router
annotates only `http` and `https` URLs whose path ends in `.mpd`, `.m3u8` or
`.m3u`. Any other URL, such as an extensionless manifest, a progressive file or
a `file` URL, is requested unannotated, as is every request when
`network.cmcd.enabled` is off. In header mode the headers travel in
`ByteStreamRequest::headers`, which the HTTP byte stream sends after the
integrator headers. In query mode the router appends the `CMCD` argument to the
request URL and keeps it out of everything else: the manifest URL that resolves
relative DASH references and that live refreshes are built from is the final URL
with the injected value removed, and a final URL whose `CMCD` value cannot be
identified as the injected one fails the load. A content identifier that is not
printable ASCII or exceeds 64 characters fails the load before any request is
made. HLS playlists keep the requested URL as their base, so an injected value
never reaches it.

Other manifest requests, including HLS playlist refreshes, are not connected.
For DASH refreshes, query mode removes the injected value from the final URL
before resolving segments or scheduling another refresh, including after
redirects; other server parameters are preserved. Redirected CMCD values that
cannot be identified as the injected value, or multiple identical values, fail
the refresh rather than being silently removed. CMCD errors are reported and stop
the refresher; ordinary refresh failures retain their retry behaviour. The web
player uses query mode as its port default, while an explicit setting can select
header mode.

### CMSD hints

The fetcher reads the `CMSD-Dynamic` response header of every successful init,
media and prefetch response and attaches the two hints that
[ADR-0020](../adr/0020-observability-logging-tracing-qoe-metrics.md) allows to
the `ResponseHints` that it reports to the `TransferTimingSink` for every media request: estimated throughput (`etp`) and maximum
suggested bitrate (`mb`), both integers in kilobits per second. Other CMSD keys,
and `CMSD-Static`, are ignored. A header such as
`"CDNA-312.663";etp=11500;rtt=16;mb=5000` is a list whose members each start
with a server identifier and carry parameters; bare `key=value` members are
accepted too. When several servers or repeated header lines supply a value, the
lowest wins. A value that is not a positive integer of at most fifteen digits is
dropped, and the other key in the same header is still read.

The adaptive source consumes the hints only when `network.cmsd.enabled` is true,
which is off by default, and only from the hints of video media responses. Each such report
replaces the stored hint, so a response without CMSD data clears it. Hints do not depend on link samples, so a
response too small to complete a sample still reports its hints. The
automatic rendition decision converts the lower of the two values to bits per
second and passes it to the rendition filter as `cmsd_max_bitrate_bps`. The cap
is raised to the lowest known rendition bitrate, so a hint can lower the choice
but never strands playback with no candidate. Decoder, viewport, user and manual
limits are intersected with it as before. `rtt`, `rd` and the other dynamic keys
are not used, and no CMSD data is ever sent upstream.

## Cancel on supersede

- `Seek(position)` bumps the generation, cancels every request of every stream, discards partial and completed but
  undelivered data, and sets the frontier to the target. It returns the new generation. The sink sees only items
  of that generation afterwards, and a late callback finds no request. So a segment requested before a seek is never
  appended after it.
- `SelectTrack(kind, selection, mode)` with `kCancelInFlight` is the emergency down-switch: all requests of the
  stream are cancelled and loading restarts at the last delivered time on the new track. With `kAfterInFlight` the
  stream keeps requests that already started and drops the queued ones that no started request follows. A queued
  segment that sits before a started one stays queued on the old track, because the request classes and caps can
  start a later segment while an earlier one still waits, and dropping it would leave a hole in the delivered
  media. Their data is delivered first, tagged with the old track, then the new track's init segment and media
  follow, so the sink always sees a consistent order and no segment of the presentation is missing.
- `RestartStream(kind, restart)` repositions one stream kind without a seek, for `SampleSource::RestartTrack`. It
  cancels the stream's requests, discards its queue, gives the stream a new generation and returns it. The other
  stream, the init cache and the recovery state are untouched. The restart carries `earliest` and `latest` and an
  alignment: the segment that contains `earliest`, or the first segment that begins at or after it and not after the
  segment that contains `latest`. With a deferred index the restart waits in the stream until the index resolves.
  A selection of another track drops it. The call refuses with no effect for a stream that is not selected or has
  failed, and for a window that is reversed or not finite. It does not schedule: the caller prepares its own state for
  the new generation and then calls `OnBufferChanged`, because scheduling can deliver a cached initialisation
  segment at once.
- `HoldScheduling()` returns a move-only `SegmentFetcher::Hold`. While any hold exists, a call that would schedule
  only records that scheduling is due, so nothing is planned, dispatched or delivered. Releasing the last hold
  schedules once. `AdaptiveSource::RestartTrack` takes a hold so that a rendition switch and the restart of the stream
  take effect together, and the request that follows is for the new position only.
- `ClearTrack` cancels and deselects.

Segments are delivered strictly in order per stream, even when concurrent requests finish out of order.

## Initialisation segment cache

The init cache is keyed by URL and byte range, holds `init_cache_max_entries` entries (default 16, range 1 to 256) and
evicts the least recently used. When an init segment is cached, a seek or switch back to a
track delivers it again with `from_cache` set, because a reset demuxer needs it. A cached delivery makes no request
and no link bytes. A combined DASH index and init response retains its init slice until delivery even if its cache
entry is evicted.

A caller can name the track that follows the selected one with `SetSuccessor(kind, successor)`, giving the track, its base
URL and the time at which it starts. When the stream has queued its last segment (for a dynamic presentation, when the
period is closed or the frontier has reached its end), the fetcher queues one prefetch item for the initialisation
section of the successor's first segment, so the period handover finds it in the cache. The item is a `kInit` request,
so it is dispatched ahead of media. It is never delivered to the sink. The fetcher skips the prefetch when the section is
already cached, queued or in flight, when the successor's index is not resolved, and when the section needs an HLS key.
A failed prefetch is dropped without failing the stream; the handover then requests the section normally. A new
selection or a seek discards the successor, so the caller sets it again after each one.

The key cache is shared by the audio and video loaders and holds at most 64 entries. Its identity combines the
resolved URI with the key tag's method, format and IV, so a rotation does not reuse the previous tag's bytes. A key
response is accepted only when it contains exactly 16 bytes.

## Deferred indexes and live

A track whose provider is deferred makes the loader fetch the index through `IndexResolver::ParseIndex`. The adaptive
source supplies a DASH resolver by default and permits callers to provide another resolver. The loader keeps the
resolved provider (`WithIndex`) and reports it through `SegmentSink::OnIndexResolved`. The fetcher never mutates a
presentation. If an update changes the deferred location or the resolved index or initialisation URL, the loader
cancels queued work from the old index before requesting the replacement.

The adaptive source retains the most recently resolved DASH index for each stream for fast-seek snapping. It uses
the index only for the same period, track, index location and resolved URL; a destination whose index is not
available falls back to the requested position. This cache does not fetch indexes for other periods or retain all
previously selected renditions.

`umbra/pipeline/dash_index_resolver.h` exposes `CreateDashIndexResolver()`. It accepts DASH SegmentBase
locations, not HLS playlists. The supplied bytes must be the complete requested range (or the complete resource when
there is no range); a non-exact range must contain complete top-level boxes and exactly one `sidx`. Exact ranges
must contain only that box. Media byte offsets are relative to the actual end of the `sidx`. Period start and
SegmentBase presentation-time offset are retained by the MPD parser and applied using their respective timescales.
Hierarchical references, multiple indexes, unbounded boxes and sub-microsecond segments are rejected. Initialisation
metadata is preserved when specified. When it is absent and the index response begins at offset zero with adjacent,
complete `ftyp` and `moov` boxes before the `sidx`, the resolver infers their combined byte range as initialisation.
The fetcher reuses those bytes from the index response. Other layouts are not inferred. When unencrypted
initialisation and index ranges share a resource, the fetcher requests their union if they overlap, are adjacent, or
the gap is at most 64 KiB and no larger than the sum of their lengths. It passes only the index bytes to the resolver.
Larger gaps and other cases use separate requests to bound unnecessary transfers. A SegmentBase without an index
range fetches the complete resource.

For a dynamic HLS presentation, `AdaptiveSource` refreshes each selected media playlist. The refresher parses and
validates the response away from the control sequence, preserves the selected track identity, and publishes the
resulting immutable snapshot back to the owner. The owner calls `UpdateTrack` with the refreshed provider. A
resolver-less dynamic HLS stream waits for that update instead of failing its deferred index request. Playlist
reload timing and stale-playlist recovery are tracked independently for each selected playlist; an `ENDLIST` response
stops that playlist, and playback ends once all selected playlists are static. Refresh scheduling uses monotonic time.
Overlapping media sequences retain their existing presentation times; a non-overlapping window needs program-date-time
anchors or an exactly contiguous media sequence to be aligned. The first playlist of a selection starts its timeline
at zero. A rendition whose playlist is first resolved while another selected rendition is already resolved is placed
on that rendition's timeline using program-date-time, so renditions with different anchors keep their offset; without
program-date-time on both sides it starts at zero. Media playlists are parsed with the variables that the multivariant
playlist defines, so `EXT-X-DEFINE:IMPORT` resolves, and playlist requests carry credentials when
`FetchConfig::include_credentials` is set. Invalid refreshed manifests stop further reloads and
fail playback with the manifest error. Playlist request failures use per-playlist bounded manifest-load recovery,
including backoff and eligible `Retry-After` delays; a selected-pathway failover is attempted when available. Exhausted
or non-retryable failures surface a network error with HTTP status detail. The advertised live window is the
intersection of selected playlists' available windows. Selected playlists are fetched one at a time, so a refreshed
rendition can briefly have no overlap with the other rendition's previous snapshot, for example when both advance
from `[0, 12]` to `[12, 24]`. That response is accepted and the previously published window is kept. The refresh is
rejected only when the windows still have no overlap after every selected playlist has been refreshed since the
disagreement began.

Runtime refresh installs the playlist's own segment index in the selected track, the same index the VOD resolver
builds. A playlist with `EXT-X-DISCONTINUITY` tags therefore refreshes as one index whose segments carry their
discontinuity sequence numbers and initialisation sections, and `AdaptiveSource` rebases the timestamps of each
discontinuity sequence on delivery. When the window slides past a discontinuity, `EXT-X-DISCONTINUITY-SEQUENCE` keeps the
numbers of the remaining segments stable. A refresh that moves an overlapping segment to a different discontinuity
sequence changes its identity and is rejected like any other identity change. A playlist that is not a media playlist,
or that lists no complete segment, is rejected.

For a dynamic presentation the owner calls `UpdateTrack` with the refreshed track after each manifest refresh. The
loader waits in `kWaitingForAvailability` while no segment is listed past the frontier and continues on the update. A
frontier that fell behind the window jumps to its first segment. The DASH MPD refresher and the HLS media playlist refresher schedule the refreshes. The
stream reports `OnEndOfStream` for a static presentation, including when its last segments are gaps. A dynamic
presentation reports it when the selection or the latest `UpdateTrack` supplies a `period_end` and the frontier has
reached it, or when `period_closed` is set and the index has no segment past the frontier. That lets a multi-period
dynamic presentation hand over to the next period, including when an explicit timeline stops short of its period, while
a live edge never ends. `UpdateTrack` clears the reported end, so the fetcher reports it again for the refreshed period
end.

A selection that sets `period_start` is a period handover. It never takes the `UpdateTrack` path, even when the track
identifier repeats from the previous period. The stream cancels any outstanding work, takes a new generation, forgets the
cached initialisation key and restarts its frontier and delivered position at `period_start`. The recovery ladder
forwards `period_start` with the first application of a selection and not with later failovers, and it carries
`period_end` and `period_closed` into alternative renditions. `RedundancyProvider::SourcesFor` receives the stream kind so
that audio and video can belong to different periods.

## Hand-off to the demuxer

`SegmentSink` is the narrow interface. `OnInitSegment` and `OnMediaSegment` carry the track id, the generation, the
`Segment` (or `InitSection`) and the bytes as `SharedBytes`. A sink may opt into media chunk delivery; its
`OnMediaChunk` callback receives decrypted bytes before the segment completes, and `OnMediaSegmentEnd` follows only
after padding validation. The ISO-BMFF demuxer ([demuxers](demuxers.md)) takes
bytes through `Demuxer::Append(offset, bytes)` and `Reset`. An adapter that implements `SegmentSink` appends the init
segment and then each media segment at the running offset, and calls `Reset` when the generation changes.
`AdaptiveSource` implements this hand-off and delivers demuxed samples through `SampleSink` ([adaptive
source](adaptive-source.md)). The fetcher does not depend on `umbra::demux`.

## Timing for ABR

The fetcher owns one `umbra::abr::LinkMeter`, constructed with `FetchConfig::link_min_sample_bytes` (the setting
`abr.bandwidth.min_sample_bytes`, default 16 KiB), and feeds it every request except the index and playlist loads, which are manifests: init, key,
media and prefetch requests of both streams share one link. The request identifier is the transfer identifier.

| Event | Call |
|-------|------|
| A body chunk arrives | `OnBytes(id, bytes, chunk.arrival_time)` |
| The response is complete and valid | `OnComplete(id, request start, response start, completion, cache_hit)` |
| The request is cancelled or fails after its first chunk | `OnAbandoned(id, arrival of its last chunk)` |

The meter returns a `LinkSample` when a completion leaves at least the minimum number of bytes in its window and every
transfer that delivered bytes into that window has completed, because the transport reports a cache hit only at
completion. The adaptive source gives its bandwidth estimator the same minimum, so a window is never discarded a second
time. The fetcher reports it to the `TransferTimingSink` as a `TransferSample`: the kind and request class of the completing request,
the bytes of the window, the busy time of the link as `transfer_time`, the time to first byte of the completing request
and the coarse-timing flag. Four media requests that overlap for four seconds give one sample of their combined bytes
over four seconds, not four samples that each read a quarter of the link. A cancelled request's bytes stay in the window and
appear in the next sample. A cache hit's bytes appear in none. A completion that leaves the window below the minimum
gives no sample, and its bytes join the next one. An index or playlist request gives none.

`ResponseHints` carries the CMSD values of a completed media response ([CMSD hints](#cmsd-hints)) and is
reported whether or not the completion produced a sample.
Timing for ABR follows [ADR-0026](../adr/0026-network-stack-and-http-transport.md),
[ADR-0033](../adr/0033-abr-algorithm-and-bandwidth-estimation.md) and
[ADR-0056](../adr/0056-measure-the-link-calibrate-the-policy-and-let-one-window-own-forward-depth.md). The adaptive
source adds each sample to its bandwidth estimator whatever the stream kind and request class.

## Tests

`test/umbra/fetch/` runs the fetcher on `TestTaskEnvironment` (the fake clock and a deterministic sequence) and the
scripted `FakeHttpTransport`. The tests compare the request log with golden sequences for VOD, seeks and switches,
and cover the concurrency caps (the maximum observed in flight), one media request per stream, link samples for overlapping, cancelled and cached transfers, the init cache, cancel on seek, byte ranges, error
mapping, goals and budgets, deferred indexes, live waiting and restarting one stream (`RestartStreamTest`). Integration tests against the in-tree HTTP server join
once the libcurl transport (#75) is in the tree.

## References

- [Shaka Player `StreamingEngine`](https://github.com/shaka-project/shaka-player/blob/main/lib/media/streaming_engine.js)
- [Media3 `LoadControl`](https://developer.android.com/reference/androidx/media3/exoplayer/LoadControl)
- [RFC 3986 section 5: Reference resolution](https://www.rfc-editor.org/rfc/rfc3986#section-5)
