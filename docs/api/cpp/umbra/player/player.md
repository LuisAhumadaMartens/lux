\file umbra/player/player.h
The `HTMLMediaElement`-shaped player of [ADR-0023](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/adr/0023-public-api-surface-and-media-error.md).

Every member follows the WHATWG HTML algorithms for the media element: resource selection, the load algorithm,
`readyState` transitions, seeking and the list of pending play promises. A member that is not built yet is absent,
never stubbed. The
[conformance table](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/reference/html-media-element-conformance.md)
lists every HTML member and event with its C++ name, stability label and covering tests.

C++ names follow one mechanical rule: `Play()` is `play()`, `current_time()` is `currentTime`, and
`set_current_time()` is its setter. Times are seconds as `double`, as in HTML. Setters that HTML would answer with
an exception return `false` instead, because the public API does not throw.

A player is thread-compatible. Create it on the sequence that owns it, call every method on that sequence, and
destroy it there. Attributes that HTML updates synchronously, such as `paused` after `Pause()` and `current_time()`
after a seek, change at once. Play callbacks and event listeners run from DispatchEvents(), on that same
sequence.

\include use_player.cc

\namespace umbra::player
The public player API: the media element subset, its state enumerations, play results, media errors and time
ranges.

\struct umbra::player::PlayerOptions
Embedder hooks and configuration for Player::Create().

\enum umbra::player::FastSeekSnap
The keyframe selection policy used by Player::FastSeek(). `kPrevious` is the default and selects the previous
keyframe. `kNearest` selects the closest keyframe.

\var umbra::player::FastSeekSnap::kPrevious
Selects the keyframe immediately before the requested position.

\var umbra::player::FastSeekSnap::kNearest
Selects the keyframe closest to the requested position.

\enum umbra::player::VideoOutputResult
The outcome of Player::SetVideoOutput().

\var umbra::player::VideoOutputResult::kAccepted
The port took the window, or detached the previous one.

\var umbra::player::VideoOutputResult::kUnsupported
The port does not take a window.

\var umbra::player::VideoOutputResult::kRejected
The port refused the window, and none is attached.

\var umbra::player::PlayerOptions::post_task
Posts a task to the sequence that owns the player, to run after the delay. Required.

The sequence must run tasks in order and support delayed tasks. The player posts a task for every port callback,
and the player itself must only be used on that sequence.

\var umbra::player::PlayerOptions::runs_on_sequence
Optional check that the caller is on the player's sequence, used by debug assertions. When empty, every caller is
assumed to be on the sequence.

\var umbra::player::PlayerOptions::on_events_available
Optional hook called when the event queue becomes non-empty ("notify, then pull", ADR-0015). It is also called
when a load's resource selection has run and entries are queued that Player::DispatchEvents() had to hold back.

The hook must be lightweight and must not call into the player. Typically it posts a task that calls
Player::DispatchEvents(). It is never called while an internal lock is held.

\var umbra::player::PlayerOptions::allow_playback
Optional platform policy. When it returns false, Player::Play() completes with PlayResultCode::kNotAllowed and
autoplay does not start playback, as a browser's autoplay policy does.

\var umbra::player::PlayerOptions::qoe_enabled
Optional reader for this player's `qoe.enabled` setting. Bind it to this player's settings store; when empty,
QoE collection is enabled. A false value clears and disables only this player's statistics model. Keep the store
alive until the Player is destroyed, or capture shared ownership in the reader.

\var umbra::player::PlayerOptions::log_sink
Optional per-player sink for structured log records. Runtime severity and category filtering comes from this player's
`observability.log.*` settings. The default is an empty sink.

\var umbra::player::PlayerOptions::trace_sink
Optional per-player sink for trace records. Enabled categories come from this player's
`observability.trace.categories` setting. The default is an empty sink.

\var umbra::player::PlayerOptions::evidence_sink
Optional sink for the playback evidence log. When it is set, the player keeps a bounded log of what happened and
calls the sink with one line of JSON per call, without the trailing newline: first the header line, then one line
per record, in the order the records were written. The lines are the format that `tools/evidence/check.py` reads.

The sink is called only on the player's sequence: from a task that the player repeats every 100 milliseconds for as
long as it exists, whatever its playback state, and once more when the player is destroyed, after the port player
has stopped, so that no record written by a port thread is lost. The sink is never called after the destructor
returns. Umbra writes a `media_event` record for each element event it delivers and a `seek` record for each seek
it sends to the port; the port writes its own records to the same log. The log holds no URL and no text from the
media. When the sink is empty, no log exists and the port receives no recorder. The default is an empty sink.

