# IMA DAI on the web

`@lux.cat/player/ima` connects a `<video>` element that Lux drives to the
[IMA DAI SDK for HTML5](https://developers.google.com/ad-manager/dynamic-ad-insertion/sdk/html5). IMA's
`StreamManager` asks Google Ad Manager for a stitched stream, and Lux plays the HLS or DASH URL that IMA returns.
This module is part of [#251](https://github.com/LuisAhumadaMartens/Lux/issues/251); the provider adapter of #173
and the shared ad timeline of #248 are not wired to it yet.

IMA DAI is a provider. The streams this module requests follow the stitched model (SSAI); the
[ad insertion models](../architecture/ad-insertion-models.md) glossary explains the difference.

## Loading

The package root and `@lux.cat/player/ui` never import this module, and nothing loads the SDK until
`loadImaDaiSdk()` runs. It injects `https://imasdk.googleapis.com/js/sdkloader/ima3_dai.js` once per document and
rejects with a `LuxImaDaiError` whose `stage` is `"load"` when the request fails, is blocked or takes longer than
`timeoutMs` (5,000 ms by default). Content without ads keeps playing; the page decides what to do with the error.

```js
import { LuxImaDaiStream, loadImaDaiSdk } from "@lux.cat/player/ima";

const api = await loadImaDaiSdk();
const dai = new LuxImaDaiStream({ api, videoElement: video, adUiElement: adContainer });
const { url } = await dai.requestStream({ kind: "vod", contentSourceId: "2548831", videoId: "tears-of-steel" });
player.src = url;
```

## Requests

| `kind` | IMA class | Required fields |
|---|---|---|
| `live` | `LiveStreamRequest` | `assetKey` |
| `vod` | `VODStreamRequest` | `contentSourceId`, `videoId` |
| `pod-live` | `PodStreamRequest` | `networkCode`, `customAssetKey` |
| `pod-vod` | `PodVodStreamRequest` | `networkCode` |

`format`, `apiKey`, `authToken`, `adTagParameters`, `streamActivityMonitorId` and `omidAccessModeRules` are copied
to the request when present. `locale` sets the language of IMA's ad UI through `UiSettings`.

## Metadata, time and cue points

- `processTimedMetadata({ scheme, data, pts })` passes ID3 payloads to `processMetadata("ID3", data, pts)` with the
  stream time of the sample. Other schemes are ignored.
- `processTimedMetadata` also takes the `LuxTimedMetadata` items that `LuxPlayer.setTimedMetadataListener` delivers.
  ID3 tags go to IMA with their stream time, or the video element's current time when the media gives none, and
  `emsg` events are ignored. `attachTimedMetadata(player)` sets that listener on a Lux player, and
  `detachTimedMetadata()` or `destroy()` removes it.
- `contentTimeForStreamTime`, `streamTimeForContentTime` and `previousCuePointForStreamTime` return IMA's answers,
  which win over Umbra's own mapping for IMA streams ([ADR-0048](../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)).
- `CUEPOINTS_CHANGED` updates `cuePoints` and dispatches `cuepointschange`. `cueMarkers` gives each break's start in
  content time, the shape that `<lux-player>`'s `cueMarkers` property takes.
- `adbreakstart` and `adbreakend` follow IMA's ad break events. Per
  [ADR-0042](../adr/0042-keep-player-chrome-off-the-ad-and-reduce-it-to-an-ad-band.md), no Lux UI is drawn over the
  ad UI element while a break plays, because IMA HTML5 has no friendly-obstruction API.

## Snapback

`seek(from, to)` applies `ads.seek.play_skipped_breaks`, passed as `playSkippedBreaks`:

- `last` (default) plays the last unplayed break before the target, IMA's `previousCuePointForStreamTime` rule.
- `all` plays every unplayed break that the seek crosses, in order.
- `none` goes straight to the target.

Watched breaks are not replayed, backward seeks and seeks during a break never snap back, and a target inside a
break resumes at the end of that break. After the last break ends, the stream seeks to the target.

## Not covered yet

Playwright runs against IMA's sample streams, device runs on iPhone, iPad, Android and the TV browser,
fullscreen on iPhone (D-24), and the Umbra side of snapback wait for #173 and #248.
