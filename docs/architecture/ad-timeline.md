# Ad timeline

`umbra::ads::AdTimeline` is the pure time mapping that [ADR-0048](../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)
asks for. It connects the **stream** timeline, which is what plays and what the
seek bar of a stitched stream shows, to the **content** timeline, which is the
primary asset's media time. It has no clock, no platform header and no
allocation after construction. The [ad insertion models](ad-insertion-models.md) glossary defines the three models
and their names.

## Break table

Each break becomes a `TimelineBreak` with four times:

| Field | Meaning |
|---|---|
| `stream_start`, `stream_end` | The span the break occupies on the stream timeline. |
| `content_start` | The content time reported while the break plays. The content timeline is frozen there. |
| `content_resume` | The content time at which content continues after the break. |

Content time never runs backwards. The table is built from one of three sources:

- `FromStreamBreaks` for stitched (SSAI) streams. Breaks are given in stream
  time, the stream carries the ad, and `content_resume` equals `content_start`.
  Content time is stream time minus the ad time before it.
- `FromContentBreaks` for server-guided (SGAI) breaks, given in primary time.
  The content advance is the resume offset. An advance of zero inserts the break
  and leaves content time unchanged. An advance equal to the duration (the
  default when `X-RESUME-OFFSET` is absent) replaces that much primary content.
  Any other advance is allowed, so a replacement may be shorter or longer than
  the ad.
- `FromLiveStreamBreaks` for live stitched streams. IMA defines content time as
  stream time for its live stitched streams, so both mappings are the identity. The table still
  answers the break queries.

Breaks are sorted by start. A table is rejected with `InvalidArgument` when a
time is unknown, infinite or negative, when stitched breaks overlap, or when a
break starts inside content that the previous break replaces.

`ContentBreaksFromInterstitials` turns an `InterstitialSchedule` into content
breaks. The duration is the break duration capped by `X-PLAYOUT-LIMIT`, and the
advance is the scheduled resume offset. Breaks without a known duration, and
breaks that start inside replaced content, are left out with a warning. They are
not rejected, because a later schedule refresh may resolve them.

## Mappings

- `ContentTimeForStreamTime` returns `content_start` while a break plays and
  `content_resume` plus the time since the break ended afterwards.
- `StreamTimeForContentTime` returns the stream time of a content position. A
  content time that falls on a break boundary, or inside content that a break
  replaces, has no single stream time. `BoundaryPreference` decides: `kAfterBreak`
  (the default) gives the end of the break, as content resumes there, and
  `kBeforeBreak` gives its start.
- `PreviousBreakForStreamTime` returns the last break that started at or before
  a stream time, which snapback uses. `BreakAtStreamTime` returns the break that
  is playing and the offset into it.

Unknown and infinite times pass through unchanged.

The two time mappings invert each other for every stream time outside a break
and every content time outside replaced content. The unit tests prove this for
random stitched and interstitial layouts, and check golden tables for stitched
VOD with pre-, mid- and post-rolls, stitched live, and interstitial insert and
replace.

## What the element reports

ADR-0048 splits the public `currentTime` by ad model. `AdModel` names the three
ad models, plus `kNone` for a stream without ads, and
`ElementTimesForStreamTime` applies the rule to a stream time. It
returns the `currentTime` the element reports, the content time and, while a
break on the stream timeline plays, the break and the offset into it.

| `AdModel` | Ads | `currentTime` | `duration` and `seekable` |
|---|---|---|---|
| `kClientSide` | CSAI: VAST and VMAP played by the client | Content time | Content |
| `kServerGuided` | SGAI: HLS Interstitials and the DASH equivalent | Content time | Content |
| `kStitched` | SSAI: IMA DAI and other stitched streams | Presentation (stream) time | The stitched stream |

- **Client-side.** Client-side ads never occupy the content's stream timeline,
  so stream time is content time and no stream break is reported. The
  `AdManager` playhead holds content time while its own breaks play.
- **Server-guided.** The element reports content time. While an interstitial
  plays, `currentTime` holds at the break's content start and moves on from the
  resume point afterwards. `ElementDuration` gives the content duration.