\var umbra::player::PlayerOptions::headless
Creates the build's default port without a visible window or audio device where supported. Defaults to false.
With the desktop port and `headless = false`, create a `lux::desktop_ui::DesktopWindow` before loading video.
Without an attached window, desktop video sink creation fails.

\var umbra::player::PlayerOptions::headless_display_width
Width in pixels of the display that a headless desktop port reports as the video area. Together with
`headless_display_height` it lets a test or a batch run choose the rendition cap that a window of that size would
give. Both values must be positive for the size to apply. When either is zero or negative, the headless port reports
an unknown display and selection is not capped by display size. A port that is not headless ignores the values.
Defaults to 0.

\var umbra::player::PlayerOptions::headless_display_height
Height in pixels of the display that a headless desktop port reports as the video area. See
`headless_display_width`. Defaults to 0.

\var umbra::player::PlayerOptions::ca_bundle_path
Optional path to a PEM CA bundle for the default desktop port's HTTPS transport. It replaces the default trust
bundle for this player; certificate chain and hostname verification remain enabled. When unset, the default trust
configuration is unchanged. Creation fails when the default desktop port is unavailable.
On macOS, a supplied bundle bypasses SecTrust and the Keychain trust store. An empty path is rejected.

\var umbra::player::PlayerOptions::preroll_ms
Media duration required ahead of the play position before playback starts. It must be from 0 to 10000 milliseconds.

\var umbra::player::PlayerOptions::fast_seek_snap
Construction-time default for the keyframe selection policy used by FastSeek(). It becomes the port default of
`playback.seek.fast_mode_snap`, so an integrator or user value for that setting overrides it.

\var umbra::player::PlayerOptions::text_cue_memory_budget_kb
Maximum cue storage for each text track, in kibibytes. It must be from 64 to 65536. The
`text.cue_memory_budget_kb` setting replaces it once an integrator, user or source sets that key, and a change
applies to existing tracks at once.

\var umbra::player::PlayerOptions::minimum_audible_rate
Lowest playback rate at which converted audio is audible. Defaults to 0.25 and must be between 0.25 and 4.0,
inclusive. This is the `playback.rate.min` setting.

\var umbra::player::PlayerOptions::maximum_audible_rate
Highest playback rate at which converted audio is audible. Defaults to 4.0 and must be between the minimum
audible rate and 4.0, inclusive. This is the `playback.rate.max` setting.

\class umbra::player::Player
A media element with the HTML `HTMLMediaElement` semantics, without the DOM.

Create it with Player::Create(). The destructor stops the port, drops the queued events and destroys the callbacks
of pending Player::Play() calls without running them.

\fn static std::unique_ptr<Player> umbra::player::Player::Create(PlayerOptions options)
Creates a player that runs on the sequence of `options.post_task`.

Returns null when `post_task` is empty, `preroll_ms` is outside 0 to 10000 or `timeupdate_interval_ms` is
outside 15 to 250. The build's default port is created when available. Until the progressive sources are connected,
setting `src` makes the load fail with `MEDIA_ERR_SRC_NOT_SUPPORTED`, which the example shows. HTML counterpart: the
`HTMLMediaElement` constructors, which have no equivalent.

\fn Settings& umbra::player::Player::settings()
Returns this player's typed settings layer. Values are validated against the generated registry, and a rejected
write returns its structured ErrorDetail while preserving the previous value.

\fn const Settings& umbra::player::Player::settings() const
Returns this player's typed settings layer for reading.

\fn umbra::player::Player::~Player()
Shuts the player down in the order of ADR-0015 and releases it.

Destroying the player from one of its own callbacks is allowed; the remaining events are dropped.

\fn const std::string& umbra::player::Player::src() const
Returns the current source URL, or an empty string before the first set_src().

HTML counterpart: `src`, the reflecting content attribute. Lux has no attribute, so a source URL that was set
and an empty string that was set are told apart only by their effect on the load.

\fn void umbra::player::Player::set_src(std::string src)
Sets the source URL and runs the media element load algorithm.

HTML counterpart: setting `src`. The element is reset at once and `network_state()` becomes
NetworkState::kNoSource. Resource selection then awaits a stable state, as in HTML: it runs in the next task on the
player's sequence, where it queues `loadstart` and resolves the URL that is current then. Events queued by the
calling task therefore come before `loadstart`, and only the latest load of a task resolves a source.
DispatchEvents() delivers nothing between the reset and the selection, so a listener for an earlier event already
sees the outcome of the selection, such as `error()`.

