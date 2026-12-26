# TypeScript SDK API documentation

These entries document the SDK's package root. Use the exported symbol name or its qualified member name, in code formatting, for each
heading. The reference build adds these descriptions to a temporary copy of the public declarations. Event
descriptions, C ABI function summaries and settings descriptions come from their existing documentation.

## `LuxStatus`

Status from a binding call. The values are success (0), invalid argument (1), invalid handle (2), unsupported
operation (3), output buffer too small (4) and wrong thread (5).

## `LuxTextTrackKind`

Track purpose. The values are subtitles (0), captions (1), descriptions (2), chapters (3) and metadata (4).

## `LuxTextTrackMode`

Presentation mode. The values are disabled (0), hidden (1) and showing (2).

## `LuxPreload`

Preload hint. The values are none (0), metadata only (1) and automatic (2).

## `LuxTextCue`

Snapshot of an active plain-text cue.

## `LuxTextCue.id`

Cue identifier within the track.

## `LuxTextCue.startTime`

Cue start on the media timeline, in seconds.

## `LuxTextCue.endTime`

Cue end on the media timeline, in seconds.

## `LuxTextCue.text`

Plain-text cue payload.

## `LuxTimeRange`

A buffered or seekable interval on the media timeline.

## `LuxTimeRange.start`

Start of the interval, in seconds.

## `LuxTimeRange.end`

End of the interval, in seconds.

## `LuxStatistics`

Playback statistics snapshot. An unavailable metric has the value `null`.

## `LuxStatistics.averageInitialStartupTimeSeconds`

Mean time from a play request to initial playback, in seconds.

## `LuxStatistics.startupFailures`

Count of failed playback starts.

## `LuxStatistics.playbackFailurePercentage`

Percentage of playback attempts that failed.

## `LuxStatistics.averagePlaybackStalledCount`

Mean number of playback stalls per measured session.

## `LuxStatistics.averageStalledTimePercentage`

Mean percentage of playback time spent stalled.

## `LuxStatistics.averagePlaybackBitrateKbps`

Mean delivered playback bitrate, in kilobits per second.

## `LuxStatistics.averageSegmentBitrateBps`

Mean media segment bitrate, in bits per second.

## `LuxStatistics.renditionSwitchCount`

Count of changes between delivered renditions.

## `LuxStatistics.droppedFrames`

Number of dropped video frames.

## `LuxStatistics.liveLatencyMs`

Distance from playback to the live edge, in milliseconds.

## `LuxStatistics.displayWidth`

Reported video presentation width, in pixels.

## `LuxStatistics.displayHeight`

Reported video presentation height, in pixels.

## `LuxStatistics.overloadHeight`

Video height associated with the reported decoder overload, in pixels.

## `LuxStatistics.renditionCapHeight`

Maximum video rendition height imposed by the active cap, in pixels.

## `LuxStatistics.renditionCapReason`

Source of the active height cap.

## `LuxAudioTrackKind`

Audio track purpose. The values are main (0), alternative (1), descriptions (2), commentary (3), dub (4), sign (5),
emergency (6), captions (7), subtitles (8) and metadata (9).

## `LuxVideoTrackKind`

Video track purpose. The values are main (0), alternative (1), descriptions (2), commentary (3), emergency (4),
captions (5), subtitles (6), sign (7) and metadata (8).

## `LuxAssCuePlacement`

Advanced SubStation placement of a cue. The values are not an ASS cue (0), aligned (1) and positioned (2).

## `LuxStyledRun`

One run of cue text with the styling that applies to all of it.

## `LuxStyledRun.text`

Text of the run.

## `LuxStyledRun.voice`

Speaker named by a WebVTT voice span, or an empty string.

## `LuxStyledRun.language`

Language tag that applies to the run, or an empty string.

## `LuxStyledRun.classes`

Class names that apply to the run, in source order.

## `LuxStyledRun.timestamp`

Time at which the run becomes current, in seconds. It is meaningful only when `hasTimestamp` is true.

## `LuxStyledRun.hasTimestamp`

Whether the run carries a karaoke timestamp.

## `LuxStyledRun.bold`

Whether the run is bold.

## `LuxStyledRun.italic`

Whether the run is italic.

## `LuxStyledRun.underline`

Whether the run is underlined.

## `LuxStyledRun.fontFamily`

Font family requested for the run, or an empty string for the default.

## `LuxStyledRun.fontSize`

Font size requested for the run, or zero for the default.

## `LuxStyledRun.foregroundArgb`

Foreground colour as a 32-bit ARGB value. It is meaningful only when `hasForegroundColor` is true.

## `LuxStyledRun.hasForegroundColor`

Whether the run carries a foreground colour.

## `LuxStyledRun.backgroundArgb`

Background colour as a 32-bit ARGB value. It is meaningful only when `hasBackgroundColor` is true.

## `LuxStyledRun.hasBackgroundColor`

Whether the run carries a background colour; a transparent one counts.

## `LuxStyledRun.color`

