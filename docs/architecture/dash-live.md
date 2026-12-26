# Live DASH

Live DASH timing and refresh are shared by `umbra::manifest` and the adaptive
source. The manifest layer owns UTC source selection, availability-window
calculation, start-position selection and MPD refresh. The adaptive source
waits for the first UTC result before it starts the segment fetcher, then applies
each refreshed immutable presentation to the active streams.

## UTC timing

`ResolveDashUtcOffset` tries the MPD's `UTCTiming` entries in declaration
order. It supports `direct`, `http-xsdate`, `http-iso`, `http-head` and
`http-ntp`. HTTP requests use the injected transport and runner; GET bodies are
limited to 4096 bytes. The result is a duration added to the injected local
wall clock. It is the server time minus the local time at which the response
headers arrived. The server cannot have stamped its answer after that, so the
corrected clock never runs ahead of the timing source and a segment is not
requested before the source says it exists. The cost is that the clock lags by
the return trip, plus up to one second for `http-head`, whose `Date` header has
no fraction. Timing from the moment the request was sent would instead count
connection setup and the outbound trip as server time.

The value of an HTTP entry is a list of URLs separated by white space. Each is
tried in turn, up to 16 HTTP sources from one MPD. A relative URL is resolved
against the first MPD-level `BaseURL`, as dash.js and Shaka Player do, and
without one against the URL the MPD was fetched from, after any redirect. After
a refresh, the refreshed MPD and its own URL are used.

If the MPD has no timing entry, the configured
`dash.live.default_utc_timing_url` is requested as an HTTP xsdate source. An
empty setting uses the local clock. If every advertised source fails, playback
continues with the local clock so a timing outage does not stop the programme.

## Availability and start position

`DashAvailableWindow` maps corrected UTC through `availabilityStartTime` to
presentation time. A segment is available when its end is no later than the
corrected time plus its inherited `availabilityTimeOffset`. Within a period,
the common edge is bounded by every resolved track. The presentation's edge is
that of the newest period with available media, so a finished period that the
MPD still lists does not hold the edge at its own end. A period with nothing
available yet, or one that has not started when an earlier period has an edge,
does not move it. `timeShiftBufferDepth` bounds the start of the window. The
segment index is generated only through MPD `publishTime` plus the declared
availability offset, so a future template segment is not queued before a later
refresh advertises it.

A dynamic `SegmentTemplate` that uses `@duration` without a `SegmentTimeline`
describes a series that the clock extends, so `publishTime` is only a lower
bound for it. Some packagers, including DASH-IF livesim2 for `testpic_2s`,
keep `publishTime` equal to `availabilityStartTime`, so the parsed index holds
at most its first segment. The parser marks the index of such a track, in a
period without a known duration, as an open series. It records the segment
duration, the first sequence number and any `endNumber` bound.
`ExtendDashLiveIndexes` rebuilds each open index from the corrected clock:

- The last segment is the final one whose end is no later than the corrected
  time plus `availabilityTimeOffset`, bounded by `endNumber`.
- The first segment is the one that contains the start of the
  `timeShiftBufferDepth` window, so a stream whose `availabilityStartTime` is
  the Unix epoch yields a window of tens of segments, not hundreds of millions.
- A window never ends before the segments the MPD itself published.
- A period that starts in the future keeps an empty index.

The adaptive source applies the extension once the UTC offset is known, before
it chooses the start position, and again to every refreshed presentation after
the offset is resolved again. The refresher keeps merging unextended
presentations, so its identity checks do not depend on the device clock. A
device clock that is wrong by thirty seconds in either direction therefore
produces the same index as a correct one, and the fetcher never queues a
segment that the server has not yet published.

The live timeline timer also extends the open series, so the segment index keeps
pace with the clock between manifest refreshes. On each tick the adaptive source
calls `ExtendDashLiveIndexes` for the current presentation with the corrected
clock and, when an index grew or its window start moved, submits the result as a
presentation update before it publishes the timeline. The update goes through
the same path as a refresh, so the fetcher drops segments that left the window
and learns the new ones. The step is idempotent with the refresh path: an
extension that changes nothing submits nothing, and a refreshed presentation is
extended again from the refresher's unextended copy. The tick does not submit
while a seek or another presentation update is in progress, because a queued
update would replace a pending refresh; the next tick retries. An MPD with
`@duration` and no `minimumUpdatePeriod` is therefore never refreshed but still
plays past the segments known at the start, and the published edge never passes
the end of the last segment in the index.

The tick normally runs once per segment duration, counted from the load. A track
with a positive `availabilityTimeOffset` would then learn of each segment up to
one segment duration late, often after it is complete. For such a track the
source also wakes 50 ms after the next segment becomes available, as
`NextDashEarlyAvailability` computes it, so the request reaches a segment that is
still being written. Tracks without an offset keep the once-per-segment tick.

