import json
import pathlib
import re
import shlex
import unittest

import yaml

from require_apple_jobs import ALWAYS_JOBS, MACOS_JOBS
from require_ci_jobs import FOUNDATION_JOBS, FULL_JOBS, FULL_PATH_JOBS, PATH_JOBS


WORKFLOWS = pathlib.Path(__file__).resolve().parents[2] / ".github/workflows"


def load(name):
    text = (WORKFLOWS / name).read_text()
    return text, yaml.load(text, Loader=yaml.BaseLoader)


class WorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("ci.yml")

    def test_pull_request_activities_and_full_run_triggers(self):
        self.assertCountEqual(
            self.workflow["on"]["pull_request"]["types"],
            ["opened", "synchronize", "reopened", "labeled"])
        self.assertNotIn("pull_request_target", self.workflow["on"])
        self.assertEqual(self.workflow["on"]["push"], {"branches": ["main"]})
        self.assertIn("schedule", self.workflow["on"])
        self.assertIn("workflow_dispatch", self.workflow["on"])

    def test_pull_requests_restore_caches_and_only_main_pushes_save_them(self):
        saver = "github.event_name == 'push' && github.ref == 'refs/heads/main'"
        saves = 0
        restores = 0
        for name, job in self.workflow["jobs"].items():
            for step in job.get("steps", []):
                uses = step.get("uses", "")
                with self.subTest(job=name, step=step.get("name")):
                    self.assertFalse(uses.startswith("actions/cache@"))
                    if uses.startswith("actions/cache/restore@"):
                        restores += 1
                    if uses.startswith("actions/cache/save@"):
                        saves += 1
                        self.assertTrue(step["if"].startswith(saver + " && "))
        self.assertGreater(restores, 0)
        self.assertGreater(saves, 0)

    def test_concurrency_groups_isolate_manual_and_scheduled_runs(self):
        self.assertEqual(
            self.workflow["concurrency"]["group"],
            "ci-${{ github.event.pull_request.number && "
            "format('pr-{0}', github.event.pull_request.number) || "
            "github.event_name == 'push' && 'main' || format('run-{0}', github.run_id) }}")
        self.assertEqual(self.workflow["concurrency"]["cancel-in-progress"],
                         "${{ github.event_name == 'pull_request' }}")

    def test_ci_ok_checks_every_job_against_its_workflow_condition(self):
        jobs = self.workflow["jobs"]
        gate = jobs["ci-ok"]
        self.assertEqual(gate["if"], "always()")
        self.assertEqual(set(gate["needs"]),
                         set(jobs) - {"ci-ok", "deploy", "demo-smoke"})
        step = gate["steps"][-1]
        self.assertEqual(step["env"], {"CI_NEEDS": "${{ toJSON(needs) }}"})
        self.assertEqual(step["run"], "python3 tools/ci/require_ci_jobs.py")

        full = "needs.changes.outputs.full_ci == 'true'"
        self.assertEqual(jobs["changes"]["outputs"]["full_ci"],
                         "${{ github.event_name != 'pull_request' || "
                         "contains(github.event.pull_request.labels.*.name, 'full-ci') }}")
        conditions = dict.fromkeys(FOUNDATION_JOBS)
        conditions.update(dict.fromkeys(FULL_JOBS, full))
        for flags, prefix in ((PATH_JOBS, ""), (FULL_PATH_JOBS, full + " && ")):
            for flag, names in flags.items():
                self.assertEqual(jobs["changes"]["outputs"][flag],
                                 f"${{{{ steps.classify.outputs.{flag} }}}}")
                condition = f"{prefix}needs.changes.outputs.{flag} == 'true'"
                conditions.update(dict.fromkeys(names, condition))
        conditions["wasm"] = f"github.event_name == 'pull_request' || ({conditions['wasm']})"
        self.assertEqual(set(conditions), set(gate["needs"]))
        for name, condition in conditions.items():
            with self.subTest(job=name):
                self.assertEqual(jobs[name].get("if"), condition)
                if condition:
                    self.assertEqual(jobs[name]["needs"], "changes")

    def test_read_only_permissions_and_credentials_are_preserved(self):
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        for job in self.workflow["jobs"].values():
            for step in job.get("steps", []):
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"], "false")

    def test_ci_installs_pinned_parser_and_runs_regressions(self):
        steps = self.workflow["jobs"]["actionlint"]["steps"]
        commands = [step.get("run", "") for step in steps]
        install = commands.index(
            'python3 -m venv "$RUNNER_TEMP/ci-venv"\n'
            '"$RUNNER_TEMP/ci-venv/bin/python" -m pip install -r tools/ci/requirements.txt\n')
        tests = commands.index(
            '"$RUNNER_TEMP/ci-venv/bin/python" -m unittest discover -s tools/ci -p \'test_*.py\'')
        checker = commands.index(
            '"$RUNNER_TEMP/ci-venv/bin/python" tools/ci/check_action_pins.py .github/workflows')
        self.assertLess(install, tests)
        self.assertLess(tests, checker)

    def test_emsdk_manager_is_pinned_and_verified_before_extraction(self):
        steps = self.workflow["jobs"]["wasm"]["steps"]
        step = next(step for step in steps if step.get("name") == "Install Emscripten SDK manager")
        self.assertRegex(step["env"]["EMSDK_MANAGER_COMMIT"], r"^[0-9a-f]{40}$")
        self.assertRegex(step["env"]["EMSDK_MANAGER_SHA256"], r"^[0-9a-f]{64}$")
        command = step["run"]
        self.assertIn("/archive/${EMSDK_MANAGER_COMMIT}.tar.gz", command)
        self.assertNotIn("/heads/main", command)
        self.assertLess(command.index("sha256sum --check --strict"), command.index("tar -xzf"))

    def test_quality_gates_share_the_compiler_pin_and_aggregate(self):
        jobs = self.workflow["jobs"]
        self.assertIn("llvm_major", jobs["changes"]["outputs"])
        for name in ("format", "tidy"):
            self.assertEqual(jobs[name]["needs"], "changes")
            self.assertIn(name, jobs["ci-ok"]["needs"])
        self.assertIn("scripts/format --check", self.text)
        self.assertIn("scripts/tidy -j 2", self.text)
        self.assertNotIn("clang-21", self.text)
        self.assertNotIn("clang++-21", self.text)
        self.assertNotIn("clang-format-21", self.text)
        self.assertNotIn("clang-tidy-21", self.text)

    def test_settings_validation_is_mandatory_and_compares_history(self):
        job = self.workflow["jobs"]["settings"]
        self.assertNotIn("if", job)
        self.assertIn("settings", self.workflow["jobs"]["ci-ok"]["needs"])
        checkout = job["steps"][0]
        self.assertEqual(checkout["with"]["fetch-depth"], "0")
        validation = job["steps"][1]
        self.assertEqual(validation["env"]["BASE"],
                         "${{ github.event.pull_request.base.sha || github.event.before }}")
        self.assertIn('tools/settings/validate.py --previous-ref "$BASE"', validation["run"])
        self.assertIn("0000000000000000000000000000000000000000", validation["run"])
        self.assertIn("python3 tools/settings/validate.py\n", validation["run"])
        self.assertEqual(job["steps"][2]["run"],
                         "python3 -m unittest discover -s tools/settings -p 'test_*.py'")
        self.assertEqual(job["steps"][3]["run"],
                         "python3 tools/settings/fuzz_validate.py --smoke 2000")
        drift = job["steps"][4]
        self.assertIn("python3 tools/settings/generate.py\n", drift["run"])
        self.assertIn("git status --porcelain", drift["run"])
        self.assertIn("exit 1", drift["run"])
        self.assertIn("Run 'python3 tools/settings/generate.py'", drift["run"])

    def test_error_catalogue_validation_remains_mandatory(self):
        job = self.workflow["jobs"]["changes"]
        self.assertNotIn("if", job)
        self.assertIn("changes", self.workflow["jobs"]["ci-ok"]["needs"])
        commands = [step.get("run", "") for step in job["steps"]]
        self.assertIn(
            "python3 tools/errors/generate.py --check\n"
            "python3 tools/errors/generate_test.py\n", commands)

    def test_foundation_jobs_always_run_and_gate_ci_ok(self):
        jobs = self.workflow["jobs"]
        for name in FOUNDATION_JOBS:
            with self.subTest(job=name):
                self.assertNotIn("if", jobs[name])
                self.assertNotIn("continue-on-error", jobs[name])
                self.assertIn(name, jobs["ci-ok"]["needs"])

    def test_compatibility_matrix_validation_is_mandatory(self):
        job = self.workflow["jobs"]["compatibility"]
        self.assertNotIn("if", job)
        self.assertIn("compatibility", self.workflow["jobs"]["ci-ok"]["needs"])
        commands = [step.get("run", "") for step in job["steps"]]
        self.assertIn("python3 tools/compatibility/generate.py --check", commands)
        self.assertIn(
            "python3 -m unittest discover -s tools/compatibility -p 'test_*.py'",
            commands)

    def test_conformance_manifest_is_validated_offline(self):
        job = self.workflow["jobs"]["conformance"]
        steps = {step["name"]: step for step in job["steps"]}
        self.assertEqual(
            steps["Validate the manifest and attribution page"]["run"],
            "python3 tools/conformance/assets.py validate\n"
            "python3 tools/conformance/assets.py attribution --check\n")
        tests = steps["Test the manifest tools"]
        self.assertEqual(tests["env"]["LUX_REQUIRE_PYYAML"], "1")
        self.assertIn("unittest discover -s tools/conformance", tests["run"])
        generated = steps["Generate and verify synthetic clips offline"]
        self.assertEqual(generated["env"]["LUX_ASSET_OFFLINE"], "1")
        self.assertEqual(generated["run"].count("fetch --tags generated"), 2)
        self.assertIn("grep -v ': cached '", generated["run"])
        self.assertNotIn("probe", " ".join(step.get("run", "") for step in job["steps"]))

    def test_av_sync_smoke_is_path_gated_and_lightweight(self):
        jobs = self.workflow["jobs"]
        classifier = jobs["changes"]["outputs"]
        self.assertEqual(classifier["av_sync"], "${{ steps.classify.outputs.av_sync }}")
        job = jobs["av_sync"]
        self.assertEqual(job["needs"], "changes")
        self.assertEqual(job["runs-on"], "ubuntu-26.04")
        self.assertNotIn("strategy", job)
        commands = "\n".join(step.get("run", "") for step in job["steps"])
        self.assertIn("unittest discover -s tools/av_sync", commands)
        self.assertIn("--duration 3", commands)
        self.assertIn("tools/av_sync/verify_clip.py", commands)
        self.assertIn(
            '(cd "$RUNNER_TEMP/av-sync" && "$GITHUB_WORKSPACE/build/debug/test/av_sync_capture_runner"',
            commands)
        self.assertIn("av_sync", jobs["ci-ok"]["needs"])

    def test_av_sync_full_matrix_is_schedule_and_dispatch_only(self):
        _, workflow = load("av-sync-full.yml")
        self.assertEqual(set(workflow["on"]), {"schedule", "workflow_dispatch"})
        job = workflow["jobs"]["matrix"]
        matrix = job["strategy"]["matrix"]
        self.assertCountEqual(matrix["runner"], ["ubuntu-26.04", "macos-26"])
        self.assertEqual(
            matrix["container"],
            """${{ fromJSON(inputs.playback_rates && '["mp4"]' || '["mp4","ts","webm"]') }}""")
        self.assertEqual(
            matrix["rate"],
            """${{ fromJSON(inputs.playback_rates && '["0.5","2.0"]' || '["1.0"]') }}""")
        commands = "\n".join(step.get("run", "") for step in job["steps"])
        self.assertIn(
            '(cd "$RUNNER_TEMP/av-sync" && "$GITHUB_WORKSPACE/build/debug/test/av_sync_capture_runner"',
            commands)
        analysis = next(line for line in commands.replace("\\\n", " ").splitlines()
                        if "python3 tools/av_sync/av_sync.py analyse" in line)
        arguments = shlex.split(analysis)
        self.assertIn("--enforce", arguments)
        self.assertIn("--require-steady-state", arguments)
        for fps in ("23.976", "25", "29.97", "50", "59.94"):
            self.assertIn(fps, commands)
        for sample_rate in ("44100", "48000"):
            self.assertIn(sample_rate, commands)
        steps = {step["name"]: step for step in job["steps"]}
        self.assertEqual(steps["Test analyser, generate full variants and capture playback"]["if"],
                         "${{ !inputs.playback_rates }}")
        long_capture = steps["Capture ten minutes of playback"]
        self.assertIn("!inputs.playback_rates", long_capture["if"])
        self.assertIn("!cancelled()", long_capture["if"])
        self.assertIn("steps.capture_runner.outcome == 'success'", long_capture["if"])
        long_run = long_capture["run"].replace("\\\n", " ")
        self.assertIn("--duration 600", long_run)
        self.assertIn("--timeout 900", long_run)
        long_analysis = next(line for line in long_run.splitlines()
                             if "python3 tools/av_sync/av_sync.py analyse" in line)
        arguments = shlex.split(long_analysis)
        self.assertIn("--enforce", arguments)
        self.assertIn("--require-steady-state", arguments)
        self.assertEqual(arguments[arguments.index("--expected-markers") + 1], "600")
        self.assertGreaterEqual(int(job["timeout-minutes"]), 90)
        for step in job["steps"]:
            action = step.get("uses", "")
            if action.startswith("actions/"):
                self.assertRegex(action, r"\Aactions/[^@]+@[0-9a-f]{40}\Z")

    def test_av_sync_playback_rates_use_the_strict_capture_and_save_evidence(self):
        _, workflow = load("av-sync-full.yml")
        rate_input = workflow["on"]["workflow_dispatch"]["inputs"]["playback_rates"]
        self.assertEqual(rate_input["type"], "boolean")
        self.assertEqual(rate_input["default"], "false")
        steps = {step["name"]: step for step in workflow["jobs"]["matrix"]["steps"]}
        rated = steps["Capture ten minutes at the selected playback rate"]
        self.assertEqual(rated["if"], "${{ inputs.playback_rates }}")
        self.assertEqual(rated["env"]["RATE"], "${{ matrix.rate }}")
        self.assertIn("test/av_sync/capture_integration.py --long", rated["run"])
        self.assertIn('--output-dir "$RUNNER_TEMP/av-sync/rate"', rated["run"])
        self.assertIn('"$RATE"', rated["run"])
        upload = steps["Upload real playback analyser report"]
        self.assertEqual(upload["if"], "always()")
        self.assertIn("matrix.rate", upload["with"]["name"])
        self.assertIn("${{ runner.temp }}/av-sync/rate", upload["with"]["path"].splitlines())

    def test_evidence_playback_is_schedule_and_dispatch_only(self):
        steps = self.workflow["jobs"]["build"]["steps"]
        evidence = next(step for step in steps if step["name"] == "Check playback evidence")
        self.assertEqual(
            evidence["if"],
            "(github.event_name == 'schedule' || github.event_name == 'workflow_dispatch')"
            " && matrix.id != 'linux-clang'")
        self.assertEqual(evidence["env"]["LUX_ASSET_OFFLINE"], "1")
        self.assertIn("cmake --preset debug -DLUX_CONFORMANCE_ASSETS=ON", evidence["run"])
        self.assertIn(r"ctest --preset debug -R '^conformance\.evidence\.'", evidence["run"])
        summary = next(step for step in steps if step["name"] == "Summarize")
        self.assertEqual(summary["if"], "always()")
        self.assertIn(
            'cp -R build/debug/test/conformance/evidence-runs "$RUNNER_TEMP/reports/"',
            summary["run"])
        upload = next(step for step in steps
                      if step.get("uses", "").startswith("actions/upload-artifact"))
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["path"], "${{ runner.temp }}/reports")

    def test_remote_probe_reports_its_result_to_ci_ok(self):
        jobs = self.workflow["jobs"]
        remote = jobs["conformance-remote"]
        self.assertNotIn("continue-on-error", remote)
        self.assertIn("conformance-remote", jobs["ci-ok"]["needs"])
        self.assertNotIn("conformance-remote", FOUNDATION_JOBS)
        commands = [step.get("run", "") for step in remote["steps"]]
        self.assertIn("python3 tools/conformance/assets.py probe", commands)
        self.assertTrue(any("fetch --kind download" in command for command in commands))

    def test_licence_inventory_covers_each_supported_native_triplet(self):
        job = self.workflow["jobs"]["licence"]
        self.assertIn("licence", self.workflow["jobs"]["ci-ok"]["needs"])
        targets = {entry["triplet"] for entry in job["strategy"]["matrix"]["include"]}
        self.assertEqual(targets, {"x64-linux", "arm64-osx"})
        commands = [step.get("run", "") for step in job["steps"]]
        install = next(command for command in commands
                       if "vcpkg install" in command)
        inventory = next(command for command in commands
                         if "third_party.py check" in command)
        policy = next(command for command in commands
                      if "third_party.py policy" in command)
        self.assertIn("--x-feature=desktop --x-feature=tests", install)
        self.assertIn("--x-no-default-features", install)
        self.assertLess(commands.index(install), commands.index(inventory))
        self.assertLess(commands.index(inventory), commands.index(policy))

    def test_sanitizer_legs_are_classified_and_required_by_ci_ok(self):
        jobs = self.workflow["jobs"]
        sanitizer = jobs["sanitizers"]
        self.assertEqual(sanitizer["needs"], "changes")
        matrix = sanitizer["strategy"]["matrix"]["include"]
        self.assertCountEqual(
            [entry["triplet"] for entry in matrix],
            ["x64-linux-asan", "x64-linux-tsan", "arm64-osx-asan"])
        self.assertIn("sanitizers", jobs["ci-ok"]["needs"])
        checkout = next(
            step for step in jobs["ci-ok"]["steps"]
            if step.get("name") == "Check out")
        self.assertRegex(checkout["uses"], r"\Aactions/checkout@[0-9a-f]{40}\Z")

    def test_linux_gpu_suites_have_a_display_without_skipping_tests(self):
        for job_name, suite_names in (
                ("build", ("Test debug", "Test release",
                           "Run quarantined tests without gating")),
                ("sanitizers", ("Test full sanitizer suite",))):
            with self.subTest(job=job_name):
                job = self.workflow["jobs"][job_name]
                self.assertIn("LUX_REQUIRE_GPU", job["env"])
                steps = {step["name"]: step for step in job["steps"]}
                packages = steps["Install Linux packages"]["run"]
                self.assertIn("xvfb", packages)
                self.assertIn("xauth", packages)
                for name in suite_names:
                    command = steps[name]["run"]
                    self.assertIn('if [ "$RUNNER_OS" = "Linux" ]', command)
                    self.assertIn("xvfb-run -a ctest ", command)
                    self.assertIn("else\n  ctest ", command)

    def test_design_token_jobs_are_classified_pinned_and_required(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["changes"]["outputs"]["tokens"],
                         "${{ steps.classify.outputs.tokens }}")
        for name in ("tokens", "tokens_swift", "tokens_validate"):
            with self.subTest(job=name):
                self.assertEqual(jobs[name]["needs"], "changes")
                self.assertIn(name, jobs["ci-ok"]["needs"])
        validate_commands = "\n".join(
            step.get("run", "") for step in jobs["tokens_validate"]["steps"])
        self.assertIn("python3 tools/design/check_tokens.py", validate_commands)
        self.assertIn("python3 tools/design/check_drift.py", validate_commands)
        steps = {step["name"]: step for step in jobs["tokens"]["steps"]}
        self.assertRegex(steps["Set up the pinned Node.js"]["with"]["node-version"],
                         r"^\d+\.\d+\.\d+$")
        self.assertRegex(steps["Set up the pinned JDK"]["with"]["java-version"],
                         r"^\d+\.\d+\.\d+\+\d+$")
        kotlin = steps["Install the pinned Kotlin compiler"]
        self.assertRegex(kotlin["env"]["KOTLIN_VERSION"], r"^\d+\.\d+\.\d+$")
        self.assertRegex(kotlin["env"]["KOTLIN_SHA256"], r"^[0-9a-f]{64}$")
        self.assertIn("sha256sum --check --strict", kotlin["run"])
        commands = "\n".join(step.get("run", "") for step in jobs["tokens"]["steps"])
        for command in (
                "npm ci --ignore-scripts",
                "python3 -m unittest discover -s tools/design -p 'test_*.py'",
                "python3 tools/design/generate_tokens.py --check",
                "npm run typecheck", "npm run lint:css", "kotlinc -Werror",
                "python3 tools/design/golden_tokens.py --css",
                "tools/design/golden/dump.ts", "-jar \"$RUNNER_TEMP/design-tokens.jar\""):
            self.assertIn(command, commands)
        swift = jobs["tokens_swift"]
        self.assertEqual(swift["runs-on"], "macos-26")
        self.assertEqual(swift["env"]["DEVELOPER_DIR"],
                         "/Applications/Xcode_26.6.app/Contents/Developer")
        swift_commands = "\n".join(step.get("run", "") for step in swift["steps"])
        self.assertIn(
            "swiftc -typecheck -warnings-as-errors antumbra/generated/DesignTokens.swift",
            swift_commands)
        self.assertIn("python3 tools/design/golden_tokens.py --run", swift_commands)

    def test_sanitizer_runtime_options_and_instrumentation_checks(self):
        sanitizer = self.workflow["jobs"]["sanitizers"]
        matrix = sanitizer["strategy"]["matrix"]["include"]
        address = [entry for entry in matrix
                   if entry["sanitizer"] == "address"]
        linux_address = [entry for entry in address
                         if entry["runner"] == "ubuntu-26.04"]
        macos_address = [entry for entry in address
                         if entry["runner"] == "macos-26"]
        thread = [entry for entry in matrix
                  if entry["sanitizer"] == "thread"]
        self.assertEqual(len(address), 2)
        self.assertEqual(len(linux_address), 1)
        self.assertEqual(len(macos_address), 1)
        self.assertEqual(len(thread), 1)
        for entry in linux_address:
            self.assertEqual(
                entry["asan_options"],
                "detect_stack_use_after_return=1:strict_string_checks=1:detect_leaks=1")
            self.assertEqual(
                entry["ubsan_options"],
                "print_stacktrace=1:halt_on_error=1")
        self.assertEqual(
            macos_address[0]["asan_options"],
            "detect_stack_use_after_return=1:strict_string_checks=1:"
            "intercept_strndup=0")
        self.assertEqual(
            thread[0]["tsan_options"],
            "halt_on_error=1:second_deadlock_stack=1")
        commands = [step.get("run", "") for step in sanitizer["steps"]]
        steps = {step["name"]: step for step in sanitizer["steps"]}
        self.assertNotIn("Test macOS sanitizer window tests", steps)
        self.assertNotIn(" -E ", steps["Test full sanitizer suite"]["run"])
        self.assertTrue(any("verify_sanitizer_instrumentation.py" in command
                            for command in commands))
        self.assertTrue(any("sanitizer_canary" in command
                            for command in commands))

    def test_linux_window_tests_have_a_display(self):
        for job_name, test_names in (
                ("build", ("Test debug", "Test release")),
                ("sanitizers", ("Test full sanitizer suite",))):
            steps = self.workflow["jobs"][job_name]["steps"]
            install = next(step["run"] for step in steps
                           if step.get("name") == "Install Linux packages")
            self.assertIn("xvfb xauth", install)
            for name in test_names:
                command = next(step["run"] for step in steps
                               if step.get("name") == name)
                self.assertIn('if [ "$RUNNER_OS" = "Linux" ]', command)
                self.assertIn("xvfb-run -a ctest", command)

    def test_cpp_reference_is_classified_pinned_and_required_by_ci_ok(self):
        jobs = self.workflow["jobs"]
        job = jobs["cpp-reference"]
        self.assertEqual(job["needs"], "changes")
        self.assertEqual(jobs["changes"]["outputs"]["cpp_reference"],
                         "${{ steps.classify.outputs.cpp_reference }}")
        self.assertIn("cpp-reference", jobs["ci-ok"]["needs"])
        commands = [step.get("run", "") for step in job["steps"]]
        install = next(index for index, command in enumerate(commands)
                       if "tools/cpp-reference/doxygen.py --install-dir"
                       in command)
        tests = commands.index(
            "python3 -m unittest discover -s tools/cpp-reference -p 'test_*.py'")
        build = commands.index(
            'python3 tools/cpp-reference/build_reference.py --output '
            '"$RUNNER_TEMP/api/cpp"')
        self.assertLess(install, tests)
        self.assertLess(tests, build)

    def test_fuzz_smoke_is_classified_pinned_and_required_by_ci_ok(self):
        jobs = self.workflow["jobs"]
        fuzz = jobs["fuzz"]
        self.assertEqual(fuzz["needs"], "changes")
        self.assertEqual(fuzz["runs-on"], "ubuntu-26.04")
        self.assertEqual(fuzz["env"]["LLVM_MAJOR"],
                         "${{ needs.changes.outputs.llvm_major }}")
        self.assertIn("detect_leaks=1", fuzz["env"]["ASAN_OPTIONS"])
        self.assertIn("halt_on_error=1", fuzz["env"]["UBSAN_OPTIONS"])
        self.assertIn("fuzz", jobs["ci-ok"]["needs"])
        steps = fuzz["steps"]
        commands = [step.get("run", "") for step in steps]
        install = next(command for command in commands
                       if "libclang-rt-" in command)
        self.assertIn('"clang-$LLVM_MAJOR" "libclang-rt-$LLVM_MAJOR-dev" '
                      '"llvm-$LLVM_MAJOR"', install)
        self.assertIn('echo "CXX=clang++-$LLVM_MAJOR"', install)
        configure = commands.index(
            "cmake --preset fuzz -DVCPKG_TARGET_TRIPLET=x64-linux-asan")
        build = commands.index("cmake --build --preset fuzz")
        smoke = next(index for index, step in enumerate(steps)
                     if step.get("id") == "fuzz-smoke")
        canary_configure = commands.index(
            "cmake --preset fuzz -DVCPKG_TARGET_TRIPLET=x64-linux-asan "
            "-DLUX_FUZZ_CANARIES=ON")
        canary_build = commands.index(
            "cmake --build --preset fuzz --target lux_fuzz_canaries")
        canaries = next(index for index, command in enumerate(commands)
                        if command.startswith(
                            "ctest --preset fuzz -L fuzz_canary "))
        self.assertLess(configure, build)
        self.assertLess(build, smoke)
        self.assertIn(
            'ctest --preset fuzz --parallel "$(nproc)" --output-junit ',
            commands[smoke])
        self.assertLessEqual(int(fuzz["timeout-minutes"]), 90)
        coverage = next(index for index, step in enumerate(steps)
                        if step.get("name") == "Report demux parser coverage")
        self.assertLess(smoke, coverage)
        self.assertIn("report_demux_coverage.py", commands[coverage])
        text_coverage = next(
            index for index, step in enumerate(steps)
            if step.get("name") == "Report text parser coverage")
        self.assertLess(smoke, text_coverage)
        self.assertIn("report_text_coverage.py", commands[text_coverage])
        self.assertIn("text-coverage", commands[text_coverage])
        self.assertLess(smoke, canary_configure)
        self.assertLess(canary_configure, canary_build)
        self.assertLess(canary_build, canaries)
        reports = "${{ runner.temp }}/reports/fuzz"
        self.assertEqual(steps[smoke]["env"]["LUX_FUZZ_REPORT_DIR"],
                         reports)
        self.assertIn("%p-%m.profraw",
                      steps[smoke]["env"]["LLVM_PROFILE_FILE"])
        self.assertEqual(steps[canaries]["env"]["LUX_FUZZ_REPORT_DIR"],
                         reports)
        upload = next(step for step in steps
                      if step.get("uses", "").startswith(
                          "actions/upload-artifact@"))
        self.assertEqual(
            upload["uses"],
            "actions/upload-artifact@cf430e030ddbb5b0abf93d22962f4752f3646cd9")
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["path"], "${{ runner.temp }}/reports")
        self.assertIn("summarize_fuzz.py", "\n".join(commands))

    def test_windows_engine_job_is_classified_pinned_and_required_by_ci_ok(self):
        jobs = self.workflow["jobs"]
        windows = jobs["windows"]
        self.assertEqual(windows["needs"], "changes")
        self.assertEqual(windows["runs-on"], "windows-2025-vs2026")
        self.assertEqual(windows["defaults"]["run"]["shell"], "bash")
        self.assertEqual(windows["env"]["TRIPLET"], "x64-windows-clang")
        llvm_major = (pathlib.Path(__file__).resolve().parent
                      / "llvm-major").read_text().strip()
        self.assertRegex(windows["env"]["LLVM_VERSION"],
                         rf"\A{llvm_major}\.[0-9]+\.[0-9]+\Z")
        self.assertRegex(windows["env"]["LLVM_SHA256"], r"\A[0-9a-f]{64}\Z")
        self.assertIn("windows", jobs["ci-ok"]["needs"])
        steps = windows["steps"]
        commands = [step.get("run", "") for step in steps]
        self.assertIn("sha256sum --check --strict", "\n".join(commands))
        install = next(index for index, command in enumerate(commands)
                       if command.startswith("../vcpkg/vcpkg install "))
        self.assertIn("--x-feature=desktop --x-feature=tests",
                      commands[install])
        self.assertIn("--x-no-default-features", commands[install])
        configure = commands.index("cmake --preset windows-debug")
        self.assertLess(install, configure)
        self.assertEqual(
            [command for command in commands
             if command.startswith(("cmake --build", "ctest"))],
            ["cmake --build --preset windows-debug",
             'ctest --preset windows-debug --output-junit '
             '"$RUNNER_TEMP/reports/junit/debug.xml"',
             "cmake --build --preset windows-release",
             'ctest --preset windows-release --output-junit '
             '"$RUNNER_TEMP/reports/junit/release.xml"'])
        self.assertFalse(any(step.get("uses", "").startswith("actions/cache/")
                             for step in steps))

    def test_windows_presets_build_the_engine_only_with_the_overlay_triplet(self):
        presets = json.loads((pathlib.Path(__file__).resolve().parents[2]
                              / "CMakePresets.json").read_text())
        configure = {preset["name"]: preset
                     for preset in presets["configurePresets"]}
        base = configure["windows"]
        self.assertEqual(base["generator"], "Ninja")
        self.assertEqual(base["condition"]["rhs"], "Windows")
        self.assertEqual(base["cacheVariables"]["LUX_PORT"], "none")
        self.assertEqual(base["cacheVariables"]["VCPKG_TARGET_TRIPLET"],
                         "x64-windows-clang")
        self.assertNotIn("CMAKE_CXX_COMPILER", base["cacheVariables"])
        for name, build_type in (("windows-debug", "Debug"),
                                 ("windows-release", "Release")):
            self.assertEqual(configure[name]["inherits"], "windows")
            self.assertEqual(
                configure[name]["cacheVariables"]["CMAKE_BUILD_TYPE"],
                build_type)
        triplet = (pathlib.Path(__file__).resolve().parents[2]
                   / "cmake/triplets/x64-windows.cmake").read_text()
        self.assertIn("VCPKG_LIBRARY_LINKAGE static", triplet)
        self.assertIn('PORT STREQUAL "ffmpeg"', triplet)

    def test_fuzz_preset_builds_and_runs_only_the_fuzz_targets(self):
        presets = json.loads((pathlib.Path(__file__).resolve().parents[2]
                              / "CMakePresets.json").read_text())

        def named(kind):
            return next(preset for preset in presets[kind]
                        if preset["name"] == "fuzz")

        configure = named("configurePresets")
        self.assertEqual(configure["inherits"], "asan")
        self.assertIs(configure["cacheVariables"]["LUX_FUZZING"], True)
        self.assertEqual(configure["cacheVariables"]["LUX_PORT"], "none")
        self.assertEqual(named("buildPresets")["targets"], ["lux_fuzz"])
        test = named("testPresets")
        self.assertEqual(test["filter"]["include"]["label"], "^fuzz_")
        self.assertEqual(test["execution"]["noTestsAction"], "error")
        self.assertEqual(
            [step["type"] for step in named("workflowPresets")["steps"]],
            ["configure", "build", "test"])

    def test_site_jobs_are_classified_and_required_by_ci_ok(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["changes"]["outputs"]["site"],
                         "${{ steps.classify.outputs.site }}")
        for name in ("prose", "site"):
            self.assertEqual(jobs[name]["needs"], "changes")
            self.assertIn(name, jobs["ci-ok"]["needs"])

    def test_wasm_reports_run_on_pull_requests_and_conformance_is_classified(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["changes"]["outputs"]["wasm"],
                         "${{ steps.classify.outputs.wasm }}")
        job = jobs["wasm"]
        self.assertEqual(job["needs"], "changes")
        self.assertEqual(job["runs-on"], "ubuntu-26.04")
        self.assertIn("wasm", jobs["ci-ok"]["needs"])
        self.assertEqual(job["env"]["WASM_CONFORMANCE"],
                         "${{ needs.changes.outputs.full_ci == 'true' && "
                         "needs.changes.outputs.wasm == 'true' }}")
        steps = {step["name"]: step for step in job["steps"]}
        current = steps["Build current WASM release bundles"]
        base = steps["Build base WASM release bundles"]
        self.assertEqual(current["working-directory"], "src")
        self.assertNotIn("if", current)
        self.assertEqual(base["working-directory"], "base")
        self.assertEqual(base["if"], "github.event_name == 'pull_request'")
        self.assertEqual(base["run"], current["run"])
        self.assertIn("for preset in wasm-release wasm-threaded;", current["run"])
        self.assertIn("--target lux_web_bindings", current["run"])
        self.assertNotIn("if", steps["Measure WASM startup and HLS playback"])
        self.assertIn("steps.wasm_build.outcome", steps["Measure and check WASM bundle sizes"]["if"])
        conformance = "Build and test every WASM variant"
        self.assertIn("cmake --workflow --preset wasm-debug", steps[conformance]["run"])
        self.assertIn('ctest --preset "$preset"', steps[conformance]["run"])
        self.assertEqual(steps[conformance]["if"],
                         "${{ !cancelled() && env.WASM_CONFORMANCE == 'true' && "
                         "steps.wasm_build.outcome == 'success' }}")
        names = list(steps)
        self.assertLess(names.index("Publish WASM startup report"), names.index(conformance))
        self.assertLess(names.index("Publish WASM size report"), names.index(conformance))
        sdk_steps = (
            "Install the locked TypeScript compiler",
            "Pack and test the installed web SDK",
            "Upload the tested web SDK tarball",
            conformance,
        )
        self.assertEqual(list(map(names.index, sdk_steps)), sorted(map(names.index, sdk_steps)))
        for name in sdk_steps[:-1]:
            self.assertNotIn("if", steps[name])
        for name in names[names.index(conformance) + 1:]:
            self.assertEqual(steps[name]["if"], "env.WASM_CONFORMANCE == 'true'")

    def test_pages_workflow_is_called_with_only_the_tokens_it_needs(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["site"]["uses"], "./.github/workflows/pages.yml")
        self.assertEqual(jobs["site"]["with"]["include-cpp-reference"],
                         "${{ " + jobs["cpp-reference"]["if"] + " }}")
        self.assertEqual(jobs["site"]["permissions"], {"contents": "read"})
        for name, job in jobs.items():
            if name != "deploy":
                self.assertNotIn("pages", job.get("permissions", {}))
                self.assertNotIn("id-token", job.get("permissions", {}))

    def test_prose_checks_use_pinned_tools_and_changed_markdown(self):
        steps = self.workflow["jobs"]["prose"]["steps"]
        install = steps[1]
        for name in ("TYPOS", "VALE", "GOOGLE_STYLE"):
            self.assertRegex(install["env"][f"{name}_SHA256"], r"^[0-9a-f]{64}$")
        self.assertEqual(install["run"].count("sha256sum --check --strict"), 3)
        commands = "\n".join(step.get("run", "") for step in steps)
        self.assertIn("typos --format brief", commands)
        self.assertIn("typos --config .typos-adr.toml", commands)
        self.assertIn("classify_changes.py --changed-markdown", commands)
        self.assertIn("xargs -0 vale", commands)


class AppleWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("apple.yml")

    def test_pull_request_filter_includes_configuration_and_coverage_inputs(self):
        paths = self.workflow["on"]["pull_request"]["paths"]
        for path in ("CMakeLists.txt", "CMakePresets.json", "cmake/**", "vcpkg.json",
                     "umbra/**", "penumbra/interface/**", "penumbra/apple/**",
                     "antumbra/generated/*.swift", "antumbra/generated/apple/**",
                     "tools/apple/**", "docs/api/swift/**",
                     "docs/architecture/apple-packaging.md",
                     ".github/workflows/apple.yml"):
            self.assertIn(path, paths)

    def test_labelling_a_pull_request_starts_the_workflow(self):
        self.assertCountEqual(self.workflow["on"]["pull_request"]["types"],
                              ["opened", "synchronize", "reopened", "labeled"])

    def test_main_pushes_can_save_cache_without_pull_request_writes(self):
        self.assertEqual(self.workflow["on"]["push"]["branches"], ["main"])
        for path in self.workflow["on"]["pull_request"]["paths"]:
            self.assertIn(path, self.workflow["on"]["push"]["paths"])
        steps = self.workflow["jobs"]["apple-xcframework"]["steps"]
        save = next(step for step in steps
                    if step.get("uses", "").startswith("actions/cache/save@"))
        self.assertEqual(
            save["if"],
            "github.event_name == 'push' && github.ref == 'refs/heads/main' "
            "&& steps.cache.outputs.cache-hit != 'true'")

    def test_gate_selects_macos_jobs_for_main_label_and_apple_paths(self):
        gate = self.workflow["jobs"]["gate"]
        self.assertEqual(gate["runs-on"], "ubuntu-26.04")
        self.assertEqual(
            gate["outputs"]["run"],
            "${{ github.event_name != 'pull_request' || "
            "contains(github.event.pull_request.labels.*.name, 'full-ci') || "
            "steps.classify.outputs.apple == 'true' }}")
        classify = next(step for step in gate["steps"] if step.get("id") == "classify")
        self.assertEqual(classify["run"],
                         'python3 tools/ci/classify_apple.py >> "$GITHUB_OUTPUT"')
        self.assertEqual(classify["env"]["EVENT"], "${{ github.event_name }}")
        checkout = gate["steps"][0]
        self.assertEqual(checkout["with"]["fetch-depth"], "0")

    def test_macos_jobs_wait_for_the_gate(self):
        jobs = self.workflow["jobs"]
        for name in ("apple-xcframework", "simulator"):
            with self.subTest(job=name):
                self.assertEqual(jobs[name]["runs-on"], "macos-26")
                self.assertEqual(jobs[name]["if"], "needs.gate.outputs.run == 'true'")
                self.assertIn("gate", jobs[name]["needs"])
        self.assertEqual(jobs["simulator-matrix"]["runs-on"], "ubuntu-26.04")

    def test_summary_job_checks_every_job_against_the_gate(self):
        jobs = self.workflow["jobs"]
        summary = jobs["apple-ok"]
        self.assertEqual(summary["if"], "always()")
        self.assertEqual(set(summary["needs"]), set(jobs) - {"apple-ok"})
        step = summary["steps"][-1]
        self.assertEqual(step["env"], {"APPLE_NEEDS": "${{ toJSON(needs) }}"})
        self.assertEqual(step["run"], "python3 tools/ci/require_apple_jobs.py")
        self.assertEqual(set(ALWAYS_JOBS + MACOS_JOBS), set(jobs) - {"apple-ok"})