Colour name carried by the source, or an empty string.

## `LuxStyledCue`

Lossless value of one styled cue. Reading a cue and adding the value back stores an identical cue.

## `LuxStyledCue.id`

Identifier of the cue, unique within its track.

## `LuxStyledCue.startTime`

Time at which the cue becomes active, in seconds.

## `LuxStyledCue.endTime`

Time at which the cue stops being active, in seconds.

## `LuxStyledCue.runs`

Styled text runs of the cue, in reading order.

## `LuxStyledCue.region`

Identifier of the region the cue is placed in, or an empty string.

## `LuxStyledCue.line`

Line position of the cue. It is ignored while `lineAuto` is true.

## `LuxStyledCue.position`

Position of the cue box along the writing direction, as a percentage.

## `LuxStyledCue.size`

Size of the cue box, as a percentage.

## `LuxStyledCue.alignment`

Text alignment within the cue box.

## `LuxStyledCue.positionAlignment`

Alignment of the cue box relative to its position.

## `LuxStyledCue.lineAlignment`

Alignment of the cue box relative to its line.

## `LuxStyledCue.snapToLines`

Whether `line` counts lines instead of giving a percentage.

## `LuxStyledCue.lineAuto`

Whether the line position is chosen automatically.

## `LuxStyledCue.fadeInSeconds`

Duration of the fade at the start of the cue, in seconds.

## `LuxStyledCue.fadeOutSeconds`

Duration of the fade at the end of the cue, in seconds.

## `LuxStyledCue.vertical`

Whether the cue is written vertically.

## `LuxStyledCue.verticalGrowingRight`

Whether the lines of a vertical cue progress from left to right. Lines progress from right to left when it is
`false`. It has no effect unless `vertical` is set. The member is optional in the type, so a complete record
written before it existed still compiles and keeps right-to-left lines. Every cue the SDK returns carries a
boolean.

## `LuxStyledCue.sizeIsRegionExtent`

Whether `size` gives the extent of the cue's region.

## `LuxStyledCue.rightToLeft`

Whether the base direction of the cue text is right to left.

## `LuxStyledCue.rubyAnnotation`

Ruby annotation text for the cue, or an empty string.

## `LuxStyledCue.assPlacement`

Advanced SubStation placement of the cue.

## `LuxStyledCue.assScriptHeight`

Script height the Advanced SubStation coordinates refer to, or zero.

## `LuxStyledCue.constrainSizeToAnchor`

Whether the cue box is limited to the space on its anchor's side.

## `LuxStyledRunInit`

Run value accepted when adding a cue. Omitted fields take the engine defaults.

## `LuxStyledCueInit`

Cue value accepted when adding a cue. Omitted fields take the engine defaults, and an omitted `id` asks the engine
to assign a free identifier.

## `LuxBitmapCueInit`

Bitmap cue accepted by a text track. The engine copies the pixels.

## `LuxBitmapCueInit.id`

Identifier for the cue, unique within its track. The engine assigns a free identifier when it is omitted.

## `LuxBitmapCueInit.startTime`

Time at which the cue becomes active, in seconds.

## `LuxBitmapCueInit.endTime`

Time at which the cue stops being active, in seconds.

## `LuxBitmapCueInit.rgba`

Pixels as four bytes per pixel in red, green, blue, alpha order, row by row.

## `LuxBitmapCueInit.width`

Width of the bitmap, in pixels.

## `LuxBitmapCueInit.height`

Height of the bitmap, in pixels.

## `LuxBitmapCueInit.hasRegion`

Whether the region fields place the bitmap.

## `LuxBitmapCueInit.regionXPercent`

Left edge of the region, as a percentage of the video width.

## `LuxBitmapCueInit.regionYPercent`

Top edge of the region, as a percentage of the video height.

## `LuxBitmapCueInit.regionWidthPercent`

Width of the region, as a percentage of the video width.

## `LuxBitmapCueInit.regionHeightPercent`

Height of the region, as a percentage of the video height.

## `LuxAudioTrack`

Snapshot of one audio track in the player's list.

## `LuxAudioTrack.id`

Identifier of the track, as accepted by `selectAudioTrack`.

## `LuxAudioTrack.kind`

Purpose of the track.

## `LuxAudioTrack.label`

Display label for the track.

## `LuxAudioTrack.language`

Language tag of the track.

## `LuxAudioTrack.enabled`

Whether the track is the one being played.

## `LuxAdBreakRules`

Skip control and restrictions that a stitched or server-guided ad break can carry, from the stream's
`X-SKIP-CONTROL-OFFSET`, `X-SKIP-CONTROL-DURATION` and `X-RESTRICT` attributes or from the ad provider.

## `LuxAdBreakRules.skipControlOffset`

Seconds into the break at which the skip control opens. When absent, the break has no skip control.

## `LuxAdBreakRules.skipControlDuration`

How many seconds the skip control stays open. When absent, it stays open until the break ends. It needs
`skipControlOffset`.

## `LuxAdBreakRules.restrictSkip`

