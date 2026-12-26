# IMA client-side ads on the web

`@lux.cat/player/ima-ads` connects a page to the [IMA SDK for HTML5](https://developers.google.com/interactive-media-ads/docs/sdks/html5/client-side).
IMA requests the ad tag, plays the ads in its own element, fires its own tracking beacons and reports back with events.
`LuxImaAds` wraps that SDK, keeps the content playhead and the break hand-over in step with it, and turns IMA's events
into the vocabulary of Umbra's `ProviderLifecycle` ([ADR-0043](../adr/0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md)).
This module is part of [#173](https://github.com/LuisAhumadaMartens/Lux/issues/173) and
[#174](https://github.com/LuisAhumadaMartens/Lux/issues/174). `attachImaAds` creates the provider for a player once the
engine has committed to MSE, and `bridgeImaAds` keeps the player's client-side break model in step with it.

## Attaching to a player

Most pages need one call:

```js
import { attachImaAds } from "@lux.cat/player/ima-ads";

const session = attachImaAds({ element: document.querySelector("lux-player"), adTagUrl });
session.addEventListener("aderror", (event) => console.warn(event.detail.providerCode));
```

`element` is a `<lux-player>` with a player attached. Its `adContainer` property is the element that IMA draws in. It
sits above the controls and lets pointer events through until a break starts. Without the element, pass `player`,
`videoElement` and `adContainer`. `adTagUrl` or `adsResponse` is required. `vastLoadTimeoutMs` and `playerVersion` are
optional.

The session never loads the SDK until the engine has committed to an output:

- `player.committedOutput` is `"mse"`, `"webcodecs"` or `null`, and `outputcommitted` fires with `{ path }` when the
  engine commits. The record clears on `emptied`, so every load commits again.
- On `"mse"` the session loads the SDK, builds the provider with the player as the content playhead, connects
  `bridgeImaAds`, copies the cue points to `element.cueMarkers` and requests the ads.
- On `"webcodecs"`, the SDK is not loaded, the session reports one `aderror` with the code `ima_unavailable_on_webcodecs`
  and the content plays. Content that reports metadata with no commitment at all is treated the same way.
- When `ads.enabled` is false, the session makes no SDK or ad request and reports no `aderror`. It moves to `skipped`
  and the content plays. The setting is read for each load, so turning it on takes effect on the next one.

`session.state` is one of `waiting`, `loading`, `requesting`, `ready`, `playing`, `skipped` and `destroyed`, and
`statechange` fires on each change. `session.ads` and `session.bridge` are `null` until the provider exists. The session
forwards every provider event listed under [Events](#events), and the same `aderror` for a load or request failure,
once. A new source (`emptied`) destroys the provider and starts the session again. `destroy()` removes every listener
and the provider.

The session keeps the SDK's `AdsLoader` and display container from one source to the next, and destroys them in
`destroy()`. A change to the locale, identifier, VPAID mode, redirect limit or custom playback setting replaces both.
The IMA SDK adds `mousedown`, `mousemove`, `touchmove`, `keydown` and `scroll` listeners to the page for each
`AdsLoader` and does not remove them when the loader is destroyed. Attach one session for each player and change the
player's source, rather than attaching a new session for each item. The SDK also adds one `message` listener for each
ad request, which destroying the session releases.

### Ad mode in the player

With the element, a linear break puts `<lux-player>` into ad mode: the ad container ends above the ad band and the
control bar, the band shows the pod position and countdown, and the play button and the play and pause keys pause and
resume the creative through the provider. The content stays paused. `ads.ui.keyboard_shortcuts_during_ads` chooses which
keys work, and by default those are play, pause and mute. The session carries the player's volume and mute to the
creative. A creative that plays beside the content does not change the player's mode. A page that passes its own
`adContainer` without the element can feed its own UI with the session's events and `LuxUi.reportAdEvent`.

### Keyboard and remote focus

IMA draws the Skip button inside its own frame, so the session moves focus there with `AdsManager.focus()` when a linear
ad becomes skippable. It does so only when the viewer is driving the player by keyboard or remote: a control of
`<lux-player>` shows its focus ring, or the player uses the TV layout and either holds focus or nothing on the page does.
A viewer who clicks or taps, or who is working elsewhere on the page, keeps their focus. When the ad is skipped or ends,
focus returns to the control it came from.

A page can ask for the same move at any point in a break with `session.focusAd()`, which returns `false` when there is no
break to focus. On the TV layout the up arrow asks for it while the ad can be skipped, so a viewer who has moved down to
the ad band can get back to Skip.

While focus is on IMA's button, key presses go to IMA's frame and not to the player. Enter and Space press Skip,
`Escape` does not skip, and the player's pause and mute keys work again after Tab or Shift+Tab leaves the frame. A remote
whose arrow keys cannot leave a frame gets focus back when the ad is skipped or ends.

The session focuses IMA's frame itself before it calls `AdsManager.focus()`, and asks again 50 ms and 250 ms later while
the frame still has focus. Without this Safari leaves focus where it was.

### The first tap

IMA needs a user gesture to initialise its display container on browsers that restrict audible ads. The session
initialises the container on the first gesture on the element after the provider exists, and starts the ads when Play
arrives and the ads manager has loaded.

When Play comes first, because the SDK is still loading, the request is still pending or `preload="none"` kept the
output uncommitted until Play, the player honours Play at once, drops the ads for that load and reports one `aderror`
with the code `ima_first_tap_unavailable`. Mid-rolls and post-rolls are dropped with the pre-roll. To keep the pre-roll,
let the output commit before the viewer presses Play, which means any `preload` other than `none`. With `autoplay` the
session initialises without a gesture, sets `adWillAutoPlay` and `adWillPlayMuted` on the request and starts the ads when
playback begins.

### Settings

The session reads these settings from the player each time it loads, so a change applies on the next load.

| Setting | Default | Effect |
|---|---|---|
| `ads.ima.locale` | empty | Language of the IMA ad controls. Empty takes the browser language, where IMA on its own shows English |
| `ads.ima.ppid` | empty | Publisher-provided identifier. Once cleared, the next load removes the one Lux passed to the SDK earlier |
| `ads.ima.vpaid_mode` | `enabled` | `disabled`, `enabled` (another origin, no access to the page) or `insecure` (access to the page) |
| `ads.ima.max_redirects` | 4 | VAST wrapper redirects IMA follows, from 1 to 10 |
| `ads.ima.custom_playback.enabled` | `false` | Lets IMA play ads in the content element where it offers that |
| `ads.ima.debug.enabled` | `false` | Loads the debug build of the SDK |
| `ads.ima.sdk_load_timeout_ms` | 5,000 | From 1,000 to 30,000 ms. A blocked or slow SDK reports one `aderror` within that time and the content starts |

It also reads `ads.ima.omid_access_mode`, described under [Open Measurement](#open-measurement).

IMA holds its language, identifier, VPAID mode, redirect limit and playback choice once for the whole page, in
`google.ima.settings`. With several players on a page, the load that starts last decides them for all. A session writes
the language and the playback choice on every load, so set those through the player. It writes the identifier, VPAID mode
and redirect limit only when the player's value differs from the default, and puts back what was there before once it no
longer does.

Custom playback is off by default, as [ADR-0043](../adr/0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md)
decides. IMA on its own turns it on for iPhone, where it then plays the ad in the content element and cannot offer a
skippable ad. With it off, the ad plays in IMA's own element and the content element stays as it was.

### Layout during a break

[ADR-0042](../adr/0042-keep-player-chrome-off-the-ad-and-reduce-it-to-an-ad-band.md) keeps Lux's interface off the ad.
While a break is active, `<lux-player>` shrinks the ad container so that it ends above a band, and the band sits above
the control bar. The band shows the ad badge and the countdown. Nothing of Lux is drawn over the container, captions
are hidden for the break, and IMA receives every click inside the container, including Skip and Learn more. The
controls below the container stay reachable. When the break ends the container returns to the full player.

The session keeps IMA's size in step with that geometry. A `ResizeObserver` on the container calls
`adsManager.resize` when the player's size changes, and the `presentationresize` event that follows every fullscreen
transition switches IMA between its normal and fullscreen view modes. The same size and mode are never sent twice, and
the call happens in the frame in which the container changes.

### Fullscreen during a break

An ad break keeps its layout in every presentation. The browser tests in
`tools/site/scripts/player-element.browser.test.mjs` start a break with a full-bleed creative, enter and leave fullscreen,
and assert from a screenshot that the creative covers the container, the band and the control bar are not covered, and
`probeAdLayering` reports no obstruction. They run in a desktop browser (element fullscreen), in iPad and Android phone
emulation, and with a break that starts while the player is already fullscreen. In iPhone emulation without element
fullscreen, the break runs in pseudo-fullscreen with emulated safe-area insets in portrait and landscape, and the creative
never reaches an inset. Each transition sends IMA the size of the container and the matching view mode once.
A request for native video fullscreen during a break falls back to the automatic mode, so the browser never takes over the
content element while an ad plays.

The desktop renderer keeps the same band geometry from the design tokens at every window size and display scale, which
the desktop UI tests check for fullscreen viewports and high-density displays.

### Checking the layout

`probeAdLayering({ container, steps })` is a debug and test aid. It samples a `steps` by `steps` grid (4 by default,
at most 16) inside the container with `elementsFromPoint` and reports every point where the top element is not the
container or one of its descendants. It also reports any visible, positioned element that intersects the container and
is stacked above it. The result has `rect`, `samples`, `clear` and `obstructions`, each of kind `"hit"` or
`"overlap"` with the `part` or class of the element.

Pass `layoutProbe: true` (or `{ steps }`) to `attachImaAds` to run the probe when a break starts, when an ad starts and
after every refit. A failing probe raises one `adlayoutviolation` event on the session with the trigger and the result.
The probe is off by default.

### Open Measurement

IMA HTML5 has no friendly-obstruction API, so the layout above is the contract: nothing covers the container, and
viewability measurement stays clean. Open Measurement still runs through the OM SDK that IMA bundles. The
`ads.ima.omid_access_mode` setting chooses how much access verification scripts get, and the session sends it with the
request as `omidAccessModeRules`, with `OmidVerificationVendor.OTHER` as the default for every vendor:

| Setting | Rule sent for `OTHER` | Use |
| --- | --- | --- |
| `limited` (default) | `LIMITED` | Verification scripts stay sandboxed. |
| `creative` | `FULL` | Google's CREATIVE mode: the player runs in a sandboxed iframe and the viewability partner gets `FULL`. |
| `full` | `FULL` | Scripts reach the creative and the page. |

`creative` only applies when the player runs inside an iframe. In a top-level page the session falls back to `limited`.
The session reports the outcome once per request with an `omidaccess` event whose detail holds `requested`, `applied`
and `reason` (`"not_in_iframe"` for the fallback). Some viewability providers do not support every mode. The value
applies to the next request.

## Loading

The package root and `@lux.cat/player/ui` never import this module, and nothing loads the SDK until `loadImaSdk()` runs.
It injects `https://imasdk.googleapis.com/js/sdkloader/ima3.js` once per document, or `ima3_debug.js` when `debug` is
`true` (the `ads.ima.debug.enabled` setting). It rejects with a `LuxImaError` whose `stage` is `"load"` when the request
fails, is blocked or takes longer than `timeoutMs` (5,000 ms by default). A failed load removes its script, so the next
call tries again. Content keeps playing; the page decides what to do with the error.

```js
import { LuxImaAds, loadImaSdk } from "@lux.cat/player/ima-ads";

const api = await loadImaSdk();
const ads = new LuxImaAds({ api, videoElement: video, adContainer, locale: "es" });
ads.addEventListener("adbreakstart", () => player.pause());
ads.addEventListener("adbreakend", () => player.play());
ads.initialize();
await ads.requestAds({ adTagUrl });
ads.start();
```

## Building the provider

`new LuxImaAds(options)` takes:

| Option | Meaning |
|---|---|
| `api` | The `google.ima` namespace that `loadImaSdk()` resolves |
| `videoElement` | The content `<video>`. IMA reuses it for ads only with `customPlayback` on iPhone |
| `adContainer` | The element IMA draws the ad UI in |
| `contentPlayback` | An object with `currentTime` and `duration`; defaults to `videoElement`. It is read live, so IMA sees the content position without Lux pushing updates |
| `locale` | IMA language code or browser language tag; an empty string leaves the SDK's value |
| `ppid` | `ads.ima.ppid`; an empty string puts back the identifier that a provider replaced |
| `playerVersion` | Reported to IMA with the player type `lux` |
| `renderingSettings` | Fields copied onto `AdsRenderingSettings` |
| `vpaidMode` | `ads.ima.vpaid_mode`; leaving it out puts back the value a provider replaced |
| `maxRedirects` | `ads.ima.max_redirects`; leaving it out puts back the value a provider replaced |
| `customPlayback` | `ads.ima.custom_playback.enabled`; defaults to `false` |

Apply the settings before building the provider, because they take effect on the next load.

Call `initialize()` from a user gesture. IMA needs one on browsers that restrict audible ads, and a later script load
cannot replay the original tap.

## Requesting and starting ads

`requestAds({ adTagUrl })` or `requestAds({ adsResponse })` resolves with the cue points once IMA has an ads manager,
and rejects with a `LuxImaError` of stage `"request"` when IMA reports an error. The slot size defaults to the ad
container, then the content element. `width`, `height`, `nonLinearHeight`, `adWillAutoPlay`, `adWillPlayMuted`,
`continuousPlayback` and `vastLoadTimeoutMs` are copied to the request when present. A new request replaces the manager
of the previous one and rejects the older request.

`start()` initialises and starts the manager. It returns `false` and reports an `aderror` when IMA throws, which is how
IMA reports a bad VAST response, so the page can resume content. Call `contentComplete()` when the content ends so that
post-rolls play.

## Cue points

`cuePoints` holds IMA's own list: `0` is the pre-roll and `-1` the post-roll. `cueMarkers` is the shape that
`<lux-player>`'s `cueMarkers` property takes: each mid-roll in seconds, the pre-roll at `0` and the post-roll at the
content duration, which is left out while the duration is unknown.

## Events

Listen with `addEventListener`. Each event is a `CustomEvent` whose `detail` repeats the event `type` and mirrors the
fields of Umbra's `AdProviderEvent`. Durations and times are seconds, and `NaN` means unknown.

| IMA event | Lux event | Extra detail |
|---|---|---|
| `ADS_MANAGER_LOADED` | `adsloaded` | `cuePoints` |
| `CONTENT_PAUSE_REQUESTED` | `adbreakstart` | `breakId` |
| `CONTENT_RESUME_REQUESTED` | `adbreakend` | `breakId` |
| `LOADED` | none; the ad is remembered for later events | |
| `STARTED` | `adstart` | |
| `AD_PROGRESS` | `adprogress` | `currentTime`, `duration` |
| `FIRST_QUARTILE`, `MIDPOINT`, `THIRD_QUARTILE` | `adquartile` | `quartile` of 1, 2 or 3 |
| `CLICK` | `adclick` | `clickThroughUrl` |
| `SKIPPABLE_STATE_CHANGED` | `adskippablestatechange` | `skippable` |
| `SKIPPED` | `adskip` | |
| `COMPLETE` | `adcomplete` | |
| `ALL_ADS_COMPLETED` | `alladscompleted` | |
| `PAUSED`, `RESUMED` | `adpause`, `adresume` | |
| `VOLUME_MUTED` | `admute` | |
| `VOLUME_CHANGED` after a mute, with a volume over zero | `adunmute` | |
| `AD_BUFFERING` | `adbuffering`, which has no Umbra counterpart yet | |
| `AD_ERROR`, from the loader or the manager | `aderror` | `providerCode`, `message` |

Ad events carry `breakId` (`ima-break-1`, `ima-break-2` and so on), `adId`, `creativeId`, `skippable`, `duration` and
`skipOffset`. The pod fields come from `AdPodInfo`: `podPosition` is the zero-based position, as in Umbra, and `podSize`
is the total number of ads in the pod. An ad without pod information is position 0 of 1.

`providerCode` is IMA's VAST error code when there is one, otherwise its own error code, as a string. An error during a
break ends the break with an `adbreakend` so that content resumes. `adbreakend` fires once per break, even when IMA
reports both an error and a resume request.

## Keeping the player in step

`bridgeImaAds({ ads, player })` connects the provider to a `<lux-player>` or a `LuxPlayer` through the client-side break
model of [ADR-0048](../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md). It returns an object
with `activeBreakId`, `breaks` and `destroy()`.

```js
import { LuxImaAds, bridgeImaAds } from "@lux.cat/player/ima-ads";

const bridge = bridgeImaAds({ ads, player });
```

- **Cue points.** Once IMA has an ads manager, `setClientSideAdBreaks` receives one break per cue point, in content time:
  `0` for the pre-roll, the cue in seconds for a mid-roll and infinity for the post-roll (`-1`). Break identifiers are
  `ima-cue-<index>`, where the index is the cue's position in IMA's list. Duplicate and invalid cues are dropped.
  `imaClientSideBreaks(cuePoints)` is the same conversion on its own.
- **Break start.** `adbreakstart` picks the break that plays. After the content has ended it is the post-roll.
  Otherwise it is the unplayed cue nearest to `currentTime`, within `toleranceSeconds` (2 by default). When no cue is
  that close, as with an ad rule that IMA decides at run time, the bridge adds an `ima-extra-<n>` break at the current
  time to the table. The bridge pauses content that is playing and calls `reportClientSideAdBreak(id, 0)`.
- **Progress.** Each `adprogress` calls `reportClientSideAdBreak` with the ad's `currentTime`, so `currentAdBreakTime`
  follows the ad.
- **Break end.** `adbreakend` calls `endClientSideAdBreak`. The bridge calls `play()` when it paused the content, and
  after a pre-roll, unless `resumeAfterBreak` is `false`. Content that was already paused stays paused.
- **Completion.** When the player fires `ended`, the bridge calls `contentComplete()` once so that post-rolls play.
- **New source.** `emptied` forgets which breaks have played.

`currentTime`, `duration` and seeks keep describing the content while an ad plays. `destroy()` removes the bridge's
listeners and ends a break that is still active, and is safe to call more than once. It does not destroy the provider.

## Tracking

`capabilities` is `IMA_ADS_CAPABILITIES`: IMA renders its own UI, owns the skip control and fires its own beacons, so
Lux code sends no tracking request. It does not preload, and it needs the content video element.

## Closing

`destroy()` removes every listener, destroys the ads manager, the loader and the display container, and rejects a
pending request. It is safe to call more than once. Destroying the provider, or requesting new ads, drops an active
break without an `adbreakend`, because the page is tearing the break down itself.

## Regression matrix

The [Web ad matrix workflow](../process.md#continuous-integration) runs
`tools/site/scripts/ad-matrix.browser.test.mjs`, which plays the built engine and the real IMA SDK behind
`<lux-player>`. Playwright answers the ad tag from a fixture, so no scenario depends on a live ad server.

| Scenario | What it proves |
|---|---|
| Skip | Skip is offered only after the skip offset, a real click on it ends the break, and the content plays |
| Learn more | A real click opens the landing page, the break stays usable, and the content resumes |
| Fullscreen | A break that starts in fullscreen fills it, can be skipped, and leaving fullscreen keeps the content playing |
| Keyboard | Play and Skip work with the keyboard alone: focus moves to Skip, `Escape` does not skip and focus returns |
| Remote | On the TV layout the up arrow brings focus back to Skip and Enter presses it |
| Shortcut | `k` during a break does not start the content |
| Breaks | A mid-roll and a post-roll hold the content, and the content ends after the post-roll |
| Pod | Hit-test sampling finds nothing over the ad at the first, middle and last position of a pod, before and after Skip is offered |
| Resize | A narrower viewport, the old viewport, fullscreen and inline each resize the ad within one frame of the player |
| OMID | A verification script run by IMA reads the access mode `limited` by default, and `full` when the setting asks for it |
| Canary | An invisible overlay is reported, and a painted one takes the click, so the matrix cannot miss a masked ad |

The same file also checks the loader against the real SDK in the desktop profile: the settings above reach
`google.ima.settings` and change on the next load, the Skip control follows the browser language and `ads.ima.locale`,
a blocked or silent SDK gives one `aderror` and the content starts, and tearing a break down leaves no SDK frame.
It follows `addEventListener` and `removeEventListener` in the page to check that destroying the session leaves no
listener of the adapter anywhere and no listener of the SDK on the player, that further sources add no lasting SDK
listener to the page, and that the ad answer for a replaced source is dropped. Handler properties such as `onmessage`
and listeners inside the SDK's own frames are outside that check.

It also compares each sample tag with a golden recording in `tools/site/scripts/ad-matrix-golden.json`, in every
profile of the browser:

| Sample tag | What is recorded |
|---|---|
| Skippable pre-roll | The break is offered for skipping, skipped and closed |
| Linear pre-roll | The pre-roll plays through its quartiles to completion |
| VMAP | The three cue points, then a pre-roll, a mid-roll and a post-roll |
| Empty response | One `aderror` and no break |

A recording holds the ordered Lux events, with break, ad and pod position, and the number of requests for the ad tag and
for each tracking beacon. Every beacon is counted once. IMA fires its own beacons, so a second request for one would mean
that Lux code had sent it too. A skipped ad's recording leaves out quartiles, which depend on when the viewer presses
Skip. A further test checks that content resumes after a mid-roll at the position it had before the break and, where the
content has a second audio track, with the track the viewer chose.

When an IMA SDK release or a change to the provider alters a sequence, the failed comparison prints both. Check the new
order against the [event table](#events) before you edit the recording.

Chromium, Chrome and Edge play VP9 and Opus content with WebM ads; Firefox does the same. WebKit plays H.264 content
with MP4 ads. The desktop profile runs everywhere, Chromium and Chrome add Android phone emulation, and WebKit adds
iPhone emulation. Set `LUX_AD_MATRIX_CANARY=1` to mask the ad in the scenarios, which must fail the run, and
`LUX_AD_MATRIX_LIVE=1` to run Google's skippable sample tag instead of the fixtures. To run one browser after building
`wasm-release`:

```sh
cd tools/site
LUX_TEST_WASM_BINDINGS=1 LUX_BROWSER=chromium node --test scripts/ad-matrix.browser.test.mjs
```

The iPhone profile is emulation, not evidence about an iPhone. With `ads.ima.custom_playback.enabled` on, IMA raises
`Illegal constructor` inside its own script there and the content element keeps playing during the break, so that path
has no passing evidence yet ([#174](https://github.com/LuisAhumadaMartens/Lux/issues/174)).

Chrome and Edge send a click to IMA's frame past an overlay that paints nothing, so for an invisible overlay the
layering probe, not the click, is what fails the run.

The matrix sets aside an error only when its top stack frame is in the IMA SDK, and logs it. Each run writes one JSON
report per browser, which the [compatibility matrix](../../tools/compatibility/README.md) can take as evidence.

## Not covered yet

This matrix has no desktop rows. The
[desktop window cases](../architecture/desktop-ui.md#ad-scenarios) run its scenarios against the built-in
provider, apart from VMAP scheduling, which the desktop window lacks. Real devices wait for D-22.

The golden recordings do not cover Safari itself. IMA does not run on the WebCodecs path, so there is no sequence for
it ([ADR-0075](../adr/0075-create-the-web-ima-provider-from-one-attach-call-after-the-output-commits.md)). Restoring
the MSE source after IMA has used the content element matters only with `ads.ima.custom_playback.enabled` on, and is
not covered. The matrix samples hit tests and reads the access mode in Playwright builds, Chrome and Edge against
fixture tags, and the run against Google's live sample tag only skips one pre-roll. The sample-tag clicks in mobile
emulation and the check that the access mode reaches a live request URL need hosted browser runs against IMA itself
([#175](https://github.com/LuisAhumadaMartens/Lux/issues/175)).

Both iPhone custom-playback modes need a physical device, because emulation has neither Safari's element behaviour nor
its safe areas. Run this checklist for an iPhone in Safari with `ads.ima.custom_playback.enabled` off and then on:

1. Open a page with `<lux-player>` and an ad tag, and tap Play.
2. During the ad, tap the fullscreen control. The player covers the whole screen, the ad stays visible, and nothing of the
   ad or the band sits under the notch, the Dynamic Island or the home indicator.
3. Rotate to landscape and back. The ad and its band follow the new safe area without a jump.
4. Tap Skip or Learn more when the ad offers them, then leave fullscreen. The break continues or ends as the ad decides.
5. Note the iOS and Safari versions and whether the ad played inside the content element, then repeat once with Low Power
   Mode on.
