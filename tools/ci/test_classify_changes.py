import contextlib
import io
import os
import pathlib
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import classify_changes

FULL = "cxx=true\ntokens=true\ncpp_reference=true\nav_sync=true\nshaders=true\n"
CODE = "cxx=true\ntokens=false\ncpp_reference=false\nav_sync=false\nshaders=false\n"
DOCS = "cxx=false\ntokens=false\ncpp_reference=false\nav_sync=false\nshaders=false\n"

class ClassifyChangesTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = pathlib.Path(self.temp.name)
        self.git("init", "-q")
        self.git("config", "user.name", "CI tests")
        self.git("config", "user.email", "ci-tests@example.invalid")
        self.git("config", "core.quotePath", "true")
        self.git("config", "diff.renames", "true")
        self.write("docs/cpp-features.md")
        self.write("src/probe.cc")
        self.base = self.commit()
        self.environment = mock.patch.dict(os.environ, {}, clear=True)
        self.environment.start()
        self.addCleanup(self.environment.stop)
        original = pathlib.Path.cwd()
        os.chdir(self.root)
        self.addCleanup(os.chdir, original)

    def git(self, *args):
        return subprocess.run(
            ["git", *args], cwd=self.root, capture_output=True, text=True,
            check=True).stdout.strip()

    def write(self, path):
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text("fixture\n", encoding="utf-8")

    def commit(self):
        self.git("add", "--all")
        self.git("commit", "-qm", "fixture")
        return self.git("rev-parse", "HEAD")

    def compare(self, head, event="pull_request"):
        os.environ.update(EVENT=event, BASE=self.base, HEAD=head,
                          BEFORE=self.base, SHA=head)
        return classify_changes.changed_files()

    def raw_output(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(io.StringIO()):
            classify_changes.main()
        return out.getvalue()

    def output(self):
        return "".join(line + "\n" for line in self.raw_output().splitlines()
                       if not line.startswith(("site=", "wasm=", "parser_perf=", "gcc=",
                                               "desktop_pressure=", "ambient_fill=")))

    def decisions(self):
        return dict(line.split("=") for line in self.raw_output().splitlines())

    def test_renames_include_deleted_probe_and_code_inputs(self):
        for source, destination in (
                ("docs/cpp-features.md", "docs/features.md"),
                ("src/probe.cc", "docs/probe.md")):
            with self.subTest(source=source):
                self.git("mv", source, destination)
                head = self.commit()
                for event in ("pull_request", "push"):
                    with self.subTest(event=event):
                        paths = self.compare(head, event)
                        self.assertIn(source, paths)
                        self.assertIn(destination, paths)
                        self.assertEqual(self.output(), CODE if event == "pull_request" else FULL)

    def test_main_push_selects_every_job_even_for_documentation(self):
        self.write("README.md")
        self.compare(self.commit(), "push")
        self.assertEqual(self.decisions(), dict.fromkeys(
            ("cxx", "wasm", "tokens", "cpp_reference", "site", "av_sync", "shaders",
             "parser_perf", "gcc"), "true") | {"desktop_pressure": "false", "ambient_fill": "false"})
        self.assertEqual(classify_changes.changed_markdown(), ["README.md"])

    def test_ambient_fill_changes_select_the_browser_checks(self):
        for path, expected in (("web/ambient_fill.mjs", "true"),
                               ("tools/site/scripts/ambient-fill-cadence.mjs", "true"),
                               ("web/wasm-loader.mjs", "false")):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["ambient_fill"], expected)

    def test_desktop_pressure_changes_select_the_reader_checks(self):
        for path, expected in (
                ("penumbra/desktop/video/ambient_conditions.cc", "true"),
                ("penumbra/desktop/internal_include/penumbra/desktop/video/ambient_fill.h", "true"),
                ("test/desktop_pressure/CMakeLists.txt", "true"),
                ("test/desktop_pressure/ambient_conditions_test.cc", "true"),
                ("penumbra/desktop/video/ambient_conditions_mac.mm", "false"),
                ("docs/architecture/desktop-ui.md", "false")):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                decisions = self.decisions()
                self.assertEqual(decisions["desktop_pressure"], expected)
                self.assertEqual(decisions["gcc"], expected)

    def test_literal_unicode_and_newline_documentation_paths(self):
        names = [
            "docs/caf\u00e9.md", "docs/line\nbreak.md", "docs/tab\tname.md",
            "docs/carriage\rreturn.md",
        ]
        for name in names:
            self.write(name)
        paths = self.compare(self.commit())
        self.assertCountEqual(paths, names)
        self.assertEqual(self.output(), DOCS)

    def test_newline_code_path_cannot_be_split_into_docs_paths(self):
        name = "docs/guide\nsrc/probe.cc"
        self.write(name)
        self.assertEqual(self.compare(self.commit()), [name])
        self.assertEqual(self.output(), DOCS)
        self.write("src/probe\nREADME.md")
        self.compare(self.commit())
        self.assertEqual(self.output(), CODE)

    def test_existing_path_filters(self):
        docs = [
            ".github/CODEOWNERS", ".github/labels.yml",
            ".github/pull_request_template.md", "LICENSE", "NOTICE",
            "docs/guide.md", ".github/ISSUE_TEMPLATE/bug.yml",
            "CONTRIBUTING.md", "umbra/README.md",
        ]
        code = [
            "docs/cpp-features.md", ".github/workflows/ci.yml",
            "CMakeLists.txt", "umbra/example.cc", "tools/ci/check_action_pins.py",
            "cmake/triplets/x64-linux-asan.cmake",
            "test/sanitizers/canary.cc",
        ]
        for path in docs:
            with self.subTest(path=path):
                self.assertTrue(classify_changes.is_docs_only(path))
        for path in code:
            with self.subTest(path=path):
                self.assertFalse(classify_changes.is_docs_only(path))
        for path in docs:
            self.write(path)
        self.compare(self.commit())
        self.assertEqual(self.output(), DOCS)
        self.write("CMakeLists.txt")
        self.compare(self.commit())
        self.assertEqual(self.output(), CODE)

    def test_gcc_classifier_selects_native_sources_including_tests(self):
        for path in ("test/umbra/theme/animation_test.cc", "umbra/base/example.h",
                     "antumbra/desktop_ui/generated/icon_names.inc",
                     "penumbra/desktop/video/shaders/ui.frag.hlsl",
                     "penumbra/desktop/video/shaders/generated/ui.frag.msl",
                     "antumbra/apps/lux-cli/settings_index.h.in", "cmake/LuxTargetOptions.cmake",
                     ".github/workflows/ci.yml"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["gcc"], "true")

    def test_gcc_classifier_skips_other_paths(self):
        for path in ("docs/api/cpp/example.h", "umbra/README.md", "tools/ci/example.py",
                     "settings/schema/engine.toml", "web/wasm-loader.mjs"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["gcc"], "false")

    def test_gcc_classifier_selects_a_change_to_only_a_cpp_test(self):
        self.write("test/umbra/theme/manifest_test.cc")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["gcc"], "true")

    def test_wasm_classifier_selects_build_and_loader_inputs(self):
        for path in ("CMakePresets.json", "cmake/emsdk-version.txt",
                     "test/wasm/CMakeLists.txt", "web/wasm-loader.mjs", "tools/wasm/size-report.mjs",
                     "settings/schema/engine.toml", "tools/site/scripts/wasm-loader.test.mjs",
                     "tools/web/types/positive.ts", "umbra/base/example.cc",
                     "penumbra/interface/example.h", "vcpkg.json"):
            with self.subTest(path=path):
                self.write(path)
                self.compare(self.commit())
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_selects_mse_seek_inputs(self):
        for path in ("tools/site/scripts/mse-browser-fixture.mjs",
                     "tools/site/scripts/mse-playback.browser.test.mjs",
                     "tools/site/scripts/mse-seek-fault.browser.test.mjs",
                     "tools/site/scripts/mse-seek-switch.browser.test.mjs",
                     "test/fixtures/web/dash_seek/manifest.mpd"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_skips_unrelated_paths(self):
        for path in ("penumbra/desktop/example.cc", "umbra/README.md",
                     "penumbra/interface/README.md"):
            with self.subTest(path=path):
                self.write(path)
                self.compare(self.commit())
                self.assertEqual(self.decisions()["wasm"], "false")

    def test_wasm_classifier_selects_fetch_transport_inputs(self):
        for path in ("penumbra/web/fetch_http_transport.cc",
                     "test/penumbra_conformance/transport_suite.cc",
                     "test/penumbra_conformance/include/penumbra_conformance/port_harness.h",
                     "tools/site/scripts/fetch-transport.browser.test.mjs"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_selects_eme_bridge_inputs(self):
        for path in ("web/eme_bridge.mjs", "tools/site/scripts/eme-bridge.browser.test.mjs"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_selects_startup_report_inputs(self):
        for path in ("tools/site/scripts/wasm-startup-report.mjs",
                     "tools/site/scripts/wasm-startup-report.test.mjs",
                     "tools/site/scripts/wasm-startup-report-budgets.json"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_selects_demo_inputs(self):
        for path in ("tools/site/demo/demo.mjs", "tools/site/demo/index.html",
                     "tools/site/scripts/demo.browser.test.mjs"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")
                self.assertEqual(self.decisions()["site"], "true")

    def test_wasm_classifier_selects_av_sync_browser_test_inputs(self):
        for path in ("tools/av_sync/av_sync.py",
                     "test/fixtures/web/av_sync/flash_beep_vp9_vorbis.webm"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_wasm_classifier_selects_viewport_test_inputs(self):
        for path in ("tools/site/scripts/player-element-engine.browser.test.mjs",
                     "tools/site/scripts/player-element-theme.browser.test.mjs",
                     "tools/site/scripts/glass-surface.browser.test.mjs",
                     "tools/site/scripts/player-element-theme-a11y.browser.test.mjs",
                     "test/fixtures/theme_animation_vectors.json",
                     "test/fixtures/web/hls_two_heights/master.m3u8"):
            with self.subTest(path=path), mock.patch.object(
                    classify_changes, "changed_files", return_value=[path]):
                self.assertEqual(self.decisions()["wasm"], "true")

    def test_reference_inputs_run_the_reference_job(self):
        reference = [
            "docs/api/cpp/index.md", "docs/api/cpp/umbra/base/base.md",
            "penumbra/interface/include/penumbra/interface/rational.h",
            "umbra/base/include/umbra/base/url_redactor.h",
            "antumbra/design_tokens/include/lux/design_tokens/design_tokens.h",
            "tools/cpp-reference/Doxyfile", "tools/cpp-reference/doxygen.py",
            "test/consumer/examples/media_time.cc", "errors/catalogue.toml",
            "tools/errors/generate.py", ".github/workflows/ci.yml",
        ]
        unrelated = [
            "docs/architecture/overview.md", "README.md", "CMakeLists.txt",
            "umbra/base/internal_include/umbra/base/status.h",
            "umbra/base/status.cc", "test/consumer/main.cc",
            "settings/schema/abr.toml", "include/stray.h",
        ]
        for path in reference:
            with self.subTest(path=path):
                self.assertTrue(classify_changes.is_reference_input(path))
        for path in unrelated:
            with self.subTest(path=path):
                self.assertFalse(classify_changes.is_reference_input(path))
        self.write("docs/api/cpp/index.md")
        self.compare(self.commit())
        self.assertEqual(
            self.output(),
            "cxx=false\ntokens=false\ncpp_reference=true\nav_sync=false\nshaders=false\n")
        self.write("umbra/base/include/umbra/base/base.h")
        self.compare(self.commit())
        self.assertEqual(
            self.output(),
            "cxx=true\ntokens=false\ncpp_reference=true\nav_sync=false\nshaders=false\n")

    def test_design_token_path_filter(self):
        tokens = [
            "themes/classic/tokens/semantic.tokens.json", "tools/design/generate_tokens.py",
            "antumbra/generated/DesignTokens.ts", "antumbra/design_tokens/CMakeLists.txt",
            ".github/workflows/ci.yml", "tools/ci/require_ci_jobs.py",
            "docs/reference/design-tokens.md", "web/lux_player_element.mjs",
            "design/contract/contract.json", "themes/another/theme.json", "umbra/theme/bundle.cc",
            "docs/reference/theme-format.md",
        ]
        unrelated = [
            "design/README.md", "docs/guide.md", "umbra/example.cc", "CMakeLists.txt",
            "antumbra/README.md", "test/umbra/base/status_test.cc",
            "web/lux_player_element.test.mjs", "web/lux_player_element.d.mts",
        ]
        for path in tokens:
            with self.subTest(path=path):
                self.assertTrue(classify_changes.needs_tokens(path))
        for path in unrelated:
            with self.subTest(path=path):
                self.assertFalse(classify_changes.needs_tokens(path))
        self.write("docs/reference/theme-format.md")
        self.compare(self.commit())
        self.assertEqual(
            self.output(),
            "cxx=false\ntokens=true\ncpp_reference=false\nav_sync=false\nshaders=false\n")
        self.write("themes/classic/tokens/semantic.tokens.json")
        self.compare(self.commit())
        self.assertEqual(
            self.output(),
            "cxx=true\ntokens=true\ncpp_reference=false\nav_sync=false\nshaders=false\n")

    def test_site_path_filters(self):
        site = [
            "docs/guide.md", "docs/cpp-features.md", "docs/api/cpp/base.md",
            "brand/lux-badge.svg", "themes/classic/tokens/resolver.json", "design/contract/contract.json",
            "tools/site/astro.config.mjs", "tools/site/pnpm-lock.yaml",
            "tools/vale/styles/config/vocabularies/Lux/accept.txt",
            ".typos.toml", ".vale.ini", "settings/schema/player.toml",
            ".github/workflows/pages.yml", ".github/workflows/ci.yml",
            "tools/ci/classify_changes.py", "README.md", "CONTRIBUTING.md",
            "umbra/README.md", ".github/pull_request_template.md",
            "umbra/base/include/umbra/base/base.h",
            "penumbra/interface/include/penumbra/interface/port_types.h",
            "web/lux.d.ts", "web/lux_ui.d.mts", "web/generated/settings.d.mts",
        ]
        other = [
            "umbra/base/base.cc",
            "umbra/base/internal_include/umbra/base/status.h",
            "CMakeLists.txt", "cmake/triplets/x64-linux.cmake", "vcpkg.json",
            "test/sanitizers/canary.cc", "test/build/public_header_cxx23/"
            "umbra/fixture/cxx23_only.h", "LICENSE", ".github/labels.yml",
            "tools/errors/generate.py", "web/lux.mjs", "tools/web/types/positive.ts",
        ]
        for path in site:
            with self.subTest(path=path):
                self.assertTrue(classify_changes.is_site_input(path))
        for path in other:
            with self.subTest(path=path):
                self.assertFalse(classify_changes.is_site_input(path))

    def test_shader_inputs_select_the_shader_check(self):
        for path in ("penumbra/desktop/video/shaders/ui.frag.hlsl",
                     "penumbra/desktop/video/shaders/generated/ui.frag.spv",
                     "tools/shaders/generate.py",
                     "cmake/ports/sdl3-shadercross/portfile.cmake"):
            with self.subTest(path=path):
                self.assertTrue(classify_changes.is_shader_input(path))
        for path in ("penumbra/desktop/video/presenter.cc", "docs/architecture/desktop-video.md"):
            with self.subTest(path=path):
                self.assertFalse(classify_changes.is_shader_input(path))
        self.write("penumbra/desktop/video/shaders/ui.frag.hlsl")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["shaders"], "true")

    def test_av_sync_path_filter(self):
        paths = [
            "tools/av_sync/av_sync.py",
            "tools/av_sync/test_av_sync.py",
            "test/av_sync/README.md",
            ".github/workflows/ci.yml",
            ".github/workflows/av-sync-full.yml",
            "tools/ci/classify_changes.py",
        ]
        unrelated = ["docs/testing.md", "tools/conformance/assets.py"]
        for path in paths:
            with self.subTest(path=path):
                self.assertTrue(classify_changes.is_av_sync_input(path))
        for path in unrelated:
            with self.subTest(path=path):
                self.assertFalse(classify_changes.is_av_sync_input(path))
        self.write("tools/av_sync/av_sync.py")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["av_sync"], "true")
        self.base = self.git("rev-parse", "HEAD")
        self.write("docs/testing.md")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["av_sync"], "false")

    def test_cxx_only_changes_skip_the_site_and_docs_run_it(self):
        self.write("umbra/base/base.cc")
        self.write("umbra/base/internal_include/umbra/base/status.h")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["cxx"], "true")
        self.assertEqual(self.decisions()["site"], "false")
        self.write("docs/guide.md")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["cxx"], "true")
        self.assertEqual(self.decisions()["site"], "true")
        self.base = self.git("rev-parse", "HEAD")
        self.write("tools/site/src/site.mjs")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["cxx"], "false")
        self.assertEqual(self.decisions()["site"], "true")
        self.base = self.git("rev-parse", "HEAD")
        self.write("umbra/base/include/umbra/base/base.h")
        self.compare(self.commit())
        self.assertEqual(self.decisions()["cxx"], "true")
        self.assertEqual(self.decisions()["site"], "true")

    def changed_markdown(self):
        out = io.BytesIO()
        stdout = io.TextIOWrapper(out)
        with mock.patch.object(sys, "argv", ["classify", "--changed-markdown"]), \
                contextlib.redirect_stdout(stdout):
            classify_changes.main()
            stdout.flush()
        return [os.fsdecode(path) for path in out.getvalue().split(b"\0") if path]

    def test_parser_instruction_path_filter(self):
        for path, expected in (
                ("umbra/manifest/hls_parser.cc", True),
                ("umbra/base/status.h", True),
                ("penumbra/protocol/flv.cc", True),
                ("test/umbra/demux/demux_benchmark.cc", True),
                ("perf/budgets.yaml", True),
                ("tools/perf/instruction_count.py", True),
                ("settings/schema/abr.toml", True),
                ("umbra/manifest/README.md", False),
                ("tools/perf/rebuffer.py", False),
                ("penumbra/desktop/video/metal_presenter.mm", False),
                ("antumbra/apps/lux-cli/main.cc", False),
                ("docs/architecture/performance-budgets.md", False)):
            with self.subTest(path=path):
                self.git("reset", "-q", "--hard", self.base)
                self.write(path)
                self.compare(self.commit())
                self.assertEqual(self.decisions()["parser_perf"], "true" if expected else "false")

    def test_changed_markdown_lists_existing_changed_files(self):
        self.write("docs/old.md")
        self.write("docs/kept.md")
        self.base = self.commit()
        self.write("docs/new.md")
        self.write("docs/caf\u00e9.md")
        self.write("umbra/base/base.cc")
        self.git("rm", "-q", "docs/old.md")
        self.compare(self.commit())
        self.assertCountEqual(
            self.changed_markdown(), ["docs/new.md", "docs/caf\u00e9.md"])

    def test_changed_markdown_without_a_base_lists_every_markdown_file(self):
        self.write("docs/guide.md")
        self.write("README.md")
        self.commit()
        os.environ.update(EVENT="workflow_dispatch")
        self.assertCountEqual(
            self.changed_markdown(),
            ["docs/cpp-features.md", "docs/guide.md", "README.md"])

    def test_empty_failed_and_uncomparable_diffs_run_everything(self):
        self.assertEqual(self.compare(self.base), [])
        self.assertEqual(self.output(), FULL)
        with contextlib.redirect_stderr(io.StringIO()) as errors:
            self.assertIsNone(self.compare("invalid-revision"))
        self.assertIn("invalid-revision", errors.getvalue())
        self.assertEqual(self.output(), FULL)
        for event in ("workflow_dispatch", "schedule", "push", ""):
            with self.subTest(event=event):
                os.environ.update(EVENT=event, BEFORE=classify_changes.ZERO_SHA)
                self.assertIsNone(classify_changes.changed_files())
                self.assertEqual(self.output(), FULL)


if __name__ == "__main__":
    unittest.main()