Whether the viewer may not seek forward or play faster than normal speed inside the break.

## `LuxAdBreakRules.restrictJump`

Whether the break plays even when a seek would jump over it.

## `LuxStitchedAdBreak`

One server-stitched ad break passed to `setStitchedAdBreaks`, with the optional fields of `LuxAdBreakRules`.

## `LuxStitchedAdBreak.id`

Identifier of the break.

## `LuxStitchedAdBreak.start`

Start of the break in seconds on the stream timeline.

## `LuxStitchedAdBreak.duration`

Duration of the break in seconds.

## `LuxInterstitialAdBreak`

One server-guided ad break passed to `setServerGuidedAdBreaks`, which plays in place of or between content, with the
optional fields of `LuxAdBreakRules`.

## `LuxInterstitialAdBreak.id`

Identifier of the break.

## `LuxInterstitialAdBreak.contentStart`

Content position in seconds where the break starts.

## `LuxInterstitialAdBreak.duration`

Duration of the ad media in seconds.

## `LuxInterstitialAdBreak.resumeOffset`

Seconds of content that the break replaces. When absent, the break replaces its own duration of content, and 0
inserts it without replacing any.

## `LuxClientSideAdBreak`

One client-side ad break passed to `setClientSideAdBreaks`, which the ad integration plays outside the content.

## `LuxClientSideAdBreak.id`

Identifier of the break.

## `LuxClientSideAdBreak.contentStart`

Content position in seconds where the break plays, or `Infinity` for a post-roll.

## `LuxTimedMetadata`

One `emsg` box or ID3 tag from the media, passed to the listener given to `setTimedMetadataListener`.

## `LuxTimedMetadata.kind`

`"emsg"` for an `emsg` box from fragmented MP4 or DASH, or `"id3"` for an ID3 tag.

## `LuxTimedMetadata.schemeIdUri`

Scheme URI of an `emsg` box, or an empty string for an ID3 tag from MPEG-TS or packed audio.

## `LuxTimedMetadata.value`

Value of an `emsg` box, or an empty string.

## `LuxTimedMetadata.id`

Event identifier of an `emsg` box, or 0 for an ID3 tag.

## `LuxTimedMetadata.startTime`

Stream time in seconds at which the item applies, or `NaN` when the media gives none.

## `LuxTimedMetadata.duration`

Duration in seconds, or `NaN` when the media gives none.

## `LuxTimedMetadata.payload`

Message data of an `emsg` box, or the whole ID3 tag.

## `LuxMappedAdBreak`

One break as an ad provider's time mapping reports it to `LuxAdTimeMapping.previousBreakForStreamTime`.

## `LuxMappedAdBreak.id`

Identifier of the break, at most 256 bytes as UTF-8.

## `LuxMappedAdBreak.start`

Start of the break in seconds on the stream timeline.

## `LuxMappedAdBreak.end`

End of the break in seconds on the stream timeline.

## `LuxMappedAdBreak.contentStart`

Content position in seconds where the break is inserted.

## `LuxMappedAdBreak.contentResume`

Content position in seconds where playback resumes after the break.

## `LuxAdTimeMapping`

Time mapping of an ad provider that maps the stream itself, such as an IMA DAI stream, passed to
`LuxPlayer.setAdTimeMapping`. The player calls its methods while it works out times; they must return at once and
must not call the player.

## `LuxAdTimeMapping.hasMapping`

Whether the provider maps the stream now. When the method is absent, the mapping always applies.

## `LuxAdTimeMapping.contentTimeForStreamTime`

Content time in seconds for a stream time, or `NaN` when it is unknown.

## `LuxAdTimeMapping.streamTimeForContentTime`

Stream time in seconds for a content time, or `NaN` when it is unknown.

## `LuxAdTimeMapping.previousBreakForStreamTime`

The last break that starts at or before a stream time, or `null` when there is none.

## `LuxAdBreak`

Snapshot of one ad break on the player's timeline.

## `LuxAdBreak.id`

Identifier of the break.

## `LuxAdBreak.start`

Start of the break in seconds on the stream timeline.

## `LuxAdBreak.end`

End of the break in seconds on the stream timeline.

## `LuxAdBreak.contentStart`

Content position in seconds where the break is inserted.

## `LuxAdBreak.contentResume`

Content position in seconds where playback resumes after the break.

## `LuxAdBreak.skipControlOffset`

Seconds into the break at which the skip control opens, or `undefined` when the break has none.

## `LuxAdBreak.skipControlDuration`

How many seconds the skip control stays open, or `undefined` when it stays open until the break ends.

## `LuxAdBreak.restrictSkip`

Whether the break refuses forward seeks and playback rates above 1.

## `LuxAdBreak.restrictJump`

Whether the break plays even when a seek would jump over it.

## `LuxAdRestriction`

One request that a skip-restricted ad break refused, passed to the listener given to `setAdRestrictionListener`.

## `LuxAdRestriction.kind`

`"seek"` for a forward seek, or `"playbackRate"` for a playback rate above 1.

