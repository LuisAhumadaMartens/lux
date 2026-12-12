# How we work

Lux is planned and built in the open. This page explains how an idea becomes a decision, and a decision
becomes code.

## The flow

```mermaid
flowchart LR
  Q["Open question"] --> D["Definition issue<br/>type:definition"]
  D -->|debate in comments| R["Recommendation converges"]
  R --> A["ADR pull request<br/>docs/adr/NNNN-*.md"]
  A -->|merged| C["Definition closed<br/>(links ADR)"]
  C -->|unblocks| I["Implementation issues<br/>(sub-issues of an epic)"]
  I --> P["Pull requests"]
```

## Definitions

A **definition** is an open design question that is hard to reverse, crosses layers, or is user-visible. Each
definition issue:

- is titled `[D-NN] Topic` and labelled `type:definition` + `status:needs-discussion`;
- states **context**, **options**, **trade-offs**, a **recommendation**, and the **questions to settle**;
- is debated in comments until a decision is reached;
- closes when its ADR is merged, linking to it.

Implementation issues that depend on a definition are **blocked by** it, so the board shows what can start.

## Architecture Decision Records

ADRs live in [`docs/adr/`](adr/) and follow [`0000-template.md`](adr/0000-template.md). They are numbered,
immutable once accepted, and superseded (never edited) when a decision changes. See
[ADR-0001](adr/0001-record-architecture-decisions.md).

## Milestones, epics and issues

| Level | GitHub object | Example |
|-------|---------------|---------|
| Milestone | Milestone `M1 · First Light` | A demoable increment with exit criteria |
| Epic | Issue `type:epic` | `[M1] Desktop playback pipeline` |
| Work item | Sub-issue `type:feature` / `type:task` | `MP4/fMP4 demuxer` |
| Decision | Issue `type:definition` | `[D-05] Demux strategy` |

Every work item has **scope**, **acceptance criteria**, a **definition of done** and **references**.

### Definition of done (all work items)

- Code follows the Google C++ Style Guide and passes clang-format, clang-tidy and CI on all affected platforms.
- Unit tests (and conformance/golden tests where relevant) cover the change; parsers have fuzz targets.
- Public behaviour is documented; settings are added to the schema, never hard-coded.
- No new dependency without a licence entry (ADR-0010).
- Performance budgets are not regressed.

## Labels

| Prefix | Values | Purpose |
|--------|--------|---------|
| `type:` | `definition`, `epic`, `feature`, `task`, `bug`, `docs`, `research`, `chore` | What kind of issue |
| `layer:` | `umbra`, `penumbra`, `antumbra` | Which architectural layer |
| `area:` | `pipeline`, `network`, `hls`, `dash`, `abr`, `demux`, `decode`, `render`, `audio`, `text`, `ads`, `drm`, `ui`, `design`, `settings`, `api`, `build`, `ci`, `perf`, `testing`, `docs` | Functional area |
| `platform:` | `desktop`, `web`, `android`, `google-tv`, `ios`, `tvos` | Platform-specific work |
| `priority:` | `p0`, `p1`, `p2` | Must / should / could within its milestone |
| `status:` | `needs-discussion`, `blocked` | Workflow state not captured by the board |

GitHub's `good first issue`, `help wanted`, `duplicate` and `wontfix` are kept as well. Labels are declared in
[`.github/labels.yml`](../.github/labels.yml) and milestones are generated from the sections of
[`roadmap.md`](roadmap.md); both are applied with
[`scripts/github/sync_repo_metadata.py`](../scripts/github/sync_repo_metadata.py), so the repository never
drifts from the documents.

## The board

The **Lux Roadmap** GitHub Project tracks every issue with the fields *Status* (Backlog → Defining → Ready →
In progress → In review → Done), *Milestone*, *Layer*, *Platform*, *Priority* and *Size*, and has views for the
board, the roadmap by milestone, the definitions queue, and work by platform.

## Continuous integration

Pull requests against any branch run change classification, workflow lint, settings, compatibility and
conformance manifest checks and `ci-ok`. The changed paths select C++ formatting, the
three design token checks, documentation prose and the site build. Apply `full-ci` to run both native licence
inventories and the remote conformance probe, and to enable the builds, clang-tidy, sanitizers, libFuzzer,
A/V smoke and the C++ API reference for the affected paths.