- **Stitched.** The element reports the stream's own position and duration, so
  `currentTime` runs through the ads. Content time comes from the mapping and
  holds at the break's content start while an ad plays.

`StreamTimeForCurrentTime` maps a value written to `currentTime` back to stream
time with the same rule, and `ContentDuration` gives the content duration of
any model. Non-finite times and durations pass through unchanged.

### Which clock to read

- **Seek bars and the elapsed and remaining time** read `currentTime` and
  `duration`. They then match what the source describes: the content for
  client-side and server-guided ads, and the whole stitched stream for SSAI,
  with ad markers from the break table.
- **Content analytics, resume points, chapters and cue points** read content
  time. It is the same for every ad model, so an app that does not know which
  model a stream uses gets one time base. The `contentTime` extension of
  ADR-0048 exposes it.
- **Ad analytics and ad UI** read the current break and the offset into it,
  never `currentTime`.

## Ad clock and provider mapping

`umbra::ads::AdClock` holds an `AdModel` and a break table and applies the same
rule as `ElementTimesForStreamTime`. `TimesAt` returns `AdTimes`, an alias of
`ElementTimes`.

The table above gives the rule per model. `kNone` is a stream without ads and
reports stream time, which equals content time.

`CurrentTimeForStreamTime` applies the same rule to the end of the stream and
to the ends of the seekable range, so the duration and the seekable range always
use the clock that `currentTime` uses. `StreamTimeForCurrentTime` maps a value
written to `currentTime` back to a stream time. For client-side and
server-guided breaks it uses `kAfterBreak`, so a seek to a break boundary lands
on the content after the break, and the seek policy of #249 decides whether the
skipped break plays. Content time is the value to store for resume positions
and analytics positions under every model, because it does not move when the
break layout changes.

Client-side breaks play outside the content timeline, so their table is empty
and the AdManager reports the break. A table of insert breaks can still be used
when an integration plays client-side ads in place.

### Provider-owned mapping

Under D-25, a provider that maps the stream itself, such as the IMA DAI stream
manager, owns the mapping. It implements `ProviderTimeMapping` and is set with
`AdClock::SetProviderMapping`. While `HasMapping` is true, its content time,
stream time and previous break win over the table. Before the provider has its
cue points, and after it is removed, the table answers.

### Public names

These are the names of the read-only extensions. They are labelled
`experimental` under ADR-0023's stability rule:

| Name | Value |
|---|---|
| `contentTime` | Content time in seconds under every ad model. |
| `currentAdBreak` | The break that is playing (id, stream start and end, content start and resume), or none. |
| `currentAdBreakTime` | Seconds since the start of the playing break, or NaN outside a break. |

The C++ player names are `content_time()`, `current_ad_break()` and
`current_ad_break_time()`. `ad_breaks()` lists every break in the table, which
a seek bar needs for its markers.

The player has these for stitched streams today. The app, or an SSAI provider such as IMA DAI,
passes the breaks in stream time with `SetStitchedAdBreaks()`, and loading a new
source clears them. `currentTime` stays stream time, as the table above gives
for stitched streams. When the duration is infinite the player builds the table
with `FromLiveStreamBreaks`. The C ABI, JavaScript and Swift bindings expose
them.

`SeekToContentTime()`, `seekToContentTime` in JavaScript and Swift, seeks back
to a stored content time. It maps the time to stream time with the same clock,
landing after a break that sits there, and then seeks as an assignment to
`currentTime` does, so the seek policy of #249 and the break restrictions still
apply.

A provider that owns the mapping implements the public
`umbra::player::AdTimeMapping`, in seconds, and the app passes it to
`Player::SetAdTimeMapping()`. The player wraps it as the clock's
`ProviderTimeMapping`, so its content time and previous break win over the
table while it has a mapping. The table still gives `ad_breaks()` for the seek
bar. A break from the provider with a non-finite time, or one that ends before
it starts, is ignored. Loading a new source clears the mapping, as it clears
the table. The provider mapping has no binding yet.