## `LuxAdRestriction.breakId`

Identifier of the break that refused the request.

## `LuxAdRestriction.requested`

The seek target in seconds or the playback rate that was asked for.

## `LuxVideoTrack`

Snapshot of one video track in the player's list.

## `LuxVideoTrack.id`

Identifier of the track, as accepted by `selectVideoTrack`.

## `LuxVideoTrack.kind`

Purpose of the track.

## `LuxVideoTrack.label`

Display label for the track.

## `LuxVideoTrack.language`

Language tag of the track.

## `LuxVideoTrack.selected`

Whether the track is the one being played.

## `LuxVideoTrack.height`

Height of the rendition in pixels, or zero when unknown.

## `LuxVideoTrack.bitrateBps`

Declared bitrate of the rendition in bits per second, or zero when unknown.

## `LuxVideoTrack.codec`

Codec string of the rendition, or an empty string when unknown.

## `LuxEventData`

State captured with a player event. The type parameter identifies the event.

## `LuxEventData.type`

Event name.

## `LuxEventData.sequence`

Engine event sequence number.

## `LuxEventData.currentTime`

Playback position at the event, in seconds.

## `LuxEventData.duration`

Media duration at the event, in seconds.

## `LuxEventData.error`

Media error associated with the event, when available.

## `LuxEventData.trackId`

Identifier of the audio or video track that was added or removed. Other events leave it undefined.

## `LuxEventData.keySystem`

Key system of the DRM session that a `keystatuschange` or `drmsessionupdate` event reports on, such as `org.w3.clearkey`. Other events leave it undefined.

## `LuxEventData.sessionId`

Identifier of the DRM session that a `keystatuschange` or `drmsessionupdate` event reports on. Other events leave it undefined.

## `LuxEventData.keyStatuses`

Frozen list of the keys of the DRM session and their statuses, on `keystatuschange` and `drmsessionupdate` events. Other events leave it undefined.

## `LuxKeyStatusName`

EME name of a key status: `usable`, `expired`, `released`, `output-restricted`, `output-downscaled`, `status-pending` or `internal-error`.

## `LuxKeyStatus`

One key of a DRM session and its status.

## `LuxKeyStatus.keyId`

Key identifier in lowercase hexadecimal.

## `LuxKeyStatus.status`

Status of the key.

## `LuxErrorDetail`

Structured diagnostic details from the Lux error catalogue.

## `LuxErrorDetail.code`

Lux error catalogue code.

## `LuxErrorDetail.category`

Numeric error category.

## `LuxErrorDetail.severity`

Numeric error severity.

## `LuxErrorDetail.retryable`

Whether the operation may succeed if retried.

## `LuxErrorDetail.context`

Diagnostic context as key and value pairs.

## `LuxErrorDetail.cause`

Nested error, a marker for a truncated cause chain, or `null`.

## `LuxErrorDetail.cause.truncated`

Marker that the cause chain was cut short.

## `LuxPlayError`

Rejection from a play request, with optional engine diagnostic details.

## `LuxPlayError.cause`

Media error that caused the rejection, when available.

## `LuxPlayError.detail`

Snapshot of the engine error details, when available.

## `LuxOutputPath`

Output path the player committed to: `mse` for Media Source Extensions or `webcodecs` for the WebCodecs decoder.

## `LuxOutputCommittedDetail`

Payload of the `outputcommitted` event.

## `LuxOutputCommittedDetail.type`

Always `outputcommitted`.

## `LuxOutputCommittedDetail.path`

Output path the player committed to for the loaded presentation.

## `LuxPlayerCreateOptions`

Options for attaching browser output while creating a player.

## `LuxPlayerCreateOptions.video`

Media element used for Media Source Extensions output and playback.

## `LuxModule`

Initialised Emscripten module returned by a Lux Wasm engine factory. Low-level exports support the binding and use
Wasm addresses and handles. Use `LuxPlayer.create` to construct an application-facing player.

## `LuxModule.LuxRequestHook`

Optional request interceptor set through `setRequestHook`.

## `LuxModule.LuxMediaOutputs`

Module-owned registry of HTML media outputs.

## `LuxModule.LuxFrameOutputs`

Module-owned registry of decoded frame outputs.

## `LuxModule._lux_web_mse_operation`

Reports the outcome of a browser source-buffer operation.

## `LuxModule._lux_web_mse_element`

Reports the media element clock, playback state, frame counts and presentation dimensions.

## `LuxModule._lux_web_mse_buffered`

Reports the buffered ranges for a source-buffer track.

## `LuxModule._lux_web_mse_streaming`

Reports whether the managed media source permits streaming.

## `LuxModule._lux_web_mse_error`

Reports an error from the Media Source Extensions output.

## `LuxModule._lux_web_codec_event`

Reports a WebCodecs event for a specific decoder configuration.

## `LuxModule.HEAPU8`

Unsigned byte view of Wasm memory.

## `LuxModule.HEAPU32`

