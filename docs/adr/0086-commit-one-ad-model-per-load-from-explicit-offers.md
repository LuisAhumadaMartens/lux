# 0086 — Commit one ad model per load from explicit offers and report the choice

- **Status:** Accepted
- **Date:** 2026-12-26
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #2255

## Context

Lux plays ads under three insertion models: client-side (CSAI), stitched (SSAI) and server-guided (SGAI). The
[glossary](../architecture/ad-insertion-models.md) defines them and separates them from providers such as IMA DAI
and from formats such as HLS Interstitials. [ADR-0048](0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)
gave each model its own rule for `currentTime`, `duration` and `seekable`, so the models are not interchangeable: a
stream that moves from one to another changes what the seek bar means.

Nothing decided how a load gets its model, or what happens when the output cannot present it. When this was written
the pieces behaved as follows:

- **The last call decides.** `SetStitchedAdBreaks()`, `SetServerGuidedAdBreaks()` and `SetClientSideAdBreaks()`
  each replace the breaks of the other models, at any time during playback.
- **Markers are always scheduled.** HLS Interstitials and DASH Alternative MPD events are scheduled whenever their
  setting is on, whether or not anything can play their assets.
- **Each integration has its own fallback.** IMA HTML5 needs a media element, so on the WebCodecs output the session
  reports one `aderror` and the content plays (decision 86,
  [ADR-0075](0075-create-the-web-ima-provider-from-one-attach-call-after-the-output-commits.md)). Content on a URL
  player cannot take a client-side break, so the break fails with VAST error 405 and the content plays on.
- **Nothing reports the outcome in one place.** An application cannot ask which model a load uses, or why its ads
  did not play.

The maintainer set the policy in #2255. The model is fixed for a load and never changes during playback. A model
that the platform cannot present is replaced only by a fallback that the application or the ad server offers
explicitly, such as the URL of a stitched variant. Otherwise the content plays without ads or the load fails, as
configured. The choice and its reason are reported through an event and the statistics overlay.

Two decisions already work this way and are the precedent:

- `umbra::pipeline::SelectPlaybackPath` decides the [playback path](../architecture/url-player.md) once per load
  from a pure function and carries a reason that the statistics report.
- [ADR-0061](0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md) commits one output mode
  per load before the first segment is requested.

HTML has the same shape for media resources: the element tries its `<source>` candidates in order and keeps the
first one it can play.

Facts the decision rests on:

- IMA HTML5 plays ads in its own element and needs the content's media element
  (`ProviderCapabilities::needs_content_video_element`).
- The built-in provider plays the creative on the content's decoder and surface
  ([ADR-0072](0072-hand-one-output-between-the-content-and-a-creative-state-machine.md)), which a URL player does not
  hand over.
- `InterstitialSplicer` gives the playback state machine one continuous sample stream, so a pipeline output needs
  no feature of its own to play a server-guided break in place.
- A URL player presents HLS Interstitials itself when it declares the `interstitials` feature, and plays HLS only
  ([ADR-0045](0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md)).
- ADR-0075 learnt that the output must be read after it commits. A prediction made before the manifest is parsed is
  wrong for streams that only one output can play.
- The ad integrations are outside the player. The desktop ad session and the web IMA session own their provider,
  pause and resume the content themselves, and tell `umbra::player::Player` about their breaks through
  `SetClientSideAdBreaks()` and `ReportClientSideAdBreak()`. The player has no provider of its own and no call that
  attaches one.
- Breaks that a caller sets describe ad media that the caller plays or that is already in the sample stream:
  `SetStitchedAdBreaks()` and `SetServerGuidedAdBreaks()` change the time mapping and play nothing. Only markers in
  a manifest ask the player to fetch and play assets itself.
- A load clears the breaks and the time mapping of the load before it.
- On the URL-player path Umbra never reads the manifest. It chooses the path from the settings, the type hint and
  the URL, and the platform fetches and parses the stream. `UrlMediaDescription` carries no marker, so a marker in
  such a stream does not reach Umbra.
