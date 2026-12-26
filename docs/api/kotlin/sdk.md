# Kotlin SDK API documentation

These entries describe the public declarations of the Kotlin SDK. Each heading names a declaration below the
`cat.lux` package, in code formatting, and one entry covers all overloads of a name. The reference build adds the
text to a temporary copy of the sources. The declarations generated from the C ABI, the settings schema and the
error catalogue take their text from those sources and have no entry here.

## `core.Lux`

Information about the native library behind the SDK.

## `core.Lux.apiVersion`

Version of the C ABI that the loaded native library implements.

## `core.Lux.supportsApiVersion`

Whether the native library accepts a caller built for the `requested` C ABI version.

## `core.LuxPlayer`

A media player shaped like `HTMLMediaElement`. It belongs to the looper it was created on: create it, use it and close
it on that thread. It draws nothing.

## `core.LuxPlayer.listener`

Receiver of every queue entry, for Java callers and code without coroutines. It runs on the looper of the player.
`close()` removes it.

## `core.LuxPlayer.playbackState`

Latest source, transport, readiness, volume, rate and error state. It keeps its last value after `close()`.

## `core.LuxPlayer.timeline`

Latest current time, duration and buffered and seekable ranges. It keeps its last value after `close()`.

## `core.LuxPlayer.tracks`

Latest audio, video and text tracks. It keeps its last value after `close()`.

## `core.LuxPlayer.events`

Media events in the order the player queued them. It has no replay and drops nothing for a slow collector.

## `core.LuxPlayer.isClosed`

Whether `close()` has run.

## `core.LuxPlayer.source`

Address of the media, as `src`. Setting it cancels a pending `prepare` call.

## `core.LuxPlayer.autoplay`

Whether playback starts by itself once enough media is ready, as `autoplay`.

## `core.LuxPlayer.loop`

Whether playback restarts from the beginning at the end, as `loop`.

## `core.LuxPlayer.muted`

Whether the audio is muted, as `muted`. It leaves `volume` unchanged.

## `core.LuxPlayer.preservesPitch`

Whether the audio keeps its pitch at rates other than 1, as `preservesPitch`.

## `core.LuxPlayer.volume`

Audio volume from 0 to 1, as `volume`.

## `core.LuxPlayer.playbackRate`

Rate of playback, where 1 is normal speed, as `playbackRate`.

## `core.LuxPlayer.defaultPlaybackRate`

Rate that a new load starts with, as `defaultPlaybackRate`.

## `core.LuxPlayer.currentTime`

Playback position in seconds, as `currentTime`. Setting it seeks.

## `core.LuxPlayer.preload`

How much to load before playback is asked for, as `preload`.

## `core.LuxPlayer.paused`

Whether playback is paused, as `paused`.

## `core.LuxPlayer.loadGeneration`

Identifies the current load on this player. Each source assignment and each call to `load()` advances the count,
even when the URL stays the same.

## `core.LuxPlayer.pauseRequestCount`

Counts pause requests, source assignments and reloads. The media session uses this count to avoid
resuming playback when a newer request supersedes a pause caused by transient audio focus loss.

## `core.LuxPlayer.ended`

Whether playback has reached the end, as `ended`.

## `core.LuxPlayer.seeking`

Whether a seek is in progress, as `seeking`.

## `core.LuxPlayer.duration`

Length of the media in seconds, as `duration`.

## `core.LuxPlayer.contentTime`

Position in seconds on the content timeline, without inserted advertising time.

## `core.LuxPlayer.readyState`

Readiness from 0 (nothing) to 4 (enough data), with the values of `readyState`.

## `core.LuxPlayer.networkState`

Loading state from 0 (empty) to 3 (no source), with the values of `networkState`.

## `core.LuxPlayer.buffered`

Time ranges that are buffered, in seconds.

## `core.LuxPlayer.seekable`

Time ranges that can be sought to, in seconds.

## `core.LuxPlayer.startDateMillis`

Wall-clock date of time zero, in milliseconds since the Unix epoch, or `null` when the media has no date mapping.

## `core.LuxPlayer.isAtLiveEdge`

Whether a live presentation is playing at its live edge.

## `core.LuxPlayer.liveLatency`

Seconds between the playhead and the live edge, or `null` when the presentation is not live.

## `core.LuxPlayer.targetLatency`

Live latency in seconds that the player aims for, or `null` when there is none.

## `core.LuxPlayer.error`

The error that stopped playback, or `null`.

## `core.LuxPlayer.statistics`

A snapshot of the playback statistics.

## `core.LuxPlayer.load`

Loads the source again from the start, as `load()`. It discards events that were not delivered yet and cancels a
pending `prepare` call.

## `core.LuxPlayer.play`

Asks for playback, as `play()`. With a `requestId` below 2^62, a `LuxQueueEntry.PlayResult` with that identifier
reports the outcome.

## `core.LuxPlayer.pause`

Pauses playback, as `pause()`.

## `core.LuxPlayer.fastSeek`

Seeks to about `seconds`, preferring speed to precision, as `fastSeek()`.

## `core.LuxPlayer.prepare`

Sets the source, loads it and returns at `loadedmetadata`. It throws `LuxPlaybackException` on a load error. A new
source, `load()`, another `prepare` or `close()` cancels it.

## `core.LuxPlayer.awaitPlay`

Calls `play()` and returns once playback is allowed. It throws `LuxPlayException` when playback is refused.

## `core.LuxPlayer.canPlayType`

How likely the player is to play media of the MIME `type`, as `canPlayType()`.

## `core.LuxPlayer.seekToLive`

Seeks to the live position. It returns `false` when the presentation is not live.

## `core.LuxPlayer.seekToContentTime`

Seeks to a position on the content timeline, in seconds. It returns `false` when the time cannot be converted or
sought.

## `core.LuxPlayer.dateAtMillis`

Wall-clock date at a position in seconds, in milliseconds since the Unix epoch, or `null` when unknown.

## `core.LuxPlayer.getSetting`