class WorkflowQueuePolicyTest(unittest.TestCase):
    workflows = tuple(sorted(path.name for path in WORKFLOWS.glob("*.yml")))
    gating = ("needs.changes.outputs.full_ci == 'true'",
              "needs.gate.outputs.run == 'true'",
              "contains(github.event.pull_request.labels.*.name, 'full-ci')")
    exempt_macos_jobs = frozenset({("ci.yml", "tokens_swift"),
                                  ("web-conformance.yml", "browsers")})

    def triggered_workflows(self):
        for name in self.workflows:
            _, workflow = load(name)
            if {"push", "pull_request"} & set(workflow["on"]):
                yield name, workflow

    def test_pull_request_and_push_workflows_exist(self):
        names = {name for name, _ in self.triggered_workflows()}
        self.assertTrue({"ci.yml", "codeql.yml", "apple.yml", "dependency-scan.yml"} <= names)

    def test_every_workflow_declares_concurrency_unless_only_called(self):
        for name in self.workflows:
            _, workflow = load(name)
            if "workflow_call" in workflow["on"]:
                continue
            with self.subTest(workflow=name):
                self.assertIn("concurrency", workflow)
                if not {"push", "pull_request"} & set(workflow["on"]):
                    self.assertIn("github.run_id", workflow["concurrency"]["group"])
                    self.assertEqual(workflow["concurrency"]["cancel-in-progress"], "false")

    def test_push_and_pull_request_workflows_share_the_queue_policy(self):
        group = re.compile(
            r"[a-z-]+-\$\{\{ github\.event\.pull_request\.number && "
            r"format\('pr-\{0\}', github\.event\.pull_request\.number\) \|\| "
            r"github\.event_name == 'push' && 'main' \|\| format\('run-\{0\}', github\.run_id\) \}\}")
        for name, workflow in self.triggered_workflows():
            with self.subTest(workflow=name):
                self.assertIsNotNone(group.fullmatch(workflow["concurrency"]["group"]))
                self.assertEqual(workflow["concurrency"]["cancel-in-progress"],
                                 "${{ github.event_name == 'pull_request' }}")
                self.assertEqual(workflow["on"]["push"]["branches"], ["main"])
                self.assertNotIn("pull_request_target", workflow["on"])
                if "pull_request" in workflow["on"]:
                    self.assertIn("labeled", workflow["on"]["pull_request"]["types"])
                    self.assertNotIn("branches", workflow["on"]["pull_request"])

    def test_concurrency_groups_are_unique_per_workflow(self):
        prefixes = [workflow["concurrency"]["group"].split("-${{")[0]
                    for _, workflow in self.triggered_workflows()]
        self.assertEqual(len(prefixes), len(set(prefixes)))

    def test_macos_jobs_do_not_run_by_default_on_pull_requests(self):
        for name, workflow in self.triggered_workflows():
            jobs = workflow["jobs"]
            for job_name, job in jobs.items():
                if "macos" not in str(job.get("runs-on", "")) + str(job.get("strategy", "")):
                    continue
                with self.subTest(workflow=name, job=job_name):
                    if (name, job_name) in self.exempt_macos_jobs:
                        continue
                    self.assertTrue(self.is_gated(jobs, job_name))

    def is_gated(self, jobs, job_name, seen=()):
        job = jobs[job_name]
        if any(gate in job.get("if", "") for gate in self.gating):
            return True
        needs = job.get("needs", [])
        needs = [needs] if isinstance(needs, str) else needs
        return any(self.is_gated(jobs, need, seen + (job_name,))
                   for need in needs if need not in seen)

    def test_gating_detection_rejects_ungated_macos_jobs(self):
        jobs = {"gate": {"if": "always()"}, "mac": {"needs": ["gate"], "if": "always()"}}
        self.assertFalse(self.is_gated(jobs, "mac"))
        jobs["gate"]["if"] = "needs.changes.outputs.full_ci == 'true'"
        self.assertTrue(self.is_gated(jobs, "mac"))

    def test_dependency_scan_reacts_only_to_its_own_workflow_file(self):
        _, workflow = load("dependency-scan.yml")
        for event in ("pull_request", "push"):
            paths = workflow["on"][event]["paths"]
            with self.subTest(event=event):
                self.assertNotIn(".github/workflows/**", paths)
                self.assertEqual([path for path in paths if path.startswith(".github/")],
                                 [".github/workflows/dependency-scan.yml"])
        self.assertTrue(workflow["on"]["schedule"])


