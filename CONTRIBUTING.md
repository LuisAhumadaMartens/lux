# Contributing to Lux

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](docs/adr/0041-releases-and-package-publication.md).

Thanks for your interest. Lux is designed in the open; contributions to the *design* are as welcome as
contributions to the code.

## Before you start

1. Read the [vision](docs/vision.md), the [architecture overview](docs/architecture/overview.md) and
   [how we work](docs/process.md).
2. Check the [board](https://github.com/users/LuisAhumadaMartens/projects) and the
   [open definitions](https://github.com/LuisAhumadaMartens/lux/issues?q=is%3Aopen+label%3Atype%3Adefinition).
   Work that is **blocked by** an open definition should not start until the definition is settled.

## Proposing a design change

Open a **Definition** issue (issue form) with context, options, trade-offs and your recommendation. Significant
changes are accepted only through an [ADR](docs/adr/).

## Reporting a bug

Use the **Bug** issue form. Include the source URL (or a minimal reproducible stream), platform, version, settings
diff and logs. Never post DRM licence URLs, tokens or ad unit credentials.

## Making a change

- Name development branches `<kind>/issue-<number>`, where `kind` is the issue's
  `type:` label (for example, `task/issue-37` or `feature/issue-20`).
- One logical change per pull request; link the issue it resolves.
- Follow the [Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html); run `clang-format` and
  `clang-tidy`.
- Do not add comments to Lux-owned source or build code; put documentation in Markdown. Preserve mandatory
  upstream legal notices and non-comment file directives.
- Respect the layer rule: **Umbra must not include platform headers**; ports never depend on each other. The
  [layering checks](docs/architecture/layering.md) enforce it; changing their allowlist needs a rationale.
- New options belong in the settings schema, never as hard-coded constants.
- New dependencies require a licence entry and must comply with [ADR-0010](docs/adr/0010-license-and-visibility.md).
- Add tests: unit tests always; conformance/golden tests for media behaviour; fuzz targets for parsers
  ([fuzz targets](test/fuzz/README.md)). The [testing guide](docs/testing.md) covers the kinds, the CTest labels
  (register new tests with `lux_add_test`) and the flaky-test policy.
- Commit messages: imperative mood, ≤ 72-character subject, body explains *why*.

### Continuous integration

Pull requests run change classification, workflow lint, settings, compatibility and conformance manifest checks,
WebAssembly size and startup reporting, and the aggregate check `ci-ok`. The changed paths select C++ formatting,
design token checks, documentation prose and the site build.
Editing the pull request description does not restart CI.

Apply the `full-ci` label to run the native licence inventories and remote conformance probe. It also enables
clang-tidy, the platform builds, sanitizers, libFuzzer, WebAssembly conformance, A/V synchronisation, the C++ API reference
for the affected paths. Every push to `main` selects the full suite and CodeQL analysis, including for
documentation changes. See the [CI job descriptions](docs/process.md#continuous-integration).

The Apple packages workflow and the dependency security scan use the scarce macOS runners, so a pull request
starts their macOS jobs only with the `full-ci` label. The Apple packages workflow also starts them when the
pull request changes an Apple-specific path: its workflow file, `tools/apple/`, `penumbra/apple/`,
`antumbra/generated/apple/`, the generated Swift sources, `docs/api/swift/` or the Apple packaging page.
A pull request that changes only shared engine paths such as `umbra/`, `cmake/` or `penumbra/interface/`
does not start them by default. Every workflow that runs on pushes or pull requests cancels superseded
pull request runs, so a new push replaces the previous run. Workflow edits start the dependency scan only
when they change `dependency-scan.yml`; the scheduled scans still catch new advisories.

## Building the desktop skeleton

Prerequisites for macOS arm64 and Ubuntu LTS:

- A C++23 toolchain at or above the [ADR-0013](docs/adr/0013-cpp-language-standard.md)
  floors, each a compiler paired with its standard library: Xcode 26.6 or newer
  (or the matching Command Line Tools) on macOS; GCC 15 with libstdc++ 15, or
  Clang 21 with libstdc++ 15 or libc++ 21, on Linux.
- CMake **4.4 or newer** (preset schema version 8) and Ninja.
- Git and a bootstrapped vcpkg checkout. Set `VCPKG_ROOT` to its absolute path;
  presets load `$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake`.
- Python 3 (standard library only) for the layering tests; configuration fails
  without it unless `LUX_BUILD_TESTS=OFF`.

On Ubuntu 26.04 LTS, install GCC 15 and the packages that vcpkg's FFmpeg and SDL3 builds need:

```sh
sudo apt-get update
sudo apt-get install -y --no-install-recommends build-essential gcc-15 g++-15 ninja-build git curl \
  zip unzip tar pkg-config python3 nasm autoconf autoconf-archive automake libtool \
  libx11-dev libxext-dev libxrandr-dev libwayland-dev wayland-protocols \
  libxkbcommon-dev libegl1-mesa-dev
```

Set `CC=gcc-15` and `CXX=g++-15` before configuring if `gcc` is not GCC 15. Install CMake 4.4 or newer from
[cmake.org](https://cmake.org/download/) if your package manager does not provide it. Add `clang` for Clang and
`libc++-dev` for libc++.
Ubuntu 24.04's default GCC 13 and Clang 18 are below the floors, and an upgraded Clang alone is not enough there
because libstdc++ 13 stays below the library floor. On macOS install Xcode or the Command Line Tools, CMake, Ninja
and `pkg-config` (for example, via Homebrew). vcpkg's FFmpeg port uses the host `pkg-config` on both systems; it does
not download one.

Prepare vcpkg outside this repository:

```sh
git clone https://github.com/microsoft/vcpkg.git ../vcpkg
../vcpkg/bootstrap-vcpkg.sh -disableMetrics
export VCPKG_ROOT="$(cd ../vcpkg && pwd)"
```

The checkout needs the history that contains the pinned baseline; a full clone
has it. The first configure of each build directory builds the dependencies; set
`VCPKG_DEFAULT_BINARY_CACHE` to reuse them across build directories and checkouts.

### Dependencies (vcpkg)

Third-party dependencies are declared only in [`vcpkg.json`](vcpkg.json), in
manifest mode, at the full-SHA `builtin-baseline`. The presets install them
during configure into `build/<preset>/vcpkg_installed`. Features keep the
portable core free of media libraries:

| vcpkg feature | Selected when | Dependencies |
|---------------|---------------|--------------|
| (core) | always | Abseil, SheenBidi, libunibreak |
| `tests` | `LUX_BUILD_TESTS=ON` | GoogleTest, Google Benchmark |
| `desktop` | `LUX_PORT=desktop` | dav1d, FFmpeg (`avcodec`, `avformat`, `swresample`; default features off), SDL3 (default features off) |

`CMakeLists.txt` selects the features from those options before `project()`, so
the presets do not set `VCPKG_MANIFEST_FEATURES`. The `core` workflow
(`LUX_PORT=none`, tests off) installs only the core dependencies and builds
Umbra and the Penumbra interface, proving they do not need desktop media
libraries. SheenBidi and libunibreak are core dependencies because Umbra owns
portable bidirectional analysis and line breaking under ADR-0035.

Overlay triplets in [`cmake/triplets/`](cmake/triplets/) (`arm64-osx`,
`x64-osx`, `arm64-linux`, `x64-linux`) keep vcpkg's default static linkage but
build FFmpeg as shared libraries, as [ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md)
requires. `ffmpeg_license_test` checks that each FFmpeg library is loaded from
its own shared object and reports `LGPL version 2.1 or later`. The stock FFmpeg
port is for local development only; the narrowed distributable build is #85's.
SDL3 backends and other features are selected by the tasks that use them (D-19).

To add a dependency:

1. Confirm its licence class and platform conditions under ADR-0014; conditional
   and unknown licences need a recorded review before use.
2. Add it to the narrowest feature that needs it in `vcpkg.json`, keeping
   `"default-features": false` unless the defaults are reviewed, and keep the file
   in `vcpkg format-manifest` layout.
3. Find and link it through its CMake package; never from Umbra if it is
   platform-specific.
4. Record it in the third-party inventory (#40).

The licence job regenerates and checks the dependency closure for the native CI
inputs `x64-linux` and `arm64-osx`, with `desktop` and `tests` selected and the
core dependencies always present. The overlay triplets `x64-osx` and
`arm64-linux` are not currently CI inventory inputs; a successful run on one
triplet does not establish coverage for them. The generator reads each
installed port's SPDX 2.3 `licenseConcluded` and copyright file, resolves
ownership through vcpkg's installed graph, classifies build dependencies from
the pinned port manifests' `host` fields, includes the port's declared purpose
and measures linkage from installed library files.

To regenerate one supported triplet after checking out the exact vcpkg
`builtin-baseline`, install its graph and run the matching command:

```sh
VCPKG_ROOT=build/tools/vcpkg
"$VCPKG_ROOT/vcpkg" install --triplet=arm64-osx --overlay-triplets=cmake/triplets \
  --x-feature=desktop --x-feature=tests --x-no-default-features \
  --x-install-root=build/licence
python3 tools/ci/third_party.py generate --triplet arm64-osx \
  --installed-root build/licence --vcpkg-root "$VCPKG_ROOT" \
  --manifest vcpkg.json --policy tools/ci/licence_policy.json \
  --output THIRD_PARTY.md --feature desktop --feature tests
```

Use `--triplet x64-linux` for the Linux input. The policy is in
[`tools/ci/licence_policy.json`](tools/ci/licence_policy.json); exceptions are
exact-version, triplet, feature, expression and linkage records backed by
evidence. The generator reports missing package-level license metadata and
does not infer an SPDX expression from the `licenseDeclared` field or from
copyright text.

A dependency that only runs on the build host and is never linked into or
distributed with Lux can be recorded with this classification:

```json
{"classification": "build-time host tool, not distributed"}
```

Such an exception must have the `build` role only and record `reviewer`,
`reviewed_on` (an ISO date), `decision`, `obligations` and the SHA-256 of the
installed copyright file in `copyright_sha256`. Its
`licence_texts` map each `LicenseRef-` identifier used in `resolved_expression`
to the upstream licence `text`, its https `source` and the `sha256` of that
text; the check requires the text to appear verbatim in the installed
copyright file. Those identifiers pass only inside that exception, and denied
identifiers still fail. Document the review in `THIRD_PARTY.md`, as for
`pkgconf`.

To bump the baseline, set `builtin-baseline` to a full vcpkg commit SHA, rebuild
every preset and re-run the licence review for any changed port. Dependabot
proposes these bumps ([dependency updates](docs/process.md#dependency-updates)):
its pull request moves `builtin-baseline` to the full commit SHA of a newer vcpkg
release tag. Update the fixed vcpkg checkout refs, baseline verification commands and cache key prefixes in
the CI, CodeQL, Apple and A/V workflows to the same SHA in that pull request.
Apply `full-ci` to run the matrix, which rebuilds the `debug`, `release`,
`asan` and `tsan` presets from the new baseline. CI does not run the `core`
workflow, so build it locally (`cmake --workflow --preset core`) before merging.
Also complete the licence review of every changed port in the same pull request. Dependabot orders release tags only and cannot place an
untagged baseline commit among them, so
[`.github/dependabot.yml`](.github/dependabot.yml) ignores tags dated on or before
the current baseline commit. A manual bump to a commit that is not a release tag
must raise that bound to the commit's date in the same pull request; otherwise
Dependabot proposes moving back to the latest, older tag.
`overrides` are rejected until a recorded rationale exists.
`vcpkg_manifest_pinning_test` (`cmake -P cmake/check_vcpkg_manifest.cmake`)
enforces this: a full-SHA baseline, no overrides, registries only of kind
`builtin` or `git` with full-SHA baselines, overlay paths inside the
repository, and FFmpeg only with default features off and features from
`avcodec`, `avformat` and `swresample`.

```sh
cmake --list-presets
cmake --workflow --preset debug
cmake --workflow --preset release
cmake --workflow --preset asan
cmake --workflow --preset tsan
cmake --workflow --preset core
```

### Building the web engine with Emscripten

The web presets use the Emscripten version in [`cmake/emsdk-version.txt`](cmake/emsdk-version.txt) and the
vcpkg community `wasm32-emscripten` triplet. Install that SDK outside the repository, then activate it for the
shell before configuring:

```sh
export EMSDK="${EMSDK:-$HOME/.cache/lux/emsdk}"
git clone https://github.com/emscripten-core/emsdk.git "$EMSDK"
"$EMSDK/emsdk" install "$(cat cmake/emsdk-version.txt)"
"$EMSDK/emsdk" activate "$(cat cmake/emsdk-version.txt)"
source "$EMSDK/emsdk_env.sh"
export VCPKG_ROOT="/absolute/path/to/vcpkg"
```

The presets build only Umbra and its Penumbra interface, with no desktop port. `wasm-release` is the
single-threaded build and runs on pages without cross-origin isolation. `wasm-threaded` enables pthreads with a
four-worker pool and requires both `crossOriginIsolated` and `SharedArrayBuffer`. Both use SIMD, ES module output,
memory growth, 64 MiB initial memory and a 512 MiB maximum. The ADR-0037 device experiment must validate these
initial memory limits on a phone and a TV before release; the ADR does not yet set heap ceilings. `engine.threading`
selects `auto`, `single` or `threaded`; unavailable threading falls back to the single-threaded build.
`engine.use_worker` defaults to true and can select a main-thread host for restricted webviews.

`wasm-debug` and `wasm-release` are the single-threaded presets; `wasm-threaded` is the threaded preset. Each
configures a Node.js cross-compiling emulator and runs the Umbra base smoke test through CTest:

```sh
cmake --workflow --preset wasm-debug
cmake --workflow --preset wasm-release
cmake --workflow --preset wasm-threaded
```

The loader selects one artefact before loading it. Its Chromium smoke test serves pages with and without
COOP/COEP headers and verifies the selected build. It is run with the locked site dependencies and a headless
Chromium installation:

```sh
cd tools/site
pnpm install --frozen-lockfile
pnpm exec playwright install --only-shell chromium
node scripts/wasm-loader.unit.test.mjs
node scripts/wasm-loader.test.mjs
```

The browser smoke test checks the loader contract only. It does not represent the full ADR-0037 isolation and IMA
experiment, which needs desktop browser versions, iPhone and iPad Safari, an Android phone and a TV browser.

For fully instrumented local dependencies, select the matching sanitizer
overlay triplet at configure time, as the CI sanitizer jobs do:

```sh
cmake --preset asan -DVCPKG_TARGET_TRIPLET=arm64-osx-asan
cmake --preset asan -DVCPKG_TARGET_TRIPLET=x64-linux-asan
cmake --preset tsan -DVCPKG_TARGET_TRIPLET=x64-linux-tsan
```

All four desktop presets use Ninja, have separate `build/<preset>/` directories and
produce `compile_commands.json`. ASan also enables UBSan; TSan is separate.
ASan/UBSan builds use `-fno-sanitize-recover=undefined` and
`-fno-omit-frame-pointer`, so a UBSan finding aborts the test instead of only
printing a diagnostic. The `asan` and `tsan` CI legs use distinct overlay
triplets and vcpkg cache identities, so Abseil, GoogleTest, Google Benchmark
and their transitive dependencies are built with matching instrumentation.
`LUX_SANITIZER_CANARIES` defaults to `OFF`; CI enables it only after the
normal sanitizer build and suite, then checks that heap-buffer-overflow and
signed-overflow canaries trigger ASan/UBSan and a two-thread data race triggers
TSan. These are isolated test executables and are never built in normal presets.
The presets are visible only on Darwin and Linux. Sanitizer execution depends on
the host's compiler/runtime support. On macOS they set `CMAKE_OSX_SYSROOT=macosx`
so the compiler searches only the SDK: without an explicit sysroot, Apple Clang
searches `/usr/local/include` before the `-isystem` directories of vcpkg packages,
and headers from an Intel Homebrew prefix (for example an older Abseil or FFmpeg)
would silently replace the pinned ones.

The `fuzz` preset builds the libFuzzer targets with ASan and UBSan, without the
desktop port, and runs each corpus replay and each target's fixed-budget smoke
run. It needs upstream Clang with libFuzzer, which Apple Clang does not ship:
use Linux with the LLVM major in `tools/ci/llvm-major` and its compiler-rt
package. Homebrew LLVM works on macOS only where its runtimes support the
host. See [fuzz targets](test/fuzz/README.md) for the helper, the budget, the
canaries and the macOS limits:

```sh
CC=clang-21 CXX=clang++-21 cmake --workflow --preset fuzz
```

Configuration prints the detected toolchain, for example
`Lux toolchain: AppleClang 21.0.0 (Xcode 27.2), libc++ 220106, __cplusplus 202302L`,
and fails with a message naming the floor when the compiler, its standard library
or the Xcode/Command Line Tools version is older. Those are the **requested**
floors. The **verified** floors are the exact toolchains whose probe results
[`docs/cpp-features.md`](docs/cpp-features.md) records; a requested floor that
has not been probed does not make any feature usable.

Lux's own targets build as C++23. Installed public headers must stay C++20:
which C++23 features implementation files may use is decided feature by feature
in [`docs/cpp-features.md`](docs/cpp-features.md), and nothing is allowed yet.

Each desktop workflow configures, builds and runs CTest, including the
GoogleTest-based `umbra_base_smoke_test.*`, `umbra_base_unittests.*` and
`ffmpeg_license_test.*` cases (registered with `gtest_discover_tests`),
the `fuzz_replay.*` corpus replays of every fuzz target,
`vcpkg_manifest_pinning_test` and its `vcpkg_manifest_rejects_*` fixtures,
`fake_clock_sleep_lint` (tests that use `FakeTickClock` or
`TestTaskEnvironment` may not sleep in real time; see
[threading](docs/architecture/threading.md)), a short `task_runner_benchmark`
smoke run (label `benchmark`) and `lux_installed_consumer`. The
`core` workflow configures and builds only. The installed consumer installs to a
private build-tree prefix, builds a separate `find_package(Lux)` consumer,
and runs its link probe. It uses installed headers/archives, not `add_subdirectory`
or the source-tree include paths. The consumer reuses the parent build's
toolchain file, compiler, sysroot, macOS architecture/deployment target and
compiler/linker flags, including each configuration's `_<CONFIG>` flags, so both
builds target the same platform. With tests enabled, `CMAKE_INSTALL_LIBDIR` and
`CMAKE_INSTALL_INCLUDEDIR` must be relative paths that stay inside the install
prefix (no leading `..` after normalisation); configuration fails otherwise
rather than installing outside the private prefix.

The workflows also run the `layering` tests, which enforce the layer dependency
rule on includes and on the configured link graph
([layering checks](docs/architecture/layering.md)). Run only those with
`ctest --preset debug -L layering`.

The consumer compiles every installed public header in its own translation unit
at exactly C++20 (`static_assert(__cplusplus == 202002L)`), so a newer compiler
default cannot hide a C++23 dependency.
`lux_installed_consumer_rejects_cxx23_header` proves the check by adding a
fixture header that uses `std::expected` and requiring that build to fail.

Installed headers may include only the C++20 standard library and other
installed Lux headers: no Abseil and no internal engine header
([public headers](docs/architecture/overview.md#public-headers)). Put new
public headers under a module's `include/` and internal ones under its
`internal_include/`, which is not installed. The consumer scans every installed
header's includes (`.h`, `.hpp`, `.hh` and `.hxx`), and the
`lux_installed_consumer_rejects_abseil*_header` fixtures prove that a header
including Abseil fails for every supported extension, naming the header and the include.

Fallible engine functions use nodiscard Abseil statuses and the typed helpers
in [error conventions](docs/architecture/errors.md). Umbra and its base unit
tests build without exceptions. The committed error catalogue is generated
with `python3 tools/errors/generate.py` (Python 3.11+); CI rejects stale outputs.
The exported static-library package also requires the producer's detected Abseil
version exactly, because its release-specific symbols remain a link-time ABI
dependency even without public Abseil headers. Set `absl_DIR` to that release's
package directory or rebuild Lux with the consumer's release.
`lux_installed_consumer_rejects_abseil_version` verifies an incompatible
release fails during configuration; the normal installed consumer verifies the
matching release configures and links.
`lux_toolchain_floor_test` checks the floor rules with below- and at-floor
toolchain descriptions.

The `cxx_probe` label runs `tools/cxx-probe` with the build's toolchain and
writes `build/<preset>/test/cxx-probe/cxx-probe-results.json`:

```sh
ctest --preset debug -L cxx_probe --output-on-failure
```

An allowed feature that fails its probe fails the run; unsupported pending or
banned features are reported without failing it. See
[`docs/cpp-features.md`](docs/cpp-features.md) for running the probes against
other toolchains and for how a feature changes status.

### Building the engine on Windows

[ADR-0031](docs/adr/0031-windows-support-scope-and-toolchain.md) builds Umbra and the
Penumbra interface, with their unit tests, on Windows 11 x64. There is no Windows port,
so presets configure `LUX_PORT=none` and the desktop port is not built.

- Install Visual Studio 2026 with the C++ desktop workload and the MSVC 14.44
  toolset and STL, the Windows SDK, CMake and Ninja, plus the LLVM release in
  `tools/ci/llvm-major` (clang-cl 21 or newer). Lux's targets build only with
  clang-cl and the MSVC STL; `cl.exe` and MinGW toolchains are rejected at
  configuration.
- Prepare vcpkg and a Python 3 on `PATH` outside this repository, as above, using
  `bootstrap-vcpkg.bat`.
- From an "x64 Native Tools Command Prompt for VS" configured for MSVC 14.44,
  point CMake at clang-cl and use the
  Windows presets:

```bat
set CC=clang-cl
set CXX=clang-cl
set LUX_CLANG_CL=C:\path\to\LLVM\bin\clang-cl.exe
set LUX_VCPKG_ROOT=%VCPKG_ROOT%
cmake --workflow --preset windows-debug
cmake --workflow --preset windows-release
```

The presets use the `x64-windows-clang` overlay triplet in `cmake/triplets`, which keeps
vcpkg's static libraries and dynamic CRT and builds FFmpeg as DLLs ([ADR-0014](docs/adr/0014-dependency-and-licensing-policy.md)).
vcpkg builds target dependencies with clang-cl and the MSVC STL. Set `LUX_CLANG_CL`
to the absolute compiler path and `LUX_VCPKG_ROOT` to the checked-out vcpkg path so
vcpkg can find both in its isolated build environment. The triplet disables CMake's
resource dependency scanner for clean vcpkg builds because it passes resource-compiler
flags to clang-cl.
Sanitizers are not available on Windows builds yet.
CI also installs the `desktop` feature for the triplet to check that every dependency
builds there; to do so locally, run `vcpkg install --triplet=x64-windows-clang
--x-feature=desktop --x-feature=tests --x-no-default-features`.

### Design tokens

The design tokens in `design/tokens/` generate CSS, TypeScript, Swift, Kotlin
and C++ outputs, which are committed. After editing a token, regenerate them
with `python3 tools/design/generate_tokens.py` (Python 3.9+, standard library
only); never edit a generated file. The C++ header is the header-only target
`lux::design_tokens`, whose `design_tokens_test` and `design_tokens_golden`
CTest cases run with the desktop workflows. The other checks need Node.js 24,
a JDK, the Kotlin compiler and, on macOS, Swift; the tools are pinned in
`tools/design/package-lock.json` and the CI workflow.
[Generated outputs](design/README.md#generated-outputs) explains the outputs,
the unit mapping and colour handling, and lists the commands.

### Settings

Settings are declared in `settings/schema/` and generate the committed C++ registry. After editing the schema,
regenerate with `python3 tools/settings/generate.py` (Python 3.11+, standard library only) and commit the result;
never edit a generated file. The **Validate settings** CI job regenerates and fails on any difference, printing the
diff and this command. [Settings](settings/README.md) describes the schema format.

### Formatting and lint

LLVM's major is pinned in `tools/ci/llvm-major`, shared by CI's Linux Clang
compiler, clang-format and clang-tidy. Install that LLVM release and put its tools
on `PATH`, or set `LLVM_BIN_DIR` to its `bin` directory (for example the directory
reported by `brew --prefix llvm`, followed by `/bin`). The helpers reject other
majors and print the actual versions:

```sh
scripts/format
scripts/format --check
scripts/tidy -j 2
```

Formatting includes tracked and untracked C/C++/Objective-C sources and headers,
including negative test fixtures and feature probes, but excludes build outputs,
generated files and third-party trees. Check mode uses `--dry-run --Werror` and
prints unified diffs. The optional hook checks the whole working tree, not just
staged files; install it only if no hook is already installed:

```sh
ln -s "$PWD/scripts/pre-commit" "$(git rev-parse --git-path hooks)/pre-commit"
```

Configure and build `debug` before running tidy: the helper reads its compilation
database and lints every repository-owned translation unit, including Umbra,
the desktop port and tests, with all warnings treated as errors. Dependencies
and generated source/header diagnostics are excluded. On macOS it uses Xcode's
Clang resource headers with the SDK from the compilation database.

The profile enables `bugprone`, `cert`, `clang-analyzer`, `concurrency`,
`cppcoreguidelines`, `google`, `misc`, `modernize`, `performance`,
`portability` and `readability`, minus checks that conflict with idioms the
Google C++ Style Guide accepts or with Lux's design. `.clang-tidy` cannot
carry comments, so the reasons live here:

- `performance-enum-size`: shrinking enum underlying types would change public
  types for a negligible saving.
- `cppcoreguidelines-avoid-do-while`: `do { … } while (false)` is the standard
  statement-macro idiom.
- `bugprone-macro-parentheses`: `LUX_ASSIGN_OR_RETURN` takes a declaration
  (`auto value`) as its left-hand side, which cannot be parenthesised.
- `misc-no-recursion`: error-cause chains are encoded recursively with a depth
  bound.
- `misc-` and `cppcoreguidelines-non-private-member-variables-in-classes`:
  plain value types such as `ErrorDetail` expose data members, as Google style
  structs do.
- `clang-analyzer-optin.core.EnumCastOutOfRange`: `ErrorCode` is an open set;
  codes from newer catalogues are decoded into it and must be representable.
- Readability and magic-number checks that duplicate Google style guidance.
- `readability-identifier-naming.FunctionIgnoredRegexp`: ADR-0023 fixes the public player's accessor names to
  mirror `HTMLMediaElement` (`current_time`, `ready_state`, `set_*` and so on) and `MediaError` (`code`, `message`,
  `detail`), so those single-word and `set_*` names are exempt from the function-case rule. Add a name to the list
  only when an ADR fixes it that way; other functions stay CamelCase.

Function-like macros are allowed only with the `LUX_` prefix. Fix findings
in code rather than suppressing them: `NOLINT` markers are comments, which
Lux-owned code does not contain, and generated files are fixed in their
generator.

The feature-policy check also replays those commands in strict C++20
syntax-only mode, while the real build stays C++23. This conservative check
rejects opt-in C++23 language/library features, including unlisted ones and
uses hidden behind aliases or macros. It also preprocesses each owned
translation unit as C++20 and as C++23 and fails when the owned source lines
that survive preprocessing differ, so no branch gated on the language version
or a feature-test macro can hide from the C++20 replay. Modules, `[[assume]]` and the Apple-floor
gated `std::format` family are additionally rejected in owned sources.
Feature probes and deliberately invalid `test/build` fixtures are exempt from
feature policy only, not formatting. Since no C++23 feature is allowed today,
adding an allowed row must update this fail-closed gate with that feature's
reviewed probe evidence; it does not silently switch the entire replay to C++23.

Mechanical formatting belongs in its own commit, recorded in
`.git-blame-ignore-revs`. Enable it locally with
`git config blame.ignoreRevsFile .git-blame-ignore-revs`.

### Individual build steps

```sh
cmake --preset debug
cmake --build --preset debug
ctest --preset debug
cmake --install build/debug --prefix "$PWD/out/install"
```

`LUX_BUILD_TESTS` defaults to `ON`; `LUX_PORT` accepts `desktop` (the
default) or `none`, which builds only Umbra and the Penumbra interface. `LUX_WARNINGS_AS_ERRORS` defaults to `ON` when `CI` is set to a
nonempty value other than `false` or `0`, and otherwise to `OFF`; every
desktop preset turns it `ON`, so a local build fails on the diagnostics the
Linux jobs fail on. Clang builds also enable
`-Wmissing-designated-field-initializers`, which Apple Clang does not include
in `-Wextra`, and `-Wunused-member-function`, Clang's counterpart of GCC's
`-Wunused-function` for class members.
`LUX_BUILD_UI` defaults to `OFF`, and every desktop preset turns it `ON`. It adds
the headless `umbra::ui` module and its tests; see [the UI page](docs/architecture/ui.md).
Ads will receive their own opt-in option when that module arrives.
`LUX_SANITIZER` accepts `none`, `address` or `thread`.
`LUX_CONFORMANCE_ASSETS` defaults to `OFF`, which registers the
`conformance.asset.*` tests as disabled; `ON` runs them, fetching or generating
their media ([conformance assets](test/conformance/README.md#ctest-labels)).
`LUX_FUZZING` defaults to `OFF`; it requires tests, `LUX_SANITIZER=address`
and upstream Clang, and adds the libFuzzer executables and `fuzz_smoke.*` tests.
`LUX_FUZZ_RUNS`, `LUX_FUZZ_SEED`, `LUX_FUZZ_RSS_LIMIT_MB`,
`LUX_FUZZ_TIMEOUT` and `LUX_FUZZ_MAX_TOTAL_TIME` hold the smoke budget,
and `LUX_FUZZ_CANARIES` (default `OFF`) adds the deliberately failing fuzz
canaries CI checks.
These are build switches, not runtime settings.

For a manual build without the presets, Abseil must be findable, because
`umbra::base` depends on it; turn tests off unless GoogleTest, Google Benchmark
and FFmpeg are available too. On macOS, pass the SDK sysroot for the reason
above:

```sh
cmake -S . -B build/manual -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DLUX_BUILD_TESTS=OFF -DCMAKE_PREFIX_PATH=/path/to/abseil \
  -DCMAKE_OSX_SYSROOT=macosx
cmake --build build/manual
```

Local overrides belong in the git-ignored `CMakeUserPresets.json`. For example:

```json
{
  "version": 8,
  "configurePresets": [
    {
      "name": "local-debug",
      "inherits": "debug",
      "cacheVariables": { "LUX_BUILD_UI": true }
    }
  ]
}
```

The installable package currently exports `umbra::base`, `penumbra::interface`,
`penumbra::desktop` (with `LUX_PORT=desktop`), the header-only
`lux::design_tokens` and optionally `umbra::ui`. None
of them links a third-party package yet, so the package config declares no
dependencies; the installed-consumer test fails if an exported target starts
linking anything beyond `penumbra::interface`, or if `lux::design_tokens`
links anything at all. Version `0.0.0`, exact-version
matching and these skeleton coordinates are provisional pending D-34. The
temporary `umbra::base::detail` link probe is not a stable engine API.
`antumbra/apps/lux-cli/` holds the reference command-line player; its options are in
[docs/apps/lux-cli.md](docs/apps/lux-cli.md).

## Documentation site

The [documentation site](https://lux.cat/) is built with Starlight
([ADR-0022](docs/adr/0022-documentation-site-and-api-reference.md)) from `docs/`, which `tools/site/` reads in
place. Keep writing plain GitHub Markdown: start each page with a single `#` heading, which becomes the page title,
and link to other files with relative paths. Links to pages in `docs/` become site links; links to other
repository files become GitHub links, and a link to a missing file fails the build. Sidecar inputs in `docs/api/`
and the ADR template are not pages. Mermaid diagrams are rendered to SVG at build time. The base path and site URL
live only in `tools/site/src/site.mjs`.

You need the Node version in `tools/site/.nvmrc` and pnpm; pnpm switches to the version pinned in
`tools/site/package.json`. Install the dependencies and the headless Chromium that renders Mermaid, then preview
(at `http://localhost:4321/`) or build:

```sh
cd tools/site
pnpm install
pnpm exec playwright install --only-shell chromium
pnpm dev
pnpm build
pnpm test
```

To check links as CI does, assemble the Pages artefact into an empty directory and run
[lychee](https://lychee.cli.rs/) on it offline:

```sh
pages="$(mktemp -d)"
node scripts/assemble.mjs --output "$pages"
lychee --config lychee.toml --offline --root-dir "$pages" "$pages/lux"
```

[`.github/workflows/pages.yml`](.github/workflows/pages.yml) does the same in CI. `ci.yml` calls it on every push to
`main` and on pull requests that change documentation, site, prose-check, public header, settings schema or CI
inputs. It builds
the site and fails on any build warning, assembles the artefact and fails on broken internal links or anchors. On
`main` it deploys the artefact to GitHub Pages; pull requests never deploy. The routes `/demo/`, `/playground/`
and `/api/<language>/` are reserved for the web demo, the design playground and the API references: the tasks
that build them pass their HTML trees to the assembly step with `--subtree <route>=<directory>`, which refuses any
other route or a collision with a documentation page. A weekly scheduled run and the manually dispatched
`Deploy Pages` workflow check external links with retries; they never block a pull request.

The **Check documentation prose** job runs two more checks:

- [`typos`](https://github.com/crate-ci/typos) checks every Markdown file for misspellings and American spellings
  (`en-gb`), skipping code, link targets and URLs. Accepted technical terms and proper nouns, such as LLVM's
  sanitizers and Android's tunneled playback, are listed in [`.typos.toml`](.typos.toml). Accepted ADRs are
  immutable ([ADR-0001](docs/adr/0001-record-architecture-decisions.md)), so they are excluded from the British
  English check and from Vale; [`.typos-adr.toml`](.typos-adr.toml) still checks them for plain misspellings.
- [Vale](https://vale.sh/) checks changed Markdown with the Google developer documentation style and the project
  vocabulary in
  [`tools/vale/styles/config/vocabularies/Lux/accept.txt`](tools/vale/styles/config/vocabularies/Lux/accept.txt).
  Error-level rules block; warnings and suggestions are only reported. [`.vale.ini`](.vale.ini) turns off Vale's
  spelling rule and `Google.Spelling` (typos owns spelling, and they expect American English), and
  `Google.Quotes`, `Google.DateFormat` and `Google.EmDash`, which contradict British punctuation, dates and the
  spaced em dashes used across the docs. `Google.Latin`, `Google.LyHyphens`, `Google.Ordinal` and `Vale.Terms`
  are warnings because quotations, cited titles, compound modifiers and file paths trigger them.

```sh
typos
vale sync
vale README.md docs/vision.md
```

## C++ API reference

The [C++ API reference](https://lux.cat/api/cpp/) covers exactly the installed
headers. Doxygen 1.18.0 builds it from those headers and from Markdown sidecars in
[`docs/api/cpp/`](docs/api/cpp/); sources never carry documentation comments
([ADR-0022](docs/adr/0022-documentation-site-and-api-reference.md)). Each installed header has a sidecar at the
same relative path with a `.md` extension, for example `docs/api/cpp/penumbra/interface/rational.md` for
`penumbra/interface/rational.h`, and `docs/api/cpp/index.md` is the main page.

A sidecar is a sequence of entries. Each entry starts at the beginning of a line with a Doxygen structural
command naming the symbol, followed by its description; the first sentence becomes the summary:

```text
\fn static constexpr std::optional<Rational> penumbra::Rational::Create(int64_t numerator, int64_t denominator)
Creates a normalised fraction, or `std::nullopt` when it cannot be represented.

Returns `std::nullopt` for a zero denominator or when either term is `INT64_MIN`.
```

- Use `\file`, `\namespace`, `\class`, `\struct`, `\enum`, `\typedef`, `\var` (variables, data members and
  enumerators) and `\fn` (functions, constructors, operators and hidden friends, qualified with their class).
  Copy `\fn` declarations from the header; every overload needs its own entry.
- `docs/api/cpp/umbra/base/error_codes.md` is generated with the error catalogue by
  `python3 tools/errors/generate.py`; do not edit it by hand.
- Examples are whole programs in [`test/consumer/examples/`](test/consumer/examples/), included with
  `\include <name>.cc`. `lux_installed_consumer` builds every file there against the installed package at
  exactly C++20 and runs it as a test, so an example that stops compiling or returns nonzero fails CI. Sidecars
  cannot contain code blocks, `\code`, `\snippet`, `\dontinclude` or lines indented as code.
- Internal symbols are excluded by the inputs, not by markers: the Doxyfile reads only the installed include
  directories, and `EXCLUDE_SYMBOLS` drops their `internal` and `detail` namespaces.
  `lux_installed_consumer` fails when the Doxyfile `INPUT` and the installed headers differ, as
  `lux_installed_consumer_rejects_unreferenced_header` proves.

Install the pinned Doxygen, then build the reference into `build/api/cpp/` (or another directory with
`--output`) and run the gate's own tests:

```sh
python3 tools/cpp-reference/doxygen.py --install-dir build/tools/doxygen
export DOXYGEN="$PWD/build/tools/doxygen/1.18.0/doxygen"
python3 tools/cpp-reference/build_reference.py
python3 -m unittest discover -s tools/cpp-reference -p 'test_*.py'
```

The installer downloads the Linux x86-64 or macOS arm64 release and verifies its SHA-256; on other hosts, pass a
Doxygen 1.18.0 binary with `--doxygen` or `DOXYGEN`. The build rejects any other Doxygen version. It fails and
lists each problem when:

- a public declaration has no entry, or its entry has no text (`EXTRACT_ALL` off, `WARN_IF_UNDOCUMENTED` on and
  every warning fatal), so extracting a declaration never counts as documenting it;
- an entry matches no declaration, such as a removed function, overload, enumerator, class or namespace, or
  documents a symbol twice;
- an installed header, namespace or enumerator is undocumented;
- an `\include` names a file outside `test/consumer/examples/`, or Doxygen reports any other warning.

Doxygen's Markdown parser cannot read `\fn` declarations, so
[`tools/cpp-reference/sidecar_filter.py`](tools/cpp-reference/sidecar_filter.py) presents each sidecar to
Doxygen's C++ parser as one documentation block per entry, keeping line numbers. Doxygen does not warn about
undocumented files, namespaces or enumerators, nor about a `\class` or an extra overload entry that matches
nothing, so [`build_reference.py`](tools/cpp-reference/build_reference.py) checks those in Doxygen's XML output.
Doxygen does attach an entry with a wrong signature to a class member that has no overloads; the page then
shows the declared signature.

The reference uses [doxygen-awesome-css](https://github.com/jothepro/doxygen-awesome-css) 2.5.0, vendored
unmodified in `tools/cpp-reference/third_party/` and recorded in [`THIRD_PARTY.md`](THIRD_PARTY.md).

## Code of conduct

Participation is governed by the [Code of Conduct](CODE_OF_CONDUCT.md).