The effective value of a setting, as text by key name or typed by `LuxSettingKey`.

## `core.LuxPlayer.setSetting`

Sets a value in the user layer of the settings, as text by key name or typed by `LuxSettingKey`.

## `core.LuxPlayer.setAppSetting`

Sets a value in the application layer of the settings, which the user layer overrides.

## `core.LuxPlayer.resetUserSetting`

Removes a setting from the user layer, so the layer below it applies again.

## `core.LuxPlayer.registerTheme`

Registers the bytes of a `.lux` theme bundle with the player, beside the themes that the build embeds, and returns the
report of the registration. A refused bundle is not an error: read `registered` in the report, and `diagnostics` for the
reasons. Set `ui.theme.id` to select a registered theme. Pass `digest`, 64 hexadecimal digits, to refuse a bundle with
another SHA-256 digest, and leave it null to accept any bundle. An empty `digest` or an empty `bundle` throws
`LuxException` with `LuxStatus.InvalidArgument`. `allowDowngrade` lets the bundle replace a registered theme of a
higher version, and `allowPublisherChange` lets it replace a theme of the build under the same identifier. A build
without the runtime theme loader, which includes the released library, registers nothing and reports the rule
`theme.registry.unavailable`. The call throws `LuxException` with `LuxStatus.Unsupported` when the library has no
theme registration at all.

## `core.LuxPlayer.themeReport`

The report of the player's latest theme registration or selection, or null before the first one. A selection happens
when the UI of the player is created and whenever `ui.theme.id`, `ui.theme.options` or `ui.theme.signature` changes
while the player has a UI. The report is updated before the call that changed the setting returns.

## `core.LuxPlayer.audioTracks`

A snapshot of the audio tracks.

## `core.LuxPlayer.videoTracks`

A snapshot of the video renditions.

## `core.LuxPlayer.textTracks`

A snapshot of the text tracks.

## `core.LuxPlayer.selectAudioTrack`

Selects the audio track with the given identifier and returns whether the request was accepted.

## `core.LuxPlayer.selectVideoTrack`

Selects the video rendition with the given identifier and returns whether the request was accepted.

## `core.LuxPlayer.clearVideoTrackSelection`

Returns video selection to the player and reports whether the request was accepted.

## `core.LuxPlayer.setTextTrackMode`

Sets the mode of the text track at `index` in `textTracks`.

## `core.LuxPlayer.addTextTrack`

Adds an empty text track and returns its position in `textTracks`.

## `core.LuxPlayer.addTextTrackFromUrl`

Adds a text track filled from a subtitle file at `url` and returns its position in `textTracks`.

## `core.LuxPlayer.activeCues`

The plain-text cues of a track that are active at the current time.

## `core.LuxPlayer.cues`

The styled cues of a track.

## `core.LuxPlayer.addCue`

Adds a styled cue and returns its identifier, or `null` when the track rejects it.

## `core.LuxPlayer.addBitmapCue`

Adds a bitmap cue and returns its identifier, or `null` when the track rejects it.

## `core.LuxPlayer.removeCue`

Removes the cue with the given identifier from a track.

## `core.LuxPlayer.setStitchedAdBreaks`

Declares the advertising breaks that are part of the stream. It returns whether the list was accepted.

## `core.LuxPlayer.setServerGuidedAdBreaks`

Declares the breaks that a server asks the player to insert. It returns whether the list was accepted.

## `core.LuxPlayer.setClientSideAdBreaks`

Declares where a client-side advertising provider places its breaks. It returns whether the list was accepted.

## `core.LuxPlayer.setAdTimeMapping`

Installs the conversion between stream time and content time of a provider, or removes it with `null`.

## `core.LuxPlayer.reportClientSideAdBreak`

Reports that the client-side break `id` started at `time` seconds, and returns whether it was accepted.

## `core.LuxPlayer.endClientSideAdBreak`

Reports that the current client-side break ended.

## `core.LuxPlayer.adBreaks`

The known advertising breaks.

## `core.LuxPlayer.currentAdBreak`

The break in progress, or `null`.

## `core.LuxPlayer.currentAdBreakTime`

Seconds since the current break started, or `NaN` outside a break.

## `core.LuxPlayer.canSkipAdBreak`

Whether the skip control of the current break is open.

## `core.LuxPlayer.skipAdBreak`

Skips the current break and returns whether it was skipped.

## `core.LuxPlayer.adRestrictions`

Seeks and rate changes that an advertising break refused. Items are recorded only while collected, and the flow
completes when the player closes.

## `core.LuxPlayer.timedMetadata`

`emsg` and ID3 metadata from the media. Items are recorded only while collected, and the flow completes when the
player closes.

## `core.LuxPlayer.takeCaptionFrame`

The caption frame when it changed since the last call, otherwise `null`.

## `core.LuxPlayer.close`

Releases the native player. It must run on the looper of the player, and a second call does nothing.

## `core.LuxPlayerListener`

Receives queue entries from a `LuxPlayer`.

## `core.LuxPlayerListener.onEntry`

Called on the looper of the player for each queue entry.

## `core.LuxQueueEntry`

One entry of the queue of a player.

## `core.LuxQueueEntry.Event`

A media event.

## `core.LuxQueueEntry.Event.event`

The event.

## `core.LuxQueueEntry.Event.detail`

Diagnostic text that goes with the event, or an empty string.

## `core.LuxQueueEntry.PlayResult`

The outcome of a `play(requestId)` call.

## `core.LuxQueueEntry.PlayResult.requestId`

The identifier that was passed to `play`.

## `core.LuxQueueEntry.PlayResult.result`

Whether playback was allowed.

## `core.LuxPlayResult`

Outcome of a request to play.

## `core.LuxPlayResult.Ok`

Playback is allowed.

## `core.LuxPlayResult.NotAllowed`

Refused, as `NotAllowedError`.

## `core.LuxPlayResult.NotSupported`

The source cannot be played, as `NotSupportedError`.

## `core.LuxPlayResult.Abort`

Abandoned before it finished, as `AbortError`.

