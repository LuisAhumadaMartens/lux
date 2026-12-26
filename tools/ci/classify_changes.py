import os
import subprocess
import sys

DOCS_ONLY_FILES = frozenset({
    ".github/CODEOWNERS",
    ".github/labels.yml",
    ".github/pull_request_template.md",
    ".typos-adr.toml",
    ".typos.toml",
    ".vale.ini",
    "LICENSE",
    "NOTICE",
})
DOCS_ONLY_PREFIXES = (
    "docs/", ".github/ISSUE_TEMPLATE/", "tools/site/", "tools/vale/",
    "brand/")
CODE_DOCS = frozenset({"docs/cpp-features.md"})
TOKEN_PREFIXES = (
    "design/", "themes/", "umbra/theme/", "tools/design/", "antumbra/",
    ".github/workflows/", "tools/ci/", "web/lux_player_element.mjs")
TOKEN_DOCS = frozenset({"docs/reference/design-tokens.md", "docs/reference/theme-format.md"})
REFERENCE_FILES = frozenset({".github/workflows/ci.yml"})
REFERENCE_PREFIXES = ("docs/api/", "tools/cpp-reference/",
                      "test/consumer/examples/", "errors/", "tools/errors/")
PUBLIC_HEADER_LAYERS = ("umbra", "penumbra", "antumbra")
AMBIENT_FILL_FILES = frozenset({
    ".github/workflows/ci.yml", "tools/ci/classify_changes.py",
    "web/ambient_fill.mjs", "web/canvas_presenter.mjs",
    "tools/site/scripts/ambient-fill.browser.test.mjs", "tools/site/scripts/ambient-fill-cadence.mjs",
    "tools/site/scripts/png-pixels.mjs", "tools/site/package.json", "tools/site/pnpm-lock.yaml",
    "test/fixtures/video_filter_vectors.json", "test/fixtures/video_filter_parity.json"})
AV_SYNC_FILES = frozenset({
    ".github/workflows/ci.yml",
    ".github/workflows/av-sync-full.yml",
    "tools/ci/classify_changes.py",
})
AV_SYNC_PREFIXES = ("tools/av_sync/", "test/av_sync/")
SITE_FILES = frozenset({
    ".typos-adr.toml", ".typos.toml", ".vale.ini", "design/contract/contract.json"})
SITE_PREFIXES = (
    "docs/", "tools/site/", "tools/vale/", "settings/", ".github/workflows/",
    "tools/ci/", "brand/", "themes/classic/tokens/")
SITE_HEADER_PREFIXES = ("umbra/", "penumbra/", "antumbra/")
SHADER_PREFIXES = (
    "penumbra/desktop/video/shaders/", "tools/shaders/", "cmake/ports/sdl3-shadercross/")
PARSER_PERF_FILES = frozenset({
    ".github/workflows/ci.yml", "CMakeLists.txt", "CMakePresets.json", "vcpkg.json",
    "perf/budgets.yaml", "test/CMakeLists.txt", "tools/ci/classify_changes.py",
    "tools/conformance/yaml_subset.py", "tools/perf/budgets.py",
    "tools/perf/instruction_count.py"})
PARSER_PERF_PREFIXES = (
    "cmake/", "errors/", "penumbra/interface/", "penumbra/protocol/", "settings/schema/",
    "test/umbra/demux/", "test/umbra/manifest/", "test/umbra/text/", "umbra/")
GCC_FILES = frozenset({".github/workflows/ci.yml"})
GCC_PREFIXES = ("cmake/", "penumbra/desktop/video/shaders/")
GCC_SUFFIXES = (".cc", ".cc.in", ".h", ".h.in", ".inc")
ZERO_SHA = "0" * 40


def is_docs_only(path):
    if path in CODE_DOCS:
        return False
    if path in DOCS_ONLY_FILES or path.startswith(DOCS_ONLY_PREFIXES):
        return True
    if "/" not in path and path.endswith(".md"):
        return True
    return path.endswith("/README.md")


