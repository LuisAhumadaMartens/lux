# Android system media integration

The `:session` module (`cat.lux:lux-session`) connects a [`LuxPlayer`](android-sdk.md) to Android's system media
features. It is optional, as [ADR-0023](../adr/0023-public-api-surface-and-media-error.md) decides: an application
that does not add it has no Media3 dependency. It uses only the public Kotlin SDK, so it needs no C ABI or port
contract change.

## What it provides

| Class | Purpose |
|-------|---------|
| `LuxSessionPlayer` | A Media3 `SimpleBasePlayer` over a `LuxPlayer`, for applications that build their own session |
| `LuxMediaSession` | The adapter, a Media3 `MediaSession` and audio focus together |
| `LuxPlaybackService` | A `MediaSessionService` base class for notifications and background playback |
| `LuxAudioFocus` | Audio focus and becoming-noisy handling on their own, for applications without a session |
| `LuxPictureInPicture` | Picture-in-picture parameters, entry and state for an `Activity` |

Every object belongs to the looper of its player, the main looper by default. Create it, use it and close it on
that thread. Closing one never closes the `LuxPlayer`.

## Media session

```kotlin
val media = LuxMediaSession(context, player)
media.metadata = MediaMetadata.Builder().setTitle("Film").build()
```

Commands from notifications, the lock screen, Bluetooth, TV remotes and the Assistant call the player's own API, so
events fire as they do for a call from the application. A command that the player rejects, such as a seek that an ad
break restricts, is dropped. Session state follows the player:

| Player | Session |
|--------|---------|
| No source, or an error | Idle, with the error when there is one |
| `ended` | Ended |
| Seeking, or `readyState` below `HAVE_FUTURE_DATA` | Buffering |
| Otherwise | Ready |

A live stream with a DVR window is reported relative to the start of `seekable`, and seeking to the default
position returns to the live edge. Seek commands are withdrawn while there is nothing seekable and while
`adBreakActive` is true. No ad provider sets that property yet, so the code that runs ads sets it.

The source URL is not published to controllers. Set `metadata` for what they should show. When
`ui.now_playing.enabled` is false the session offers no item and no playback commands. Settings have no change
notification, so call `refresh()` on the `LuxMediaSession`, or on a `LuxAudioFocus` used on its own, after changing
one. Muting and unmuting from a controller sets the player's `muted` and keeps its volume.

## Audio focus

Lux requests focus while media is audible: it has a source, is playing, is not muted and has a volume above zero. Muted autoplay
therefore leaves other applications' audio alone.

| Event | Behaviour |
|-------|-----------|
| The request is refused, for example during a call | Playback pauses |
| Transient loss, for example a call | Playback pauses, then resumes on regain if `audio.resume_after_interruption` is true |
| Loss that allows ducking | The system lowers the volume; playback continues |
| Permanent loss | Playback pauses and stays paused |
| Headphones unplugged | Playback pauses if `audio.pause_on_route_loss` is true |

A resume never overrides a later decision. `LuxPlayer.pauseRequestCount` counts every `pause()`, `load()` and source
change, including a `pause()` on a player that is already paused. It also counts every native UI action or key that
pauses, such as a play/pause toggle. A regain resumes only when the count has not moved since the interruption. With
`audio.focus.enabled` false, the module neither requests nor abandons focus for new playback, and the host application
owns it. Headphone removal still pauses.

## Background playback

Playback stops when the application leaves the foreground unless `playback.background.enabled` is true. The
`LuxLifecycleObserver` of the Kotlin SDK honours the setting, and `LuxPlaybackService` pauses and stops when the
task is removed while it is false.

An application that enables it subclasses `LuxPlaybackService`, keeps the player in the service or in an
application-scoped holder, and declares the service in its manifest:

```xml
<uses-permission android:name="android.permission.FOREGROUND_SERVICE" />
<uses-permission android:name="android.permission.FOREGROUND_SERVICE_MEDIA_PLAYBACK" />
<service
    android:name=".PlaybackService"
    android:exported="true"
    android:foregroundServiceType="mediaPlayback">
    <intent-filter>
        <action android:name="androidx.media3.session.MediaSessionService" />
    </intent-filter>
</service>
```

## Picture-in-picture

The activity declares `android:supportsPictureInPicture="true"` and handles the `screenSize`,
`smallestScreenSize`, `screenLayout` and `orientation` configuration changes, then forwards two callbacks:

```kotlin
override fun onUserLeaveHint() {
    super.onUserLeaveHint()
    pictureInPicture.onUserLeaveHint()
}

override fun onPictureInPictureModeChanged(active: Boolean, configuration: Configuration) {
    super.onPictureInPictureModeChanged(active, configuration)
    pictureInPicture.onPictureInPictureModeChanged(active)
}
```

Set `aspectRatio` to the video's ratio and `sourceView` to the view that shows it, which gives the system its
source rectangle. Ratios outside the range Android accepts, 1:2.39 to 2.39:1, are clamped. `ui.pip.enabled` turns
the feature off and `ui.pip.auto_enter` enters it when the user leaves the application: through the platform's
automatic entry from Android 12, and through `onUserLeaveHint` before it. A request made while `adBreakActive` is
true is held for the current load. When the break ends, the helper requests entry once if the request still stands
([ADR-0040](../adr/0040-fullscreen-and-picture-in-picture.md)). A source assignment or reload cancels the request,
even for the same URL. Playback failure or independent entry into picture-in-picture also cancels it.
Call `cancelPendingEntry()` when the user withdraws the request. Repeated calls are safe, including while the
activity is already in picture-in-picture. The helper can accept a new request afterwards.
`enter()` returns false if it cannot hold a request or the system refuses entry, for example after the activity stops.

After each live change to `ui.pip.enabled` or `ui.pip.auto_enter`, call `LuxPictureInPicture.refresh()` on the
player looper to update Android's cached parameters. Refreshing with `ui.pip.enabled` off also cancels a held
request. Turning off automatic entry still allows a manual request.

`isActive` reports the mode. The Compose player view
[reports it to the headless UI](android-compose.md#picture-in-picture) by itself. Any other renderer hides its controls
and caption overlay while it is true.

## Not here yet

- Captions inside the picture-in-picture window (`ui.pip.mirror_captions`).
- A check of the module's public API against a committed baseline, as `:core` has.

## Tests

`session/src/test` covers the state mapping, the audio focus policy and the picture-in-picture rules on the JVM.
`session/src/androidTest` runs on the emulator matrix: a Media3 controller and the platform's media controller
drive the session, other focus requests interrupt a native player, and an activity enters and leaves
picture-in-picture. Real Bluetooth devices, phone calls and notification layouts are not exercised.
