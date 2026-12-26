# Compatibility matrix data

`matrix.json` is the source for the compatibility tables in `docs/compatibility.md` and the release-test candidate
input in `release-testing.json`. `schema.json` describes the data shape; `generate.py` validates the stricter
project rules and emits both files.

Each platform row and each compatibility table has an evidence reference. A table's evidence reference applies to
every non-empty cell marked `●` or `◐` in that table. The validator rejects missing or unknown references and
requires secure HTTPS URLs. A dash or `n/a` cell does not make a support claim and does not need evidence.

Tier definitions are fixed to [ADR-0039](../../docs/adr/0039-compatibility-matrix-and-support-tiers.md). A matrix
change cannot redefine their release cadence. Tier 1 uses CI on each change, or a named device on a fixed cadence
where CI cannot run; tier 2 uses a reference device before each release; tier 3 is best effort and does not block a
release.

Regenerate the committed outputs after changing the data:

```sh
python3 tools/compatibility/generate.py
```

Check the data, evidence references and committed outputs with:

```sh
python3 tools/compatibility/generate.py --check
python3 -m unittest discover -s tools/compatibility -p 'test_*.py'
```

`release-testing.json` includes tier 1 and tier 2 platform floors and one candidate per supported capability cell,
with the evidence URL and label carried into each record for downstream release tooling.

## Ad evidence

The **Web ad matrix** workflow uploads one report per browser as the `ad-matrix-results` artefact, and the debug test
jobs of CI write `desktop-window-<platform>.json` to their `reports-*` artefacts. Copy the reports of a reviewed hosted
run to `tools/compatibility/ad-results/`, one file per browser configuration, as they were issued. A browser or window
is linked under **Ads** only for the rows whose scenarios all passed.

## Web playback evidence

Download the JSON artefacts for the reviewed attempt of the web conformance workflow. Copy the selected browser
reports as issued to `tools/compatibility/web-results/`, with one JSON file per browser configuration. Use reports
from the hosted workflow and check the run, attempt, and tested commit before committing them. Replace the previous
report for that browser when reviewing a newer result, including when playback has failed.

Run `python3 tools/compatibility/generate.py` and include the generated matrix in the same pull request. The Web
column under **Sources and protocols** links each passing H.264/AAC MSE fixture to the exact workflow attempt.
Only passing fixtures supply evidence. Each link names the browser, its version, and the test platform. The macOS
job's `mse-desktop-results` artefact includes one `safaridriver` report each for desktop Safari and the iPhone and
iPad simulators. Playwright's WebKit build keeps its own file.
Support floors and release-test candidates come from `matrix.json`.

The hosted simulator step launches Safari after each device boots and then starts its WebDriver suite. Hosted
simulators can take longer than SafariDriver waits for Safari to register with Web Inspector, so the suite retries a
timed-out session up to three times on the same simulator and logs each failed attempt. Desktop Safari gets the same
session retries. On either, the suite also replaces a SafariDriver process that does not become ready, up to three
processes in total. The step allows 30 minutes for both devices. On failure, the job log names the simulator and records any Safari and Web Inspector entries before
deleting the device.

When HLS fMP4 playback and measurement pass on either Safari simulator or in Chrome on the Android emulator, the
report includes a `playbackProfile`. The `firstFrameMs` measurement starts before the fixture loads the web engine
and ends when `requestVideoFrameCallback` reports the first frame. It includes the wait for trusted playback
activation if the frame arrives after activation. The report gives the Wasm linear memory size before source attachment
and after playback ends. Linear memory only grows, so the final size is the session peak.
These measurements describe the simulator or emulator run, not a physical device. They exclude JavaScript heap and
native media memory.
If measurement fails after playback passes, the test reports the measurement error and the report preserves
the passing playback result.

## Web ad evidence

Download the `ad-matrix-results` artefact for the reviewed attempt of the web ad matrix workflow and copy its JSON
reports to `tools/compatibility/ad-results/`, one file per browser. Then run `python3 tools/compatibility/generate.py`
and include the regenerated matrix in the same pull request.

