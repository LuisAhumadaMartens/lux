# Ads

Lux treats ads as part of the player and not as a plug-in on top of it. One ad manager in Umbra owns the schedule, the
pause and resume of the content, the snapback after a seek and the ad events, and a provider on each platform supplies
the ads themselves ([ADR-0008](../adr/0008-ads-architecture.md),
[ADR-0043](../adr/0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md)). This guide shows the
ad models, what an integrator can use today, the settings and the rules for controls during an ad. The
[settings reference](../reference/settings/README.md) is the source of truth for every default quoted here.

## What works today

| Model | State |
|---|---|
| IMA DAI on the web | `@lux.cat/player/ima` loads the SDK, requests a stitched stream and maps its events. See [IMA DAI on the web](ima-dai-web.md). The provider adapter and the shared ad timeline are not wired to it yet |
| IMA client-side ads on the web | `attachImaAds` connects IMA HTML5 to the player on the Media Source Extensions (MSE) output, including ManagedMediaSource. On WebCodecs, the session reports that IMA is unavailable and plays content. See [IMA client-side ads on the web](ima-ads-web.md) |
| Client-side ads (VAST and VMAP) | Umbra parses VAST 4.x and VMAP, resolves wrappers, selects a media file, schedules breaks and builds tracking requests. On the desktop, `DesktopWindow::PlayVast` plays an inline VAST response as a break, or runs the breaks of a VMAP playlist; see [Play a VAST response on the desktop](#play-a-vast-response-on-the-desktop). The player does not yet fetch ad tags or wrappers |
| HLS Interstitials and the DASH equivalent | Umbra schedules breaks from `EXT-X-DATERANGE` tags and DASH Alternative MPD events and parses asset lists. Fetching and playing the assets is still to come |
| IMA on Android, iOS and tvOS | Planned for milestones M6 and M7 |

[Ad scheduling](../architecture/ads-scheduling.md), [VAST parser and wrapper resolution](../architecture/vast-parser.md)
and [VAST tracking](../architecture/ads-tracking.md) describe what exists. The C++ pieces are in `umbra::ads`
(`ad_manager.h` and `provider.h` in the [API reference](../api/cpp/umbra/ads/ad_manager.md)).

## The ad models

| Model | Who inserts the ad | `currentTime` | `duration` and `seekable` |
|---|---|---|---|
| Client-side (VAST and VMAP) | The player, at a scheduled time | Content time | Content |
| Server-guided (HLS Interstitials, DASH Alternative MPD) | The player, on the manifest's instruction | Content time | Content |
| Stitched (IMA DAI and other SSAI) | The server, inside the stream | Presentation time | The stitched stream |

[ADR-0048](../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md) explains the split. For client
and server-guided ads, `currentTime` stays on the content, so a seek bar keeps its meaning while an ad plays. A stitched
stream is ordinary content whose time includes the ads. The [ad timeline guide](../architecture/ad-timeline.md)
explains how Lux maps between the content time, the time that plays and the time the seek bar shows.

The IMA element plays client-side ads on the web, and the built-in provider plays them on desktop. The Android
integration plans to play ad media through Lux's pipeline using IMA's `VideoAdPlayer`. The iOS and tvOS integration
plans to use the IMA SDK for ad playback. For a client-side break, the provider reports ad errors separately from
content errors, and the player resumes the content at the saved position with the same tracks selected.

## Ads in fullscreen and picture-in-picture

| Platform | Client-side ads inline and in fullscreen | Picture-in-picture (PiP) |
|---|---|---|
| Desktop player window | Lux shows a countdown in the ad band, Skip once the creative allows it, and Learn more when there is a click-through. The ad band follows the window into fullscreen | The desktop player window has no PiP mode |
| Web browsers | IMA shows Skip and click-through controls when the creative offers them. Lux shows the countdown in its ad band. Inline, element fullscreen and pseudo-fullscreen keep those controls available. iPhone custom playback can limit which controls IMA offers | Lux hides its PiP control during a client-side break. A request through Lux waits until the break ends |
| iOS and iPadOS apps | The app must handle fullscreen requests from the SwiftUI controls. Native IMA remains in development | On supported devices the system presents the video layer. The Apple integration can defer PiP entry during an ad break |
| tvOS apps | TV ad controls and remote focus are part of the planned native IMA integration | Automatic PiP entry through Lux is limited to iOS and iPadOS |
| Android and Google TV apps | The app must handle fullscreen requests from the Compose UI. Native IMA remains in development | On Android phones and tablets, the Activity integration can hold a PiP request while the app reports an active break |

See the [web IMA fullscreen and ad controls](ima-ads-web.md), the [Apple system integration](../architecture/apple-system-integration.md)
and the [Android media session integration](../architecture/android-media-session.md) for details.

Server-side ad insertion (SSAI) delivers the ad and content in one stream. Its video can keep playing in native
fullscreen or PiP where the output supports that mode. A countdown, Skip or a click-through needs a separate
provider interface or app overlay, and the system presentation may hide it. The web IMA DAI helper provides break
events, cue points and a [seek helper](ima-dai-web.md#snapback). The page must still prevent seeks that would bypass
restricted breaks, including seeks from system controls. Native IMA DAI integrations are planned.

## How the web player chooses fullscreen

With `auto`, Lux first requests fullscreen for the whole player where the browser supports it. The controls,
styled captions and ad container stay with the video. On a phone without element fullscreen, Lux tries native
fullscreen for video content. Safari then shows its system controls. A canvas or a refused native request
uses a modal dialog that fills the available viewport.

During a client-side IMA break, Lux keeps the ad controls on the page. If the video was in native fullscreen,
Lux asks Safari to leave it and opens the dialog when the video confirms exit. If Safari still shows native
video after a second, Lux retries once while the break is active. If Safari keeps the video fullscreen,
use its exit control to reach the ad controls on the page.

At the end of the break, Lux requests native video once for a dialog opened by this switch and keeps the
dialog until Safari confirms entry. Leaving fullscreen cancels the return. A dialog opened by the viewer
during the break stays open for content. A stitched stream can stay in native fullscreen across an ad boundary.

Set [`ui.fullscreen.mode`](../reference/settings/ui.md#ui.fullscreen.mode) to `pseudo` to keep Lux controls
throughout playback. The demo's statistics panel lists the document flags, the element methods and the native
video method so a device report can identify the available modes.

### iPhone 17 Pro simulator, iOS 27.2

Mobile Safari (runtime build `24B8117`) returned `undefined` for both `document.fullscreenEnabled` and
`document.webkitFullscreenEnabled`. A non-video element had neither `requestFullscreen` nor
`webkitRequestFullscreen`. The video exposed `webkitEnterFullscreen`.

Tapping **Full screen** in the demo with its local fragmented MP4 stream raised `webkitbeginfullscreen` and set
`webkitDisplayingFullscreen` to `true`. In portrait and landscape, a simulated client-side break sent through
the player API switched to the modal dialog. A landscape recheck recorded the dialog closed during native
exit and open after `webkitendfullscreen`. Ending the break without a new tap left the dialog open.
The screenshots show the test pattern in [native fullscreen](../research/ios-fullscreen/content.jpg) and
[in the dialog during the break](../research/ios-fullscreen/client-break.jpg).

For a separate native HLS check, Safari played a two-second fragmented MP4 playlist to `ended`. An
`EXT-X-DATERANGE` with class `com.apple.hls.interstitial` scheduled a two-second asset one second into
the stream. The local server recorded the content playlist and both content segments, with no request for
the separate `X-ASSET-URI`. Interstitial playback is unconfirmed on this runtime. A physical iPhone check
is tracked in [#2250](https://github.com/LuisAhumadaMartens/Lux/issues/2250).

## Safari caveats on iPhone and iPad

- **Playback starts inline.** Lux sets `playsinline` on its video element. A tap is the reliable way to start
  playback with sound. Safari can allow muted autoplay, but policies can still require a tap. Use a tap to unmute.
  See [WebKit's iOS video policies](https://webkit.org/blog/6784/new-video-policies-for-ios/).
- **Choose a compatible stream.** When iPhone Safari exposes `ManagedMediaSource` in place of `MediaSource`, Lux
  selects its MSE output. H.264 video with AAC audio in fragmented MP4 is a suitable starting point. The homepage
  investigation reproduced playback with this format in an emulated ManagedMediaSource-only environment. The
  real-iPhone check is tracked in [#2252](https://github.com/LuisAhumadaMartens/Lux/issues/2252). See
  [WebKit's Managed Media Source notes](https://webkit.org/blog/14735/#managed-media-source).
- **System fullscreen takes over the video.** On iPhone, element fullscreen may be unavailable to the page. Native
  video fullscreen shows Safari's controls, so Lux's styled captions and overlays, including ad Skip and
  click-through, are outside that view. Use the page's fullscreen mode for interactive ads. If you use the system
  player for a stitched stream, verify that seeks still respect the ad restrictions.
- **Safe areas and rotation.** Pseudo-fullscreen sizes the player to the visible viewport and locks page scrolling.
  Set `viewport-fit=cover` on the host page so the player can pad its controls away from the camera cutout and
  home indicator. Safari may keep its browser bars visible, and the web player cannot force iPhone rotation.
- **Open from the Home Screen.** In Safari, use **Add to Home Screen** and enable **Open as Web App** to launch
  without Safari's address and toolbar. This gives the same site more room in pseudo-fullscreen. Element
  fullscreen and native video controls still depend on what Safari exposes to the page. See
  [Apple's Home Screen instructions](https://support.apple.com/guide/iphone/iph42ab2f3a7/ios).

## Play a VAST response on the desktop

A desktop application that owns a `lux::desktop_ui::DesktopWindow` passes it an inline VAST response when a break
should start, on the player's control sequence:

```cpp
const bool accepted = window->PlayVast(vast_xml, [](std::string_view vast_code) {
  ReportAdError(std::string(vast_code));
});
```

The call returns false for malformed XML, a wrapper that is not resolved, an empty pod, a break that is already
playing, or when `ads.enabled` is false or the build has no ads. Keep calling `PumpEvents()` and `RenderFrame()`
while the break plays. The window then does the rest:

- It chooses a progressive, HLS or DASH media file that the decoder, the window size, `ads.media.*` and the
  bandwidth estimate allow, and plays it on the content's decoder and surface
  ([ADR-0072](../adr/0072-hand-one-output-between-the-content-and-a-creative-state-machine.md)).
- The ad band keeps its token sizes and follows the window into and out of fullscreen. Each creative is chosen for the
  window's size when it starts, so an ad that begins after a resize gets a file that suits the new size. The one
  already playing is not replaced.
- `current_time()`, `duration()` and `src()` keep describing the content. `current_ad_break()` and
  `current_ad_break_time()` describe the break. Seeks are refused until it ends.
- The ad band shows Skip at the creative's skip offset and Learn more when it has a click-through. Pause and play,
  volume and mute act on the creative. `Player::Pause()` and `Player::Play()` do the same from your own code.
- Impressions, quartiles, pause, resume, skip, complete and error beacons are sent with the tracking macros filled
  from the `ads.tracking.*` settings and `ads.consent.tcf_string`.
- When the creative ends, is skipped or fails, the content resumes where it stopped, playing or paused as its
  paused state says. A failure reaches the callback as a VAST code: 401 for a missing file, 402 for a timeout, 403
  when no media file is supported and 405 when the creative cannot be shown.

After a click-through pauses the creative, call `ResumeAd()` when the viewer returns. Content that plays through a
platform URL player, or that can neither seek nor restart from its buffer, cannot take a break; the callback then
receives 405 and the content plays on.

### Schedule a VMAP playlist

`PlayVast` also takes a VMAP playlist whose breaks carry inline VAST (`VASTAdData`). Call it once the content's
duration is known, for example from `loadedmetadata`. The window then times the breaks itself:

- Pre-rolls wait for the content to play, mid-rolls start when the playhead passes their offset and post-rolls start
  when the content ends.
- A forward seek over breaks plays what `ads.seek.play_skipped_breaks` selects. A backward seek plays nothing, and a
  break that has played does not play again.
- `Player::ad_breaks()` lists the breaks, and the seek bar shows their markers.
- Each break reports its `breakStart`, `breakEnd` and `error` beacons. A break that names an `AdTagURI`, or whose VAST
  is a wrapper, is not fetched: the callback receives 900 and the content plays on.
- A playlist given part way through plays its pre-roll first and leaves out the breaks behind the playhead.

The schedule lasts until every break has played or the player loads another source. The call returns false while the
duration is unknown or infinite, when no linear break is usable and while an earlier schedule is in force. The callback
is kept for the length of the schedule.

## Turn ads off

`ads.enabled` is on by default. When it is false the player does not call a provider.
`ads.interstitials.enabled` and `ads.dash.alternative_mpd.enabled` switch off the two
server-guided models on their own; the markers then stay in the metadata and no break is scheduled.

## Settings

All of them apply at the next load.

| Setting | Default | Meaning |
|---|---|---|
| `ads.request_timeout_ms` | 5000 | Time for an ad request, 1000 to 30000 |
| `ads.beacon.timeout_ms` | 5000 | Time for one tracking beacon, 500 to 30000 |
| `ads.prefetch_lead_ms` | 5000 | How long before a break its source is requested; 0 requests it at the break |
| `ads.preload.enabled` | true | Allow the next ad to be requested ahead of its break, within the ad memory budget |
| `ads.vast.max_wrapper_depth` | 5 | Wrappers followed for one response |
| `ads.vast.request_timeout_ms` | 5000 | Time for each wrapper request |
| `ads.vast.max_response_bytes` | 1048576 | Largest VAST body accepted |
| `ads.media.max_bitrate_kbps` | 0 | Largest ad media bit rate; 0 means no cap |
| `ads.media.preferred_delivery` | `any` | `progressive`, `streaming` or `any` |
| `ads.click_through.pause_on_click` | true | Pause the ad while the app handles a click-through |
| `ads.interstitials.lookahead_ms` | 10000 | How long before a break its assets are resolved |
| `ads.interstitials.asset_list_timeout_ms` | 5000 | Time for an asset list before the break is cancelled |
| `ads.interstitials.strategy` | `in_place` | `second_pipeline` plays assets in a second pipeline where the platform has a second decoder |

The VAST reader rejects DTDs and never resolves external XML. A wrapper chain deeper than the limit fails with VAST
error 302, a failed fetch with 301 and an empty response with 303.

## Seeking over breaks

A forward seek can cross one or more breaks. `ads.seek.play_skipped_breaks` decides what happens: `last` plays the last
break crossed and is the default, `all` plays every break and `none` skips them all. The seek then continues to its
target. Breaks that the policy skips are marked as played so playback does not return to them. The player applies the
same policy to stitched breaks set with `SetStitchedAdBreaks()` or a provider mapping; see
[Ad timeline](../architecture/ad-timeline.md#seeking-over-stitched-breaks). HLS Interstitials add two
rules that override the policy:

- A break marked `restrict_jump` must play before a seek can pass it, even under `none`.
- A break marked `restrict_skip` rejects forward seeks and rates above 1 while it plays. The manager reports the
  rejection through `AdManagerOptions::on_restriction`, so a renderer can disable the controls.

The player applies the same two rules to the `restrict_jump` and `restrict_skip` fields of the breaks set with
`SetStitchedAdBreaks()` and `SetServerGuidedAdBreaks()`, and reports a rejected seek or rate through
`AddAdRestrictionListener()`.

The manager gives the seek bar one marker per break, as a point or, when the break has a known duration and occupies the
timeline, as a range.

## Controls during an ad

[ADR-0042](../adr/0042-keep-player-chrome-off-the-ad-and-reduce-it-to-an-ad-band.md) keeps the player's controls off the
ad and reduces them to a band beside it.

- Allowed in the band: pause, volume and mute, fullscreen, the ad badge and the countdown.
- Hidden: the seek bar, captions, settings and playback speed. Captions stay hidden during ads by default.
- Lux never handles pointer events inside the ad rectangle. The design has the state machine report `inputOwner` as `ad`,
  `band` or `none`; that part of the contract is still to come (#177).
- On the web the ad container shrinks to leave room for the band and the provider is told through `adsManager.resize`.
  The planned Android and Apple IMA integrations use a band registered as a friendly obstruction. The planned TV
  layout gives focus to Skip when it is available.

| Setting | Default | Meaning |
|---|---|---|
| `ads.ui.show_countdown` | true | Show the remaining ad time in the band |
| `ads.ui.show_pod_position` | true | Show the position of the ad in its pod |
| `ads.ui.keyboard_shortcuts_during_ads` | `media_keys_only` | `none`, `media_keys_only` or `all`. Escape always leaves fullscreen |

The [accessibility guide](accessibility.md) covers focus order and screen readers.

## Consent and privacy

Lux passes consent signals through and does not interpret, store or log them.

| Setting | Default | Meaning |
|---|---|---|
| `ads.consent.tcf_string` | empty | The IAB TCF consent string your consent platform produced |
| `ads.consent.gpp_string` | empty | The IAB GPP string |
| `ads.consent.limited_ads.enabled` | false | Your limited-ads choice |
| `ads.consent.child_directed.enabled` | false | Your child-directed treatment choice |
| `ads.tracking.limit_ad_tracking` | false | Reported in VAST tracking macros |
| `ads.tracking.app_bundle` | empty | Your application bundle identifier, reported in VAST tracking macros |
| `ads.ima.ppid` | empty | The publisher-provided identifier that IMA receives |
| `ads.ima.locale` | empty | The IMA interface language; empty uses the browser or app language |
| `ads.ima.debug.enabled` | false | Turn on IMA debug mode |

The engine never derives an identifier from the device or invents an application identifier. A macro that has no value
is sent as `-1`, and a missing device or application identifier is withheld as `-2`. Apply the IMA settings before you
create the provider. [Troubleshooting](troubleshooting.md) shows how to record a run without leaking a value.

## What is still to come

- The desktop player fetching remote VMAP ad tags and wrappers.
- The layering and input-ownership contract on every platform
  ([#177](https://github.com/LuisAhumadaMartens/Lux/issues/177)).
- Interstitial playback, `X-SNAP` and DASH SGAI ([#256](https://github.com/LuisAhumadaMartens/Lux/issues/256) and
  [#249](https://github.com/LuisAhumadaMartens/Lux/issues/249)).
- IMA on Android, iOS and tvOS, and IMA DAI beyond the web.
