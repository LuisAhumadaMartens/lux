# Android capability query

`AndroidCapabilityProvider` (`penumbra/android`) answers the port's `CapabilityProvider` interface on Android and
Google TV, so the [adaptive bitrate filter](abr-filter.md) never selects a rendition the device cannot decode or
show smoothly. No Android port creates it yet; the decoders (#185, #186) will.

## Parts

| Part | Role |
|---|---|
| `LuxCapabilityProbe` (Kotlin, `cat.lux.port`) | Reads `MediaCodecList(REGULAR_CODECS)`, the default display, the audio outputs and the device identity, and watches for output changes |
| `JniPlatformProbe` | Calls the Kotlin probe from C++ and turns its reports into values |
| `PlatformProbe` | The boundary between the two, so the decisions are tested on any host |
| `AndroidCapabilityProvider` | Decides what is supported, smooth and power efficient, and caches the answers |

## What counts as supported

A decoder matches a stream when all of the following hold:

- its media type matches the codec, and the container, if one is given, is one Lux demuxes;
- it lists the stream's profile at the stream's level or higher, when the codec string carries them: AVC constraint
  flags pick the constrained profiles, a high-tier HEVC stream needs a high-tier decoder and AAC compares the audio
  object type;
- for video, `CodecCapabilities.isFormatSupported` accepts the size, rounded up to the decoder's alignment, together
  with the stream's profile and level;
- for audio, the channel count and the sample rate, when the stream gives them, each fall in a range that
  `AudioCapabilities` lists;
- it does not require secure or tunnelled playback;
- it is not software-only while `decode.allow_software_decoders` is false;
- the [decoder blocklist](../reference/decoder-blocklist.md) does not exclude it on this device.

Protected streams are reported as unsupported until Android DRM lands. An HDR stream also needs a display that
reports HDR10 for PQ or HLG for HLG.

A video answer is smooth when `isFormatSupported` still accepts the format with its frame rate, a performance point
covers the format where the device publishes any (API 29 and later), and a software decoder is not asked for more
than 1080p at 60 frames per second. A hardware decoder is preferred and reported as power efficient.

### Limits that depend on the profile

A decoder's `VideoCapabilities` describe the largest format of any profile it lists. Android limits a format that
names a profile to the highest level the decoder lists for that profile, so a decoder with AVC Baseline at level 3
and High at level 5 decodes 1920×1088 in High only. Those limits are a table inside the platform that differs between
Android releases, so Lux does not copy it. The provider names the profiles the decoder lists for the stream, with the
stream's level, and the probe asks `isFormatSupported` once for each until one accepts. A stream without a profile,
or a decoder that lists none, is asked about without one, which leaves the decoder-wide limits.

### Channel counts

The probe reports `AudioCapabilities.getInputChannelCountRanges` from API 31, where a decoder can exclude mono or
leave gaps. Before API 31 Android accepts every count from one to `getMaxInputChannelCount`, and the probe reports
that single range.

A video answer offers punch-out output only. A change of type stays on one decoder only if video keeps its NAL unit
framing and colour, and AAC keeps its whole configuration.

## Device quirks

Quirks are entries in [`decoders/blocklist.toml`](../../decoders/blocklist.toml), the table the
[decoder chain](decoder-chain.md#blocklist) already uses. An Android entry sets `port = "android"`, names the codec
as `MediaCodecList` does, and may narrow itself by `os_min` and `os_max`, which compare the API level, and by
`device_model`, which compares `Build.MODEL`. Every entry needs evidence.

## Caching and change events

Decoder, output and device descriptions are read once and each query result is kept, so a repeated query makes no
platform call. A display being added, removed or changed, and an audio device being added or removed, compare a
snapshot of the display modes, HDR types, channel count and encodings with the previous one. Only a real difference
clears the cache and calls the observer set with `SetChangeObserver`. A failed platform call is returned to the
caller and not cached.

## Limits

- Audio output encodings are recorded but do not yet make a passthrough-only codec supported; the Android audio sink
  (#186) owns passthrough.
- The blocklist's integrator-supplied `decode.blocklist.extra_decoders` apply where the decoder chain selects a
  decoder, not in this query.

## Tests

`penumbra_android_capability_test` runs the decisions against a fake probe on every desktop host, including a
decoder whose profiles reach different levels and channel ranges with a lower bound and a gap.
The Android emulator jobs run two instrumented classes. `LuxCapabilityAgreementTest` compares answers with the platform
APIs:

- video, across codec profiles and levels, sizes, frame rates and both values of the software setting, against
  `CodecCapabilities.isFormatSupported` with the profile, level and frame rate set, `areSizeAndRateSupported` and
  performance points;
- audio, across codecs, channel counts and sample rates, against `isFormatSupported`;
- HDR streams, display modes, HDR types and audio outputs against `Display` and `AudioManager`.

Sizes are rounded up to the decoder's alignment on both sides. `LuxCapabilityProbeTest` checks the decoder list and the
device identity, simulates an output change and fails if the mean cached query, including the JNI call, takes 1 ms or
more. Both run on emulators only; agreement on reference devices is not yet measured.
