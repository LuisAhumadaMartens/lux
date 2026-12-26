# Apple system integration

[ADR-0045](../adr/0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) renders Apple
playback from sample buffers, so the system does not see a playing item unless Lux tells it.
[ADR-0079](../adr/0079-integrate-apple-system-playback-in-the-swift-sdk.md) puts that in the Swift SDK, over the public
player API, so one implementation serves both playback paths.

| Type | Product | Job |
| --- | --- | --- |
| `LuxNowPlaying` | `LuxConsumer` | Publishes the item and serves the remote commands. |
| `LuxPictureInPicture` | `LuxConsumer` | Drives the Picture in Picture window for the player's video layer. |
| `LuxRoutePickerView` | `LuxPlayerUI` | The system AirPlay route button. |
| `LuxUIModel.connect(_:)`, `perform(_:with:)` | `LuxPlayerUI` | Joins the headless UI to Picture in Picture. |

Both adapters read the player through a small package-level transport (`snapshot`, `play`, `pause`, `seek`), so the
tests drive them with a fake. They follow the player's events and read its state afresh each time. Nothing is kept in
the Apple port.

## Now Playing and remote commands

**Published fields.** Title, artist, album, artwork, elapsed time, playback rate and the live flag are published. The
duration is published only for on-demand content of known length. The rate is the player's rate while it is moving and
zero while paused, seeking or buffering, which is what the system needs to extrapolate the lock-screen position.

**Update policy.** The system advances the position itself from the published elapsed time and rate. `LuxNowPlaying`
publishes again only when something the system cannot predict changes: the metadata, the effective rate, the live
flag, the duration, or an elapsed time that differs from the extrapolated position by more than
`player.events.timeupdate_interval_ms`.

**Remote commands.** Play, pause, toggle, skip forward, skip backward and change playback position are handled.

| Situation | Play, pause, toggle | Skip forward and backward | Change position |
| --- | --- | --- | --- |
| No item | Not enabled; refused as having no actionable item | Not enabled | Not enabled |
| On demand | Enabled | Enabled | Enabled |
| Live with a seekable window | Enabled | Enabled | Off, because the duration is unknown |
| Live without a window | Enabled | Off | Off |
| Ad break | Enabled | Off | Off |

Seeking is off for every ad break, as it is in the headless UI. A seek command that still arrives while its command is
off returns a command-failed status and changes nothing. Skips are relative to the player's current time, and every
seek target is clamped to the seekable window. The skip interval offered to the system comes from
`ui.controls.seek_step_ms`.

**Threading.** The adapters belong to the main actor, like the player. A command handler that the system calls on
another queue waits for the main queue and then answers.

**Setting.** `ui.now_playing.enabled` (default true) switches the integration off: no handler is registered and nothing
is published.

The command centre belongs to the whole app, so an app uses one `LuxNowPlaying` at a time.

## Picture in Picture

`LuxPictureInPicture` looks for the player's video layer directly inside the layer that the app gave to
`setVideoOutput(_:)`. It uses the sample-buffer content source for an `AVSampleBufferDisplayLayer` and the player-layer
controller for an `AVPlayerLayer`. When the player replaces that layer, for example for a new source, the window closes
and the adapter binds to the new one.

| Window control | Behaviour on the sample-buffer path |
| --- | --- |
| Time range | On demand: zero to the duration. Live with a seekable window: that window. Otherwise indefinite, which hides the scrubber. |
| Paused state | The inverse of the player's playing state. |
| Play and pause | Call `play()` or `pause()`. |
| Skip | Seeks relative to the player's time, clamped to the window. Does nothing during an ad break or without a window. |

`ui.pip.enabled` switches Picture in Picture off. With `ui.pip.auto_enter`, iOS and iPadOS may enter it when the app
goes to the background while media is playing outside an ad break; tvOS has no such entry. `start()` refuses during an
ad break, and the headless UI holds a request made then until the break ends, as
[ADR-0040](../adr/0040-fullscreen-and-picture-in-picture.md) requires.

With the headless UI, connect the model and hand it the presentation effects:

```swift
model.connect(pictureInPicture)
model.effectHandler = { effect in
    if !model.perform(effect, with: pictureInPicture) {
        handle(effect)
    }
}
```

`perform(_:with:)` returns `false` for effects the app still has to carry out, including a change to fullscreen that
follows leaving Picture in Picture.

`LuxPlayerView` does this itself when the app passes `allowsPictureInPicture: true`: it creates the adapter for its own
video layer, connects the model and replaces the adapter when the player changes. The view is the only owner of that
layer, so an app that uses it has no layer to give an adapter of its own. It is off by default, because the app decides
whether it takes part in system playback
([ADR-0079](../adr/0079-integrate-apple-system-playback-in-the-swift-sdk.md)), and because Picture in Picture also
needs the background mode [below](#background-audio), which only the app can declare.

The adapter the view owns lives as long as the view shows that player:

- The window closes when the view goes away, when the player changes or when the app passes `false` again.
- A model swapped in while the window is open learns that the player is in Picture in Picture, and the model it
  replaces returns to inline.
- The view answers the system's request to restore the interface at once, because its interface is still there.

An app that keeps the window open after its player screen has gone, or that rebuilds the screen when the user returns
from the window, needs `restoreUserInterface` and an adapter that outlives the view. It hosts `LuxVideoUIView` itself
and creates `LuxPictureInPicture` for that view's layer, as above.

The system puts a hidden window of zero size ahead of the app's own window once the controller exists. Code and UI
tests that take the first window of a scene or an app as the main one pick the wrong one.

**Captions.** Captions that Lux draws over the video are not part of the video layer, so they are not visible in the
window. `ui.pip.mirror_captions` has no effect on Apple platforms yet.

## AirPlay

`LuxRoutePickerView` shows the system route button. On the sample-buffer path AirPlay is expected to carry audio
routes and screen mirroring; handing the stream to an Apple TV needs the `AVPlayer` path
([#364](https://github.com/LuisAhumadaMartens/Lux/issues/364)), where `allowsExternalPlayback` keeps its system default
of on. Neither has been observed on hardware, so this is what Apple documents and not yet a Lux result.

## Background audio

Background audio and Picture in Picture need the `audio` value in the app's `UIBackgroundModes`. Without it the system
refuses to open the window and stops the sound in the background.

## Tests

`LuxSystemIntegrationTests` in the Swift package covers position correction, publish throttling, command availability
for each situation in the table, clamping, refused input, teardown, the time ranges, the window controls, automatic
entry, layer replacement and the UI wiring. `LuxPlaybackTests` checks the transport against a real player. The Apple
workflow runs both on the iPhone, iPad and Apple TV simulators. The
[sample app](../../antumbra/apps/apple-sample/README.md) UI tests enter and leave Picture in Picture on the iPad
simulator. Simulators cannot show a lock screen, and the iPhone simulator has no Picture in Picture.

## Not covered yet

- Automatic entry, the window controls, remote commands, headphones and AirPlay on a reference device.
- The time range against live and DVR streams on a device.
- Mirroring captions into the window.
- A Picture in Picture button in the built-in controls ([#2246](https://github.com/LuisAhumadaMartens/Lux/issues/2246)).
  An app sends `togglePictureInPicture` from its own button.