Unsigned 32-bit integer view of Wasm memory.

## `LuxModule.HEAPF64`

64-bit floating-point view of Wasm memory.

## `LuxModule.HEAPU64`

Unsigned 64-bit integer view of Wasm memory.

## `LuxModule._malloc`

Allocates a byte range in Wasm memory.

## `LuxModule._free`

Releases a Wasm memory allocation.

## `LuxModule.addFunction`

Registers a JavaScript callback in the Wasm function table.

## `LuxModule.removeFunction`

Releases a callback slot in the Wasm function table.

## `LuxModule.UTF8ToString`

Reads a UTF-8 string from Wasm memory.

## `LuxModule.stringToUTF8`

Writes a UTF-8 string to Wasm memory.

## `LuxModule.lengthBytesUTF8`

Counts the UTF-8 bytes needed for a string, excluding the terminator.

## `LuxRequestHook`

Synchronous callback that can replace a fetch URL or its initialisation options. Return no value to keep the
original request.

## `LuxRequestHook.request.url`

URL of the request about to be sent.

## `LuxRequestHook.request.init`

Fetch options of the request about to be sent.

## `LuxRequestHook.url`

Replacement URL for the request.

## `LuxRequestHook.init`

Replacement fetch options for the request.

## `setRequestHook`

Installs a request hook for the module. Pass `null` to clear it.

## `LuxBindingError`

Failure reported by a binding call.

## `LuxBindingError.status`

Status returned by the underlying binding.

## `LuxThemeDiagnostic`

One finding from validating, registering or selecting a theme.

## `LuxThemeDiagnostic.severity`

Whether the finding refused the theme (`error`) or only advises (`warning`).

## `LuxThemeDiagnostic.rule`

Stable name of the rule that produced the finding, such as `theme.registry.digest`.

## `LuxThemeDiagnostic.file`

File of the bundle that the finding concerns, or an empty string.

## `LuxThemeDiagnostic.member`

Member of that file that the finding concerns, or an empty string.

## `LuxThemeDiagnostic.message`

Explanation of the finding in English, for developers.

## `LuxThemeReport`

Outcome of the player's latest theme registration or selection.

## `LuxThemeReport.operation`

Whether the report describes a registration or a selection.

## `LuxThemeReport.registered`

Whether the player now holds the bundle. Present for a registration.

## `LuxThemeReport.version`

Version of the bundle, or an empty string when the bundle could not be read. Present for a registration.

## `LuxThemeReport.applied`

Whether this operation attached the theme to the player's UI. A selection that fails keeps the theme that was drawn before, and a refused registration reports false even when an earlier bundle of the same identifier is still drawn.

## `LuxThemeReport.id`

Identifier of the theme that was registered or selected, or an empty string when the bundle could not be read.

## `LuxThemeReport.diagnostics`

Findings of the operation, in the order in which they were found.

## `LuxThemeRegistrationOptions`

Choices for `LuxPlayer.registerTheme`.

## `LuxThemeRegistrationOptions.digest`

SHA-256 digest that the bundle must have, as 64 hexadecimal digits. A bundle with another digest is refused.

## `LuxThemeRegistrationOptions.allowDowngrade`

Lets the bundle replace a registered theme of a higher version.

## `LuxThemeRegistrationOptions.allowPublisherChange`

Lets the bundle replace a theme of the build under the same identifier. Bundles are not signed yet, so one registered bundle may replace another without this choice.

## `LuxMediaError`

Media failure with an HTML media error code and optional Lux diagnostics.

## `LuxMediaError.code`

HTML media error code.

## `LuxMediaError.name`

Standard error name reported by Lux media errors.

## `LuxMediaError.detail`

Structured catalogue details, when available.

## `LuxMediaError.luxCode`

Lux error catalogue code, when available.

## `LuxTextTrack`

Handle to a text track owned by the player.

## `LuxTextTrack.dispose`

Releases this JavaScript track handle.

## `LuxTextTrack.kind`

Purpose of the track.

## `LuxTextTrack.mode`

Current presentation mode of the track.

## `LuxTextTrack.id`

Identifier assigned to the track.

## `LuxTextTrack.label`

Display label for the track.

## `LuxTextTrack.language`

Language tag supplied by the source or application.

## `LuxTextTrack.activeCues`

Snapshot of the currently active cues.

## `LuxTextTrack.getActiveCues`

Reads the currently active cues as independent snapshots.

## `LuxTextTrack.cues`

Snapshot of every styled cue in the track, in start order.

## `LuxTextTrack.getCues`

Reads every styled cue in the track as independent lossless values.

## `LuxTextTrack.addCue`

Adds a styled cue and returns its identifier, or null when the track refuses it, for example because the times are
invalid, the identifier is taken or the track is full.

## `LuxTextTrack.addBitmapCue`

Adds a bitmap cue and returns its identifier, or null when the track refuses it.

## `LuxTextTrack.removeCue`

Removes the cue with the given identifier. An identifier the track does not hold is ignored.

## `LuxPlayerEventMap`

