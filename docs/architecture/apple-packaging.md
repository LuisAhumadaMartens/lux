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
its static link dependencies as resolved by CMake, not unrelated archives from previous builds, pre-linked into one
object as described in [Exported symbols](#exported-symbols). Every slice is built with `LUX_PORT=apple`, so
`lux_player_create` returns a player that plays through the [Apple port](apple-sample-buffers.md). The IMA provider is
a separate work item; the SwiftUI control overlay and video view are described in
[SwiftUI renderer](swiftui-renderer.md). This package exposes the experimental C ABI defined by [ADR-0038](../adr/0038-sdk-bindings-through-a-public-c-abi.md).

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

Each Apple workflow run also packages the built XCFramework as a release dry run. `tools/apple/package_xcframework.py`
writes `Lux.xcframework.zip` with `LICENSE` and `THIRD_PARTY.md` at its root, checks that every slice named in
`Info.plist` is present, that both notices are there and that the archive holds no symbolic links, then writes the
SHA-256 checksum that a SwiftPM binary target needs to `Lux.xcframework.zip.sha256`. The entries have fixed
timestamps and modes, so the same framework always gives the same checksum. The workflow checks the archive against
the [XCFramework size budget](performance-budgets.md#xcframework-archive-size) before uploading both files as
the `xcframework-package` artefact and publishes nothing.

## Simulator CI

The Apple workflow reports `apple-ok` on every pull request head and runs simulator jobs for Apple-specific
changes and pull requests labelled `full-ci`. The simulator jobs share the built XCFramework and SwiftPM
consumer. The matrix in `tools/apple/simulator-matrix.json` covers iPhone, iPad and Apple TV at the 17 floor
and the newest available runtime matching the pinned Xcode SDK major. The matrix test checks the floor against
`docs/compatibility.md`. The package runner omits unavailable 17 runtimes from the test matrix and reports each
omission as a coverage gap in its job summary. A missing SDK-major runtime or compatible device type fails the
job. Every included destination is checked again on its test runner; if the runtime is no longer available, the
job fails rather than reporting a test that did not run. The SDK-major runtime is not necessarily the latest
publicly released OS. Runtime availability and successful CI results must be checked before claiming coverage.

A separate job builds the C++ tests of the Apple port and runs them on the newest iOS and tvOS simulators, as
described in [the sample-buffer path](apple-sample-buffers.md#on-the-simulators). It builds from source rather than
from the XCFramework and uploads the CTest results as JUnit XML.

Each available destination runs the package's `LuxConsumer-Package` XCTest scheme, which covers both the `LuxConsumer` and the `LuxPlayerUI` product and uploads its `.xcresult` and a
JUnit XML conversion, including on test failure. `tools/apple/xcresult_junit.py` converts the test-results JSON
from `xcresulttool`; the original bundle remains the authoritative diagnostic artefact. Conversion errors fail
the job without preventing bundle upload. The upload step fails if XCTest produces no result files.
The separate iPhone Address Sanitizer and Thread Sanitizer runs instrument the
Swift test build; the shared release XCFramework is not sanitizer-instrumented, so these runs do not provide
full native engine sanitizer coverage. The workflow shares slice build products as an artefact, not a persistent build
cache. It restores the vcpkg binary cache but does not save it for the configured events.

Simulators cannot validate hardware decode, Picture in Picture, AirPlay, or FairPlay. Those require the device
testing in #216. See [Protection for main](../process.md#protection-for-main) for the checks to verify before
requiring `apple-ok` in the branch ruleset.

The Apple build selects only the manifest's core dependencies: Abseil, SheenBidi and libunibreak. It does not
select the desktop feature or FFmpeg. Their notices and the applicable licence decisions remain in
[`THIRD_PARTY.md`](../../THIRD_PARTY.md).

### Verify failure reporting on a throwaway branch

Add a test method that calls `XCTFail` with a distinct message to the SwiftPM consumer tests under
`tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/`. Push the branch and use
`gh workflow run apple.yml --ref <branch>` to start the Apple workflow. Verify that the seeded assertion fails
the **Run XCTest** step, that `apple-ok` fails and that the simulator job still uploads its results.

For the iPhone simulator without a sanitizer, download and inspect the results on a Mac with Xcode:

```sh
gh run download <run-id> --name apple-results-iPhone-latest-none --dir apple-canary-results
xcrun xcresulttool get test-results tests --path apple-canary-results/Tests.xcresult
```

Look for the seeded test and its message in the result bundle and in `apple-canary-results/junit.xml`.

## Stream conformance on the simulators

The newest-runtime iPhone and iPad legs without a sanitizer also play the Apple conformance set through the sample
app. The set is every unprotected remote or downloadable stream of the
[conformance manifest](../../test/conformance/manifest.yaml) that the app lists.
`antumbra/apps/apple-sample/UITests/ConformanceTests.swift` holds one XCUITest per stream, and
`python3 tools/apple/conformance.py check` fails on every pull request when the tests and the set differ.

A stream passes when it starts playing within 45 seconds, has a selected video track unless it is audio only, reports
no error and advances five seconds. This does not inspect the pictures or the sound, so it cannot show that frames
reach the screen.

`tools/apple/conformance.py report` reads the result bundle and writes `conformance.json` in the
[shared result format](../../tools/compatibility/README.md#conformance-results), with the platform
`iOS, iPadOS, tvOS`. The job fails when a stream fails or does not run. A failed stream that the runner itself cannot
fetch is recorded as `unavailable` instead, and the run still fails if no stream passes. The job summary lists every
stream and names the artefact that holds `Conformance.xcresult`.

A known failure is an entry in `tools/apple/conformance_known_failures.json` with the stream ID, the tracking issue,
the device family (`iPhone` or `iPad`), the major OS version and whether the failure is intermittent. The stream still
runs and is recorded as failed, but does not fail the job. The job fails once a stream that is not marked intermittent
passes, so that the entry is removed. An intermittent entry has to be removed by whoever closes its issue.

To run the set locally, build the slices and prepare the app as its
[README](../../antumbra/apps/apple-sample/README.md) describes, then:

```sh
xcodebuild test -project antumbra/apps/apple-sample/LuxSample.xcodeproj -scheme LuxSample \
  -destination "platform=iOS Simulator,name=<simulator>" ARCHS=arm64 \
  -only-testing:LuxSampleUITests/ConformanceTests -resultBundlePath build/apple/results/Conformance.xcresult
python3 tools/apple/conformance.py report --xcresult build/apple/results/Conformance.xcresult \
  --output build/apple/results/conformance.json --commit "$(git rev-parse HEAD)" --run-id 1 --run-attempt 1 \
  --toolchain "$(xcodebuild -version | head -n 1)" --artefact local
```

The streams are hosted by third parties, so the run needs the network.

## Exported symbols

`build_xcframework.py` joins each slice with `ld -r` into a single relocatable object before archiving it. Only two
groups of symbols stay global: the `lux_*` functions of the C ABI, and the engine symbols that the test-only
conformance driver refers to. The list is computed from the built archives on every run. Everything else, including
the copies of Abseil and the other dependencies, becomes local to the object. It cannot clash with a second copy
that an app links, and apps cannot call the C++ API through this package; C++ hosts use the C++ SDK
([ADR-0038](../adr/0038-sdk-bindings-through-a-public-c-abi.md)).

Pre-linking also keeps one copy of each template and inline definition instead of one per translation unit, which
made each slice about 30% smaller when compressed. The optimisation level is unchanged and local symbol names are
kept for crash reports. The object keeps its subsections, so an app that links with `-dead_strip` still drops the
functions it does not use. An app that links without it now carries the whole engine, and every system framework
that any part of the engine refers to must be linked. The module map declares them: `libc++`, and the Apple
frameworks that the engine and its port use.

## API conformance on the simulators

The same build produces `build/apple/LuxConformance.xcframework`, a test-only companion that is never part of a
release. It holds the conformance driver of
[ADR-0071](../adr/0071-replay-the-api-conformance-traces-through-each-sdk-with-a-test-only-c-driver.md): the fake
port, the fake source and four C functions that move them. Each slice contains only the archives that the driver adds
to the engine's link closure, so linking it beside `Lux.xcframework` defines no global symbol twice. Only the package's test
target depends on it, and `package_xcframework.py` still zips `Lux.xcframework` alone.

`testSharedEventTracesReplayThroughTheSwiftAPI` replays the event traces of the
[API conformance suite](../../test/api_conformance/README.md) through `LuxPlayer` on every simulator destination. The
player is created by `LuxPlayer()` as in an application; the driver only supplies the port underneath it and the fake
time. The traces are generated into `EventTraceCases.swift` by `tools/apple/event_trace_cases.py`, and the workflow
fails when that file is stale.

## Swift SDK documentation and API baseline

The repository forbids comments in source, so the public Swift symbols are documented in a DocC catalogue at `tools/apple/swiftpm-consumer/Sources/LuxConsumer/LuxConsumer.docc`. A landing page curates the symbols, and each public symbol has one extension file that carries its abstract. Add a file for every public symbol you add, except for the generated settings keys described below.

`tools/settings/generate.py` writes `LuxSettings`, a typed key for every setting that applies to iOS, iPadOS or tvOS, to `LuxSettings.swift`, and a test that reads and writes each key to `LuxSettingsCases.swift`. Both are committed and checked for drift with the other settings outputs. Their extension files are not committed: `swift_docc.py` renders them from the settings schema into a temporary copy of the catalogue, so a new setting is documented without a new file.

The Apple package workflow runs `tools/apple/swift_docc.py` against the built iOS Simulator consumer. The script extracts the symbol graph, converts the catalogue with `docc` and treats every warning, including an unresolved link, as an error. It then reads the DocC coverage report and fails when a public symbol has no abstract. Operators and members that the compiler synthesises from standard-library protocols, such as `localizedDescription` and `!=`, are excluded because their documentation comes from the standard library. The workflow uploads the archive as `swift-sdk-docc.tar` in the `swift-sdk-docc` artefact, because DocC names operator pages such as `!=(_:_:).json` with characters that artefact paths cannot contain. Publishing the archive follows the documentation site decision (D-33) and is not part of this check.

The same job runs `tools/apple/swift_api_digester.py check`, which compares the module with the committed baseline `tools/apple/swift-api/LuxConsumer.api.json` using `swift-api-digester`. Any breaking change fails the job unless `tools/apple/swift-api/breakage-allowlist.txt` lists it. After reviewing an intended change, regenerate the baseline from a built consumer:

```sh
cmake --preset apple-xcframework -DLUX_APPLE_SLICES=ios-simulator-arm64
cmake --build --preset apple-xcframework
python3 tools/apple/swift_api_digester.py dump --consumer build/apple/swiftpm-consumer
```

The dump removes the tool arguments, which name local paths, so the baseline is the same on every machine. The baseline describes the iOS Simulator slice. The public Swift surface is the same on every Apple slice, so one slice is enough.

## Swift playback example

The experimental `LuxConsumer` wrapper is a packaging test harness, not a released Swift SDK. The following
example changes a setting through its typed key, subscribes before requesting playback, and returns the
observation task to the caller. Cancel the task when observation is no longer needed, and keep the player alive
until then. `load()` requests the load and does not wait for readiness. `play()` is asynchronous: it returns once
playback has started and throws `LuxPlayError` when the player rejects the request.
Actual playback also requires an Apple playback port, which is not yet available.

```swift
import LuxConsumer

@MainActor
func startPlayback(_ player: LuxPlayer, source: String) async throws -> Task<Void, Never> {
    try player.setSetting(true, for: LuxSettings.textEnabled)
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
        try await player.play()
        return observer
    } catch {
        observer.cancel()
        throw error
    }
}
```

The Apple package workflow compiles this example with the consumer tests and checks that this copy matches the
source. It does not run playback or establish that a `timeupdate` event is delivered.