def needs_tokens(path):
    if path in TOKEN_DOCS:
        return True
    return not is_docs_only(path) and path.startswith(TOKEN_PREFIXES)


def is_reference_input(path):
    if path in REFERENCE_FILES or path.startswith(REFERENCE_PREFIXES):
        return True
    parts = path.split("/")
    return parts[0] in PUBLIC_HEADER_LAYERS and "include" in parts[1:-1]


def is_site_input(path):
    if path in SITE_FILES or path.startswith(SITE_PREFIXES):
        return True
    if path.endswith(".md"):
        return True
    if path.startswith("web/") and path.endswith((".d.ts", ".d.mts")):
        return True
    return path.startswith(SITE_HEADER_PREFIXES) and "/include/" in path


def is_av_sync_input(path):
    return path in AV_SYNC_FILES or path.startswith(AV_SYNC_PREFIXES)


def is_shader_input(path):
    return path.startswith(SHADER_PREFIXES)


def is_parser_perf_input(path):
    if path in PARSER_PERF_FILES:
        return True
    return not is_docs_only(path) and path.startswith(PARSER_PERF_PREFIXES)


def is_gcc_input(path):
    if path in GCC_FILES:
        return True
    if is_docs_only(path):
        return False
    return path.startswith(GCC_PREFIXES) or path.endswith(GCC_SUFFIXES)


def is_desktop_pressure_input(path):
    return path in {
        "penumbra/desktop/internal_include/penumbra/desktop/video/ambient_fill.h",
        "penumbra/desktop/video/ambient_conditions.cc",
    } or path.startswith("test/desktop_pressure/")


def changed_files():
    event = os.environ.get("EVENT", "")
    if event == "pull_request":
        revisions = [f"{os.environ['BASE']}...{os.environ['HEAD']}"]
    elif event == "push" and os.environ.get("BEFORE", ZERO_SHA) != ZERO_SHA:
        revisions = [os.environ["BEFORE"], os.environ["SHA"]]
    else:
        return None
    result = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", "-z", *revisions],
        capture_output=True, check=False)
    if result.returncode != 0:
        print(os.fsdecode(result.stderr), file=sys.stderr)
        return None
    return [os.fsdecode(path) for path in result.stdout.split(b"\0") if path]


def tracked_markdown():
    result = subprocess.run(
        ["git", "ls-files", "-z", "--", "*.md"], capture_output=True,
        check=True)
    return [os.fsdecode(path) for path in result.stdout.split(b"\0") if path]


def changed_markdown():
    files = changed_files()
    if not files:
        return tracked_markdown()
    return [path for path in files
            if path.endswith(".md") and os.path.isfile(path)]