Event names accepted by the player and the payload type associated with each name.

## `LuxPlayerEventMap.outputcommitted`

Raised once the player commits to an output path for the loaded presentation. The payload names the path.

## `LuxPlayer`

Playback controller shaped like an HTML media element. Dispose the controller when the application finishes with it.

## `LuxPlayer.create`

Creates a player from an initialised Wasm module, optionally attaching an HTML media element for output.

## `LuxPlayer.committedOutput`

Output path the player committed to for the loaded presentation, or null before it commits.

## `LuxPlayer.addEventListener`

Registers a listener whose event payload matches the selected event name.

## `LuxPlayer.removeEventListener`

Removes a previously registered listener for the selected event name.

## `LuxPlayer.src`

URL of the current media resource. Assign a URL to select a new resource. A relative URL is resolved against the
document base URL, as `<video>` does, and reading the property returns the absolute URL.

## `LuxPlayer.currentTime`

Playback position in seconds. Assign a position to seek.

## `LuxPlayer.seeking`

Whether the player is resolving a seek.

## `LuxPlayer.paused`

Whether playback is paused.

## `LuxPlayer.ended`

Whether playback reached the end of the media.

## `LuxPlayer.autoplay`

Whether the player requests playback automatically after loading.

## `LuxPlayer.loop`

Whether playback restarts after reaching the end.

## `LuxPlayer.duration`

Duration of the media timeline, in seconds.

## `LuxPlayer.isAtLiveEdge`

Whether the playhead is at the live edge. False when the presentation is not live. A change raises `liveedgechange`.

## `LuxPlayer.liveLatency`

Distance in seconds from the playhead to the live edge. For a DASH stream whose segments can be fetched before they
are complete, the distance is measured from the synchronised wall clock. `NaN` when the presentation is not live.

## `LuxPlayer.targetLatency`

Distance in seconds from the live position to the live edge, or to the synchronised wall clock where `liveLatency` is
measured from it. `NaN` when the presentation is not live. Read-only; the
`live.target_latency_ms` setting changes it for the next load.

## `LuxPlayer.contentTime`

Position in seconds on the content timeline, without inserted ad time. Equal to `currentTime` without stitched ad
breaks and on live streams, also inside a break. On on-demand streams, inside a break it is the content position where
the break starts.

## `LuxPlayer.seekToContentTime`

Seeks to a position in seconds on the content timeline, such as a stored resume position. The player maps it through
the ad breaks, landing after a break that sits at that position, and then seeks as an assignment to `currentTime` does,
so a crossed break can play first. Returns false when the player refused the seek, for example during a break that
restricts skipping. A time that is not finite throws.

## `LuxPlayer.adBreaks`

Snapshot of the ad breaks on the timeline of the current media.

## `LuxPlayer.currentAdBreak`

Snapshot of the ad break that contains the playhead, or `null` outside a break.

## `LuxPlayer.currentAdBreakTime`

Seconds since the current ad break started. `NaN` outside a break.

## `LuxPlayer.buffered`

Snapshot of buffered time ranges.

## `LuxPlayer.seekable`

Snapshot of seekable time ranges.

## `LuxPlayer.preload`

Hint that controls how much media may load before playback.

## `LuxPlayer.playbackRate`

Current playback speed as a multiple of normal speed.

## `LuxPlayer.defaultPlaybackRate`

Default playback speed as a multiple of normal speed.

## `LuxPlayer.preservesPitch`

Whether audio pitch is preserved when the playback speed changes.

## `LuxPlayer.volume`

Volume as a value between zero and one.

## `LuxPlayer.muted`

Whether audio is muted.

## `LuxPlayer.readyState`

Numeric readiness state, following the HTML media element states.

## `LuxPlayer.networkState`

Numeric networking state, following the HTML media element states.

## `LuxPlayer.error`

Current media error, or `null` when there is no error.

## `LuxPlayer.faulted`

Whether the binding has encountered a terminal engine fault.

## `LuxPlayer.dispose`

Releases the player and its output resources.

## `LuxPlayer.load`

Starts the media load algorithm for the selected source.

## `LuxPlayer.play`

Requests playback. The promise fulfils when playback starts and rejects when the request fails or is interrupted.

## `LuxPlayer.pause`

Pauses playback.

## `LuxPlayer.fastSeek`

Seeks to an approximate position in seconds, allowing the engine to choose a nearby access point.

## `LuxPlayer.canPlayType`

Estimates support for a MIME type and optional codecs. The values are unsupported (0), maybe (1) and probably (2).

## `LuxPlayer.setSource`

Sets the media URL through the method form of `src`.

## `LuxPlayer.getSource`

Reads the selected media URL through the method form of `src`.

## `LuxPlayer.getCurrentTime`

Reads the playback position in seconds.

## `LuxPlayer.setCurrentTime`

Seeks to the specified playback position in seconds. A seek that the player refuses, such as a forward seek inside a
break with `restrictSkip`, throws a `LuxBindingError` with status 1.