## `core.LuxPlayResult.value`

Number of the value in the C ABI.

## `core.LuxPreload`

Values of the `preload` hint.

## `core.LuxPreload.None`

Do not load media ahead of playback.

## `core.LuxPreload.Metadata`

Load the metadata only.

## `core.LuxPreload.Auto`

The player may load ahead.

## `core.LuxPreload.value`

Number of the value in the C ABI.

## `core.LuxCanPlayType`

Answer of `canPlayType`.

## `core.LuxCanPlayType.None`

The type cannot be played, the empty string in HTML.

## `core.LuxCanPlayType.Maybe`

The type might be playable.

## `core.LuxCanPlayType.Probably`

The type is probably playable.

## `core.LuxCanPlayType.value`

Number of the value in the C ABI.

## `core.LuxTimeRange`

A span of media time.

## `core.LuxTimeRange.start`

Start in seconds.

## `core.LuxTimeRange.end`

End in seconds.

## `core.LuxMediaErrorCode`

The error codes of `MediaError`.

## `core.LuxMediaErrorCode.Aborted`

Fetching was stopped on request.

## `core.LuxMediaErrorCode.Network`

A network error stopped playback.

## `core.LuxMediaErrorCode.Decode`

The media could not be decoded.

## `core.LuxMediaErrorCode.SourceNotSupported`

The source or its format is not supported.

## `core.LuxMediaErrorCode.value`

Number of the code in `MediaError`.

## `core.LuxPlayerError`

The error that stopped playback.

## `core.LuxPlayerError.rawCode`

The `MediaError` code as a number.

## `core.LuxPlayerError.message`

Diagnostic message, which starts with the `LUX-` code of the error when it has one.

## `core.LuxPlayerError.code`

The `MediaError` code, or `null` for an unknown number.

## `core.LuxPlayerError.detail`

The Lux error code read from the message, or `null`.

## `core.LuxException`

A call into the native library failed.

## `core.LuxException.statusCode`

Status number of the C ABI.

## `core.LuxException.status`

The status, or `null` for an unknown number.

## `core.LuxPlaybackException`

`prepare` could not load the source.

## `core.LuxPlaybackException.error`

The error of the player, when it reported one.

## `core.LuxPlayException`

`awaitPlay` was refused.

## `core.LuxPlayException.result`

Why playback was refused.

## `core.LuxLifecycleObserver`

Pauses a player when its lifecycle owner stops, subject to `playback.lifecycle.pause_on_stop`, and closes it when the
owner is destroyed.

## `core.LuxLifecycleObserver.onStop`

Pauses the player if the setting asks for it.

## `core.LuxLifecycleObserver.onDestroy`

Stops observing and closes the player.

## `core.LuxSettingValue`

A value of an enumerated setting.

## `core.LuxSettingValue.value`

Text of the value in the settings schema.

## `core.LuxSettingKey`

Typed name of a setting. `LuxSettings` holds the keys.

## `core.LuxSettingKey.name`

Key in the settings schema.

## `core.LuxSettingKey.toString`

Returns the key name.

## `core.LuxThemeSeverity`

How serious a theme diagnostic is.

## `core.LuxThemeSeverity.Warning`

The operation went on and the theme has something to correct.

## `core.LuxThemeSeverity.Error`

The reason an operation was refused.

## `core.LuxThemeOperation`

The kind of theme operation that a report describes.

## `core.LuxThemeOperation.Registration`

A call to `LuxPlayer.registerTheme`.

## `core.LuxThemeOperation.Selection`

The UI of the player choosing its theme, when it is created or when a theme setting changes.

## `core.LuxThemeDiagnostic`

One finding about a theme, from its registration or its selection.

## `core.LuxThemeDiagnostic.severity`

Whether the finding is a warning or an error.

## `core.LuxThemeDiagnostic.rule`

The stable name of the rule that the theme broke, such as `theme.registry.digest`.

## `core.LuxThemeDiagnostic.file`

The file of the bundle that the finding is about, or an empty string.

## `core.LuxThemeDiagnostic.member`

The member of that file that the finding is about, or an empty string.

## `core.LuxThemeDiagnostic.message`

An explanation in English for the developer, which is not meant to be shown to the viewer or parsed.

## `core.LuxThemeReport`

The outcome of the latest theme registration or selection of a player.

## `core.LuxThemeReport.operation`

Whether the report describes a registration or a selection.

## `core.LuxThemeReport.registered`

Whether the player now holds the bundle. It is null for a selection.

## `core.LuxThemeReport.version`

The version of the bundle, which can be empty for a registration that was refused. It is null for a selection.

## `core.LuxThemeReport.applied`

Whether this operation attached the theme to the UI of the player. A selection that fails keeps the theme that was
drawn before.

## `core.LuxThemeReport.id`

The identifier of the theme. It can be empty for a registration that was refused.

## `core.LuxThemeReport.diagnostics`

The warnings and errors of the operation, which are the reasons when it was refused.

## `core.LuxPlaybackState`

A snapshot of the state of a player.

## `core.LuxPlaybackState.source`

Address of the media.

## `core.LuxPlaybackState.paused`

Whether playback is paused.

## `core.LuxPlaybackState.ended`

Whether playback reached the end.

## `core.LuxPlaybackState.seeking`

Whether a seek is in progress.

## `core.LuxPlaybackState.readyState`

Readiness from 0 to 4, with the values of `readyState`.

## `core.LuxPlaybackState.networkState`

Loading state from 0 to 3, with the values of `networkState`.

## `core.LuxPlaybackState.autoplay`

Whether playback starts by itself.

## `core.LuxPlaybackState.loop`

Whether playback restarts at the end.

## `core.LuxPlaybackState.muted`

Whether the audio is muted.

## `core.LuxPlaybackState.volume`

Audio volume from 0 to 1.

## `core.LuxPlaybackState.playbackRate`

Rate of playback, where 1 is normal speed.

## `core.LuxPlaybackState.error`

The error that stopped playback, or `null`.

