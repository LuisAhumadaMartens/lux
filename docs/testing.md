# Testing guide

This is the daily guide to testing Lux: which kind of test to write, where it lives, how CTest labels it and how
flaky tests are handled. [ADR-0021](adr/0021-testing-strategy.md) is the source of truth for the strategy; this page
turns it into practice. The inventory of what exists is in [test/README.md](../test/README.md).

## Choosing a kind of test

| Kind | Write it when | Where it lives | Reference example |
|------|---------------|----------------|-------------------|
| Unit | You test one class or function with fakes for time, network and ports | `test/<module path>/<name>_test.cc`, mirroring the source path | [`test/umbra/base/status_test.cc`](../test/umbra/base/status_test.cc) |
| Integration | Several real components run together, or a build, install or tooling check runs a whole flow | Beside the components it joins, or `test/build/` for build-system checks | [`test/penumbra_reference_player/`](../test/penumbra_reference_player), `lux_installed_consumer` |
| Conformance | A behaviour must hold for every port, or for every stream in the manifest | `test/penumbra_conformance/`, `test/conformance/` | [`test/penumbra_interface/fake_port_conformance_test.cc`](../test/penumbra_interface/fake_port_conformance_test.cc), `conformance.asset.*` |
| Golden | Output frames or text are compared with a reference | `test/penumbra_desktop/` for video; references live in the test or in `test/golden/` | [`test/penumbra_desktop/video_golden_test.cc`](../test/penumbra_desktop/video_golden_test.cc) |
| Fuzz | A parser reads untrusted input | `test/fuzz/<target>/` | [`test/fuzz/byte_reader_fuzzer/`](../test/fuzz) |
| Benchmark | You assert a measured cost, such as the disabled-tracing overhead | Beside the unit tests, as `*_benchmark.cc` | [`test/umbra/base/task_runner_benchmark.cc`](../test/umbra/base/task_runner_benchmark.cc) |
| Sanitizer canary | A sanitizer must be shown to fail on a known defect | `test/sanitizers/` | `sanitizer_canary_*`, built with `LUX_SANITIZER_CANARIES=ON` |

Start with a unit test. Add the other kinds when the change touches what they cover: conformance and golden tests
for media behaviour, a fuzz target for every parser of untrusted input.

## Unit tests

Unit tests use GoogleTest. Name the file `<name>_test.cc` and put it next to its siblings under `test/`, in the same
relative directory as the source it covers. They must be fast, hermetic and deterministic: no network, no real
clock, no files outside the build tree.

```cmake
add_executable(umbra_example_unittests widget_test.cc)
target_link_libraries(umbra_example_unittests PRIVATE umbra::example GTest::gtest_main)
lux_target_options(umbra_example_unittests)
lux_add_test(TARGET umbra_example_unittests LABELS unit)
```

## Integration tests

Integration tests join real components, usually over the fake port in `test/penumbra_interface/`, or check the build
itself, such as the installed consumer and the layering checks. They may be slower than unit tests but remain
offline and deterministic.

## Conformance tests

Three systems provide conformance tests.

- **Manifest-driven streams.** [`test/conformance/manifest.yaml`](../test/conformance/manifest.yaml)
  lists every test stream with provenance, licence evidence, checksums and expected behaviour. Each entry becomes a
  `conformance.asset.<id>` test labelled `conformance` and with its manifest tags. Remote streams carry the
  `network` label and never gate a merge. See the [asset documentation](../test/conformance/README.md).
- **Port conformance kit.** The kit of parameterised suites in `test/penumbra_conformance/` is what every Penumbra
  port instantiates with its own factory, as described in the [porting guide](architecture/porting-guide.md). The
  fake port runs it in `penumbra_fake_port_conformance_test`, the desktop port in
  `penumbra_desktop_conformance_test`, and deliberately broken fakes prove that the suites fail when they should.