Opening, reopening, labelling or pushing commits to a pull request starts CI and CodeQL change classification.
CodeQL analysis runs only on trusted `main` revisions. Editing a pull request description does not restart
either workflow. Each workflow cancels superseded runs for the same pull request. Pushes to `main` always
select the full suite. Each workflow lets its active `main` run finish and keeps only the newest push pending.
Weekly and manual runs select the full suite and have separate groups for each run. The CI schedule runs on
Thursdays at 02:13 UTC. See the [CI workflow](../.github/workflows/ci.yml).

The Apple packages workflow ([`apple.yml`](../.github/workflows/apple.yml)) and the dependency security scan
([`dependency-scan.yml`](../.github/workflows/dependency-scan.yml)) follow the same queue policy as CI and CodeQL:
one group for each pull request that cancels superseded runs, one group for `main` that finishes the active run and
keeps only the newest push pending, and a separate group for every scheduled or manual run. A
pull request starts the Apple macOS jobs only when it carries `full-ci` or changes an Apple-specific path
(`.github/workflows/apple.yml`, `tools/apple/`, `penumbra/apple/`, `antumbra/generated/apple/`,
`antumbra/generated/*.swift`, `docs/api/swift/` or `docs/architecture/apple-packaging.md`).
Changes to shared engine paths (`umbra/`, `cmake/`, `penumbra/interface/`, `CMakeLists.txt`,
`CMakePresets.json` and `vcpkg.json`) do not start them without the label, and adding `full-ci` does.
Pushes to `main`, the schedule and manual runs run every job. The `apple-ok` job fails if a job that ran failed or was
cancelled and passes when the gate skipped the macOS jobs; helper tests require every workflow that runs on `push` or
`pull_request` to declare this policy. The dependency scan runs on a pull request only with `full-ci`, and
workflow edits start it only when they change `dependency-scan.yml`; the daily and weekly schedules remain.