## `LuxPlayer.isSeeking`

Reads the current seek state.

## `LuxPlayer.isPaused`

Reads whether playback is paused.

## `LuxPlayer.hasEnded`

Reads whether playback reached the end.

## `LuxPlayer.getAutoplay`

Reads the automatic playback preference.

## `LuxPlayer.setAutoplay`

Sets the automatic playback preference.

## `LuxPlayer.getLoop`

Reads the loop preference.

## `LuxPlayer.setLoop`

Sets the loop preference.

## `LuxPlayer.getDuration`

Reads the duration of the media timeline in seconds.

## `LuxPlayer.getStartDate`

Reads the wall-clock date for timeline position zero. Returns an invalid date when no mapping is available.

## `LuxPlayer.dateAt`

Maps a timeline position in seconds to a wall-clock date. Returns an invalid date when the position has no mapping.

## `LuxPlayer.seekToLive`

Seeks to the live position. Returns false, and does nothing, when the presentation is not live.

## `LuxPlayer.getBuffered`

Reads the buffered time range snapshot.

## `LuxPlayer.getSeekable`

Reads the seekable time range snapshot.

## `LuxPlayer.getPreload`

Reads the preload hint.

## `LuxPlayer.setPreload`

Sets the preload hint.

## `LuxPlayer.getVolume`

Reads the volume level between zero and one.

## `LuxPlayer.setVolume`

Sets the volume level between zero and one.

## `LuxPlayer.isMuted`

Reads whether audio is muted.

## `LuxPlayer.setMuted`

Sets whether audio is muted.

## `LuxPlayer.getPlaybackRate`

Reads the current playback speed.

## `LuxPlayer.setPlaybackRate`

Sets the current playback speed. Inside a break with `restrictSkip` a rate above 1 is refused and throws a
`LuxBindingError` with status 1.

## `LuxPlayer.getDefaultPlaybackRate`

Reads the default playback speed.

## `LuxPlayer.setDefaultPlaybackRate`

Sets the default playback speed.

## `LuxPlayer.getPreservesPitch`

Reads the pitch-preservation preference.

## `LuxPlayer.setPreservesPitch`

Sets the pitch-preservation preference.

## `LuxPlayer.getReadyState`

Reads the current media readiness state.

## `LuxPlayer.getNetworkState`

Reads the current networking state.

## `LuxPlayer.getError`

Reads the current media error, if one is present.

## `LuxPlayer.getStatistics`

Reads a snapshot of playback statistics.

## `LuxPlayer.getTextTracks`

Returns handles for the player's current text tracks.

## `LuxPlayer.audioTracks`

Snapshot of the audio tracks of the current media.

## `LuxPlayer.videoTracks`

Snapshot of the video tracks of the current media.

## `LuxPlayer.getAudioTracks`

Reads the audio tracks of the current media as independent snapshots.

## `LuxPlayer.getVideoTracks`

Reads the video tracks of the current media as independent snapshots.

## `LuxPlayer.getAdBreaks`

Reads the ad breaks of the current media as independent snapshots.

## `LuxPlayer.getCurrentAdBreak`

Reads the ad break that contains the playhead, or `null` outside a break.

## `LuxPlayer.setStitchedAdBreaks`

Replaces the server-stitched ad breaks of the current source. Returns false, and keeps the previous breaks, when the
player rejects the list, for example for overlapping breaks or non-finite times. An empty list clears the breaks, and
loading a new source clears them too.

## `LuxPlayer.setServerGuidedAdBreaks`

Replaces the server-guided ad breaks of the current source, given in content time. `currentTime`, `duration`,
`seekable` and seeks then use content time. Returns false, and keeps the previous breaks, when the player rejects the
list, for example for overlapping breaks or non-finite times. A non-empty list replaces stitched and client-side
breaks, an empty list clears the breaks, and loading a new source clears them too.

## `LuxPlayer.setClientSideAdBreaks`

Replaces the client-side ad breaks of the current source, given in content time, so `getAdBreaks` lists them for seek
bar markers. The content clock is unchanged. Returns false, and keeps the previous breaks, for a negative or NaN time
or a repeated identifier. A non-empty list replaces stitched and server-guided breaks, an empty list clears the
breaks, and loading a new source clears them too.

## `LuxPlayer.reportClientSideAdBreak`

Reports the client-side break that the ad integration is playing and the seconds played into it, so
`getCurrentAdBreak` and `currentAdBreakTime` describe it. Returns false for an unknown identifier or a negative or
non-finite time.

## `LuxPlayer.endClientSideAdBreak`

Reports that the playing client-side break has finished, so `getCurrentAdBreak` returns `null` again.

## `LuxPlayer.setAdTimeMapping`

Sets the time mapping of an ad provider that maps the stream itself, or `null` to remove it. While it reports a
mapping, its content times and previous break win over the stitched break table for `contentTime`,
`getCurrentAdBreak` and `currentAdBreakTime`. Loading a new source removes it. An exception that a method throws is
reported and counts as no answer.

