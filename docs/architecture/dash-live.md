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
wall clock. If the MPD has no timing entry, the configured
`dash.live.default_utc_timing_url` is requested as an HTTP xsdate source. An
empty setting uses the local clock. If every advertised source fails, playback
continues with the local clock so a timing outage does not stop the programme.

## Availability and start position

`DashAvailableWindow` maps corrected UTC through `availabilityStartTime` to
presentation time. A segment is available when its end is no later than the
corrected time plus its inherited `availabilityTimeOffset`. The common edge is
bounded by every resolved track, and `timeShiftBufferDepth` bounds the start of
the window. The segment index is generated only through MPD `publishTime` plus
the declared availability offset, so a future template segment is not queued
before a later refresh advertises it.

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

An MPD with `@duration` and no `minimumUpdatePeriod` is not refreshed, so its
index is extended once and stops growing; live playback of such a stream ends at
that window until the refresher also learns to wake without an update period.

`DashLiveStartPosition` uses `dash.live.start_delay_ms` when it is non-negative.
Otherwise it uses `suggestedPresentationDelay`, then three target segment
durations. It clamps the result to the availability window. The adaptive
source also clamps live seeks to that window and reports it as the seekable
range.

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