An empty string selects no usable resource, so the selection fails with `MEDIA_ERR_SRC_NOT_SUPPORTED`, as an empty
`src` attribute does. Deviation: URLs are opaque strings resolved by the data sources, and a URL no source handles
also fails with `MEDIA_ERR_SRC_NOT_SUPPORTED`, whatever the `preload` hint.

\fn void umbra::player::Player::Load()
Runs the media element load algorithm again with the current source.

HTML counterpart: `load()`. It aborts pending play calls with PlayResultCode::kAbort, resets the element and clears
the error. Without a source it only resets the element. With one, resource selection runs in the next task on the
player's sequence, as described for set_src().

\fn CanPlayTypeResult umbra::player::Player::CanPlayType(std::string_view type) const
Reports how likely the player is to play a MIME type, with an optional `codecs` parameter.

HTML counterpart: `canPlayType()`. The container must be one the engine declares (MP4, WebM, FLAC or MPEG audio)
and every codec in `codecs` must parse and fit the container. With a capability provider, each codec is also
queried and the result is CanPlayTypeResult::kProbably when all are supported. Without one the result never
exceeds CanPlayTypeResult::kMaybe. Any other parameter gives CanPlayTypeResult::kNone.

\fn NetworkState umbra::player::Player::network_state() const
Returns the current network state.

HTML counterpart: `networkState`, with the same four values and transitions.

\fn void umbra::player::Player::Play(PlayCallback done)
Starts or resumes playback and reports the outcome through `done`.

HTML counterpart: `play()`. The callback replaces the returned promise and runs exactly once, from
DispatchEvents(), ordered against the `play`, `playing` and `pause` events as HTML orders the promise. Results:
PlayResultCode::kOk when playback has started, PlayResultCode::kAbort when `Pause()` or `Load()` interrupted it,
PlayResultCode::kNotAllowed when platform policy refuses, before the start or in answer to it, and
PlayResultCode::kNotSupported, with the detail of the media error, after a fatal error before metadata. If the
player is destroyed first, the callback is destroyed without running. Calling `Play()` at the end of the media
seeks to the start.

\fn void umbra::player::Player::Pause()
Pauses playback.

HTML counterpart: `pause()`. Pending Player::Play() calls complete with PlayResultCode::kAbort. While the player
presents a linear ad creative on the content's output, the call also holds the creative, and Player::Play() starts
it again. The content resumes after the break only when it is not paused.

\fn bool umbra::player::Player::paused() const
Returns whether playback is paused.

HTML counterpart: `paused`. It changes at once when Player::Play() or Player::Pause() is called.

\fn bool umbra::player::Player::ended() const
Returns true when playback has reached the end of the media and looping is off.

HTML counterpart: `ended`. Setting Player::set_loop() to true on an element that has ended makes this false at once;
the position stays at the end and Player::paused() stays true.

\fn bool umbra::player::Player::autoplay() const
Returns whether playback starts as soon as enough data is buffered.

HTML counterpart: `autoplay`.

\fn void umbra::player::Player::set_autoplay(bool autoplay)
Sets whether playback starts as soon as enough data is buffered.

HTML counterpart: setting `autoplay`. Autoplay is subject to PlayerOptions::allow_playback.

\fn bool umbra::player::Player::loop() const
Returns whether playback restarts from the start at the end of the media.

HTML counterpart: `loop`.

\fn void umbra::player::Player::set_loop(bool loop)
Sets whether playback restarts from the start at the end of the media.

HTML counterpart: setting `loop`.

\fn double umbra::player::Player::current_time() const
Returns the current playback position in seconds.

HTML counterpart: `currentTime`. Before metadata it is the default playback start position, which is 0 unless
set_current_time() ran before the metadata arrived.