## `core.LuxTimeline`

A snapshot of the positions of a player.

## `core.LuxTimeline.currentTime`

Playback position in seconds.

## `core.LuxTimeline.duration`

Length of the media in seconds.

## `core.LuxTimeline.buffered`

Buffered time ranges.

## `core.LuxTimeline.seekable`

Time ranges that can be sought to.

## `core.LuxStatistics`

A snapshot of the playback statistics. A value is `null` when the player does not have it.

## `core.LuxStatistics.averageInitialStartupTimeSeconds`

Average initial startup time in seconds.

## `core.LuxStatistics.startupFailures`

Number of startup failures.

## `core.LuxStatistics.playbackFailurePercentage`

Percentage of playback sessions that failed.

## `core.LuxStatistics.averagePlaybackStalledCount`

Average number of stalls for each playback session.

## `core.LuxStatistics.averageStalledTimePercentage`

Percentage of watched time spent stalled.

## `core.LuxStatistics.averagePlaybackBitrateKbps`

Average playback bitrate in kilobits for each second.

## `core.LuxStatistics.averageSegmentBitrateBps`

Average segment bitrate in bits for each second.

## `core.LuxStatistics.renditionSwitchCount`

Number of rendition switches.

## `core.LuxStatistics.droppedFrames`

Number of dropped video frames.

## `core.LuxStatistics.liveLatencyMillis`

Latest live latency in milliseconds.

## `core.LuxStatistics.displayWidth`

Width in pixels of the box that shows the video. An unstable diagnostic value.

## `core.LuxStatistics.displayHeight`

Height in pixels of the box that shows the video. An unstable diagnostic value.

## `core.LuxStatistics.overloadHeight`

Lowest video height at which decoding overloaded during this load. An unstable diagnostic value.

## `core.LuxStatistics.renditionCapHeight`

Height of the tallest rendition that the lowest height limit admits. An unstable diagnostic value.

## `core.LuxStatistics.renditionCapReason`

Number of the `LuxRenditionCapReason` behind `renditionCapHeight`. An unstable diagnostic value.

## `core.LuxStatistics.playbackPath`

Number of the `LuxPlaybackPath` that the last load took. An unstable diagnostic value.

## `core.LuxStatistics.playbackPathReason`

Number of the `LuxPlaybackPathReason` for `playbackPath`. An unstable diagnostic value.

## `core.LuxStatistics.isPresent`

Whether the snapshot has a value for `statistic`.

## `core.LuxAudioTrack`

An audio track.

## `core.LuxAudioTrack.id`

Identifier, for `selectAudioTrack`.

## `core.LuxAudioTrack.kind`

Purpose of the track.

## `core.LuxAudioTrack.label`

Name to show, possibly empty.

## `core.LuxAudioTrack.language`

Language tag, possibly empty.

## `core.LuxAudioTrack.enabled`

Whether the track is enabled.

## `core.LuxVideoTrack`

A video rendition.

## `core.LuxVideoTrack.id`

Identifier, for `selectVideoTrack`.

## `core.LuxVideoTrack.kind`

Purpose of the track.

## `core.LuxVideoTrack.label`

Name to show, possibly empty.

## `core.LuxVideoTrack.language`

Language tag, possibly empty.

## `core.LuxVideoTrack.selected`

Whether this is the selected rendition.

## `core.LuxVideoTrack.height`

Height in pixels, or 0 when unknown.

## `core.LuxVideoTrack.bitrateBitsPerSecond`

Declared bitrate, or 0 when unknown.

## `core.LuxVideoTrack.codec`

Codec string, possibly empty.

## `core.LuxTextTrack`

A text track.

## `core.LuxTextTrack.index`

Position in `textTracks`, which the cue and mode calls take.

## `core.LuxTextTrack.id`

Identifier of the track.

## `core.LuxTextTrack.kind`

Purpose of the track.

## `core.LuxTextTrack.label`

Name to show, possibly empty.

## `core.LuxTextTrack.language`

Language tag, possibly empty.

## `core.LuxTextTrack.mode`

Whether the track is off, loaded or shown.

## `core.LuxTrackList`

A snapshot of all tracks.

## `core.LuxTrackList.audio`

The audio tracks.

## `core.LuxTrackList.video`

The video renditions.

## `core.LuxTrackList.text`

The text tracks.

## `core.LuxActiveCue`

A plain-text cue that is active.

## `core.LuxActiveCue.id`

Identifier within the track.

## `core.LuxActiveCue.startTime`

Start in seconds.

## `core.LuxActiveCue.endTime`

End in seconds.

## `core.LuxActiveCue.text`

Text of the cue.

## `core.LuxTextRun`

A stretch of cue text with one style.

## `core.LuxTextRun.text`

The text.

## `core.LuxTextRun.voice`

Name of the speaker, possibly empty.

## `core.LuxTextRun.language`

Language tag of the run, possibly empty.

## `core.LuxTextRun.classes`

Style class names.

## `core.LuxTextRun.flags`

Which style properties of the run apply.

## `core.LuxTextRun.timestamp`

Karaoke time in media seconds, used when its flag is set.

## `core.LuxTextRun.fontFamily`

Font family, or empty for the default.

## `core.LuxTextRun.fontSize`

Font size multiplier, or 0 for the default.

## `core.LuxTextRun.foregroundArgb`

Text colour as ARGB, used when the foreground flag is set.

## `core.LuxTextRun.backgroundArgb`

Background colour as ARGB, used when the background flag is set.

## `core.LuxTextRun.color`

Colour as the source wrote it, possibly empty.

## `core.LuxTextCue`

A styled text cue.

## `core.LuxTextCue.startTime`

Start in seconds, inclusive.

## `core.LuxTextCue.endTime`

End in seconds, exclusive.

## `core.LuxTextCue.runs`

The styled stretches of text, in order.

## `core.LuxTextCue.id`

Identifier within the track. A cue added without one receives one.

## `core.LuxTextCue.flags`

Layout switches of the cue.

## `core.LuxTextCue.line`

