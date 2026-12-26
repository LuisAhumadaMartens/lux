# ``LuxConsumer``

Swift access to the Lux player on iOS and tvOS.

## Overview

``LuxPlayer`` wraps the Lux C API in the shape of an HTMLMediaElement. It is confined to the main actor, reports failures by throwing, and delivers events as `AsyncStream` values. This package is an experimental packaging harness. Actual playback needs an Apple playback port, which is not yet available.

## Topics

### Playing media

- ``LuxPlayer``
- ``LuxPlayerState``
- ``LuxEvent``
- ``LuxPreload``
- ``LuxCanPlayTypeResult``
- ``LuxTimeRange``
- ``LuxStitchedAdBreak``
- ``LuxServerGuidedAdBreak``
- ``LuxClientSideAdBreak``
- ``LuxAdBreak``
- ``LuxAdRestriction``
- ``LuxAdRestrictionKind``
- ``LuxTimedMetadata``
- ``LuxTimedMetadataKind``

### Joining system playback

- ``LuxPictureInPicture``
- ``LuxNowPlaying``
- ``LuxNowPlayingMetadata``

### Using themes

- ``LuxThemeReport``
- ``LuxThemeOperation``
- ``LuxThemeDiagnostic``
- ``LuxThemeSeverity``

### Supplying the network stack

- ``LuxHTTPTransport``
- ``LuxHTTPTask``
- ``LuxHTTPExchange``
- ``LuxHTTPRequest``
- ``LuxHTTPResponse``
- ``LuxHTTPHeader``
- ``LuxHTTPByteRange``
- ``LuxHTTPMethod``
- ``LuxHTTPRequestClass``
- ``LuxHTTPPriority``
- ``LuxHTTPProtocol``
- ``LuxHTTPFailure``

### Changing settings

- ``LuxSettings``
- ``LuxSettingKey``
- ``LuxSettingError``

### Handling errors

- ``LuxError``
- ``LuxMediaError``
- ``LuxPlayError``
- ``LuxPlayErrorReason``

### Inspecting the build

- ``luxConsumerVersion()``