Server-guided breaks that play in place reach the player through
`SetServerGuidedAdBreaks()`. Each `ServerGuidedAdBreak` gives its content start,
the length of its ad media and an optional resume offset, which the player
turns into a `ContentBreak` (an absent offset replaces the break's own length
of content, and 0 inserts it). The player builds the table with
`FromContentBreaks` and an `AdClock` with `kServerGuided`, so `currentTime`,
`duration`, `seekable` and the state on each event are content time, and a
seek converts the content target to stream time with `kAfterBreak`. Setting
breaks of one model replaces those of the other, and the player fires
`durationchange` when the content duration changes. The C ABI exposes it as
`lux_player_set_server_guided_ad_breaks()` and JavaScript as
`setServerGuidedAdBreaks()`, and Swift as `setServerGuidedAdBreaks(_:)` with
`LuxServerGuidedAdBreak` values.
Client-side breaks reach the player through `SetClientSideAdBreaks()`, each
with its content time and infinity for a post-roll. They take no stream time,
so the player keeps `kClientSide` with an empty table: `currentTime`,
`duration`, `seekable` and seeks stay as they are, and `ad_breaks()` lists the
breaks for the seek bar markers. The ad integration, such as the `AdManager`
through its `ContentController`, pauses and resumes the content and applies the
seek policy. While it plays a break it calls `ReportClientSideAdBreak()` with
the break and the time into it, and `EndClientSideAdBreak()` when it finishes,
so `current_ad_break()` and `current_ad_break_time()` answer for every ad model.
Setting breaks of one model replaces those of the others. The C ABI exposes
the three calls as `lux_player_set_client_side_ad_breaks()`,
`lux_player_report_client_side_ad_break()` and
`lux_player_end_client_side_ad_break()`, and JavaScript as
`setClientSideAdBreaks()`, `reportClientSideAdBreak()` and
`endClientSideAdBreak()`, and Swift as `setClientSideAdBreaks(_:)` with
`LuxClientSideAdBreak` values, `reportClientSideAdBreak(_:at:)` and
`endClientSideAdBreak()`.

The `AdManager` reports its breaks through two options:
`on_break_progress` with the break and the time into it, when the break starts
and on each `Tick()` while it plays, and `on_break_end` when it finishes or
fails, before the content resumes. `umbra::ads_player::AdBreakReport` joins
them to the player: `Attach()` sets both options, keeping any callbacks
already there, so they call `ReportClientSideAdBreak()` and
`EndClientSideAdBreak()`, and `Publish()` hands the `AdManager`'s schedule to
`SetClientSideAdBreaks()` with each break at its content time.

The mapping lives in the `umbra::ad_timeline` library. It is built whatever
`LUX_BUILD_ADS` says, because the player always needs it, while the rest of
`umbra::ads` stays opt-in.

## Timed metadata

`umbra::ads::TimedMetadataRouter` hands ID3 frames (MPEG-TS and packed audio)
and `emsg` boxes (fMP4 and DASH) to the provider with their stream time, through
`ProviderLifecycle::OnTimedMetadata`. The demuxer pushes items as it parses
them, and the player calls `Advance` with the stream time of each presented
frame. An item goes out on the first frame at or after its time, so it reaches
the provider within one frame of its presentation time. Items with an unknown
time, and items that arrive after their time, go out on the next frame.

- An `emsg` with the same scheme, value and id goes out once, as DASH requires.
  ID3 frames are not deduplicated.
- `Seek` drops items that the seek skips over and keeps those after the target.
  It also forgets which `emsg` boxes were sent, so a box that plays again after a
  backward seek is sent again.
- At most 256 items wait. Past that, the item with the latest time is dropped
  and counted.