The early wake also publishes the live timeline, so the published edge and the
end of `seekable` follow the segment that has just become requestable.

### The edge and the clock

The edge answers what may be requested, so it counts `availabilityTimeOffset`.
It does not answer how far behind the encoder playback is: with an offset the
edge leads the synchronised clock by up to the offset. For a track with a
positive or unbounded offset, `DashAvailableWindow` therefore also reports the
position of the corrected clock on the presentation timeline, which is the
corrected time minus `availabilityStartTime`, and the source publishes it as the
clock position of the [live timeline](live-timeline.md#the-value). The live
position and the latency are then measured from the clock position, as
[ADR-0084](../adr/0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md) decides, and the edge keeps bounding requests and `seekable`.

| Stream | Edge | Latency and live position measured from |
|---|---|---|
| No offset, or `dash.ll.enabled` false | End of the last complete segment | The edge |
| Positive or unbounded offset | End of the last segment that may be requested | The clock position |

The clock position is published whether the time came from `UTCTiming` or from
the device clock, because the edge comes from the same clock.

`DashLiveStartPosition` uses `dash.live.start_delay_ms` when it is non-negative.
That delay is a distance behind the edge, so with an offset it starts playback
up to the offset closer to the clock than the same value given as a target.
Otherwise the source starts at the live position of the
[live timeline](live-timeline.md), which also reads `ServiceDescription` and
`live.target_latency_ms`. Without a timeline it falls back to
`suggestedPresentationDelay`, then three target segment durations, clamped to
the availability window. The adaptive source also clamps live seeks to that
window and publishes it in the live timeline after each refresh and once per
segment duration.

## Regular latency

`dash.ll.enabled` (default on) switches the low-latency signals of an MPD off for one load. When it is false,
`ParseDashMpd` takes a `DashParseOptions` with `low_latency` set to false, and the parser removes every
`availabilityTimeOffset` and `availabilityTimeComplete` attribute and every `ServiceDescription` element before it reads
the manifest. The refresher gets the same option, so a refreshed MPD is read the same way. Segments then become
available only when they are complete, no track qualifies for chunked appends, and the live latency target comes from
`suggestedPresentationDelay` and the `live.*` settings. The value is read when a presentation loads, so changing it
applies to the next load.

## Chunked media segments

The segment fetcher streams the body of a media request to its sink as the
response arrives, and each chunk carries its byte offset within the segment. The
adaptive source asks for this for a DASH track with an `availabilityTimeOffset`
while `dash.ll.chunked_append` is true. Other tracks, and HLS, read the whole
segment first. The fetcher holds the chunks of a media request until every
earlier request of the stream, such as the initialisation segment, has been
delivered. A chunk at offset zero starts a segment: the
source runs the usual segment set-up, resets the demuxer for the track and
declares the size unknown. Later chunks are appended and stepped, so the samples
of a CMAF chunk are queued before the request completes. The end of the segment
marks the end of the demuxer input.

A chunk is accounted when its samples are queued. The delivery report for it
carries the bytes of every chunk since the previous report and the summed
duration of those samples, so the bitrate sample keeps its meaning. Bytes after
the last sample of a segment are not reported.

A request that fails after some chunks is retried from byte zero. The restart
begins at the end of the last queued sample of the aborted attempt, so the
overlap trimming drops the samples already queued and keeps the rest. A stale
chunk, one whose generation, track, sequence number or offset does not match
the open segment, is ignored.

A seek cancels the open chunked request. The transport stops delivering, the new
generation makes any chunk that was already in flight stale, and the fetcher
requests the segment of the destination from byte zero. Samples queued after the
seek carry the new seek ticket only. `AdaptiveSourceTest` covers this with a
scripted transport that records which requests were cancelled.

The ABR policy can ask to abandon the segment in flight when it switches
rendition (`AbrDecision::abandon_in_flight_segment`). The adaptive source passes
the request to the fetcher as the `kCancelInFlight` switch mode, and the fetcher
applies this splice rule:

- A request that has not delivered a chunk to the source is cancelled, and the
  segment is requested again from the new rendition. This covers a request that
  is still waiting for its response, a response whose chunks are held behind an
  earlier request, and a whole-segment request. The source never saw a sample of
  it, so nothing has to be taken back.
- A segment that has delivered a chunk is not abandoned. The fetcher lets it end
  and switches at the next segment boundary, as it does for an ordinary switch.
  The samples already queued belong to the old rendition and the rest of the
  segment follows them, so no sample is dropped or repeated, the join with the
  new rendition is at a segment start, which is a key frame when the segments
  are independently decodable, and the audio queue is not touched, so audio and
  video stay in step.

A cancel in the middle of a segment is not possible without decode-only
samples. The new rendition begins its segment at a key frame before the samples
already queued, the overlap trimming would drop that key frame, and the video
would wait for the next key frame with a hole in between. Replacing the queued
samples of the segment goes through the `RestartTrack` splice of ADR-0053 and is
a separate piece of work.

Chunks and the end of a segment carry the generation that was current when the
segment delivered its first chunk. A switch in the middle of a segment advances
the generation of the stream, and the source ignores a chunk whose generation
differs from that of the open segment, so the rest of the segment would be lost
without this rule.

## Resync points

A `Resync` element declares that a segment of the track has a random access
point at every multiple of its `dT` after the segment start. The parser keeps
the elements on `DashTrackExtension::resyncs`. `DashResyncPoint` returns the
latest point at or before a position, counted from the segment start, among the
elements whose SAP type is 1 or 2. A point at the segment start is not a
point, because decoding starts there anyway. Type 0 (unknown), type 3 (open
GOP) and an interval of zero are ignored.

When the source starts or seeks, the first video segment that holds the
position is decoded from the resync point instead of from its first sample.
The source holds the video samples that precede the point and decides on the
first key frame whose presentation time lies between the point and the
position:

- A key frame in that range releases the point. The source discards the held
  samples and queues the key frame and everything after it. The audio queue is
  not changed, so audio can start earlier than video.
- A key frame after the position, a sample after the position that is not a
  key frame, a sample without a presentation time, or the end of the segment
  means that the declaration did not hold for this segment. The source queues
  the held samples in order and carries on, so a wrong `Resync` costs nothing.

Only the first video segment after a start or a seek is affected, and only when
the track declares a usable point before the position. The setting
`dash.ll.resync.enabled` (default on) turns the behaviour off for one load.
The held samples never exceed the part of the segment before the position.

## Producer reference times

A `prft` box ties a track's media time to the wall-clock time at which the
producer captured that frame. The adaptive source maps the media time onto the
presentation timeline with the mapping it uses for samples and for timed
metadata, converts the 64-bit NTP timestamp to Unix microseconds, and reports
both to the sink as a `ProducerReference`. A box whose NTP timestamp is zero or
falls before the Unix epoch is dropped. A timestamp whose top bit is clear is
read as the second NTP era, which starts in 2036. The report comes from any
track that carries the box, because every track of a live stream carries the
same producer clock.

The playback state machine keeps the latest reference in a `ProducerClock`. For
a live presentation, `ProducerLatency(now)` returns the wall-clock time now
minus the producer wall-clock time of the current position. This is the latency
as the producer sees it and does not depend on the edge or the
`availabilityStartTime` that the manifest declares. The caller supplies a synchronised wall clock; the clock itself is not
read here. A new load clears the reference. The latency controller does not
consume this value yet.

## Refresh

`DashMpdRefresher` schedules a manifest GET after `minimumUpdatePeriod`, uses
the first `Location` as the next MPD URL, parses the response and merges it with
`RefreshPresentation`. The response's final URL remains the base for relative
segment references. A refresh error is reported to the callback and retried
after the update period, with a one-second minimum. A static MPD stops the
timer and updates the adaptive source so the fetcher can drain its final
segments and end playback.

For a `$Time$`-only segment template, a refresh retains the synthetic sequence
number of the first overlapping segment. A disjoint forward window starts
after the previous window's last sequence number. A backward window or a
first start inside an existing segment is rejected. Templates using `$Number$`
instead retain the MPD's numbering, which is part of their segment URLs.

The refresh controller owns its timer and request cancellation. Tests use
`TestTaskEnvironment`, the fake HTTP transport and fixed wall clocks; they do
not wait on real time or contact a timing service.

## Side-loaded subtitles

The adaptive source hands the player every presentation it commits: the one it
starts with, each MPD refresh and each extension of a template series. The
player keeps one text track for each subtitle or caption adaptation set, matched
across periods by kind, label and language, and requests the segments that are
new in each presentation, newest first and at most four at a time.

A segment is requested once. A failed segment is requested again with a later
presentation, three times in all, and a failed initialisation segment with each
later presentation. Nothing is requested while the track is disabled. A
subtitle failure never fails playback.

Cues in `wvtt` and `stpp` samples are placed by the period start and
`presentationTimeOffset`, the same mapping as audio and video. A plain WebVTT
or TTML segment starts where its media segment starts. A cue repeated in a
later segment is stored once.

Every `vttc` box of a `wvtt` sample becomes its own cue, in box order. This
holds for DASH and fragmented MP4 alike. Boxes with the same text stay separate
cues, and reading a sample again, after a seek for instance, adds no duplicate.