Line position, in lines or per cent according to the snap-to-lines flag.

## `core.LuxTextCue.position`

Text position in per cent.

## `core.LuxTextCue.size`

Size of the cue box in per cent.

## `core.LuxTextCue.region`

Name of the cue region, or empty.

## `core.LuxTextCue.alignment`

Text alignment, as in WebVTT.

## `core.LuxTextCue.positionAlignment`

Which part of the box `position` places, as in WebVTT.

## `core.LuxTextCue.lineAlignment`

Which part of the box `line` places, as in WebVTT.

## `core.LuxTextCue.rubyAnnotation`

Ruby text, or empty.

## `core.LuxTextCue.fadeInSeconds`

Duration of the fade in.

## `core.LuxTextCue.fadeOutSeconds`

Duration of the fade out.

## `core.LuxTextCue.assPlacement`

How an ASS script placed the cue.

## `core.LuxTextCue.assScriptHeight`

Vertical resolution of the ASS script, or 0.

## `core.LuxCueRegion`

Where a bitmap cue is drawn, in per cent of the video.

## `core.LuxCueRegion.xPercent`

Left edge in per cent of the video width.

## `core.LuxCueRegion.yPercent`

Top edge in per cent of the video height.

## `core.LuxCueRegion.widthPercent`

Width in per cent of the video width.

## `core.LuxCueRegion.heightPercent`

Height in per cent of the video height.

## `core.LuxBitmapCue`

A cue drawn from a picture.

## `core.LuxBitmapCue.startTime`

Start in seconds.

## `core.LuxBitmapCue.endTime`

End in seconds.

## `core.LuxBitmapCue.width`

Width of the picture in pixels.

## `core.LuxBitmapCue.height`

Height of the picture in pixels.

## `core.LuxBitmapCue.rgba`

Four bytes for each pixel, in row order.

## `core.LuxBitmapCue.region`

Where to draw the picture, or `null` for the whole video.

## `core.LuxBitmapCue.id`

Identifier within the track. A cue added without one receives one.

## `core.LuxStitchedAdBreak`

An advertising break that is part of the stream.

## `core.LuxStitchedAdBreak.id`

Identifier of the break.

## `core.LuxStitchedAdBreak.start`

Start in seconds on the stream timeline.

## `core.LuxStitchedAdBreak.duration`

Duration in seconds.

## `core.LuxStitchedAdBreak.skipControlOffset`

Seconds into the break at which the skip control opens, or `null` for no skip control.

## `core.LuxStitchedAdBreak.skipControlDuration`

Seconds the skip control stays open, or `null` until the break ends.

## `core.LuxStitchedAdBreak.restrictSkip`

Whether seeking forward and faster playback are refused inside the break.

## `core.LuxStitchedAdBreak.restrictJump`

Whether the break plays even when a seek would jump over it.

## `core.LuxServerGuidedAdBreak`

A break that a server asks the player to insert into the content.

## `core.LuxServerGuidedAdBreak.id`

Identifier of the break.

## `core.LuxServerGuidedAdBreak.contentStart`

Content position in seconds where the break is inserted.

## `core.LuxServerGuidedAdBreak.duration`

Duration in seconds.

## `core.LuxServerGuidedAdBreak.resumeOffset`

Offset in seconds that decides where content resumes, or `null` for the default.

## `core.LuxServerGuidedAdBreak.skipControlOffset`

Seconds into the break at which the skip control opens, or `null` for no skip control.

## `core.LuxServerGuidedAdBreak.skipControlDuration`

Seconds the skip control stays open, or `null` until the break ends.

## `core.LuxServerGuidedAdBreak.restrictSkip`

Whether seeking forward and faster playback are refused inside the break.

## `core.LuxServerGuidedAdBreak.restrictJump`

Whether the break plays even when a seek would jump over it.

## `core.LuxClientSideAdBreak`

A break that a client-side provider plays.

## `core.LuxClientSideAdBreak.id`

Identifier of the break.

## `core.LuxClientSideAdBreak.contentStart`

Content position in seconds where the break is inserted.

## `core.LuxAdBreak`

A break as the player knows it.

## `core.LuxAdBreak.id`

Identifier of the break.

## `core.LuxAdBreak.start`

Start in seconds on the stream timeline.

## `core.LuxAdBreak.end`

End in seconds on the stream timeline.

## `core.LuxAdBreak.contentStart`

Content position in seconds where the break is inserted.

## `core.LuxAdBreak.contentResume`

Content position in seconds where playback resumes.

## `core.LuxAdBreak.skipControlOffset`

Seconds into the break at which the skip control opens, or `null`.

## `core.LuxAdBreak.skipControlDuration`

Seconds the skip control stays open, or `null`.

## `core.LuxAdBreak.restrictSkip`

Whether forward seeks and rates above 1 are refused.

## `core.LuxAdBreak.restrictJump`

Whether the break plays even when a seek would jump over it.

## `core.LuxAdTimeMapping`

Conversion between stream time and content time that only an advertising provider knows. Lux calls it on the thread of
the player, often: each method must answer at once and must not call into the player.

## `core.LuxAdTimeMapping.hasMapping`

Whether the conversion is available.

## `core.LuxAdTimeMapping.contentTimeForStreamTime`

Content position in seconds for a stream position.

## `core.LuxAdTimeMapping.streamTimeForContentTime`

Stream position in seconds for a content position.

## `core.LuxAdTimeMapping.previousBreakForStreamTime`

The break before a stream position, or `null`.

## `core.LuxAdRestrictionKind`

What an advertising break refused.

## `core.LuxAdRestrictionKind.Seek`

A seek.

## `core.LuxAdRestrictionKind.PlaybackRate`

A change of playback rate.

## `core.LuxAdRestrictionKind.value`

Number of the value in the C ABI.

## `core.LuxAdRestriction`

A request that an advertising break refused.

## `core.LuxAdRestriction.kind`

What was refused.

## `core.LuxAdRestriction.breakId`

Identifier of the break that refused it.