class WebConformanceWorkflowTest(unittest.TestCase):
    def test_desktop_runs_on_relevant_pull_requests_without_a_label(self):
        _, workflow = load("web-conformance.yml")
        triggers = workflow["on"]
        paths = triggers["pull_request"]["paths"]
        self.assertCountEqual(paths, triggers["push"]["paths"])
        self.assertTrue({"web/**", "penumbra/web/**", "tools/site/demo/**",
                         "umbra/c_api/**", "test/fixtures/web/**",
                         "tools/site/pnpm-workspace.yaml", "tools/web/prepare-source-map.mjs",
                         "tools/site/scripts/player-element-engine.browser.test.mjs",
                         ".github/workflows/web-conformance.yml"} <= set(paths))
        self.assertTrue(all("*" not in path.split("/")[0] for path in paths))
        self.assertTrue({"opened", "synchronize", "reopened"} <=
                        set(triggers["pull_request"]["types"]))
        self.assertNotIn("if", workflow["jobs"]["browsers"])

    def test_android_still_requires_full_ci_on_pull_requests(self):
        _, workflow = load("web-conformance.yml")
        jobs = workflow["jobs"]
        desktop = jobs["browsers"]
        upload = next(step for step in desktop["steps"] if step.get("id") == "engine")
        self.assertEqual(upload.get("if"), "github.event_name != 'pull_request' || "
                         "contains(github.event.pull_request.labels.*.name, 'full-ci')")
        self.assertEqual(desktop["outputs"]["engine-uploaded"],
                         "${{ steps.engine.outcome == 'success' }}")
        self.assertEqual(jobs["android"]["needs"], "browsers")
        self.assertIn("needs.browsers.outputs.engine-uploaded == 'true'", jobs["android"]["if"])

    def test_desktop_browsers_run_the_same_suite_and_upload_failure_traces(self):
        _, workflow = load("web-conformance.yml")
        job = workflow["jobs"]["browsers"]
        steps = job["steps"]
        playback = {step["env"]["LUX_BROWSER"]: step["run"] for step in steps
                    if "LUX_BROWSER" in step.get("env", {})}
        self.assertEqual(set(playback), {"chromium", "chrome", "msedge", "firefox", "webkit"})
        self.assertEqual(set(playback.values()), {"node --test scripts/player-element-engine.browser.test.mjs"})
        install = {step["id"]: step["run"] for step in steps if step.get("id") in {"chrome", "edge"}}
        self.assertEqual(install, {"chrome": "pnpm exec playwright install chrome",
                                  "edge": "pnpm exec playwright install msedge"})
        trace_upload = next(step for step in steps if step.get("with", {}).get("name") == "mse-desktop-traces")
        self.assertEqual(trace_upload["if"], "failure()")
        self.assertEqual(trace_upload["with"]["path"], "${{ env.LUX_MSE_TRACE_DIR }}")
        self.assertIn("LUX_MSE_TRACE_DIR", job["env"])
        self.assertEqual(workflow["on"]["schedule"], [{"cron": "41 3 * * *"}])


class PagesWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("pages.yml")

    def test_runs_only_when_called_or_scheduled(self):
        self.assertCountEqual(self.workflow["on"],
                              ["workflow_call", "schedule"])
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})

    def test_only_the_deploy_job_can_write_pages(self):
        jobs = self.workflow["jobs"]
        for job in jobs.values():
            self.assertNotIn("permissions", job)
        for workflow in ("ci.yml", "pages-deploy.yml"):
            deploy = load(workflow)[1]["jobs"]["deploy"]
            self.assertEqual(deploy["permissions"],
                             {"pages": "write", "id-token": "write"})
            self.assertEqual(deploy["needs"], "site")
            self.assertIn("github.ref == 'refs/heads/main'", deploy["if"])
            self.assertEqual(deploy["environment"]["name"], "github-pages")
            self.assertEqual(deploy["concurrency"],
                             {"group": "pages", "cancel-in-progress": "false"})
            self.assertEqual(len(deploy["steps"]), 1)
            self.assertTrue(deploy["steps"][0]["uses"].startswith(
                "actions/deploy-pages@"))
        self.assertEqual(set(load("pages-deploy.yml")[1]["on"]), {"workflow_dispatch"})

    def test_the_engine_is_built_for_deployments_and_the_demo_embeds_it(self):
        jobs = self.workflow["jobs"]
        engine = jobs["engine"]
        self.assertEqual(engine["if"], "inputs.include-engine")
        self.assertNotIn("needs", engine)
        commands = "\n".join(step.get("run", "") for step in engine["steps"])
        self.assertIn("cmake --preset wasm-release", commands)
        self.assertIn("--target lux_web_bindings", commands)
        self.assertIn("test \"$(jq -r '.\"builtin-baseline\"' vcpkg.json)\"", commands)
        upload = engine["steps"][-1]
        self.assertTrue(upload["uses"].startswith("actions/upload-artifact@"))
        self.assertEqual(upload["with"]["name"], "demo-engine")
        self.assertEqual(upload["with"]["if-no-files-found"], "error")
        site = jobs["site"]
        self.assertEqual(site["needs"], "engine")
        self.assertIn("!cancelled()", site["if"])
        self.assertIn("needs.engine.result == 'success'", site["if"])
        self.assertIn("needs.engine.result == 'skipped'", site["if"])
        names = [step["name"] for step in site["steps"]]
        download = site["steps"][names.index("Download the playback engine")]
        self.assertTrue(download["uses"].startswith("actions/download-artifact@"))
        self.assertEqual(download["with"]["name"], "demo-engine")
        self.assertEqual(download["if"], "env.INCLUDE_ENGINE == 'true'")
        self.assertLess(names.index("Download the playback engine"),
                        names.index("Build the demo"))
        build = site["steps"][names.index("Build the demo")]
        self.assertIn('--engine "$RUNNER_TEMP/engine"', build["run"])
        self.assertEqual(self.workflow["on"]["workflow_call"]["inputs"]["include-engine"]
                         ["default"], "false")

    def test_deployments_include_the_engine_and_are_smoke_tested(self):
        deploy_workflow = load("pages-deploy.yml")[1]["jobs"]
        self.assertEqual(deploy_workflow["site"]["with"]["include-engine"], "true")
        self.assertEqual(deploy_workflow["smoke"]["needs"], "deploy")
        ci = load("ci.yml")[1]["jobs"]
        self.assertEqual(ci["site"]["with"]["include-engine"],
                         "${{ github.event_name != 'pull_request' }}")
        smoke = ci["demo-smoke"]
        self.assertEqual(smoke["needs"], "deploy")
        self.assertEqual(smoke["uses"], "./.github/workflows/demo-smoke.yml")
        self.assertIn("github.ref == 'refs/heads/main'", smoke["if"])
        self.assertNotIn("pages", smoke.get("permissions", {}))
        steps = load("demo-smoke.yml")[1]["jobs"]["smoke"]["steps"]
        commands = "\n".join(step.get("run", "") for step in steps)
        self.assertIn("demo/smoke.mjs", commands)
        self.assertIn("--require-engine", commands)
        wasm = ci["wasm"]["steps"]
        names = [step["name"] for step in wasm]
        preview = wasm[names.index("Publish the demo preview")]
        self.assertEqual(preview["with"]["name"], "demo-preview")
        self.assertIn("--engine", wasm[names.index("Build the demo preview with the engine")]["run"])

    def test_site_build_fails_on_warnings_and_broken_internal_links(self):
        steps = self.workflow["jobs"]["site"]["steps"]
        names = [step["name"] for step in steps]
        build = steps[names.index("Build the site and fail on warnings")]
        self.assertIn("set -o pipefail", build["run"])
        self.assertIn("\\[(WARN|ERROR)\\]", build["run"])
        self.assertIn("exit 1", build["run"])
        links = steps[names.index("Check internal links and anchors")]
        self.assertIn("--offline", links["run"])
        self.assertIn("--root-dir", links["run"])
        self.assertLess(names.index("Assemble the Pages artefact"),
                        names.index("Check internal links and anchors"))
        self.assertLess(names.index("Check internal links and anchors"),
                        names.index("Upload the Pages artefact"))
        upload = steps[names.index("Upload the Pages artefact")]
        self.assertTrue(upload["uses"].startswith(
            "actions/upload-pages-artifact@"))

    def test_cpp_reference_is_built_and_published_under_its_route(self):
        steps = self.workflow["jobs"]["site"]["steps"]
        names = [step["name"] for step in steps]
        assemble = steps[names.index("Assemble the Pages artefact")]
        self.assertEqual(self.workflow["jobs"]["site"]["env"]["INCLUDE_CPP_REFERENCE"],
                         "${{ github.event_name != 'pull_request' || inputs.include-cpp-reference }}")
        for name in ("Build the C++ API reference", "Install pinned Doxygen"):
            self.assertEqual(steps[names.index(name)]["if"], "env.INCLUDE_CPP_REFERENCE == 'true'")
        self.assertIn('if [[ "$INCLUDE_CPP_REFERENCE" == "true" ]]', assemble["run"])
        self.assertIn('--subtree "api/cpp=$RUNNER_TEMP/api/cpp"',
                      assemble["run"])
        build = steps[names.index("Build the C++ API reference")]
        self.assertIn("tools/cpp-reference/build_reference.py", build["run"])
        self.assertLess(names.index("Install pinned Doxygen"),
                        names.index("Build the C++ API reference"))
        self.assertLess(names.index("Build the C++ API reference"),
                        names.index("Assemble the Pages artefact"))

    def test_external_links_run_on_schedule_or_explicit_request(self):
        job = self.workflow["jobs"]["external-links"]
        self.assertEqual(job["needs"], "site")
        self.assertEqual(
            job["if"],
            "github.event_name != 'pull_request' && github.ref == 'refs/heads/main' && "
            "(github.event_name == 'schedule' || inputs.external-links)")
        self.assertEqual(self.workflow["on"]["workflow_call"]["inputs"]
                         ["external-links"]["default"], "false")
        run = job["steps"][-1]["run"]
        self.assertNotIn("--offline", run)
        self.assertIn("--exclude", run)

    def test_downloaded_tools_are_checksum_verified(self):
        for job in self.workflow["jobs"].values():
            for step in job.get("steps", []):
                run = step.get("run", "")
                if "curl " in run:
                    self.assertIn("sha256sum --check --strict", run)
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"], "false")


if __name__ == "__main__":
    unittest.main()