The Web column under **Ads** links each browser and profile that passed. **Client-side VAST 4 / VMAP** needs the skip,
Learn more, break, pod, OMID and canary scenarios, plus the keyboard, remote and shortcut scenarios on the desktop
profile. **Styled fullscreen during ads** needs the fullscreen, resize and canary scenarios. A failed canary withholds
every row of its profile, because the run could not have seen a masked ad.

## Desktop ad evidence

Download the `reports-linux-gcc` and `reports-macos-xcode` artefacts for the reviewed attempt of the CI workflow. Copy
`ad-results/desktop-window-linux.json` and `ad-results/desktop-window-darwin.json` to
`tools/compatibility/ad-results/`, then regenerate the matrix as above.

The beacon and fetch checks cover the whole run, so a scenario is `passed` only when every case passed and those checks
held. The Desktop column under **Ads** links each platform that passed. It needs the same scenarios as the web rows, without
`remote` and `omid`. The `breaks` scenario covers the VMAP playlists that the desktop window schedules.

## Conformance results

`results.py` defines the result format and converts CTest JUnit reports and the web playback reports above into it.
`dashboard.py` is the command line:

```sh
python3 tools/compatibility/dashboard.py collect --junit debug.xml --commit <sha> --created 2026-12-13T10:00:00Z \
  --run-id <id> --run-attempt <n> --platform Linux --env os=ubuntu-26.04 --env toolchain="GCC 15" \
  --interface-header penumbra/interface/include/penumbra/interface/interface.h \
  --manifest test/conformance/manifest.yaml --output results/linux.json
python3 tools/compatibility/dashboard.py convert-web --report chromium.json --created 2026-12-13T10:00:00Z --output results/web.json
python3 tools/compatibility/dashboard.py archive --results results --previous previous-history --output history
python3 tools/compatibility/dashboard.py build --results history --output dashboard
python3 tools/compatibility/dashboard.py gate --results results --require Linux --require macOS
python3 tools/compatibility/dashboard.py drift --results results
```

The platform name must be one of the names in `matrix.json`. Case names choose the suite: `conformance.` is a stream
case, `penumbra_conformance.` and `penumbra_desktop_conformance` are port cases, and `umbra_api_conformance_tests.`
is an API case. Other tests are ignored. `skipped` covers a case that did not run, and `unavailable` covers an
unreachable input such as a browser that did not start; neither counts as a pass.

`archive` merges the results of a run into a history directory with one file per commit and keeps the newest 50
commits, or the number given with `--keep`. A result for the same commit, platform, suite and environment replaces the
older one, so a rerun overwrites its earlier attempt. `--previous` is optional, and a missing directory starts a new
history. In CI the history travels between `main` runs as the `conformance-history` artefact.

`dashboard.py build` writes `index.html` and `dashboard.json`. `gate` prints each failed case on a tier 1 or tier 2
platform and exits with status 1. Failures on other platforms are shown but do not block.

When `collect` is given the manifest, each `desktop_playback` and `dash_playback` case records the **Sources and
protocols** row it measures, taken from the manifest entry's protocol and container. Web cases record the row of their
fixture. The dashboard shows these rows by platform.

`drift` compares the **Sources and protocols** table with the results of the latest commit. Desktop covers macOS,
Linux and Windows, Web covers the four web platforms, and the other columns cover their own platform. It fails when a
cell claims support (`●` or `◐`) and a case failed on a tier 1 or tier 2 platform in that column, when a cell claims
no support and every measured case passed, or when a result names a source the table does not have. A claimed cell
with no results is listed as unmeasured and does not fail. The conformance dashboard job runs it on every push to
`main`.

## Wasm build parity summary

`parity.py` reads the `mse-desktop-wasm-parity` or `mse-android-wasm-parity` reports and prints a Markdown summary.
It shows each browser and loader configuration with its build and fixture counts, and the pass rate of the
single-threaded and threaded builds. It also lists every fixture whose outcome differs between the two builds. The web
conformance workflow adds this summary to each job's summary page. It reports and does not fail the job: the playback
tests already fail when a build cannot play a fixture.

```sh
python3 tools/compatibility/parity.py --results mse-parity-results
```