- **Evidence tests.** `lux_add_evidence_test` plays a stamped clip with `lux-cli --evidence` and checks the log
  against the [playback evidence rules](architecture/playback-evidence.md#rules-of-the-checker). Scheduled and
  manually dispatched CI runs exercise these tests on Linux and macOS. The
  [conformance README](../test/conformance/README.md#evidence-tests) explains how to add a test and read its report.
- **DASH addressing playback.** One test per DASH addressing scheme plays a generated presentation with `lux-cli`
  and checks that audio and video reach the sinks over the whole presentation. Tests for the published DASH-IF vectors
  carry the `network` label. Scheduled and manually dispatched CI runs on Linux play them. The
  [conformance README](../test/conformance/README.md#dash-addressing-playback) lists them.

### Conformance results and the dashboard

Every conformance run can be turned into the common result format defined by
[ADR-0021](adr/0021-testing-strategy.md) and implemented in [`tools/compatibility`](../tools/compatibility/README.md).
A result file covers one suite (`api`, `port` or `stream`) on one platform and environment at one commit. It records the
run and its workflow attempt URL, the Penumbra interface version, the SHA-256 digest of the conformance manifest, the
operating system, toolchain, browser, decoder and output mode where they apply, and one status per case: `passed`,
`failed`, `skipped` or `unavailable`. Each case links to its evidence.

The `build` job in CI converts the CTest JUnit report into result files with `dashboard.py collect`, and uploads them
with the other reports. After a push to `main`, the `conformance-dashboard` job in CI downloads those files and the
`conformance-history` artefact of the previous `main` run, adds this commit with `dashboard.py archive`, which keeps the
newest 50 commits, and uploads the result as the next `conformance-history`. It then runs `dashboard.py build` on the
history and uploads a static page: platforms by suite, every case at the latest commit, and a history row for each
kept commit. Each Pages deployment from `main` publishes the newest of these dashboards under `conformance/` on the
documentation site. The site is built before this run's dashboard exists, so the published page shows the previous
`main` commit. A cell is green only when every case in it passed. `dashboard.py gate` exits non-zero
when a case fails on a platform that the compatibility matrix puts in tier 1 or 2, and `--require` demands results
from named platforms. The release workflow is meant to call it.

The A/V synchronisation analyser consumes captures of presented flashes and audible beeps. Its input timestamps,
calibration, output fields and synthetic-CI boundary are documented in [`test/av_sync/README.md`](../test/av_sync/README.md).
The short Linux smoke job runs on pull requests and pushes only when the classifier detects A/V analyser, fixture or
workflow changes. The full Linux/macOS container and rate matrix runs weekly and on manual dispatch through
[`av-sync-full.yml`](../.github/workflows/av-sync-full.yml). Linux gates the result. The hosted macOS cells report only because the virtualised GPU
stalls the presenter for up to 650 ms. The workflow uploads the reports those cells produce. The eight-second playback
captures must contain steady-state markers. A separate step per container plays a ten-minute clip at 25 frames per second and 48 kHz through
the desktop port's offscreen GPU and paced audio sinks. The step allows 15 minutes for playback, requires all 600
flash and beep pairs, and enforces the same tolerance and steady-state requirement on the whole capture.
The generated 640 × 360 clips use full-frame white flashes as markers. The offscreen GPU renders to a 160 × 90
target for the luminance check, reducing the number of pixels transferred and scanned per observation by a factor of 16.
Clip verification compares the reported frame rates with the exact intended rational rate, allowing a relative
error of at most one part per million. WebM timestamp and frame-duration rounding can make FFprobe report a nearby
rational instead of the source rate. This tolerance still distinguishes 60000/1001 fps from 60 fps.
WebM generation defaults to `libvorbis`. When FFmpeg lacks that encoder, pass `--vorbis-encoder vorbis` to use its
experimental native Vorbis encoder. The weekly macOS job uses this option because Homebrew FFmpeg omits `libvorbis`.

To check playback at 0.5× and 2×, dispatch the MP4 playback-rate matrix on Linux and macOS.

```sh
gh workflow run av-sync-full.yml --ref main -f playback_rates=true
```

Each rate uses the ten-minute capture with an offscreen GPU, the paced audio sink, and all 600 marker
pairs. The rate-specific artefacts retain the raw capture and the analyser's JSON and SVG when available,
including when the timing gate fails. The release check for built-in or wired output uses a calibrated
physical capture.

Fake ports are test tools, not evidence that a real port conforms. A claimed platform needs the kit run against that
port.

## Golden frames

A golden test renders output and compares it with a reference. ADR-0021 allows exact hashes only for a decoder, build
and configuration shown to be deterministic. For GPU or scaled output, compare against an independent reference with
a calibrated per-case tolerance and record why that tolerance is enough. No project-wide image threshold exists:
every tolerance is reviewed with the case that uses it, and a golden test needs a demonstration that an intended
regression fails it. [Desktop video output](architecture/desktop-video.md#tests) records the calibrated values for
Metal and lavapipe. Document how to update a reference next to the test that owns it. Label these tests `golden`
and keep large reference media out of the repository; reference it by URL or generate it with a committed script.

## Fuzzing

Every parser of untrusted input has a libFuzzer target registered with `lux_add_fuzz_target`. The helper builds
the target as a corpus-replay test on every preset and as a libFuzzer executable under the `fuzz` preset. Seed corpora,
dictionaries and minimised regression inputs live with the target. See the [fuzz target guide](../test/fuzz/README.md).
A CI check fails when a parser module has no target, and a daily workflow grows and prunes the corpus; the guide
describes both.

## Live acceptance

The [Live acceptance](../.github/workflows/live-acceptance.yml) workflow plays live origins whose window moves with
the wall clock, which the fake clocks of the unit tests cannot do. It runs on pull requests and pushes that touch
`lux-cli`, the live timeline, the live manifest code or `tools/live_acceptance`, every Tuesday, and on demand. Both
origins run on the CI runner only; never install or run them on a development machine.

[`install_servers.sh`](../tools/live_acceptance/install_servers.sh) builds livesim2 and mediamtx from their Go
modules, pinned by version and by the `h1:` checksum that the Go checksum database records, and fails when a
download does not match. [`serve.sh`](../tools/live_acceptance/serve.sh) starts both on loopback: livesim2 serves
its `testpic_2s` asset at `tsbd_30` (a 30 s window of 2 s segments) with a local `UTCTiming`, and mediamtx serves
MPEG-TS HLS of 2 s segments, RTMP and RTMPS from a test pattern that FFmpeg publishes over RTSP. The same instance
serves SRT and RTSP for the frame latency measurement. A second mediamtx
instance serves low-latency HLS over TLS for the [frame latency measurement](architecture/live-latency.md#tests). For RTMPS the
script first creates a one-day self-signed certificate for `127.0.0.1` with `openssl`, and the workflow passes it to the
checker as `--ca-bundle`. The workflow also
[checks that live playback converges from off target](architecture/live-latency.md#convergence-from-off-target).
[`live_acceptance.py`](../tools/live_acceptance/live_acceptance.py) then runs `lux-cli --headless` with a scenario
and `--evidence` for each case and checks the `live` and `warning` records that the evidence log holds. The RTMP and RTMPS cases have no manifest and so no `live` records; they check the media events and the presented frames instead.

| Case | Scenario | Assertion and tolerance |
|------|----------|-------------------------|
| `dash-join-<source>`, once per `live.clock_sync.source` | Join and play for 10 s | Every sample from `playing` on has a `seekable` range of 30 s within one segment (2 s), and the last one is at the live edge |
| `dash-low-latency` | Join a chunked livesim2 stream with `ltgt_5000` and play for 25 s | After 10 s of warm-up, observe at least 8 s of playback. The target is exactly 5,000 ms and each observed latency stays inside the MPD's 3,750–10,000 ms band |
| `dash-seek` | Seek to the window start plus one segment, then seek to live | The first seek lands within two segments of the window start; the seek to live lands within `live.seek_to_live_threshold_ms` (5 s) of the live position and is at the live edge |
| `dash-pause-<policy>`, once per `live.behind_window.recovery` | Pause for 40 s, longer than the window, then play | `seek_to_live` logs one `warning` with `LiveBehindWindow` and `seek_to_window_start` one or two, each from a playhead behind the window; the destination is within one segment after the window start, or within one segment of the live position, and the seek lands within one segment of it. `error` ends with exit 12 and neither warns nor seeks |
| `hls-hold` | Join and play for 65 s | The target latency and the join latency are the hold-back of three target durations (6 s) within one target duration, and every sample for at least 60 s is at the live edge and playing |
| `rtmp-play` | Play `rtmp://127.0.0.1:1935/live/main` for 10 s | The stream reaches `playing`, never waits again, moves the playhead past 5 s, presents at least 100 frames and renders audio. The FLV from the RTMP provider goes through the own FLV demuxer |
| `rtmps-play` | Play `rtmps://127.0.0.1:1936/live/main` for 10 s with `--ca-bundle` set to that certificate | The same checks as `rtmp-play`. The connection uses TLS, and chain and hostname verification stay on |
| `rtmps-untrusted` | Play the same URL with the default trust bundle | `lux-cli` ends with a playback error (exit 11 to 14), never reaches `playing` and presents no frame |

The window and seek checks use a segment tolerance because the live edge moves in whole segments and a sample can be taken on either
side of a step. The recovery checks add 100 ms, because livesim2 audio segments last 2.006 s, and the policy seeks one manifest segment past the window start. `seek_to_window_start` may warn a second time, because the window can slide one step between the decision and the seek and leave the playhead a few milliseconds behind it; the check then holds the second warning to the same rules, after the first recovery seek. The job uploads each case's scenario, evidence and `stderr` with a `report.json`, and
`python3 -m unittest discover -s tools/live_acceptance` tests the checks themselves.

## Sanitizers

CI runs ASan with UBSan and, separately, TSan over the full suite. Build
locally with `cmake --workflow --preset asan` or `--preset tsan`. Every suppression needs a linked issue. The
`sanitizer_canary` tests prove that each sanitizer still reports a known defect; they exist only when
`LUX_SANITIZER_CANARIES=ON`.

## Benchmarks

Benchmarks use Google Benchmark and register as tests labelled `benchmark`, so a regression in a measured overhead
fails the suite. Do not invent thresholds: a budget needs a measured baseline ([ADR-0021](adr/0021-testing-strategy.md)).

The disabled-tracing and enabled-tracing overheads have a report script. See
[observability](architecture/observability.md#overhead-report).

### Microbenchmarks

Each hot parser and lookup path has a microbenchmark that runs as a short smoke test in the `benchmark` label and
as a full run when you need numbers. They generate their input in the benchmark, so no fixture files are needed.

| Area | Target | Measures |
| --- | --- | --- |
| HLS playlists | `hls_parser_benchmark` | Media playlist parsing by segment count |
| DASH manifests | `dash_mpd_parser_benchmark` | Timeline manifests by segment count and by representation count |
| ISOBMFF | `demux_benchmark` | Progressive and fragmented MP4 demuxing |
| MPEG-TS | `demux_benchmark` | Transport stream demuxing with video and audio |
| WebVTT and TTML | `text_parser_benchmark` | Cue parsing by cue count |
| ABR | `abr_policy_benchmark` | One rendition decision by ladder size |
| Settings | `settings_lookup_benchmark` | Typed lookup, string assignment and snapshot cost |
| Colour conversion | `colour_conversion_benchmark` | Per-frame conversion parameters and plane layout for each pixel format, and the CPU reference tone mapper per pixel |

To collect JSON results, build a release configuration and pass Google Benchmark's own flags:

```sh
build/release/test/umbra/demux/demux_benchmark --benchmark_format=json --benchmark_out=demux.json
```

`perf/budgets.yaml` lists the budgets that these runs are checked against; see [performance budgets](architecture/performance-budgets.md).

Timings from a debug build are only useful for finding gross regressions. The shader that converts pixels on the GPU is measured by the Metal import benchmark on macOS; the colour benchmark covers only the work done on the CPU.

## Deterministic time

Components read time through an injected `TickClock`, never the system clock. Tests use `FakeTickClock` and
`TestTaskEnvironment` from `umbra/base/test_support/` and advance time with `FastForwardBy` or `RunUntilIdle`. A test
that uses the fake clock must not sleep in real time: the `fake_clock_sleep_lint` test fails the build when it finds a
`sleep` call there. Waiting on a real thread uses `WaitableEvent`, not a delay. See [threading](architecture/threading.md).

## Labels

CTest labels select tests; `ctest --print-labels` lists all of them. Every test carries **exactly one kind label**,
and any number of modifiers.

| Kind label | Meaning |
|------------|---------|
| `unit` | Fast, hermetic, deterministic test of one unit. The default for GoogleTest binaries |
| `integration` | Real components together, or build, install and tooling checks. The default for other tests |
| `conformance` | Port conformance kit, manifest-driven streams and the broken-fake checks |
| `golden` | Reference-output comparisons |
| `benchmark` | Google Benchmark overhead checks |
| `fuzz` | Corpus replays, smoke runs and canaries of fuzz targets |
| `sanitizer_canary` | Proofs that a sanitizer reports a known defect |

| Modifier | Meaning |
|----------|---------|
| `network` | Needs an external network. Never gates a merge. Remote conformance streams get it automatically |
| `slow` | Takes long enough that developers may skip it locally. Use it with `integration`, `golden` or `conformance` |
| `quarantine` | Known flaky; see below |

| Category label | Meaning |
|----------------|---------|
| `api_conformance` | Selects the public player API conformance suite and its index checks |
| `fake_port` | Marks tests that exercise the fake Penumbra port |
| `network_fault` | Runs `lux-cli` against a loopback server that injects network faults ([`lux-cli`](apps/lux-cli.md)) |

Existing category labels stay as they were and are added to a kind: `layering`, `cxx_probe`, `conformance_tools`,
`design_tokens`, `fuzz_replay`, `fuzz_smoke`, `fuzz_canary`, `api_conformance`, `fake_port` and `network_fault`. Conformance tests also
carry their manifest tags.

Select with anchored expressions, because CTest matches label regular expressions anywhere in the label:

```sh
ctest --preset debug -L '^unit$'
ctest --preset debug -L '^golden$'
ctest --preset debug -L '^integration$' -LE '^slow$'
ctest --preset debug -L '^conformance$'
```

CI verifies on every C++ change that each test has exactly one kind label, that `-L '^unit$'` selects only unit
tests and that every quarantined test names an issue (`tools/testing/check_test_labels.py`).

### How tests get their labels

Existing registrations need no label arguments. `cmake/LuxTesting.cmake` applies defaults centrally:

- A `gtest_discover_tests` call gets `unit`, unless the target is listed in the target table in that file (for example
  `penumbra_fake_port_conformance_test` is `conformance`). An explicit `LABELS` property, such as `golden`, is kept and
  completed with a kind if it lacks one.
- An `add_test` call gets the kind implied by an existing label (`layering` is `integration`, `design_tokens` is
  `golden`, `fuzz_replay` is `fuzz`), then by the name rules in that file (`*_generator`, `*.unit` and `*_unittests`
  are `unit`; the port-conformance checks are `conformance`), and otherwise `integration`.

**New tests use `lux_add_test` instead and name their kind.** It is the one place that checks labels:

```cmake
lux_add_test(TARGET umbra_example_unittests LABELS unit)
lux_add_test(NAME example_tool_check
  COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/example/check.py"
  LABELS integration slow)
```

`TARGET` discovers every GoogleTest case of an executable with `TEST_PREFIX` defaulting to `<target>.`; `NAME` with
`COMMAND` registers one test. `PROPERTIES` passes extra test properties and `WORKING_DIRECTORY` is accepted for
`TARGET`. Configuration fails when `LABELS` holds no kind, two kinds, or a label that is not registered in
`cmake/LuxTesting.cmake`. Register a new label there and in the tables above in the same change.

## Code coverage

Coverage is informational. It shows where tests are thin; it is not a gate, and a high figure is not evidence that a
platform works (ADR-0021 asks for conformance runs for that).

CI measures it on the Linux Clang build job, which is the `debug` preset configured with `-DLUX_COVERAGE=ON`. The option
adds LLVM source-based instrumentation (`-fprofile-instr-generate -fcoverage-mapping`) to every Lux target, so the build
that runs the full CTest suite also records coverage and no extra build is needed. Dependencies from vcpkg are not
instrumented. The option needs Clang and `LUX_BUILD_TESTS=ON`, and it conflicts with `LUX_FUZZING`, whose build is
already instrumented.

- **C++.** CTest runs with `LLVM_PROFILE_FILE` set to a merge pool, so every test process adds to one profile per
  executable. `tools/ci/export_coverage.py` merges the profiles with `llvm-profdata`, finds the test executables from
  `ctest --show-only=json-v1`, runs `llvm-cov export -format=lcov` and rewrites the paths relative to the repository root.
  It drops `test/`, `perf/`, `tools/`, `third_party/`, vcpkg and build output, generated sources, test-support libraries, and
  test, benchmark and fuzzer sources, so the figure covers `umbra/`, `penumbra/`, `antumbra/` and `decoders/` only.
- **Web.** The Node test runner produces lcov for `web/*.mjs` while it runs the `web/*.test.mjs` suites that need no
  WebAssembly build: `node --test --experimental-test-coverage --test-reporter=lcov`. The browser and WebAssembly suites
  are not part of this figure.
- **Publishing.** The `coverage` job downloads both lcov files and uploads them to Codecov with the `cpp` and `web`
  flags. It runs no pull request code, it is the only job that reads `CODECOV_TOKEN`, and it is skipped for pull
  requests from forks. It publishes whenever the Linux Clang job uploaded its reports, even when another build job
  failed, and skips the uploads when there are no reports. An upload failure does not fail CI. It is not part of
  `ci-ok`.
- **Configuration.** `codecov.yml` makes the project and patch statuses informational and repeats the exclusions above.
  Codecov carries the last `cpp` and `web` figures forward when a run does not upload them.

The build job runs on pushes to `main` and on pull requests that carry the `full-ci` label, so only those pull requests
receive a Codecov comment and status. Codecov is a maintained hosted service used only by CI, so it adds no dependency
under ADR-0014.

To reproduce the C++ figure locally with a Clang that ships `llvm-cov`:

```sh
export CC=clang CXX=clang++
cmake --preset debug -B build/coverage -DLUX_COVERAGE=ON
cmake --build build/coverage
rm -rf build/coverage-raw
LLVM_PROFILE_FILE="$PWD/build/coverage-raw/%m.profraw" ctest --test-dir build/coverage
python3 tools/ci/export_coverage.py --build-dir build/coverage --profile-dir build/coverage-raw \
  --output build/coverage-cpp.lcov --llvm-profdata llvm-profdata --llvm-cov llvm-cov
```

## Flaky tests

A flaky test is a defect, not noise. ADR-0021 allows no tolerated flake rate for blocking checks: preserve the first
failure and its diagnostics, and do not retry a gate until it passes.

If a test cannot be fixed at once, quarantine it:

1. Open an issue that names the owner, the reason, an expiry and what coverage is lost.
2. Register the test with `QUARANTINE <issue-number>`; this adds the `quarantine` label:

   ```cmake
   lux_add_test(TARGET umbra_flaky_unittests LABELS unit QUARANTINE 123)
   ```

   Quarantine covers a whole registration, so move the flaky cases into their own executable first.
3. Quarantined tests are excluded from the test presets and so no longer gate merges. CI runs them in a separate,
   non-blocking step and lists them with their issues in the job summary, so quarantine stays visible.
4. Remove `QUARANTINE` when the fix lands. Quarantine is not verified coverage: a quarantined case never counts toward
   a release claim, and quarantining a required case leaves its evidence gap open.

A quarantined test without an issue fails configuration.

## Where to go next

- [ADR-0021: testing strategy](adr/0021-testing-strategy.md)
- [Test assets and suites](../test/README.md)
- [Porting guide and conformance kit](architecture/porting-guide.md)
- [GoogleTest primer](https://google.github.io/googletest/primer.html)
- [Test sizes](https://testing.googleblog.com/2010/12/test-sizes.html)