With ads, the position follows the ad model, as
[ADR-0048](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)
decides. It is content time for client-side ads (VAST and VMAP) and for server-guided breaks (HLS Interstitials),
so it holds while a break plays. It is the stream's own presentation time for stitched (SSAI) streams, so it runs
through the ads. Seek bars read this value with duration(). Content analytics, resume points and cue points read
content time, which is the same for every model; the
[ad timeline](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/architecture/ad-timeline.md#which-clock-to-read)
explains which clock to read.

\fn bool umbra::player::Player::set_current_time(double seconds)
Seeks to a position in seconds.

HTML counterpart: setting `currentTime`. Before metadata the value becomes the default playback start position and
playback seeks to it when the metadata arrives. Returns false, and does nothing, for NaN and infinite values, where
HTML throws a `TypeError`. The position is clamped to the media, and `seeking` and `current_time()` change at once.

With breaks set by Player::SetServerGuidedAdBreaks() the value is content time, and the player seeks to the stream
time after any break at that point. With those breaks, with breaks set by Player::SetStitchedAdBreaks() or with a
provider mapping set by Player::SetAdTimeMapping(), a forward seek from outside a break that crosses breaks not yet watched follows `ads.seek.play_skipped_breaks`. Under `last`,
the default, the player seeks to the start of the last crossed break not yet watched instead, and under `all` to the
first. When the break ends, playback moves to the next selected break or to the target, or to the end of the last break
if the target lies inside it. A break counts as watched once playback runs past its end, also when a seek follows before
Player::DispatchEvents() runs, and the breaks that the policy skips count as watched too. Another seek or
Player::SeekToLive() cancels the pending move, and loading a new source forgets which breaks were watched. New breaks or
a new provider mapping keep the breaks of a pending move that still exist; if none is left, playback goes on to the
target. Player::FastSeek() follows the same rule. The move happens in Player::DispatchEvents() once playback is past
the end of the break, even if it never stopped inside it.

A break that restricts jumping, as `restrict_jump` marks it, plays before a forward seek past it unless it was
watched, whatever the setting says and also when the seek starts inside another break. While a break that restricts
skipping plays, as `restrict_skip` marks it, a forward seek returns false and does nothing, and a listener added with
Player::AddAdRestrictionListener() hears about it. A backward seek still works.

\fn bool umbra::player::Player::FastSeek(double seconds)
Seeks to a position in seconds, favouring speed over accuracy.

HTML counterpart: `fastSeek()`. Where the container identifies keyframes, this resolves to one using
`playback.seek.fast_mode_snap`: `previous` selects the keyframe before the position and `nearest` the closest one.
The setting applies to the next seek, including a seek requested in the same task that changed it. Where keyframes
are not identified, or the source cannot be verified to start on one, the seek is exact. The `currentTime` the
element then reports is the position the seek resolved to. Before metadata, the request becomes the default start
position. Returns false for NaN and infinite values.

\fn bool umbra::player::Player::seeking() const
Returns whether a seek is in progress.

HTML counterpart: `seeking`.

\fn double umbra::player::Player::duration() const
Returns the length of the media in seconds.

HTML counterpart: `duration`. It is NaN before the metadata is known and +Infinity for a stream with no announced
end. With breaks set by Player::SetServerGuidedAdBreaks() it is the content duration, which leaves out the ad time,
and setting or clearing such breaks fires `durationchange` when the value changes.

\fn TimeRanges umbra::player::Player::buffered() const
Returns the range of media that is buffered.

HTML counterpart: `buffered`. It is the intersection of the selected tracks' ranges, so it holds at most one range
that starts where the last seek or load started. Deviation: HTML allows several disjoint ranges, which the player
will report once seeks use buffered data without a flush (#91).

\fn TimeRanges umbra::player::Player::seekable() const
Returns the range of media that can be seeked to.

HTML counterpart: `seekable`. It is empty before metadata. A live presentation reports its DVR window, from the
earliest position that can still be fetched to the live edge, and the range moves as the window slides. With the
`live.dvr.enabled` setting off it is limited to the region that counts as the live edge. A live presentation that
has ended reports the window its final manifest still lists. Other media covers 0 to `duration`, and an unbounded
stream without a live window reports an empty range. With breaks set by Player::SetServerGuidedAdBreaks() the range
is in content time, like `currentTime`.

\fn std::optional<std::chrono::system_clock::time_point> umbra::player::Player::GetStartDate() const
Returns the wall-clock date of the start of the media timeline.

The HTML counterpart is `getStartDate()`. The date is the one that `currentTime` zero maps to, derived from the
earliest `EXT-X-PROGRAM-DATE-TIME` anchor of the loaded HLS presentation. The default HLS source uses the mapping
from the initially loaded playlists. The result is empty before the source has opened, for DASH and progressive
sources, for HLS playlists without an anchor, and for dates outside the system clock's range. An empty optional
corresponds to HTML's invalid `Date`.

\fn bool umbra::player::Player::SeekToLive()
Seeks to the live position of a live presentation.

The live position is the live edge minus the target latency, never before the start of the seekable range. The
seek is exact and fires `seeking` and `seeked` like an assignment to `currentTime`. Returns false, and does
nothing, when the presentation is not live, has not opened or has failed. It is an experimental extension
([ADR-0060](../../../../adr/0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md))
with no HTML counterpart.

\fn double umbra::player::Player::content_time() const
Returns the content time of the playhead in seconds.

Content time is the position in the programme with ad time left out. When a provider mapping set with Player::SetAdTimeMapping() has a mapping, the
provider gives it. For breaks set with Player::SetServerGuidedAdBreaks() or Player::SetClientSideAdBreaks() it
equals `currentTime`. For breaks set with
Player::SetStitchedAdBreaks(), it is `currentTime` minus the length of the breaks before it, and a position inside a
break maps to the content time at which the break sits. For a live stitched stream it equals `currentTime`, as IMA
defines it. Without ad breaks it equals `currentTime`. `currentTime` itself is unchanged
([ADR-0048](../../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)). It is an
experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::SeekToContentTime(double seconds)
Seeks to a content time in seconds, such as a stored resume position.

Content time does not move when the break layout changes, so it is the value to store for resume positions and
analytics positions ([ADR-0048](../../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)).
The player maps it to stream time with the same rule as Player::content_time(): the provider mapping set with
Player::SetAdTimeMapping() when it has one, otherwise the ad breaks. A content time at which a break sits lands after
the break. The seek then follows the same rules as an assignment to `currentTime`, so crossed breaks play first as
`ads.seek.play_skipped_breaks` decides and a break that restricts skipping stops it. Returns false, and does nothing,
when the time is not finite or the seek is refused. Without ad breaks it is the same as an assignment to
`currentTime`. It is an experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::SetStitchedAdBreaks(const std::vector<StitchedAdBreak>& breaks)
Sets the ad breaks stitched into the current stream.

The breaks are in stream time, from an SSAI provider such as IMA DAI or the app's own cue points, in any order. Returns false, and
keeps the previous breaks, when a break has a negative or non-finite start or duration, or when two breaks overlap.
An empty list clears the breaks. Loading a new source clears them too. It is an experimental extension with no HTML
counterpart.

\fn bool umbra::player::Player::SetServerGuidedAdBreaks(const std::vector<ServerGuidedAdBreak>& breaks)
Sets the server-guided breaks that the current stream plays in place.

The breaks are in content time, as the interstitials of an HLS playlist place them, in any order. While they are set,
`currentTime`, `duration`, `seekable` and the state that events carry report content time, so the position holds
while a break plays
([ADR-0048](../../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)). Returns false,
and keeps the previous breaks, when a time is negative or not finite, or when a break starts inside the content that
an earlier one replaces. An empty list clears the breaks. Setting breaks of one kind replaces breaks of the other
kind, and loading a new source clears them. It is an experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::SetClientSideAdBreaks(const std::vector<ClientSideAdBreak>& breaks)
Sets the client-side breaks of the current source, such as the breaks of a VMAP schedule.

The breaks are in content time, in any order, with infinity for a post-roll. Client-side ads play outside the content,
so `currentTime`, `duration`, `seekable` and seeks are unchanged, and the ad integration pauses and resumes the
content and applies the seek policy itself
([ADR-0048](../../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)). The breaks
give Player::ad_breaks() for the seek bar markers. Returns false, and keeps the previous breaks, when a time is
negative or NaN or when two breaks share an identifier. An empty list clears the breaks. Setting breaks ends the
break that Player::ReportClientSideAdBreak() reported, setting them replaces stitched and server-guided breaks, and
loading a new source clears them. It is an experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::ReportClientSideAdBreak(std::string_view id, double time)
Reports the client-side break that the ad integration plays and the seconds since its start.

Until Player::EndClientSideAdBreak(), Player::current_ad_break() returns that break and
Player::current_ad_break_time() returns `time`, so ad UI and ad analytics read one surface for every ad model. Call it
when the break starts and again as it plays. Returns false, and changes nothing, when no break set with
Player::SetClientSideAdBreaks() has the identifier, or when `time` is negative or not finite. It is an experimental
extension with no HTML counterpart.

\fn void umbra::player::Player::EndClientSideAdBreak()
Reports that the client-side break has finished, so Player::current_ad_break() is empty again. It is an experimental
extension with no HTML counterpart.

\fn std::vector<AdBreakInfo> umbra::player::Player::ad_breaks() const
Returns the ad breaks on the presentation timeline, ordered by start.

Each break carries its content start and resume. The list is empty when no breaks are set. It is an experimental
extension with no HTML counterpart.

\fn std::optional<AdBreakInfo> umbra::player::Player::current_ad_break() const
Returns the ad break under the playhead.

Empty when the playhead is outside every break or no breaks are set. For client-side breaks it is the break that
Player::ReportClientSideAdBreak() reported. Ad analytics and ad UI read this and
Player::current_ad_break_time(), never `currentTime`. It is an experimental extension with no HTML counterpart.

\fn double umbra::player::Player::current_ad_break_time() const
Returns the seconds since the start of the ad break under the playhead.

NaN when the playhead is outside every break or no breaks are set. For client-side breaks it is the time that
Player::ReportClientSideAdBreak() reported. It is an experimental extension with no HTML
counterpart.

\fn bool umbra::player::Player::CanSkipAdBreak() const
Returns whether the skip control of the break under the playhead is open.

It opens once Player::current_ad_break_time() reaches the break's `skip_control_offset` and closes when
`skip_control_duration` has passed, or stays open to the end of the break when there is no duration. A break without
a skip control, a client-side break and a position outside every break return false. A UI shows its skip button while
this is true. It is an experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::SkipAdBreak()
Skips the rest of the break under the playhead.

While Player::CanSkipAdBreak() is true, the player seeks to the end of the break, counts the break as watched and
returns true. A pending move from a forward seek over breaks carries on from there, as if the break had played to its
end. The skip control is the author's own permission, so it works in a break that restricts skipping too. Otherwise it
returns false and does nothing. It is an experimental extension with no HTML counterpart.

\fn void umbra::player::Player::SetAdTimeMapping(std::shared_ptr<const AdTimeMapping> mapping)
Sets the time mapping of a provider that maps the stream itself.

While the mapping reports that it has one, Player::content_time(), Player::current_ad_break() and
Player::current_ad_break_time() use its answers instead of the breaks set with Player::SetStitchedAdBreaks(), which
still give Player::ad_breaks() for the seek bar markers. `currentTime` stays stream time. Null removes the mapping,
and loading a new source clears it. It is an experimental extension with no HTML counterpart.

\fn Subscription umbra::player::Player::AddAdRestrictionListener(std::function<void(const AdRestriction&)> listener)
Adds a listener that hears when an ad break stops a seek or a rate change.

While a break that restricts skipping plays, the player rejects a forward seek and a rate above 1, and queues an
AdRestriction that names the break and what was asked for. Listeners receive it from Player::DispatchEvents(), on the
sequence that owns the player, so an app can show why the control did nothing. A rate above 1 that was set before
the break drops to 1 while it plays and comes back after it, unless the app picks another rate during the break.
Live catch-up also waits while such a break plays, so it neither speeds the ad up nor seeks past it to the live
position.
Cancelling the returned Subscription removes the listener. Restrictions come from the break tables set with
Player::SetStitchedAdBreaks() and Player::SetServerGuidedAdBreaks(); a provider mapping does not set them. It is an
experimental extension with no HTML counterpart.

\fn bool umbra::player::Player::is_at_live_edge() const
Returns whether the playhead is at the live edge.

True while the playhead of a live presentation is no further behind the live position than one edge step plus the
`live.seek_to_live_threshold_ms` setting. The edge step is the longest interval by which the edge advances at once,
which is the segment duration. False when the presentation is not live. A `LiveEdgeChangeEvent` is queued each time
the value changes. It is an experimental extension with no HTML counterpart.

\fn std::optional<double> umbra::player::Player::live_latency() const
Returns the distance from the playhead to the live edge in seconds.

The live edge is the end of the last segment that the source can fetch, so the value falls while playback advances
and rises each time a new segment becomes available. For a DASH stream whose segments can be fetched before they are
complete, the distance is measured from the synchronised wall clock instead, because that edge runs ahead of the
clock. Empty when the presentation is not live. It is an experimental
extension with no HTML counterpart.

\fn std::optional<double> umbra::player::Player::target_latency() const
Returns the distance from the live position to the live edge in seconds, or to the synchronised wall clock where
Player::live_latency() is measured from it.

It is the latency that Player::SeekToLive() and the initial join aim for. The `live.target_latency_ms` setting takes
precedence when it differs from its default, then the manifest (`ServiceDescription`, `HOLD-BACK`,
`suggestedPresentationDelay`), then three segment durations. It is shorter than that target when the window itself
is shorter. Empty when the presentation is not live. It is an experimental extension with no HTML counterpart.

\fn std::optional<std::chrono::system_clock::time_point> umbra::player::Player::DateAt(double seconds) const
Returns the wall-clock date of a position on the media timeline.

The position is a `currentTime` value in seconds. Each `EXT-X-PROGRAM-DATE-TIME` tag re-anchors the mapping, so the
result stays exact across wall-clock jumps and discontinuities. The result is empty when the position is invalid or
outside the loaded playlist, the source has no wall-clock mapping, or the date is outside the system clock's range.

\fn ReadyState umbra::player::Player::ready_state() const
Returns how much data the element has.

HTML counterpart: `readyState`, computed as the lowest level among the selected tracks as ADR-0023 decides.

\fn Preload umbra::player::Player::preload() const
Returns the preload hint.

HTML counterpart: `preload`. The default is Preload::kMetadata.

\fn void umbra::player::Player::set_preload(Preload preload)
Sets the preload hint.

HTML counterpart: setting `preload`. HTML defines it as a hint. With `none` the player does not fetch until
`Play()` or until the hint changes, and fires `suspend` after `loadstart`. `metadata` and `auto` behave alike,
because the player always prefetches enough data to reach `HAVE_ENOUGH_DATA`.

\fn double umbra::player::Player::playback_rate() const
Returns the current playback rate.

HTML counterpart: `playbackRate`.

\fn bool umbra::player::Player::set_playback_rate(double rate)
Sets the current playback rate.

HTML counterpart: setting `playbackRate`. Deviation, from ADR-0024: only finite, non-negative rates are accepted,
because reverse playback is out of scope. Other values return false and change nothing. A change fires `ratechange`.
While an ad break that restricts skipping plays, a rate above 1 returns false and changes nothing, as
Player::AddAdRestrictionListener() describes.

\fn double umbra::player::Player::default_playback_rate() const
Returns the rate that the next load starts with.

HTML counterpart: `defaultPlaybackRate`.

\fn bool umbra::player::Player::set_default_playback_rate(double rate)
Sets the rate that the next load starts with.

HTML counterpart: setting `defaultPlaybackRate`, with the restriction of set_playback_rate().

\fn bool umbra::player::Player::preserves_pitch() const
Returns whether the audio pitch is preserved when the rate is not 1.

HTML counterpart: `preservesPitch`. The default is true.

\fn void umbra::player::Player::set_preserves_pitch(bool preserves_pitch)
Sets whether the audio pitch is preserved when the rate is not 1.

HTML counterpart: setting `preservesPitch`. The value is sent to the active port and applied to converted audio.

\fn double umbra::player::Player::volume() const
Returns the audio volume from 0 to 1.

HTML counterpart: `volume`.

\fn bool umbra::player::Player::set_volume(double volume)
Sets the audio volume.

HTML counterpart: setting `volume`. Returns false, and changes nothing, for values outside 0 to 1 and for NaN,
where HTML throws `IndexSizeError`. A change fires `volumechange`.

\fn bool umbra::player::Player::muted() const
Returns whether the audio is muted.

HTML counterpart: `muted`.

\fn void umbra::player::Player::set_muted(bool muted)
Sets whether the audio is muted.

HTML counterpart: setting `muted`. Muting keeps `volume`.

\fn VideoOutputResult umbra::player::Player::SetVideoOutput(void* native_window)
Gives the port the native window to draw video into, or detaches the current one when the pointer is null.

The platform defines the pointer's type, which is `ANativeWindow*` on Android. The port takes its own reference before
the call returns, and after it returns, whatever the result, no longer draws into the previous window. The window stays
across loads and source changes, and destroying the player detaches it. No HTML counterpart.

\fn std::optional<MediaError> umbra::player::Player::error() const
Returns the fatal error, or an empty value when there is none.

HTML counterpart: `error`, which is null when empty. Load() clears it.

\fn std::vector<AudioTrack> umbra::player::Player::audio_tracks() const
Returns a snapshot of this player's audio tracks in manifest order, or in the file's order for a progressive
source. Each entry reports its typed role, label, language, identifier and enabled state.

HTML counterpart: `audioTracks`.

\fn std::vector<VideoTrack> umbra::player::Player::video_tracks() const
Returns a snapshot of this player's video renditions in manifest order, including height, bitrate and codec. A
progressive source lists the file's video streams with a bitrate of zero, which means unknown.

HTML counterpart: `videoTracks`.

\fn bool umbra::player::Player::SelectAudioTrack(std::string_view id)
Selects one listed audio track. Returns false if the identifier is not in the current list or the source cannot
switch to it, or while a desktop linear ad holds the output. A successful change queues one `change` event
on the audio track list.

HTML counterpart: setting `AudioTrack.enabled`.

\fn bool umbra::player::Player::SelectVideoTrack(std::string_view id)
Pins the listed video rendition. Returns false if the identifier is not in the current list or the source cannot
switch to it, or while a desktop linear ad holds the output. A successful change queues one `change` event
on the video track list.

Lux extension to the `VideoTrack.selected` model.

\fn bool umbra::player::Player::ClearVideoTrackSelection()
Clears a manually selected video rendition and returns control to automatic rendition selection. Returns false if
the source cannot clear the selection or while a desktop linear ad holds the output. When the source reports its
automatic choice, the video track list reflects that choice and queues one `change` event if it differs from the
previous selection.

Lux extension. Clearing the selection allows the adaptive source's automatic quality policy to resume.

\fn StatisticsSnapshot umbra::player::Player::Statistics(bool include_unstable_debug) const
Returns this player's event-derived statistics snapshot. Collection follows this player's `qoe.enabled` setting;
disabling it clears this player's snapshot and prevents subsequent events from being timestamped or aggregated.
The unstable debug extension is absent unless explicitly requested.

\fn TextTrackList& umbra::player::Player::text_tracks()
Returns the ordered text-track collection.

HTML counterpart: `textTracks`. TextTrackList listeners run synchronously on the player sequence. Player event listeners
receive the corresponding track events from `DispatchEvents()`.

\fn std::shared_ptr<TextTrack> umbra::player::Player::AddTextTrack(TextTrackKind kind, std::string label, std::string language)
Creates and adds an app-generated text track using the configured cue-memory budget.

HTML counterpart: `addTextTrack()`.

\fn std::shared_ptr<TextTrack> umbra::player::Player::AddTextTrackFromUrl(std::string url, std::string label, std::string language, TextTrackKind kind)
Creates a text track and loads its payload from a `file:`, `http:` or `https:` URL. The parser is selected from the payload signature, independently of the URL extension and content type. The configured `text.sideload.max_bytes` setting bounds the read. The track is returned immediately; a failed read or parse removes it.

Lux extension for side-loaded text tracks. The track's kind, label and language are supplied by the caller.

\fn Subscription umbra::player::Player::AddTimedMetadataListener(std::function<void(const TimedMetadata&)> listener)
Adds a listener for the `emsg` boxes and ID3 tags that the demuxers find in the media. The demuxers usually find each
item ahead of playback, so the player holds it until playback reaches its stream time, and Player::DispatchEvents()
then hands it to every listener on the thread that calls it, in stream-time order. An item with no known time goes out
on the next dispatch. An `emsg` event that repeats with the same scheme, value and id goes out once; ID3 tags are not
deduplicated. Seeking drops the items before the seek target and forgets which `emsg` events went out, and loading a new
source drops every item of the old one. Cancelling the returned subscription removes the listener.

Lux extension with no HTML counterpart, for ad integrations such as IMA DAI that read timed metadata (#248).

\fn void umbra::player::Player::DispatchEvents()
Delivers the queued events to their listeners and the queued play results to their callbacks, in the order they
were queued.

A listener or play callback that calls Load() or set_src() removes the events that are still waiting in this
dispatch, as the HTML load algorithm removes the element's pending event tasks. The event being delivered still
reaches its remaining listeners, the events queued before the call are skipped, and play results are still
delivered in order. The events of the new load are delivered by a subsequent dispatch, including one called
from the listener.

Lux extension, the "pull" of ADR-0015's notify-then-pull delivery. Call it from the task that
PlayerOptions::on_events_available posts. Listeners and callbacks may call any method, including destroying the
player; entries that are still queued then are dropped, so no event is delivered after the player is destroyed.
Between a load with a source and its resource selection the call delivers nothing and keeps the queue;
PlayerOptions::on_events_available is called again once the entries can be delivered.

\fn template <typename Event> Subscription umbra::player::Player::AddEventListener(std::function<void(const Event&)> listener)
Registers a listener for one event type and returns the handle that keeps it registered.

Lux extension, the typed form of `addEventListener()`. `Event` is one of the event structs of events.h, such as
LoadStartEvent. Listeners of an event run in registration order, from DispatchEvents(), after the state change
that caused the event. A listener added while an event is delivered sees only later events, and one that is
cancelled during delivery is not called.