The player follows the same rules for its own timed metadata listeners. The
source router hands it the `emsg` boxes and ID3 tags of progressive and
adaptive sources with their timeline time, and
`Player::AddTimedMetadataListener` receives each one when the stream time
checked in `DispatchEvents()` reaches it, so an app or an ad integration on top
of the player sees the same timing without its own router. Delivery waits while
a seek is in progress, and loading a new source drops what the old one left.
The C ABI collects the delivered items once
`lux_player_set_timed_metadata_enabled` turns collection on, and
`LuxPlayer.setTimedMetadataListener` on the web reads them after each event
drain. In Swift, `LuxPlayer.timedMetadata` is an `AsyncStream` of
`LuxTimedMetadata` values, and collection runs while a stream is open.

`umbra::ads_player::TimedMetadataFeed` joins the two. It listens to the
player's timed metadata, turns each item into the provider's
`umbra::ads::TimedMetadata` with its stream time, and pushes it into a
`TimedMetadataRouter` whose sink is the provider's `OnTimedMetadata`. The
player already holds each item until its time, so the router sends it on at
once, on the same frame, and still applies its own `emsg` rule. A seek and a
new source clear what the router remembers, as they do in the player, so an
event that plays again after a seek back reaches the provider again.

## Seeking over stitched breaks

The player applies `ads.seek.play_skipped_breaks` to the stitched and
server-guided clocks, so a
stream without the `AdManager` still gets the shared seek policy of ADR-0043.
`set_current_time()` and `FastSeek()` look for the breaks between the playhead
and the target with `PreviousBreakForStreamTime`, so a provider mapping decides
them as well as the table. A seek from inside a break, a backward seek and a
seek to the same time are not held, except by a break that restricts jumping.

- `last` (the default) seeks to the start of the last crossed break, `all` to
  the first, and `none` straight to the target.
- When `DispatchEvents()` sees that the playing break has ended, the player
  seeks to the next selected break, or to the target, or to the end of the last
  break when the target lies inside it.
- A break is watched once playback runs past its end. Watched breaks are not
  played again, and the crossed breaks that the policy skips count as watched,
  as the `AdManager` does.
- Another seek cancels the pending move. Loading a new source forgets the
  watched breaks.

The break tables carry the `X-RESTRICT` values of each break (#249), and the
player applies them on top of the policy:

- A break with `restrict_jump` that was not watched plays before any forward
  seek past it, whatever the policy says and also when the seek starts inside
  another break.
- While a break with `restrict_skip` plays, `set_current_time()` and
  `FastSeek()` reject a forward seek and `set_playback_rate()` rejects a rate
  above 1. Each rejection reaches the listeners of `AddAdRestrictionListener()`
  as an `AdRestriction` from `DispatchEvents()`, so the controls can say why
  nothing happened.
- A rate above 1 chosen before such a break drops to 1 while it plays and comes
  back after it, unless the app picks another rate during the break.
- Live catch-up waits while such a break plays: it does not change the rate or
  seek to the live position until the break ends.

Each break can also carry a skip control, from `X-SKIP-CONTROL-OFFSET` and
`X-SKIP-CONTROL-DURATION`. `CanSkipAdBreak()` says whether it is open at the
playhead, and `SkipAdBreak()` then seeks to the end of the break and counts it
as watched, so a pending snapback carries on. The skip control works in a break
that restricts skipping, because it is the author's own permission.

The C ABI and the JavaScript bindings carry the restrictions and the skip
control on each break record in both directions. A refusal reaches a C caller
through `lux_player_poll_ad_restriction()` and a web page through
`setAdRestrictionListener()`, and both can ask whether the skip control is open
and skip the break. The Swift wrapper carries them on `LuxStitchedAdBreak` and
`LuxAdBreak`, delivers refusals through the `adRestrictions` stream and offers
`canSkipAdBreak` and `skipAdBreak()`.

A provider mapping carries no restrictions or skip control, so its breaks are
not restricted.

## Not yet built

The player uses `AdClock` for stitched and server-guided breaks and for provider
mappings, but it does not yet drive the rest of the ads module.
The provider mapping has no binding at all.
The player does not yet feed interstitial schedules to the splicer
([interstitial splicing](interstitial-splice.md)) or publish the interstitial
events, and the second pipeline is not built. That is #256's.
Stitched, server-guided and client-side breaks each have an element-level
conformance case that also asserts the events.