def main():
    if sys.argv[1:] == ["--changed-markdown"]:
        for path in changed_markdown():
            sys.stdout.buffer.write(os.fsencode(path) + b"\0")
        return
    files = changed_files()
    ambient_fill = not AMBIENT_FILL_FILES.isdisjoint(files or [])
    desktop_pressure = any(is_desktop_pressure_input(path) for path in files or [])
    if os.environ.get("EVENT") == "push":
        reason = "full run on main"
        cxx = tokens = reference = site = av_sync = wasm = shaders = parser_perf = gcc = True
    elif files is None:
        reason = "full run: no comparable base for this event"
        cxx = tokens = reference = site = av_sync = wasm = shaders = parser_perf = gcc = True
    elif not files:
        reason = "full run: the diff is empty"
        cxx = tokens = reference = site = av_sync = wasm = shaders = parser_perf = gcc = True
    else:
        code = [path for path in files if not is_docs_only(path)]
        cxx = bool(code)
        tokens = any(needs_tokens(path) for path in files)
        reference = any(is_reference_input(path) for path in files)
        site = any(is_site_input(path) for path in files)
        wasm = any(path in {"tools/site/scripts/player-element-engine.browser.test.mjs",
                            "tools/site/scripts/player-element-theme.browser.test.mjs",
                            "tools/site/scripts/theme-animation-drawings.mjs",
                            "tools/site/scripts/theme-animation-harness.mjs",
                            "tools/site/scripts/theme-animation.browser.test.mjs",
                            "tools/site/scripts/glass-surface.browser.test.mjs",
                            "tools/site/scripts/player-element-theme-a11y.browser.test.mjs",
                            "test/fixtures/theme_animation_vectors.json",
                            "tools/site/scripts/mse-browser-fixture.mjs",
                            "tools/site/scripts/mse-playback.browser.test.mjs",
                            "tools/site/scripts/mse-seek-fault.browser.test.mjs",
                            "tools/site/scripts/mse-seek-switch.browser.test.mjs"}
                   or path == "tools/av_sync/av_sync.py"
                   or path.startswith(("test/fixtures/web/hls_two_heights/",
                                       "test/fixtures/web/dash_seek/",
                                       "test/fixtures/web/av_sync/"))
                   or (not is_docs_only(path) or path.startswith(("tools/site/scripts/wasm-loader",
                                                               "tools/site/scripts/wasm-startup-report",
                                                               "tools/site/scripts/fetch-transport",
                                                               "tools/site/scripts/eme-bridge",
                                                               "tools/site/scripts/demo.browser",
                                                               "tools/site/demo/"))) and
                   (path in {"CMakeLists.txt", "CMakePresets.json", "vcpkg.json",
                             ".github/workflows/ci.yml",
                             "test/penumbra_conformance/transport_suite.cc",
                             "test/penumbra_conformance/conformance_fixture.cc",
                             "test/penumbra_conformance/control_runner_adapter.cc"}
                    or path.startswith(("cmake/", "settings/schema/", "test/wasm/", "tools/wasm/",
                                        "test/penumbra_conformance/include/",
                                        "tools/web/", "web/", "tools/site/scripts/wasm-loader",
                                        "tools/site/scripts/wasm-startup-report", "umbra/",
                                        "penumbra/interface/", "penumbra/web/", "errors/",
                                        "tools/site/scripts/fetch-transport",
                                        "tools/site/scripts/eme-bridge",
                                        "tools/site/scripts/demo.browser",
                                        "tools/site/demo/")))
                   for path in files)
        av_sync = any(is_av_sync_input(path) for path in files)
        shaders = any(is_shader_input(path) for path in files)
        parser_perf = any(is_parser_perf_input(path) for path in files)
        gcc = desktop_pressure or any(is_gcc_input(path) for path in files)
        reason = (f"{len(code)} of {len(files)} changed files need the C++ matrix"
                  if cxx else f"all {len(files)} changed files are documentation")
        reason += ("; design-token outputs are checked" if tokens
                   else "; no design-token input changed")
        reason += ("; the C++ API reference is affected" if reference
                   else "; the C++ API reference is not affected")
        reason += ("; the documentation site and prose checks run" if site
                   else "; no change reaches the documentation site")
    print(f"cxx={'true' if cxx else 'false'}")
    print(f"tokens={'true' if tokens else 'false'}")
    print(f"cpp_reference={'true' if reference else 'false'}")
    print(f"site={'true' if site else 'false'}")
    print(f"wasm={'true' if wasm else 'false'}")
    print(f"ambient_fill={'true' if ambient_fill else 'false'}")
    print(f"av_sync={'true' if av_sync else 'false'}")
    print(f"shaders={'true' if shaders else 'false'}")
    print(f"parser_perf={'true' if parser_perf else 'false'}")
    print(f"gcc={'true' if gcc else 'false'}")
    print(f"desktop_pressure={'true' if desktop_pressure else 'false'}")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a", encoding="utf-8") as stream:
            stream.write(f"### Change classification\n\n{reason}.\n")
            for path in files or []:
                kind = "docs" if is_docs_only(path) else "code"
                if is_reference_input(path):
                    kind += ", reference"
                if is_site_input(path):
                    kind += ", site"
                stream.write(f"- `{path}` ({kind})\n")
    print(reason, file=sys.stderr)


if __name__ == "__main__":
    main()
