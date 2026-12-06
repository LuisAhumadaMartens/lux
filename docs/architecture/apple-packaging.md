# Apple binary packaging

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](../adr/0041-releases-and-package-publication.md).

The Apple packaging workflow builds the portable engine and its experimental C ABI for iOS and tvOS. The four
default slices are `ios-arm64`, `ios-simulator-arm64`, `tvos-arm64` and `tvos-simulator-arm64`, each at the
platform minimums in [ADR-0039](../adr/0039-compatibility-matrix-and-support-tiers.md). Simulator builds use
arm64, which is the architecture selected for the Apple simulator tier.

The build runs on macOS with Xcode 26.6 or newer and a bootstrapped vcpkg checkout. Run the complete release-shape
build with:

```sh
cmake --workflow --preset apple-xcframework
```

The result is `build/apple/Lux.xcframework`. Each framework slice contains the static Lux archive, the
public C ABI header, a Clang module map and `PrivacyInfo.xcprivacy`. The archive includes the C ABI target and
its static link dependencies as resolved by CMake, not unrelated archives from previous builds. The Apple
playback port, Swift API, SwiftUI UI product and IMA provider are separate work items; this package exposes the
experimental C ABI defined by [ADR-0038](../adr/0038-sdk-bindings-through-a-public-c-abi.md).

The slice configure presets are also available individually for local work: `apple-ios-arm64`,
`apple-ios-simulator-arm64`, `apple-tvos-arm64` and `apple-tvos-simulator-arm64`. Set
`LUX_APPLE_SLICES` to a semicolon-separated subset when building the workflow. `LUX_APPLE_CATALYST` is
reserved for the opt-in Catalyst slice; it fails with a clear message until Catalyst dependency triplets have
licence and build coverage.

The same build produces a separate `build/apple/ui/<slice>/LuxIcons.bundle` for each requested slice.
An app with playback controls copies the bundle for its target into its resources. Open the nested bundle with
`Bundle(url:)`, read `icon_tokens.json` from it and pass the mapped asset name and that bundle to
`UIImage(named:in:compatibleWith:)`. For example, `icon.mute` maps to `icon_volume_off`.
The package check resolves every shared token and alias against the bundle's compiled asset catalogue.

`tools/apple/verify_xcframework.py` checks the platform, architecture and minimum OS recorded in each built
archive, and verifies the module map and privacy manifest. The same workflow builds a small SwiftPM consumer for
each requested target triple. The consumer uses a local-path binary target so developers can test a build without
publishing an archive. Release automation creates the URL-and-checksum manifest in the distribution repository,
as required by [ADR-0012](../adr/0012-repository-topology-and-packaging.md).

## Simulator CI

The path-filtered Apple workflow shares the built XCFramework and SwiftPM consumer with simulator jobs. The
matrix in `tools/apple/simulator-matrix.json` covers iPhone, iPad and Apple TV at the 17 floor and the newest
available runtime matching the pinned Xcode SDK major. The matrix test checks the floor against
`docs/compatibility.md`. The package runner omits unavailable 17 runtimes from the test matrix and reports each
omission as a coverage gap in its job summary. A missing SDK-major runtime or compatible device type fails the
job. Every included destination is checked again on its test runner; if the runtime is no longer available, the
job fails rather than reporting a test that did not run. The SDK-major runtime is not necessarily the latest
publicly released OS. Runtime availability and successful CI results must be checked before claiming coverage.

Each available destination runs the existing `LuxConsumer` XCTest scheme and uploads its `.xcresult` and a
JUnit XML conversion, including on test failure. `tools/apple/xcresult_junit.py` converts the test-results JSON
from `xcresulttool`; the original bundle remains the authoritative diagnostic artefact. Conversion errors fail
the job without preventing bundle upload. A local deliberately failing XCTest produced a failing test run and
an `.xcresult`; artefact upload still needs a CI canary verification in a throwaway branch. No XCUITest target
exists yet. The separate iPhone Address Sanitizer and Thread Sanitizer runs instrument the Swift test
build; the shared release XCFramework is not sanitizer-instrumented, so these runs do not provide full native
engine sanitizer coverage. The workflow shares slice build products as an artefact, not a persistent build
cache. It restores the vcpkg binary cache but does not save it for the configured events.

Simulators cannot validate hardware decode, Picture in Picture, AirPlay, or FairPlay. Those require the device
testing in #216. Branch protection and required checks must be configured separately; path-filtered jobs should
not be made unconditional required checks without a suitable gate.

The Apple build selects only the manifest's core dependencies: Abseil, SheenBidi and libunibreak. It does not
select the desktop feature or FFmpeg. Their notices and the applicable licence decisions remain in
[`THIRD_PARTY.md`](../../THIRD_PARTY.md).

## Swift playback example

The experimental `LuxConsumer` wrapper is a packaging test harness, not a released Swift SDK. The following
example uses its current string-based settings API, subscribes before requesting playback, and returns the
observation task to the caller. Cancel the task when observation is no longer needed, and keep the player alive
until then. `load()` and `play()` request operations; they do not wait for readiness or playback to complete.
Actual playback also requires an Apple playback port, which is not yet available.

```swift
import LuxConsumer

@MainActor
func startPlayback(_ player: LuxPlayer, source: String) throws -> Task<Void, Never> {
    try player.setSetting("true", for: "text.enabled")
    try player.setSource(source)
    let events = player.events
    let observer = Task { @MainActor in
        for await event in events {
            if case let .timeUpdate(_, currentTime, duration) = event {
                print(currentTime, duration)
            }
        }
    }

    do {
        try player.load()
        try player.play()
        return observer
    } catch {
        observer.cancel()
        throw error
    }
}
```

The Apple package workflow compiles this example with the consumer tests and checks that this copy matches the
source. It does not run playback or establish that a `timeupdate` event is delivered.