- A platform player can present markers on its own initiative. `AVPlayer` plays the HLS Interstitials of its item
  unless it is told not to (`automaticallyHandlesInterstitialEvents` is on by default), and the Apple port neither
  tells it nor reports them.
- `SetServerGuidedAdBreaks()` describes ad media inside the sample stream: the player converts content time to a
  stream time that contains the breaks (ADR-0048). A URL player has no such stream time, because its clock is that
  of the primary content.
- `SetAdTimeMapping()` returns nothing, while the three break setters return whether the breaks were accepted.

## Decision drivers

- The meaning of `currentTime` never changes during a load.
- No silent substitution: the player never invents a fallback, and every candidate it passes over is reported.
- An ad problem does not stop the content unless the application asked for that
  ([ADR-0043](0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md)).
- The rule is a pure function in Umbra, tested without a platform.
- An application that declares nothing keeps working as it does today.
- The decision is made against the real playback path and output, not a prediction.

## Considered options

1. **Keep the model implicit.** The last setter or signal decides, and each integration handles its own fallback.
2. **Commit one model per load from an ordered list of explicit offers.** The first offer that the load's path and
   output can present is committed, and the decision is reported with its reason.
3. **Build a fallback chain into the player.** The player tries SGAI, then SSAI, then CSAI on its own.
4. **Choose from a prediction at load start,** before the path and the output are known.

What a load without offers does:

1. **It commits to the first ad signal.** The first breaks that the application, a provider or the manifest supplies
   fix the model.
2. **It plays no ads until the application declares a model.**

What happens when nothing can be presented, by default:

1. **The content plays without ads.**
2. **The load fails.**

## Decision

Chosen option: **2, commit one model per load from an ordered list of explicit offers.** A load without offers
**commits to the first ad signal**, and when nothing can be presented **the content plays without ads** unless the
application sets the load to fail.

### Names

The model values are `none`, `client_side`, `stitched` and `server_guided`, as `umbra::ads::AdModel` already spells
them. Provider and format names never stand for a model. The glossary holds the rules. The Status lines of
ADR-0008, ADR-0043 and ADR-0048 now point to it: where those texts write "DAI" for a model, they mean SSAI.

### Offers

An offer names one model and, optionally, the URL and type of the stream that carries it:

| Field | Meaning |
|---|---|
| `model` | `client_side`, `stitched`, `server_guided` or `none` |
| `src` | The URL to load for this offer. Empty means the element's own `src` |
| `type` | The type hint for `src`, as for the element |

- The application sets the list on the player before the load, and an ad integration that the application attached
  may add offers to the same list.
- **The load takes the list.** A later load starts without offers unless the application sets a list again, as it
  starts without the breaks and the time mapping of the load before it. An offer with a URL belongs to one piece of
  content, so a list that outlived its load could play the previous content's variant under a new `src`. A reload
  that the player starts itself, such as a recreated player or a recovery step, is the same load and keeps its
  list and its commitment.
- **Nothing else creates an offer.** A manifest, a URL pattern and the player itself never do. The content under a
  server-guided break is not an offer of a stitched stream.
- The order is the application's preference. An offer of `none` is allowed, for example the URL of a clean feed
  as the last entry.
- A model appears at most once in a list. A list that repeats a model, or names an unknown one, is refused when it
  is set.

### The commitment

Each load commits its model **at most once**. The *commitment point* is the earliest time it can commit:

