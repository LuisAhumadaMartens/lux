# Test assets and suites

The M0 skeleton registers `umbra_base_smoke_test` (a plain CTest executable),
`lux_installed_consumer` (install, configure, build and run a separate
consumer of the exported CMake package) and the `layering` tests with their
fixtures in `build/layering/` ([layering checks](../docs/architecture/layering.md)).
All run through the desktop workflow presets; see
[CONTRIBUTING.md](../CONTRIBUTING.md#building-the-desktop-skeleton).

- `umbra/base/` — unit tests for the threading primitives, status helpers and byte/bit readers (`umbra_base_unittests`) and `task_runner_benchmark`
  ([threading](../docs/architecture/threading.md)).
- `umbra/drm/` — deterministic fake-backed tests for key-system negotiation, manual session transitions, callback
  delivery and backend failures. These are contract unit tests, not ClearKey, platform-CDM or playback conformance.
- `antumbra/design_tokens/` — `design_tokens_test` checks sample tokens with `static_assert`, contexts and
  runtime overrides; `design_tokens_golden` (label `design_tokens`) compares every C++ token value in every
  context with the sources ([generated outputs](../design/README.md#generated-outputs)).
- `umbra/source/` — unit tests for URLs, the scheme registry and resolver, source-type sniffing and detection, and the
  buffered reader and cancellable reads over a fake data source (`umbra_source_unittests`)
  ([data sources](../docs/architecture/data-sources.md)).
- `penumbra_interface/` — the in-memory fake port, including a scripted HTTP transport and stream providers, with the
  contract tests (`penumbra_port_test`; [port contract](../docs/architecture/port-contract.md)).
- `api_conformance/` — the [API conformance suite](api_conformance/README.md): web-platform-tests media cases ported to
  GoogleTest against the fake port, recorded event traces with a comparator, and `wpt-index.md`, which maps every WPT
  case to adopted, adapted, deviation, not-applicable or deferred (label `api_conformance`).
- `sanitizers/` — opt-in ASan/UBSan and TSan canary executables. The CI runner
  expects each canary process to fail with its specific sanitizer diagnostic
  and uploads that output as evidence; normal builds leave them disabled. The
  `asan.supp` is empty and any future suppression entry must cite an issue. `tsan.supp` suppresses reports inside Mesa's
  lavapipe driver and its LLVM JIT, which are not instrumented and report their internal mutex reuse and lock order,
  and applies only to the `golden` tests (#68).
- `build/fake_clock_sleeps/` — fixture proving that `fake_clock_sleep_lint` rejects a real sleep in a fake-clock
  test. `tools/testing/check_fake_clock_sleeps_test.py` covers POSIX and multiline calls, transitive fixture
  headers and include cycles.
- `build/public_header_abseil*` — installed consumer rejection fixtures for `.h`, `.hpp`, `.hh` and `.hxx`.
- `consumer/examples/` — C++ API reference examples. The installed consumer builds each file against the
  installed package at exactly C++20 and runs it as a test; the reference includes them whole
  ([C++ API reference](../CONTRIBUTING.md#c-api-reference)).
- `conformance/` — the [conformance asset manifest](conformance/README.md): downloadable, generated
  and remote test streams with provenance, licence evidence, checksums and expected behaviour, fetched and
  verified by `tools/conformance/assets.py`. Third-party works are credited on the
  [conformance attribution page](conformance/ATTRIBUTION.md).
- `av_sync/` — the capture JSON fixture, format guide and real-playback integration check for the A/V
  synchronisation analyser in `tools/av_sync/`; relevant pull requests and pushes run a short Linux smoke check,
  while the full Linux/macOS container and rate matrix runs weekly and on manual dispatch.
- `penumbra_conformance/` — the test-only Penumbra [port conformance kit](../docs/architecture/porting-guide.md):
  parameterised GoogleTest suites, capability-gated skips and a JSON report that every port instantiates with its
  factory. `penumbra_interface/` runs it against the fake port and against deliberately broken fakes.
- `penumbra_desktop/` — the desktop video output: conversion maths and geometry tests, and the `golden`-labelled
  readback tests that render through SDL_GPU on Metal or Mesa lavapipe
  ([desktop video output](../docs/architecture/desktop-video.md)); and the desktop audio sink: the real-time renderer,
  the position estimate and the SDL sink against SDL's `disk` and `dummy` drivers, with no device
  (`penumbra_desktop_audio_test`; [desktop audio output](../docs/architecture/desktop-audio.md)).
- `golden/` — reference frames for rendering and text-track tests.
- `fuzz/` — libFuzzer targets for every parser of untrusted input, their seed corpora, regression inputs
  and dictionaries, registered with `lux_add_fuzz_target`. Each corpus replays in `ctest` on every
  preset (`fuzz_replay.*`); the `fuzz` preset adds the libFuzzer smoke runs and opt-in canaries
  ([fuzz targets](fuzz/README.md)).

Every test carries exactly one kind label (`unit`, `integration`, `conformance`, `golden`, `benchmark`, `fuzz` or
`sanitizer_canary`); `ctest -L '^unit$'` runs only unit tests. `cmake/LuxTesting.cmake` applies the labels and
`tools/testing/check_test_labels.py` checks them in CI. The [testing guide](../docs/testing.md) explains the labels,
`lux_add_test` and the flaky-test policy.

Large media is referenced by URL or generated by committed scripts, never committed. The testing strategy is
[ADR-0021](../docs/adr/0021-testing-strategy.md).