## `core.LuxAdRestriction.requested`

The seek target in seconds or the rate that was asked for.

## `core.LuxTimedMetadataKind`

Carriage of a timed metadata item.

## `core.LuxTimedMetadataKind.Emsg`

An `emsg` box.

## `core.LuxTimedMetadataKind.Id3`

An ID3 tag.

## `core.LuxTimedMetadataKind.value`

Number of the value in the C ABI.

## `core.LuxTimedMetadata`

A timed metadata item from the media.

## `core.LuxTimedMetadata.kind`

Carriage of the item.

## `core.LuxTimedMetadata.scheme`

Scheme that names the meaning of the item.

## `core.LuxTimedMetadata.value`

Value that goes with the scheme.

## `core.LuxTimedMetadata.id`

The `emsg` event identifier, or 0 for an ID3 tag.

## `core.LuxTimedMetadata.startTime`

Stream time in seconds at which the item applies, or `NaN`.

## `core.LuxTimedMetadata.duration`

Duration in seconds, or `NaN`.

## `core.LuxTimedMetadata.payload`

The bytes of the item.

## `core.LuxCaptionFrame`

The captions to draw now.

## `core.LuxCaptionFrame.version`

Grows whenever the showing cues, their content or the caption preferences change.

## `core.LuxCaptionFrame.showing`

Number of caption and subtitle tracks that are showing.

## `core.LuxCaptionFrame.cueCount`

Number of text cues in the frame.

## `core.LuxCaptionFrame.json`

The frame as JSON.

## `core.LuxUi`

The state of the player controls for a renderer, from the headless UI state machine. It follows the thread of its
player, and a player has at most one.

## `core.LuxUi.listener`

Receiver of host effects, for callers that do not collect `effects`.

## `core.LuxUi.controls`

The ordered controls and their states.

## `core.LuxUi.menu`

The menu tree, the open path and the highlighted item.

## `core.LuxUi.seekBar`

The playhead, duration, seekable window, buffered ranges, advertising markers and scrub.

## `core.LuxUi.focus`

The focused control and the focus graph.

## `core.LuxUi.announcements`

Messages for a screen reader.

## `core.LuxUi.modes`

Phase, visibility, error, advertising, presentation and layout state.

## `core.LuxUi.effects`

Requests that the host must carry out, in order. It does not replay.

## `core.LuxUi.isClosed`

Whether the projection has been released.

## `core.LuxUi.send`

Sends a user intent to the state machine, with the argument and value that the intent takes.

## `core.LuxUi.dispatchKey`

Sends the intent that the shared keyboard map gives a key name, and returns whether the key was handled.

## `core.LuxUi.notifyPresentation`

Reports the presentation mode that the platform reached.

## `core.LuxUi.reportPresentationAvailable`

Reports whether the host can enter fullscreen or picture-in-picture. The built-in `pip` control is shown only while
picture-in-picture is available, and the `fullscreen` control is hidden while fullscreen is unavailable. Fullscreen
starts available and picture-in-picture does not. Throws `IllegalArgumentException` for inline, which is always
available.

## `core.LuxUi.reportGamut`

Reports the colour gamut of the display, for the theme.

## `core.LuxUi.reportContexts`

Reports the colour scheme, contrast, density, motion and dynamic range of the host, for the theme.

## `core.LuxUi.reportAdEvent`

Reports what an advertising provider run by the host observed.

## `core.LuxUi.nowUs`

Current time on the clock of the state machine, in microseconds.

## `core.LuxUi.registerControl`

Adds an application control and returns its identifier.

## `core.LuxUi.updateControl`

Changes whether an application control is visible, enabled or pressed. A `null` argument leaves that property
unchanged.

## `core.LuxUi.close`

Detaches the projection. The player keeps playing.

## `core.LuxUiContexts`

The presentation preferences of the host.

## `core.LuxUiContexts.scheme`

Colour scheme.

## `core.LuxUiContexts.contrast`

Contrast preference.

## `core.LuxUiContexts.density`

Kind of device, for sizing.

## `core.LuxUiContexts.motion`

Motion preference.

## `core.LuxUiContexts.dynamicRange`

Dynamic range of the display.

## `core.LuxUiProviderAdEvent`

An event from an advertising provider that the host runs.

## `core.LuxUiProviderAdEvent.type`

What happened.

## `core.LuxUiProviderAdEvent.flags`

Properties of the provider.

## `core.LuxUiProviderAdEvent.podPosition`

Position of the creative in its pod, counted from zero.

## `core.LuxUiProviderAdEvent.podSize`

Number of creatives in the pod, or zero when unknown.

## `core.LuxUiProviderAdEvent.positionSeconds`

Position in the creative for progress events. `NaN` means unknown.

## `core.LuxUiProviderAdEvent.skipOffsetSeconds`

Position from which the creative can be skipped, read when it starts. `NaN` means that it cannot.

## `core.LuxUiHostEffect`

A request that the host must carry out.

## `core.LuxUiHostEffect.kind`

What to do.

## `core.LuxUiHostEffect.sequence`

Order of the effect. A later effect has a larger number.

## `core.LuxUiHostEffect.presentation`

The presentation mode to enter, for a presentation request.

## `core.LuxUiHostEffect.enabled`

Whether to start or stop, for caption mirroring.

## `core.LuxUiHostEffect.text`

Text of the effect, such as the name of a custom control.

## `core.LuxUiEffectListener`

Receives host effects.

## `core.LuxUiEffectListener.onEffect`

Called on the thread of the player for each effect.

## `core.LuxUiControlKind`

How a control behaves.

## `core.LuxUiControlKind.Button`

A push button.

## `core.LuxUiControlKind.ToggleButton`

A button with a pressed state.

## `core.LuxUiControlKind.Slider`

A control that sets a value in a range.

## `core.LuxUiControlKind.MenuButton`

A button that opens a menu.

## `core.LuxUiControlKind.Custom`

A control that the application registered.

## `core.LuxUiRole`

Accessibility role of a control or menu item.