The Web MSE conformance workflow ([`web-conformance.yml`](../.github/workflows/web-conformance.yml)) builds the
WebAssembly engine on macOS and plays the [MSE conformance streams](architecture/web-port.md#tests) in Chromium,
Google Chrome, Microsoft Edge, Firefox, and WebKit. The desktop job logs the browser versions and uploads
Playwright traces with screenshots and DOM snapshots when a stream fails. The desktop job runs on
pull requests and pushes to `main` that match the workflow's path filters, nightly at 03:41 UTC, and
on manual dispatch. A Linux job downloads the engine and plays the same streams in Chrome on an
Android emulator. On pull requests, the Android job also requires the `full-ci` label.

[ADR-0021](adr/0021-testing-strategy.md) defines the testing strategy and the merge/release evidence
boundary. The table below describes implemented jobs, not its staged future gates. Missing assets,
calibrated thresholds or real-device/output results remain explicit evidence gaps, not passing checks.

| Job | What it does |
|-----|--------------|
| **Classify changes** | Lists the changed paths and decides whether the C++ matrix and the documentation site checks are needed ([`tools/ci/classify_changes.py`](../tools/ci/classify_changes.py)). |
| **Lint workflows** | Runs actionlint 1.7.12 (checksum-verified download), CI helper regression tests and YAML-based action pin checks ([`tools/ci/check_action_pins.py`](../tools/ci/check_action_pins.py)). |
| **Check C++ formatting** | Runs the pinned `scripts/format --check` over owned sources and prints diffs on failure. |
| **Check C++ lint and feature policy** | Builds `debug` with pinned Linux Clang, runs clang-tidy over every owned translation unit with `WarningsAsErrors: '*'`, and enforces the ADR-0013 feature policy. |
| **Build the C++ API reference** | Installs the pinned Doxygen 1.18.0 (checksum-verified download), proves with fixtures that undocumented and stale symbols fail, builds the reference from the installed headers and the `docs/api/cpp/` sidecars with every warning fatal, and uploads the HTML as the `cpp-api-reference` artefact. See [C++ API reference](../CONTRIBUTING.md#c-api-reference). |
| **Validate settings** | Runs the stdlib-only TOML validator, base-revision compatibility checks, validator unit tests and deterministic parser fuzz smoke; always contributes to `ci-ok`. See [`settings/README.md`](../settings/README.md#validation). |
| **Validate compatibility matrix** | Validates the matrix data, tier rules and evidence for supported cells, runs generator regression tests and checks the generated documentation and release-testing input for drift. See [`tools/compatibility/`](../tools/compatibility/). |
| **Validate conformance manifest** | Validates the conformance manifest with the stdlib-only checker, rejects a stale attribution page, runs the parser and fetcher unit tests (local HTTP fixture, PyYAML parity required) and generates and verifies the synthetic clips offline; always contributes to `ci-ok`. See [`test/conformance/README.md`](../test/conformance/README.md#continuous-integration). |
| **A/V synchronisation smoke check** | On labelled pull requests, runs for changes to the analyser, fixtures or CI workflow. One Linux job tests the analyser, generates and probes one short clip per container, captures a short MP4 through the headless desktop player, enforces the measured tolerance and uploads its JSON/SVG report. The change classifier and `ci-ok` require success for relevant changes and accept a skip otherwise. |
| **A/V synchronisation full matrix** | In `av-sync-full.yml`, runs weekly with manual dispatch available. Linux and macOS generate and probe ten-minute MP4, MPEG-TS and WebM variants at all required frame and audio rates. Each job enforces the timing tolerance on an eight-second clip and the ten-minute, 25 fps, 48 kHz variant played through the desktop capture sinks. The workflow uploads JSON and SVG reports. See [`test/av_sync/README.md`](../test/av_sync/README.md). |
| **Playback evidence tests** | On scheduled and manually dispatched runs, the Linux GCC and macOS build jobs play stamped clips headlessly and check each evidence log. The jobs upload the logs and reports. See the [conformance README](../test/conformance/README.md#evidence-tests). |
| **Apple HLS playback** | In `apple-hls.yml`, runs weekly and on manual dispatch: a Linux job builds the headless player and plays every variant of Apple's advanced MPEG-TS and fragmented MP4 examples for 7 s, checking the evidence log. It is not part of `ci-ok`. See [`test/conformance/README.md`](../test/conformance/README.md#apple-hls-examples). |
| **Probe remote conformance vectors** | Probes the remote HLS/DASH vectors and every download source, then fetches and verifies the small downloads. A failed or cancelled probe fails `ci-ok` on a full run. |
| **Linux x64 GCC 15**, **Linux x64 Clang 21**, **macOS arm64 Xcode 26.6** | Configure, build and test the `debug` and `release` presets, including the layering, C++ feature probe, installed-consumer, vcpkg manifest and fuzz corpus replay tests. |
| **Linux x64 Clang 21 ASan/UBSan**, **Linux x64 Clang 21 TSan**, **macOS arm64 Xcode 26.6 ASan/UBSan** | Run the complete CTest suite under each applicable sanitizer, verify instrumentation in Lux compile commands and dependency archives, and preserve the output of deliberately failing opt-in canaries. |
| **Linux x64 Clang 21 libFuzzer smoke** | Builds the `fuzz` preset with the pinned Clang, libFuzzer and ASan/UBSan-instrumented dependencies, replays every corpus and runs every registered fuzz target with the fixed `-runs`, `-seed`, `-rss_limit_mb` and `-timeout` budget. It publishes per-target text-parser coverage reports and container-parser coverage, then proves with opt-in canaries that a crash, a leak, running out of memory and a timeout each fail the run and keep a reproducer. The `fuzz-reports` artefact contains logs, statistics, reproducers and coverage reports. See [fuzz targets](../test/fuzz/README.md). |
| **Windows x64 clang-cl 21 MSVC STL** | Installs the manifest's desktop and test dependencies for the `x64-windows-clang` overlay triplet, then configures, builds and tests the engine (Umbra and the Penumbra interface, no port) with the `windows-debug` and `windows-release` presets, including the layering, C++ feature probe, installed-consumer and vcpkg manifest tests. Target dependencies and `tools/cxx-probe` use clang-cl with the MSVC STL. The job publishes the probe matrix and JUnit reports as `reports-windows-clang-cl`. Sanitizers are not run on Windows yet. |

| **Check documentation prose** | Runs `typos` (`en-gb`) over every Markdown file and Vale with the Google style over changed Markdown; Vale's error-level rules block. See [CONTRIBUTING.md](../CONTRIBUTING.md#documentation-site). |
| **Documentation site** | Calls [`.github/workflows/pages.yml`](../.github/workflows/pages.yml): builds the Starlight site with warnings as errors, assembles the Pages artefact and checks internal links and anchors with lychee. A separate job deploys on `main`. |
| **WebAssembly** | On Linux only, changes to CMake, presets, settings schemas or web loader inputs configure, build and run the `wasm-debug`, `wasm-release` and `wasm-threaded` presets with pinned Emscripten and Node.js, then run the Chromium isolation-aware loader smoke test. |
| **ci-ok** | Checks the result of every job in `ci.yml` against the event, label and changed paths. |

The Windows job remains active but its failure is temporarily non-blocking for
`ci-ok` on pushes to main while the compiler and STL floor conflict is resolved
in [#608](https://github.com/LuisAhumadaMartens/lux/issues/608). Cancellation
or an unexpected skip still fails the gate.

On labelled pull requests the A/V smoke check follows the classifier's `av_sync` output for changes to
`tools/av_sync/**`, `test/av_sync/**`, the classifier and the two A/V workflows.
The scheduled/manual full matrix is a separate workflow, so it does not start
with every pull request or push.

The classify job also checks the committed error catalogue and its generator
tests with Python 3.11+, including documentation-only changes. This prevents
catalogue/SDK/reference drift from escaping the C++ path filter.

**Required check.** `ci-ok` runs even when a dependency fails or is skipped. It requires each selected
job to succeed and each unselected job to report a skip. A failure, cancellation or missing classifier
decision fails the check. The coordinator merge gate must require it. Maintainers can also add it to the
`main` ruleset.

Linux ASan enables leak detection. Apple's ASan runtime reports that
`detect_leaks` is unsupported, so that option is omitted on macOS.

**Pull request path filters (ADR-0012).** A labelled pull request skips the C++ matrix when every changed path is documentation, including `docs/**`
except `docs/cpp-features.md` (the C++ probes read it), top-level `*.md`, any `README.md`, `.github/ISSUE_TEMPLATE/**`,
`.github/pull_request_template.md`, `.github/labels.yml`, `.github/CODEOWNERS`, `LICENSE`, `NOTICE`, the site
project `tools/site/**` and the prose-check configuration (`.typos.toml`, `.typos-adr.toml`, `.vale.ini`,
`tools/vale/**`). The
documentation site and prose jobs run when any changed path is Markdown, `docs/**`, `tools/site/**`, prose-check
configuration, a public header under a layer's `include/` directory, `settings/**`, `.github/workflows/**` or
`tools/ci/**` ([ADR-0022](adr/0022-documentation-site-and-api-reference.md)). An empty or unavailable diff selects every path category. Pull requests compare against their
base branch. Renames classify both the deleted and added paths;
NUL-delimited Git output preserves literal Unicode, tab and newline filenames.

The classifier separately decides whether the **C++ API reference** job runs: for changes to `docs/api/**`, an `include/` directory under `umbra/` or `penumbra/`, `test/consumer/examples/**`, `tools/cpp-reference/**`, `errors/**`, `tools/errors/**` or the CI workflow, and, failing closed, for an empty diff or an event without a comparable base. On a labelled pull request, a change to the sidecars alone skips the C++ matrix but still builds the reference. `ci-ok` requires the job to succeed when it is needed and to be skipped otherwise.

Every pull request builds the WebAssembly release bundles and publishes size and startup reports against its
base. `ci-ok` requires the job to succeed, including the bundle size gate. On pull requests with `full-ci`, the
job also runs the Wasm test suites when the fail-closed `wasm` classifier selects the changes. Its inputs include
CMake files and presets, the vcpkg manifest, Umbra code, the Penumbra interface and web port code, error
catalogues, settings schemas, Wasm tools, the web loader and its smoke tests, and CI workflow changes. The
[web build guide](architecture/web-build.md) describes the reports.

**Toolchains.** Runners are named explicitly, never `*-latest`. Linux uses `ubuntu-26.04` with `g++-15` and
`clang++-21` (libstdc++ 15) plus `nasm` for the x64 FFmpeg and dav1d builds. macOS uses `macos-26` (arm64) with
`DEVELOPER_DIR=/Applications/Xcode_26.6.app/Contents/Developer`, the ADR-0013 Xcode floor. Each job prints its
compiler, CMake, Ninja and runner image versions and publishes its C++ feature probe matrix in the job summary and
in the `reports-<leg>` artefact, together with the JUnit reports. The matrix describes that runner's toolchain only;
[`docs/cpp-features.md`](cpp-features.md) decides what is allowed.

**vcpkg.** Each job checks out `microsoft/vcpkg` at a fixed commit verified against the manifest's
`builtin-baseline`, bootstraps it, and uses the `files` binary cache stored with `actions/cache`. The cache
key combines the leg, triplet, the fixed baseline and a hash of
`vcpkg.json` and the overlay triplets. Sanitizer triplets are distinct from the ordinary build triplets and from
each other; their cache keys cannot reuse unsanitized or differently instrumented binaries. Partial matches
remain scoped to the same sanitizer leg, and vcpkg reuses or rebuilds packages by ABI hash. The fuzz smoke
uses the `x64-linux-asan` triplet without the desktop port, under its own `vcpkg-v2-fuzz-` cache key. The cache is saved
right after the first configure, so a later test failure does not discard a cold build.

**Other rules.** Default token permissions are `contents: read`, checkouts do not persist credentials, superseded
pull request runs are cancelled, and every job has a timeout. Only the main-only deploy jobs in CI and the
manual Pages deployment workflow request `pages: write` and `id-token: write`; the reusable site build has
only read permissions.

**Pinned actions.** Every action is pinned to a full commit SHA. Workflow files carry no comments and this page
does not repeat the pins, so neither can go stale: the release behind a pin is recorded in the pull request that
set it, in Dependabot's title and description or in the author's description for a manual change. To resolve a
pin, `git log -S <sha> -- .github/workflows` finds the commit, and so the pull request, that introduced it, and
`gh api repos/<owner>/<repo>/tags --paginate --jq '.[] | select(.commit.sha == "<sha>") | .name'` lists the
upstream tags that point at it.

| Action | Used for |
|--------|----------|
| `actions/checkout` | Checking out Lux, and vcpkg at the manifest baseline, in CI and CodeQL. |
| `actions/cache/restore`, `actions/cache/save` | The vcpkg binary cache: CI restores and saves it; CodeQL only restores it. |
| `actions/upload-artifact` | Build, probe and sanitizer reports from the CI matrix. |
| `github/codeql-action/init`, `github/codeql-action/analyze` | CodeQL code scanning. |

actionlint is a release binary rather than an action. Its version and SHA-256 are set in the **Lint workflows**
job's environment (`ACTIONLINT_VERSION`, `ACTIONLINT_SHA256`), and Dependabot does not update it.

Doxygen is likewise a release binary: its version and SHA-256 are set in
[`tools/cpp-reference/doxygen.py`](../tools/cpp-reference/doxygen.py), and Dependabot does not update it.

The pin checker parses YAML mapping keys with PyYAML 6.0.3 (MIT, CI-only), pinned in
[`tools/ci/requirements.txt`](../tools/ci/requirements.txt). It ignores names, comments and script scalar
text and unrelated `env`/`with` keys. It checks job and step action references (including composite action
steps), quoted/flow mappings, multiline values, anchors and merge keys, and fails on invalid YAML or
non-string action references. Remote actions and reusable workflows require a full commit SHA; Docker
actions require a SHA-256 digest; local actions are allowed. Dependency licensing is recorded in
[`THIRD_PARTY.md`](../THIRD_PARTY.md).

Run the focused checks locally in an isolated environment:

```sh
python3 -m venv .venv-ci
.venv-ci/bin/python -m pip install -r tools/ci/requirements.txt
.venv-ci/bin/python -m unittest discover -s tools/ci -p 'test_*.py'
.venv-ci/bin/python tools/ci/check_action_pins.py .github/workflows
actionlint
```

| Action | Version | Commit |
|--------|---------|--------|
| `actions/checkout` | v7.0.1 | `3d3c42e5aac5ba805825da76410c181273ba90b1` |
| `actions/cache/restore`, `actions/cache/save` | v6.1.0 | `55cc8345863c7cc4c66a329aec7e433d2d1c52a9` |
| `actions/upload-artifact` | v7.0.2 | `cf430e030ddbb5b0abf93d22962f4752f3646cd9` |
| actionlint (release binary) | 1.7.12 | SHA-256 `8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8` |
| `actions/setup-node` | v7.1.0 | `949feb2413d6458794dcd2491c4babbbce0c15c1` |
| `actions/upload-pages-artifact` | v5.0.0 | `fc324d3547104276b827a68afc52ff2a11cc49c9` |
| `actions/deploy-pages` | v5.0.1 | `368f82528645a54fb793d4d04e342629a3f51346` |
| `actions/download-artifact` | v8.0.2 | `9000827ccba6bdab643e8b6fd33ac0654aef8333` |
| Node.js (`tools/site/.nvmrc`) | 26.13.0 | Installed by `actions/setup-node` |
| pnpm (`pnpm-linux-x64` release) | 12.16.1 | SHA-256 `565ff81174a14f6f7bd5d84c1b17e51031a80230d370a1fe24be5d16bd02a825` |
| lychee (`x86_64-unknown-linux-gnu` release) | 0.24.2 | SHA-256 `1f4e0ef7f6554a6ed33dd7ac144fb2e1bbed98598e7af973042fc5cd43951c9a` |
| typos (`x86_64-unknown-linux-musl` release) | 1.51.1 | SHA-256 `93c301fd4120ff076e2cc2a6d6a61cab4a4bdb81899287c0938b452e56d1f454` |
| Vale (`Linux_64-bit` release) | 3.25.1 | SHA-256 `4bf5c5176b682b1da0830f471584d3494f1c2e27ee3029e1ad6f6661d4962182` |
| Vale Google style (`Google.zip`) | 0.7.1 | SHA-256 `4b67fca1f2a88595b2a578ab98bbf3017a23af677b04f93e862843f3ea1a9a0b` |

### Code scanning

[`.github/workflows/codeql.yml`](../.github/workflows/codeql.yml) runs CodeQL's advanced setup with the
`security-extended` query suite on every push to `main`, weekly on Monday at 03:41 UTC
and on demand from `main`. Pull requests do not run the privileged analysis jobs. Results appear under the repository's code scanning alerts. Default token
permissions are `contents: read`; only the two analysis jobs add `security-events: write` to upload results.

| Job | What it analyses |
|-----|------------------|
| **Analyze workflows** | The `actions` language: every workflow under `.github/workflows`, without a build. |
| **Analyze C++** | The `c-cpp` language, built manually on `ubuntu-26.04` with GCC 15. |

The C++ job configures the `debug` preset with `LUX_BUILD_UI=ON` before CodeQL starts tracing, so vcpkg
dependencies are installed (or built) untraced. It also sets `CMAKE_CXX_SCAN_FOR_MODULES=OFF`: CMake's C++20
module scanning adds `-fmodules-ts` and `-fdeps-format=p1689r5` to every compile, CodeQL does not support
modules, and with those flags its extractor rejects every translation unit. Lux uses no modules. It then builds every target under the tracer: Umbra, the Penumbra
interface, the desktop port, the UI skeleton, the unit tests and the benchmarks. The `debug` preset is used rather
than `core`, because `core` omits the desktop port and the tests. The build directory lies outside the analysed
source root `src`. The headers vcpkg installs there are not part of the repository, but CodeQL still extracts and
analyses them with each source that includes them. Sources that only CTest compiles
are not analysed: the C++ feature probes, the deliberately invalid build fixtures and the installed-consumer link
probe. The sanitizer canaries, which contain deliberate defects, and the Clang-only libFuzzer target are not built
either.

The job restores, but never saves, the **Linux x64 GCC 15** leg's vcpkg binary cache, computing the same key from
the same triplet, baseline and manifest. A cold cache only makes the job slower. Pushes to `main`, scheduled runs and
manual runs from `main` analyse C++.

#### Cache and checkout hardening

CodeQL's `actions/cache-poisoning` and `actions/untrusted-checkout` queries run against the workflows. Every
vcpkg binary cache is restored with `actions/cache/restore`. Only a push to `main` saves one, through
`actions/cache/save` guarded by `github.event_name == 'push' && github.ref == 'refs/heads/main'`, so a pull
request run can never create or overwrite an entry that `main` restores. Workflows use `pull_request`, never
`pull_request_target`, so a pull request runs with a read-only token and no secrets. Fixed checkout refs
cannot be redirected through a pull request's manifest, and cache keys use only static values, matrix values
and file hashes. The setup-node automatic package-manager cache is disabled.
CodeQL's TRAP and dependency caches are disabled as well.

### Dependency updates

[`.github/dependabot.yml`](../.github/dependabot.yml) checks for updates every Monday at 06:00 UTC. Each
ecosystem's updates are grouped into one pull request, labelled `type:chore` with `area:build` (vcpkg) or
`area:ci` (GitHub Actions). A seven-day cooldown keeps releases out of pull requests until they are a week old.

- **vcpkg** moves `builtin-baseline` to the full commit SHA of the newest vcpkg release tag. Dependabot cannot
  order an untagged baseline commit against release tags, so the configuration ignores tags dated on or before
  the current baseline commit (see [CONTRIBUTING](../CONTRIBUTING.md#dependencies-vcpkg) for raising that
  bound). Update the fixed workflow pins and cache key prefixes to match, apply `full-ci` to run the matrix
  and review the licence of every changed port before merging.
- **GitHub Actions** replaces each full-SHA pin with the full commit SHA of the action's newest release, so
  pins stay immutable and pass the pin check. The pull request's title and description name the releases, which
  is the record of each pin (see **Pinned actions** above).