## `LuxPlayer.canSkipAdBreak`

Whether the skip control of the current stitched or server-guided break is open.

## `LuxPlayer.skipAdBreak`

Skips the current break when its skip control is open: the break counts as watched and playback moves to its end.
Returns false when the control is closed.

## `LuxPlayer.setAdRestrictionListener`

Sets the function that receives each seek or playback rate that a break with `restrictSkip` refused, or `null` to
stop receiving them. The listener runs after the events of the same drain, and an exception it throws is reported and
does not stop the drain.

## `LuxPlayer.setTimedMetadataListener`

Sets the function that receives the media's `emsg` boxes and ID3 tags once playback reaches their stream time, or
`null` to stop receiving them. The listener runs after the events of the same drain. An `emsg` event that repeats goes
out once, a seek drops the items it skips, and loading a new source drops the old source's items. An exception thrown
by the listener is reported and does not stop the drain.

## `LuxPlayer.selectAudioTrack`

Enables the audio track with the given identifier. Returns false when no such track exists or the source cannot
switch to it.

## `LuxPlayer.selectVideoTrack`

Pins playback to the video track with the given identifier. Returns false when no such track exists or the source
cannot switch to it.

## `LuxPlayer.clearVideoTrackSelection`

Releases a pinned video track so that adaptive selection resumes. Returns false when the source cannot clear the
selection.

## `LuxPlayer.addTextTrack`

Adds an application-created text track with the specified purpose, label and language.

## `LuxPlayer.addTextTrackFromUrl`

Adds a text track and loads its cues from the supplied URL.

## `LuxPlayer.getSetting`

Reads the effective value of a setting. The key determines the type of the returned value.

## `LuxPlayer.setSetting`

Sets the user-layer value of a setting. The key determines the required type of the value. A user value outranks the app value until `resetUserSetting` clears it.

## `LuxPlayer.setAppSetting`

Sets the app-layer value of a setting. The key determines the required type of the value. It applies while the key has no user value and stays below a user value when one is set.

## `LuxPlayer.resetUserSetting`

Clears the user-layer value of a setting, so that the latest app value, the port default or the compiled default applies again.

## `LuxPlayer.registerTheme`

Registers a theme bundle with the player, beside the themes that the build embeds, and returns the report of the registration. The bundle is the bytes of a `.lux` file. `registered` in the report says whether the player now holds the bundle, and `diagnostics` gives the reasons when it does not. The `ui.theme.id` setting selects a registered theme by its identifier. A build without the runtime theme loader, which includes the published package, registers nothing and reports the rule `theme.registry.unavailable`. Throws a `LuxBindingError` with the unsupported status when the module has no theme registration at all.

## `LuxPlayer.getThemeReport`

Returns the report of the player's latest theme registration or selection, or null before the first one and in a module without theme reports. A selection happens when the player's UI is created and whenever `ui.theme.id`, `ui.theme.options` or `ui.theme.signature` changes while the player has a UI.

## `LuxSettingValues`

Schema-derived map from web setting keys to their value types. A release that adds a setting adds a member to this interface, so read and write values through a key, as `getSetting` and `setSetting` do, and describe a set of values with `Partial<LuxSettingValues>` or `Pick<LuxSettingValues, Keys>`, not with an object that must name every key.

## `LuxSettingKey`

Name of a setting exposed by the web SDK.

## `LuxSettingKind`

Schema value kind used when encoding or decoding setting values.

## `MediaPayloadCopyStats`

Counters for transfer of media samples to browser APIs.

## `MediaPayloadCopyStats.samples`

Number of payloads passed to browser transfer methods.

## `MediaPayloadCopyStats.copies`

Number of copies made by this transfer helper.

## `MediaPayloadCopyStats.bytesCopied`

Total bytes copied by this transfer helper.

## `LuxEncodedVideoChunkOptions`

Metadata for constructing a WebCodecs encoded video chunk.

## `LuxEncodedVideoChunkOptions.type`

Whether the chunk starts with a key frame or depends on previous frames.

## `LuxEncodedVideoChunkOptions.timestamp`

Chunk timestamp, in microseconds.

## `LuxEncodedVideoChunkOptions.duration`

Chunk duration, in microseconds, when known.

## `MediaPayloadTransfer`

Passes media samples to browser APIs and tracks the work done by the helper.

## `MediaPayloadTransfer.appendBuffer`

Passes the bytes to a Media Source Extensions source buffer.

## `MediaPayloadTransfer.copyForBrowser`

Validates and counts a typed array before passing it to a browser API.

## `MediaPayloadTransfer.createEncodedVideoChunk`

Constructs an encoded video chunk using the supplied WebCodecs constructor.

## `MediaPayloadTransfer.stats`

Snapshot of the sample and copy counters.

## `MediaPayloadTransfer.reset`

Zeros the sample and copy counters.

## `mapMediaErrorCode`

Validates a numeric HTML media error code and returns it.

## `mapErrorCategory`

Maps a Lux error category name to an HTML media error code.