## `core.LuxUiRole.Button`

A button.

## `core.LuxUiRole.Slider`

A slider.

## `core.LuxUiRole.Menu`

A menu.

## `core.LuxUiRole.MenuItem`

A menu item.

## `core.LuxUiRole.MenuItemRadio`

One choice of a group.

## `core.LuxUiRole.MenuItemCheckbox`

A menu item that switches on and off.

## `core.LuxUiMenuNodeKind`

What a menu node does.

## `core.LuxUiMenuNodeKind.Submenu`

Opens further nodes.

## `core.LuxUiMenuNodeKind.Choice`

Picks one value.

## `core.LuxUiMenuNodeKind.Toggle`

Switches something on or off.

## `core.LuxUiMarkerOccupies`

Extent of a timeline marker.

## `core.LuxUiMarkerOccupies.Point`

A point in time.

## `core.LuxUiMarkerOccupies.Range`

A span of time.

## `core.LuxUiMarkerStyle`

Emphasis of a timeline marker.

## `core.LuxUiMarkerStyle.Highlight`

Draw it in the highlight style.

## `core.LuxUiMarkerStyle.Primary`

Draw it in the primary style.

## `core.LuxUiPoliteness`

How urgently a screen reader speaks a message.

## `core.LuxUiPoliteness.Polite`

Waits for current speech to end.

## `core.LuxUiPoliteness.Assertive`

Interrupts current speech.

## `core.LuxUiPhase`

The overall playback phase.

## `core.LuxUiPhase.Idle`

No media is loaded.

## `core.LuxUiPhase.Loading`

Media is loading.

## `core.LuxUiPhase.Playing`

Media is playing.

## `core.LuxUiPhase.Paused`

Playback is paused.

## `core.LuxUiPhase.Buffering`

Playback waits for data.

## `core.LuxUiPhase.Ended`

Playback reached the end.

## `core.LuxUiPhase.Error`

An error stopped playback.

## `core.LuxUiAdOwner`

Who draws the advertising controls.

## `core.LuxUiAdOwner.Ui`

The Lux renderer.

## `core.LuxUiAdOwner.Provider`

The advertising provider.

## `core.LuxUiSkip`

State of the skip control.

## `core.LuxUiSkip.NotSkippable`

The advertisement cannot be skipped.

## `core.LuxUiSkip.Waiting`

It can be skipped later.

## `core.LuxUiSkip.Available`

It can be skipped now.

## `core.LuxUiAdState`

State of the advertisement.

## `core.LuxUiAdState.Loading`

Loading.

## `core.LuxUiAdState.Playing`

Playing.

## `core.LuxUiAdState.Paused`

Paused.

## `core.LuxUiAdState.Buffering`

Waiting for data.

## `core.LuxUiVideoFit`

How the picture fits its box.

## `core.LuxUiVideoFit.Contain`

The whole picture is visible, with bars where the shapes differ.

## `core.LuxUiVideoFit.Cover`

The picture fills the box and is cropped.

## `core.LuxUiVideoFit.Stretch`

The picture is stretched to the box.

## `core.LuxUiVideoFillMode`

What fills the bars around the picture.

## `core.LuxUiVideoFillMode.Solid`

A plain colour.

## `core.LuxUiVideoFillMode.Ambient`

A soft fill derived from the picture.

## `core.LuxUiText`

A localisable message.

## `core.LuxUiText.key`

Key of the message in the string catalogue.

## `core.LuxUiText.args`

Values that the message takes.

## `core.LuxUiRange`

The range of a slider.

## `core.LuxUiRange.minimum`

Lowest value.

## `core.LuxUiRange.maximum`

Highest value.

## `core.LuxUiRange.now`

Current value.

## `core.LuxUiControl`

A control of the player.

## `core.LuxUiControl.controlId`

Identifier of the control.

## `core.LuxUiControl.name`

Stable name of the control.

## `core.LuxUiControl.kind`

How it behaves.

## `core.LuxUiControl.role`

Accessibility role.

## `core.LuxUiControl.slot`

Region of the layout that holds it.

## `core.LuxUiControl.visible`

Whether to draw it.

## `core.LuxUiControl.enabled`

Whether it accepts input.

## `core.LuxUiControl.focusable`

Whether it can take focus.

## `core.LuxUiControl.pressed`

Pressed state of a toggle, or `null` for other controls.

## `core.LuxUiControl.expanded`

Open state of a menu button, or `null` for other controls.

## `core.LuxUiControl.labelKey`

Catalogue key of the accessible label.

## `core.LuxUiControl.iconToken`

Name of the icon.

## `core.LuxUiControl.range`

Range of a slider, or `null`.

## `core.LuxUiControl.valueText`

Spoken form of the value, or `null`.

## `core.LuxUiControls`

The controls section.

## `core.LuxUiControls.version`

Grows when the section changes.

## `core.LuxUiControls.items`

Controls in order.

## `core.LuxUiControls.get`

The control with the given name, or `null`.

## `core.LuxUiMenuNode`

An item of the menu tree.

## `core.LuxUiMenuNode.id`

Identifier of the node.

## `core.LuxUiMenuNode.labelKey`

Catalogue key of its label.

## `core.LuxUiMenuNode.labelArgs`

Values that the label takes.

## `core.LuxUiMenuNode.kind`

What it does.

## `core.LuxUiMenuNode.selected`

Whether it is chosen or on.

## `core.LuxUiMenuNode.children`

Nodes below it.

## `core.LuxUiMenu`

The menu section.

## `core.LuxUiMenu.version`

Grows when the section changes.

## `core.LuxUiMenu.open`

Whether the menu is open.

## `core.LuxUiMenu.path`

Indexes of the open submenus from the root.

## `core.LuxUiMenu.highlighted`

Index of the highlighted item.

## `core.LuxUiMenu.root`

Root of the tree, or `null` when there is no menu.

## `core.LuxUiPlayhead`

A position that advances with a rate from an anchor time.

## `core.LuxUiPlayhead.positionUs`