- **On the pipeline,** the playback path is decided, the manifest is parsed and the output is committed (ADR-0061,
  or the port's own choice for a source with one configuration). No media segment has been requested by then.
- **On the URL-player path,** the playback path is decided and the URL player has not been created. Umbra parses
  no manifest there and the URL player is the output, so nothing more is known later. Nothing has been requested
  by then.

With offers, the load takes them in order:

1. An offer whose model the settings switch off is abandoned with the cause `disabled`.
2. The load starts with the offer's URL and runs to the commitment point.
3. The player asks whether that path and output can present the model, as [Support](#support) defines. If they
   can, the model is committed and the load continues. If they cannot, the offer is abandoned with its cause, the
   load is reset and the next offer is taken.
4. After the last offer, `ads.unsupported_model` decides:
   - `play_content`, the default, loads the element's `src` with the model `none`;
   - `fail` ends the load with the fatal error `AdModelUnavailable`.

A URL that fails to load is a load error and follows the recovery ladder of
[ADR-0018](0018-error-model-and-recovery.md). It does not move the load to the next offer: offers answer the
question "can this output present this model", not "is this server up".

Without offers, the load starts uncommitted and reports `none`. The first ad signal commits it:

| Signal | Model |
|---|---|
| `SetStitchedAdBreaks()` with at least one break, or `SetAdTimeMapping()` with a mapping | `stitched` |
| `SetClientSideAdBreaks()` with at least one break, which is how the schedule of an integration's provider reaches the player; or the declaration of an integration that has ads for every load, as [Support](#support) defines | `client_side` |
| `SetServerGuidedAdBreaks()` with at least one break, or, on the pipeline, the first HLS Interstitial or DASH Alternative MPD event in the manifest while its setting is on | `server_guided` |

- An empty list and a null mapping clear what was set. They are not signals.
- A signal that arrives before the commitment point waits for it: the setter checks its breaks and returns true,
  and the breaks, or the mapping, are held. A signal on a live stream may arrive long after playback started. It
  is still the load's one commitment, and it is reported like any other.
- **The first signal decides, in a fixed order.** Signals that wait at the commitment point are taken in the order
  of their calls, and every call made before the manifest was parsed comes before the manifest's markers. A later
  signal of another model is refused like any break of another model. It is never a fallback: when the first
  signal cannot be presented, the next one is not tried.
- A load that can receive more than one kind of signal after the commitment point, such as a schedule that an
  integration fetches for a stream that also carries markers, commits to whichever arrives first. An application
  with more than one source of ads declares offers.
- When the path and output cannot present the signalled model, `ads.unsupported_model` decides as above. Under
  `play_content` the load commits to `none`: the breaks are not scheduled and the content plays. Under `fail`
  playback ends with `AdModelUnavailable`.

### Where signals come from

The player handles every signal on its owner thread, so "first" is the order in which that thread handles them.
Two components supply signals, and nothing else does:

| Signal | Supplied by | Place in the order |
|---|---|---|
| A break setter, a mapping or a declaration | The caller: the application or its ad integration | The order of the calls |
| Markers in a manifest, on the pipeline | Umbra's manifest parser, for the first manifest and for every live refresh | The moment the player handles the parsed manifest. Every call handled before it comes first |
| Markers in the stream of a URL player | Nobody | They are not a signal |

**The stream of a URL player supplies no signal.** Umbra does not parse the manifest on that path, the port
reports no marker for the decision, and Umbra does not fetch the manifest a second time to look for one: that
request would not be the platform's own (another token, another redirect, another moment of a live playlist), and
it would bring back the transport that the path exists to leave to the platform. A marker there is therefore
unobservable, and an unobservable marker changes nothing:

- It does not commit the load and it is not reported. The load stays uncommitted, reports `none` with the reason
  `default`, and can still commit to a signal from a setter.
- Neither value of `ads.unsupported_model` acts on it. The setting guards the models that an application offered
  or signalled, not what a stream might carry.
- The platform does not act on it either. A URL player presents server-guided breaks only when Umbra asked for
  them as it created the player, as [Support](#support) defines. Otherwise the port keeps the platform from
  presenting them and the stream plays its primary content, which is what an unscheduled marker means on the
  pipeline.

Server-guided breaks on a URL player therefore take an offer. The offer is answered before the URL player exists:
a URL player that cannot present the breaks abandons it with the cause `playback_path`, the next offer is taken,
and under `fail` the load ends before anything is requested. An application that forces the URL player and wants
the platform to present the stream's interstitials, or that must not play the content without them, declares the
offer.

### After the commitment

The model does not change until the next load. In particular:

- **Another model's breaks are refused.** A setter for a different model returns false and changes nothing. Markers
  of server-guided breaks in the manifest of a load that committed to another model stay in the metadata and are
  not scheduled, as when their setting is off.
- **A mapping is refused in the same way.** `SetAdTimeMapping()` returns a `bool` from this decision on, as the
  three break setters do. It returns false for a mapping when the load is committed to a model other than
  `stitched`. A refused mapping is not kept and is never consulted, so `contentTime` and the current break keep
  the answers of the committed model. Null removes the mapping and returns true under every model, because a
  clear is not a signal. The return type is an intentional change to an experimental member: the C entry point
  gains the `accepted` output that the break setters have and calls the `release` of a refused mapping before it
  returns, and `setAdTimeMapping` returns a boolean in the SDKs that bind it.
- **A failed break is not a fallback.** An asset list that times out, a VAST error or an asset that the output
  cannot decode skips that break under the existing rules. The model stays.
- **A commitment to `none` is final too.** A load that could not present its ads does not start to play them later.
- **A recreated player keeps the model,** as it keeps the output mode of ADR-0061.
- Breaks of the committed model can be replaced or cleared at any time.

One load therefore has one model. A client-side pre-roll in front of a stitched stream is two models and is not
supported by this decision; the pre-roll belongs in the stitched stream, or the application plays it as a load of
its own.

### Support

`umbra::ads::SelectAdModel` is a pure function of the candidates, the settings and one support answer per
candidate. The player builds the answers at the commitment point. The question behind each answer is who has to
play the break:

- **An offer and a marker in the manifest** ask for the break to be played: by the player for a server-guided
  break, and by an integration that has declared itself for a client-side one.
- **Breaks that a caller sets on a load without offers** are played by the caller, or are already in the stream.
  The player plays nothing extra for them, so it only checks that the path and the output keep the model's rules.

| Model | Candidate | Supported when | Cause when not |
|---|---|---|---|
| `none` | Any | Always | |
| `stitched` | Any | Always. A stitched stream is ordinary content | |
| `server_guided` | An offer, or markers in the manifest on the pipeline | The player can play the assets of the source's format. On the pipeline, the player feeds that format's schedule to the splicer (HLS Interstitials and DASH Alternative MPD events). On a URL player, where the candidate can only be an offer, the player declares `interstitials` and the source is HLS | `playback_path` |
| `server_guided` | `SetServerGuidedAdBreaks()` | The path is the pipeline, where the caller's breaks are part of the sample stream | `playback_path` |
| `client_side` | An offer | An integration has declared itself; the path is the pipeline; and the output is a media element when the integration declared `needs_content_video_element` | `no_provider`, `playback_path`, `output` |
| `client_side` | `SetClientSideAdBreaks()`, or a declaration with ads for every load | The path is the pipeline; and the output is a media element when an integration declared `needs_content_video_element`. The caller is the integration, so `no_provider` does not apply | `playback_path`, `output` |

A model whose settings switch it off has the cause `disabled`, whatever the output.

**An integration declares itself.** The player cannot see a provider that lives in the desktop ad session or in
JavaScript, so a client-side integration tells the player that it exists and passes its `ProviderCapabilities`. It
does so before the load, or at the latest before the commitment point, and withdraws the declaration when it is
destroyed. This is one call on the player, carried through the C ABI for the web session; the engine task names
it. An offer of `client_side` on a load with no declaration has the cause `no_provider`.

A declaration lasts until it is withdrawn, so it covers every load, while an offer list covers one. An integration
that has ads for every load says so in its declaration. `attachImaAds` does, when it is called and before the
provider exists (ADR-0075), because its ad tag is requested only after the output commits. On a load without
offers such a declaration is a `client_side` signal that waits at the commitment point as a setter call made when
the load began would. The integration then reads the decision and requests its ads only when the model is
`client_side`. The desktop ad session declares itself without that statement, because it plays ads only when the
application passes it a response.

**A URL player presents server-guided breaks on request, and reports them.** The port contract changes with the
tasks that build this, in three parts:

- **The request.** `UrlPlayerConfig` gains `present_interstitials`, off by default. Umbra sets it when it creates
  a URL player: on when the load is committed to `server_guided`, and off otherwise, which includes a load that
  has not committed. The value never changes during the life of a URL player. A URL player that is recreated, or
  created for a hand-off during the load, receives the value of the load's commitment.
- **Off means withheld,** on every port, whether or not it declares `interstitials`. The port keeps the platform
  from presenting the stream's markers, the stream plays its primary content and the port reports no break.
  `AVPlayer` allows this (`automaticallyHandlesInterstitialEvents`, or an empty schedule on an
  `AVPlayerInterstitialEventController`).
- **On means presented and reported.** `UrlPlayerFeatures::interstitials` promises both: the platform presents the
  breaks, and the port lists them in the `UrlMediaDescription` (each break's identifier, its place in content
  time and its length when known, and the break that plays with the time into it). The port issues `MediaChanged`
  when any of that changes, and lists a break before the platform starts it. A port that cannot report does not
  declare the feature. These reports are the break table of the load, in the place that
  `SetServerGuidedAdBreaks()` has on the pipeline, so `ad_breaks()`, `current_ad_break()` and the ad events answer
  from them, and `currentTime` stays content time (ADR-0048).

`SetServerGuidedAdBreaks()` with breaks returns false on a URL player, whatever the load committed to, because it
maps a sample stream that this path does not have. On a load without offers it is still a signal, of a model that
the path cannot present, so `ads.unsupported_model` decides.

Until #256 feeds the schedule to the splicer, the player schedules no marker on the pipeline. Markers there are
not a signal until then, so a load without offers treats them as it did before this decision, and an offer of
`server_guided` has the cause `playback_path`. Breaks set through `SetServerGuidedAdBreaks()` are supported on the
pipeline before and after #256.

The assets of a server-guided break are filtered against the committed output mode like any rendition (ADR-0061).
An asset that cannot play fails as an asset.

While a load tries an offer of `server_guided`, the playback path decision receives the need it already has a name
for, `PlaybackPathNeeds::interstitials`. ADR-0045 keeps deciding which path `auto` prefers. A load without offers
has no such need when its path is decided, so its server-guided breaks play in place on the pipeline.

### Capability matrix

The matrix is the target that the support answers implement. "Yes" means the model can be committed on that output
once the named piece is built; the [glossary](../architecture/ad-insertion-models.md#what-works-today) tracks what
is built.

| Platform and output | CSAI | SSAI | SGAI |
|---|---|---|---|
| Desktop, pipeline | Yes: the built-in provider, on the content's decoder and surface | Yes | Yes, in place: HLS Interstitials and DASH Alternative MPD |
| Web, MSE (`MediaSource`) | Yes: IMA HTML5 in its own element | Yes | Yes, in place: one buffer timeline, with `changeType` or a recreated player at a codec change |
| Web, `ManagedMediaSource` (iPhone Safari) | Yes, as MSE, with the first-tap rule of ADR-0075 | Yes | Yes, as MSE |
| Web, WebCodecs canvas | No (`output`): IMA HTML5 needs the media element | Yes | Yes, in place through the reference player |
| Apple, sample-buffer pipeline | Yes: IMA iOS and tvOS (#214) | Yes | Yes, in place |
| Apple, `AVPlayer` URL player | No (`playback_path`): the URL player does not hand its output to a break | Yes, for HLS | Yes for HLS Interstitials when the load offers the model, once the URL player declares `interstitials`; AVFoundation presents them. No for DASH |
| Android, pipeline | Yes: IMA Android through `VideoAdPlayer`, in the same pipeline (#196) | Yes | Yes, in place |

- The stitched model is supported wherever the stream plays. A provider for it can still be missing: whether the
  IMA DAI SDK for HTML5 follows a stream that plays on the WebCodecs canvas is unverified, and ADR-0043 records IMA
  DAI as MSE-only. A provider that cannot run reports an ad error, and the stream plays as a stitched stream
  without the provider's ad interface.
- A second pipeline is a strategy inside SGAI (`ads.interstitials.strategy`) and never changes a cell.

### Fullscreen and picture-in-picture

Fullscreen is a state during playback, so it cannot take part in the choice of model. The committed model decides
how each presentation behaves instead ([ADR-0040](0040-fullscreen-and-picture-in-picture.md), #2250):

| Presentation | CSAI | SSAI | SGAI |
|---|---|---|---|
| Element fullscreen and pseudo-fullscreen | The ad container and the ad band are inside the fullscreen tree, so a break changes nothing | The stream plays on, and the ad band shows the break | As SSAI |
| iPhone native video fullscreen | The system player shows the content element only, and IMA plays in its own element. Native fullscreen is not entered during a break. A break that starts in it moves the player to pseudo-fullscreen for the break (#2250), and back afterwards when Safari allows that without a tap | The ad is in the content element and plays through. The ad band, the skip control and the click-through are not visible. The player stays in native fullscreen | As SSAI when the break plays in place |
| Picture-in-picture | A request during a break waits until the break ends | The stream plays on | As SSAI when the break plays in place |
| `AVPlayer` system interface | Not available on this path | The system interface shows the stitched stream | AVFoundation presents the interstitials and applies their restrictions itself |

Umbra enforces the seek policy and the break restrictions under every presentation (ADR-0048). A seek that the
system controls start on the content element reaches the same policy when the element announces it. That path is
unverified on a device and is checked with #2250.

### Reporting

Every commitment produces one `AdModelDecision`:

| Field | Meaning |
|---|---|
| `model` | The committed model |
| `reason` | `default`: nothing is committed and the model is `none`. `offered`: the first offer was committed. `fallback`: a later offer was committed. `signalled`: a load without offers committed to its first signal. `unsupported`: nothing could be presented and the content plays, so the model is `none` |
| `offer_index` | The position of the committed offer, when there is one |
| `abandoned` | Each candidate passed over, in order, with its model and its cause: `disabled`, `no_provider`, `playback_path` or `output` |

- **Event.** The player fires one event per commitment with the decision, and a getter returns it for the rest of
  the load. A load without offers and without an ad signal fires nothing and reports `none` with the reason
  `default`. The names in each SDK follow the glossary and are fixed by the follow-up issues; they are labelled
  `experimental` under [ADR-0023](0023-public-api-surface-and-media-error.md).
- **Statistics.** The debug statistics carry `ad_model`, `ad_model_reason` and the model and cause of the first
  abandoned candidate, next to `playback_path` and `playback_path_reason`. The statistics overlay shows them on
  every platform.
- **Errors.** `AdModelUnavailable` is a new fatal code in the `ads` category, and its detail lists the abandoned
  candidates. A refused setter and a provider that cannot run stay ad errors and never become a `MediaError`.
- **Logs.** The decision is logged once through the observability facade, with URLs redacted as
  [ADR-0020](0020-observability-logging-tracing-qoe-metrics.md) requires.

### Settings

`ads.unsupported_model` is an enum with the values `play_content` and `fail`. The default is `play_content`, and a
change applies at the next load. No existing key changes its meaning.

### Tests

The selection function has a table-driven unit test, and each path below has a player-level test with a fake port
and a fake provider:

1. The first offer is supported: `offered`.
2. `server_guided` is offered first on a path that cannot present it, with a stitched variant URL next: `stitched`,
   `fallback`, cause `playback_path`, and the variant's URL is the one loaded.
3. `client_side` is offered first and the output commits to WebCodecs, with a stitched offer next: `stitched`,
   `fallback`, cause `output`.
4. `client_side` is offered and no integration has declared itself: cause `no_provider`.
5. An offer's model is switched off by its setting: cause `disabled`.
6. No offer can be presented under `play_content`: `none`, `unsupported`, the element's `src` plays and no break is
   scheduled.
7. No offer can be presented under `fail`: `AdModelUnavailable`, and no media segment is requested.
8. An offer of `none` with its own URL is the last entry and is reached: `none`, `fallback`.
9. No offers and a first signal, once per model: `signalled`. The breaks come from the setters, on the pipeline,
   with no declared integration and no splicer. A mapping passed to `SetAdTimeMapping()` is the `stitched` signal
   as well.
10. No offers on a URL player, with `interstitials` declared and without: the URL player is created with
    `present_interstitials` off, and nothing is committed under either value of `ads.unsupported_model` (`none`,
    `default`, no event). `SetStitchedAdBreaks()` then commits `stitched`. In a second case
    `SetServerGuidedAdBreaks()` is the first signal, called once the URL player exists: it returns false, with
    `none` and `unsupported` (cause `playback_path`) under `play_content`, and the error under `fail`.
11. After the commitment: a setter of another model is refused, `SetAdTimeMapping()` with a mapping returns false
    on a load that is not `stitched` and the mapping is never consulted, a null mapping returns true, markers of
    another model are not scheduled, and the model survives a seek, a failed break and a recreated player.
12. No offers, breaks of one model set before the manifest is parsed and markers of another in the manifest: the
    setter's model is committed and the markers are not scheduled. With the setter's model unsupported, the markers
    are not tried. The same with the declaration of an integration that has ads for every load in place of the
    setter, on an output that is a media element and on one that is not (cause `output`).
13. The load takes the offer list: a second load without a new list has no offers, loads the element's `src` and
    never the URL of an earlier offer.
14. `server_guided` is offered on a URL player that declares `interstitials`: `offered`, the URL player is created
    with `present_interstitials` on, and a recreated URL player has it on too. With a stitched offer committed on
    that URL player it is off.

Each SDK adds a conformance case for the event and the getter.

## Consequences

**Positive**
- `currentTime`, `duration` and `seekable` keep one meaning for the whole load.
- An application can state its fallbacks, such as a stitched variant, and learns which one was taken and why.
- The WebCodecs and URL-player rules, which were local behaviours, become rows of one table with one report.
- Applications that declare nothing see the same playback as before, with a report added.
- The selection is a pure function with one test per path.

**Negative / costs**
- A load has one model, so a client-side pre-roll before a stitched or server-guided stream is not supported.
- Setting breaks of another model during playback, which replaced the model before, is now refused. The tests that
  relied on the replacement change with the implementation.
- An abandoned offer with its own URL costs one manifest request before the next offer is tried.
- A live stream without offers can commit long after playback started, so "at load" means "once per load", not
  "before the first frame", for those streams. Applications that need the decision before playback declare offers.
- The markers of a stream on a URL player are invisible to the decision. Without an offer they are neither
  presented nor reported, and `fail` does not act on them. An application that forces the URL player has to offer
  the server-guided model to have the platform present them.
- `AVPlayer` presents a stream's interstitials on its own today, outside Lux's clock, events and restrictions.
  That stops when the Apple port withholds them, which changes what a forced URL-player load without an offer
  shows.
- `SetAdTimeMapping()` changes its return type and its C entry point gains a parameter. Both are experimental
  members.
- The port contract grows: one field of the URL player's configuration, the rule that a URL player withholds
  markers unless asked, and break reports in its description.
- The offer list is set again for each load, as breaks are.
- More API surface: the offer list, the integration's declaration, the decision event and getter, one setting and
  one error code.

**Follow-ups**
- An engine task builds `SelectAdModel`, the offer list, the integration's declaration, the commitment in the
  player, `ads.unsupported_model`, `AdModelUnavailable`, the statistics and the tests above, makes the desktop ad
  session declare itself, and updates the ads guide and the glossary's state table. It adds
  `UrlPlayerConfig::present_interstitials` to the port contract with the fake URL player, and gives
  `SetAdTimeMapping()` its return value.
- An SDK task carries the offers, the declaration and the decision through the C ABI and the JavaScript, Swift and
  Kotlin SDKs, adds the rows to the statistics overlay and the conformance cases, makes the web IMA session
  declare itself and read the decision, and carries the mapping setter's result.
- #256 wires the splicer, which turns the pipeline rows of SGAI from target to built. A new task makes the `AVPlayer`
  URL player withhold interstitials unless asked, then present and report them and declare `interstitials`, which
  does the same for its row.
- #2250 verifies the iPhone fullscreen rows on a device, including seeks from the system controls.
- A stream that needs two models in one load is not planned. It needs its own decision, because ADR-0048 gives each
  model a different `currentTime`.

## Pros and cons of the options

### 1 — Keep the model implicit
- Good, because there is nothing to build and no new API.
- Bad, because the model can change during playback, a fallback is invisible and each integration invents its own
  rule.

### 2 — One commitment from explicit offers
- Good, because the application's intent and the platform's limits meet in one tested function, and the outcome is
  reported.
- Good, because it matches how the playback path, the output mode and HTML's own resource selection behave.
- Bad, because it adds API surface and refuses a mid-stream change that worked before.

### 3 — A fallback chain built into the player
- Good, because an application needs no configuration.
- Bad, because the player cannot know that a stitched variant exists or where, and playing a different model than
  the publisher planned changes who measures and sells the ad.

### 4 — Choose from a prediction at load start
- Good, because the decision exists before any request.
- Bad, because the output is not known until the manifest is parsed, which is the mistake ADR-0075 corrected for
  IMA.

### A load without offers
- Committing to the first signal is good because existing integrations keep working, and bad because a live stream
  can commit late.
- Playing no ads until a model is declared is good for a strict "at load" rule, and bad because every existing
  integration would lose its ads until it adopted the new call.

### Markers in the stream of a URL player
- Treating them as no signal is good because the decision needs nothing that Umbra cannot see, the request is
  fixed when the URL player is created, and no port has to order a report against a presentation. It is bad
  because an application that forces the URL player gets native interstitials only with an offer.
- Letting the port report markers as signals is good because a load without offers would behave as on the
  pipeline. It is bad because a setter can commit another model between the creation of the URL player and the
  first report, so the port would need a switch that takes effect during playback, and every port would have to
  hold a break until Umbra had answered.
- Fetching the manifest in Umbra to look for markers is bad because it is a second request that the platform did
  not make, and it can see another playlist than the one that plays.

### A mapping that the model refuses
- Returning false is good because one rule covers every setter and the caller learns the outcome from the call.
  It is bad because a public signature changes.
- Keeping the `void` return and ignoring the mapping is good for source compatibility, and bad because the
  player would hold state that it never uses and the caller could learn of the refusal only by reading the
  decision.

### When nothing can be presented
- Playing the content is good because an ad problem never costs the viewer the content, as ADR-0043 requires, and
  bad for a service that must not show content without ads.
- Failing is good for that service and bad as a default. It is one setting away.

## References

- [Glossary: ad insertion models](../architecture/ad-insertion-models.md)
- [ADR-0008](0008-ads-architecture.md),
  [ADR-0040](0040-fullscreen-and-picture-in-picture.md),
  [ADR-0043](0043-normalise-ads-in-one-ad-manager-with-capability-negotiating-providers.md),
  [ADR-0045](0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md),
  [ADR-0048](0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md),
  [ADR-0061](0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md),
  [ADR-0072](0072-hand-one-output-between-the-content-and-a-creative-state-machine.md),
  [ADR-0075](0075-create-the-web-ima-provider-from-one-attach-call-after-the-output-commits.md)
- [URL player](../architecture/url-player.md), [interstitial splicing](../architecture/interstitial-splice.md),
  [ad timeline](../architecture/ad-timeline.md)
- [Research: SSAI and SGAI](../research/ssai-and-sgai.md)
- [HTML: the resource selection algorithm](https://html.spec.whatwg.org/multipage/media.html#concept-media-load-algorithm)
- [Google Ad Manager: Dynamic Ad Insertion](https://developers.google.com/ad-manager/dynamic-ad-insertion),
  [Pod Serving](https://developers.google.com/ad-manager/dynamic-ad-insertion/pod-serving),
  [server-guided ad insertion](https://developers.google.com/ad-manager/dynamic-ad-insertion/server-guided)
- [IETF: HLS 2nd edition draft, Appendix D](https://datatracker.ietf.org/doc/draft-pantos-hls-rfc8216bis/)