Media position in microseconds at the anchor.

## `core.LuxUiPlayhead.rate`

Media seconds for each second of the clock.

## `core.LuxUiPlayhead.anchorUs`

Clock time of the position, in microseconds, on the clock of `LuxUi.nowUs`.

## `core.LuxUiSpan`

A span of the timeline.

## `core.LuxUiSpan.startUs`

Start in microseconds.

## `core.LuxUiSpan.endUs`

End in microseconds.

## `core.LuxUiAdMarker`

An advertising marker on the seek bar.

## `core.LuxUiAdMarker.startUs`

Start in microseconds.

## `core.LuxUiAdMarker.durationUs`

Duration in microseconds.

## `core.LuxUiAdMarker.occupies`

Whether it marks a point or a span.

## `core.LuxUiAdMarker.style`

How to emphasise it.

## `core.LuxUiAdMarker.played`

Whether its break has played.

## `core.LuxUiScrub`

A drag of the seek bar in progress.

## `core.LuxUiScrub.fraction`

Position of the thumb from 0 to 1.

## `core.LuxUiScrub.positionUs`

Media position under the thumb, in microseconds.

## `core.LuxUiSeekBar`

The seek bar section.

## `core.LuxUiSeekBar.version`

Grows when the section changes.

## `core.LuxUiSeekBar.playhead`

Anchor of the playhead.

## `core.LuxUiSeekBar.durationUs`

Duration in microseconds.

## `core.LuxUiSeekBar.durationKnown`

Whether the duration is known.

## `core.LuxUiSeekBar.live`

Whether the presentation is live.

## `core.LuxUiSeekBar.atLiveEdge`

Whether playback is at the live edge.

## `core.LuxUiSeekBar.window`

Seekable window.

## `core.LuxUiSeekBar.buffered`

Buffered spans.

## `core.LuxUiSeekBar.adMarkers`

Advertising markers.

## `core.LuxUiSeekBar.scrub`

The drag in progress, or `null`.

## `core.LuxUiSeekBar.positionUsAt`

Playhead position in microseconds at the clock time `nowUs`, kept inside the seekable window.

## `core.LuxUiFocusEdge`

Neighbours of one control in the focus graph. A `null` neighbour means that there is none.

## `core.LuxUiFocusEdge.id`

Name of the control.

## `core.LuxUiFocusEdge.up`

Control above.

## `core.LuxUiFocusEdge.down`

Control below.

## `core.LuxUiFocusEdge.left`

Control to the left.

## `core.LuxUiFocusEdge.right`

Control to the right.

## `core.LuxUiFocus`

The focus section.

## `core.LuxUiFocus.version`

Grows when the section changes.

## `core.LuxUiFocus.target`

Name of the focused control, or `null`.

## `core.LuxUiFocus.restore`

Name of the control that takes focus when the chrome returns.

## `core.LuxUiFocus.edges`

The focus graph.

## `core.LuxUiAnnouncement`

A message for a screen reader.

## `core.LuxUiAnnouncement.sequence`

Order of the message. A later one has a larger number.

## `core.LuxUiAnnouncement.key`

Catalogue key of the message.

## `core.LuxUiAnnouncement.args`

Values that the message takes.

## `core.LuxUiAnnouncement.politeness`

How urgently to speak it.

## `core.LuxUiAnnouncements`

The announcements section.

## `core.LuxUiAnnouncements.version`

Grows when the section changes.

## `core.LuxUiAnnouncements.queue`

Recent messages in order.

## `core.LuxUiError`

The error to show.

## `core.LuxUiError.code`

The `LUX-` error number.

## `core.LuxUiError.retryable`

Whether trying again can help.

## `core.LuxUiAd`

The advertising state.

## `core.LuxUiAd.active`

Whether advertising mode is on.

## `core.LuxUiAd.owner`

Who draws the advertising controls.

## `core.LuxUiAd.skip`

State of the skip control.

## `core.LuxUiAd.phase`

State of the advertisement.

## `core.LuxUiAd.providerOwnsSkip`

Whether the provider draws the skip control.

## `core.LuxUiAd.showCountdown`

Whether to show the countdown.

## `core.LuxUiAd.showPodPosition`

Whether to show the position in the pod.

## `core.LuxUiAd.countdownSeconds`

Seconds left to show in the countdown.

## `core.LuxUiAd.podIndex`

Position of the advertisement in its pod.

## `core.LuxUiAd.podSize`

Number of advertisements in the pod.

## `core.LuxUiPictureInPicture`

The picture-in-picture state.

## `core.LuxUiPictureInPicture.suspended`

Whether the controls and captions are hidden because the player is in picture-in-picture.

## `core.LuxUiPictureInPicture.held`

Whether a picture-in-picture request waits for an advertising break to end.

## `core.LuxUiPictureInPicture.restore`

Presentation to return to afterwards.

## `core.LuxUiPictureInPicture.captionsMirrored`

Whether captions are mirrored into the picture-in-picture window.

## `core.LuxUiModes`

The modes section.

## `core.LuxUiModes.version`

Grows when the section changes.

## `core.LuxUiModes.phase`

Overall playback phase.

## `core.LuxUiModes.spinner`

Whether to show the loading spinner.

## `core.LuxUiModes.error`

The error to show, or `null`.

## `core.LuxUiModes.chromeVisible`

Whether to show the controls.

## `core.LuxUiModes.ad`

Advertising state.

## `core.LuxUiModes.presentation`

Current presentation mode.

## `core.LuxUiModes.pictureInPicture`

Picture-in-picture state.

## `core.LuxUiModes.layout`

Layout in use.

## `core.LuxUiModes.rightToLeft`

Whether the interface reads from right to left.

## `core.LuxUiModes.controlBarRightToLeft`

Whether the control bar is mirrored.

## `core.LuxUiModes.videoFit`

How the picture fits its box.

## `core.LuxUiModes.videoFillMode`

What fills the bars around the picture.

## `core.LuxUiModes.videoFillColor`

Colour of a solid fill, possibly empty.
