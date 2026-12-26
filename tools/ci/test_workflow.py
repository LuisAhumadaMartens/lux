import json
import pathlib
import re
import shlex
import subprocess
import unittest

import yaml

from require_android_jobs import ALWAYS_JOBS as ANDROID_ALWAYS_JOBS, ANDROID_JOBS
from require_apple_jobs import ALWAYS_JOBS, MACOS_JOBS
from require_ci_jobs import (FOUNDATION_JOBS, FULL_JOBS, FULL_PATH_JOBS, PATH_JOBS,
                             REDUCED_PULL_REQUEST_JOBS)


WORKFLOWS = pathlib.Path(__file__).resolve().parents[2] / ".github/workflows"


def load(name):
    text = (WORKFLOWS / name).read_text()
    return text, yaml.load(text, Loader=yaml.BaseLoader)


class WorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("ci.yml")

    def test_parser_instruction_job_builds_every_budgeted_benchmark_and_gates_it(self):
        job = self.workflow["jobs"]["parser-instructions"]
        self.assertEqual(job["if"], "needs.changes.outputs.parser_perf == 'true'")
        self.assertNotIn("continue-on-error", job)
        steps = {step["name"]: step for step in job["steps"]}
        budgets = (WORKFLOWS.parents[1] / "perf/budgets.yaml").read_text()
        executables = set(re.findall(r"source: callgrind:([a-z_]+):", budgets))
        self.assertTrue(executables)
        built = shlex.split(steps["Build the parser benchmarks"]["run"].replace("\\\n", " "))
        self.assertEqual(set(built[built.index("--target") + 1:]), executables)
        check = steps["Check the instruction budgets"]
        self.assertIn("check --gate ci --source callgrind", check["run"])
        self.assertEqual(check["shell"], "bash")
        self.assertNotIn("if", check)
        self.assertNotIn("continue-on-error", check)
        self.assertIn("parser-instructions", self.workflow["jobs"]["ci-ok"]["needs"])

    def test_pull_request_activities_and_full_run_triggers(self):
        self.assertCountEqual(
            self.workflow["on"]["pull_request"]["types"],
            ["opened", "synchronize", "reopened", "labeled"])
        self.assertNotIn("pull_request_target", self.workflow["on"])
        self.assertEqual(self.workflow["on"]["push"], {"branches": ["main"]})
        self.assertIn("schedule", self.workflow["on"])
        self.assertIn("workflow_dispatch", self.workflow["on"])

    def test_linux_install_size_uses_the_release_build_and_existing_reports(self):
        steps = self.workflow["jobs"]["build"]["steps"]
        names = [step.get("name") for step in steps]
        measurement = names.index("Measure the Linux release install tree")
        self.assertLess(names.index("Build release"), measurement)
        self.assertLess(measurement, names.index("Test release"))
        step = steps[measurement]
        self.assertEqual(step["if"], "matrix.id == 'linux-gcc'")
        self.assertEqual(step["shell"], "bash")
        self.assertIn('cmake --install build/release --config Release --prefix "$prefix"', step["run"])
        self.assertIn('measure-install-size "$prefix"', step["run"])
        report = "linux-install-size.json"
        self.assertIn(f'"$RUNNER_TEMP/reports/{report}"', step["run"])
        check = names.index("Check the Linux release install size budget")
        self.assertLess(names.index("Test release"), check)
        self.assertEqual(steps[check]["if"], "matrix.id == 'linux-gcc'")
        self.assertEqual(steps[check]["shell"], "bash")
        self.assertNotIn("continue-on-error", steps[check])
        self.assertIn("check --gate ci --source install-size", steps[check]["run"])
        self.assertIn(f'--results "$RUNNER_TEMP/reports/{report}"', steps[check]["run"])
        upload = names.index("Upload reports")
        self.assertLess(check, upload)
        self.assertEqual(steps[upload]["with"]["path"], "${{ runner.temp }}/reports")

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
            "(github.event.action != 'labeled' || github.event.label.name == 'full-ci') && "
            "format('pr-{0}', github.event.pull_request.number) || "
            "github.event_name == 'push' && 'main' || format('run-{0}', github.run_id) }}")
        self.assertEqual(self.workflow["concurrency"]["cancel-in-progress"],
                         "${{ github.event_name == 'pull_request' }}")

    def test_ci_ok_checks_every_job_against_its_workflow_condition(self):
        jobs = self.workflow["jobs"]
        gate = jobs["ci-ok"]
        self.assertEqual(gate["if"], "always()")
        self.assertEqual(set(gate["needs"]),
                         set(jobs) - {"ci-ok", "conformance-dashboard", "coverage", "deploy", "demo-smoke",
                                      "duplicate-schedule"})
        step = gate["steps"][-1]
        self.assertEqual(step["env"], {"CI_NEEDS": "${{ toJSON(needs) }}"})
        self.assertEqual(step["run"], "python3 tools/ci/require_ci_jobs.py")

        full = "needs.changes.outputs.full_ci == 'true'"
        self.assertEqual(jobs["changes"]["outputs"]["full_ci"],
                         "${{ github.event_name != 'pull_request' || "
                         "((github.event.action != 'labeled' || "
                         "github.event.label.name == 'full-ci') && "
                         "contains(github.event.pull_request.labels.*.name, 'full-ci')) }}")
        conditions = dict.fromkeys(FOUNDATION_JOBS)
        conditions.update(dict.fromkeys(FULL_JOBS, full))
        for flags, prefix in ((PATH_JOBS, ""), (FULL_PATH_JOBS, full + " && ")):
            for flag, names in flags.items():
                self.assertEqual(jobs["changes"]["outputs"][flag],
                                 f"${{{{ steps.classify.outputs.{flag} }}}}")
                condition = f"{prefix}needs.changes.outputs.{flag} == 'true'"
                conditions.update(dict.fromkeys(names, condition))
        conditions["wasm"] = f"github.event_name == 'pull_request' || ({conditions['wasm']})"
        pressure = "needs.changes.outputs.desktop_pressure == 'true'"
        self.assertEqual(jobs["changes"]["outputs"]["desktop_pressure"],
                         "${{ steps.classify.outputs.desktop_pressure }}")
        conditions["windows"] = f"({conditions['windows']}) ||\n{pressure}\n"
        for flag, names in REDUCED_PULL_REQUEST_JOBS.items():
            self.assertEqual(jobs["changes"]["outputs"][flag],
                             f"${{{{ steps.classify.outputs.{flag} }}}}")
            conditions.update(dict.fromkeys(
                names, "github.event_name == 'pull_request' && "
                "needs.changes.outputs.full_ci == 'false' && "
                f"needs.changes.outputs.{flag} == 'true'"))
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

    def test_conformance_dashboard_keeps_history_with_read_only_access(self):
        job = self.workflow["jobs"]["conformance-dashboard"]
        self.assertEqual(job["permissions"], {"actions": "read", "contents": "read"})
        names = [step["name"] for step in job["steps"]]
        self.assertLess(names.index("Gather the results"), names.index("Download the previous history"))
        self.assertLess(names.index("Download the previous history"), names.index("Add this commit to the history"))
        self.assertLess(names.index("Add this commit to the history"), names.index("Build the dashboard"))
        steps = {step["name"]: step for step in job["steps"]}
        self.assertIn("select(.workflow_run.head_branch == \\\"main\\\")",
                      steps["Download the previous history"]["run"])
        self.assertEqual(steps["Upload the history"]["with"]["name"], "conformance-history")
        self.assertIn('--results "$RUNNER_TEMP/history"', steps["Build the dashboard"]["run"])

    def test_ci_installs_pinned_parser_and_runs_regressions(self):
        steps = self.workflow["jobs"]["actionlint"]["steps"]
        commands = [step.get("run", "") for step in steps]
        install = commands.index(
            'python3 -m venv "$RUNNER_TEMP/ci-venv"\n'
            '"$RUNNER_TEMP/ci-venv/bin/python" -m pip install --require-hashes -r tools/ci/requirements.txt\n')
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

    def test_attribution_check_reads_the_whole_history_without_a_token(self):
        job = self.workflow["jobs"]["attribution"]
        self.assertNotIn("permissions", job)
        checkout = job["steps"][0]
        self.assertEqual(checkout["with"]["fetch-depth"], "0")
        self.assertEqual([step["run"] for step in job["steps"][1:]],
                         ["python3 tools/ci/check_ai_attribution.py",
                          "python3 tools/ci/check_repository_casing.py"])
        for step in job["steps"][1:]:
            self.assertNotIn("env", step)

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

    def test_av_sync_full_matrix_gates_on_linux_and_reports_macos(self):
        _, workflow = load("av-sync-full.yml")
        job = workflow["jobs"]["matrix"]
        self.assertEqual(job["continue-on-error"], "${{ startsWith(matrix.runner, 'macos') }}")
        steps = {step["name"]: step for step in job["steps"]}
        upload = steps["Upload real playback analyser report"]
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["if-no-files-found"], "error")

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
        required_results = evidence["run"].rsplit('if [ "$RUNNER_OS" = "Linux" ]; then', 1)[1]
        self.assertIn('check_required_ctest_results.py "$RUNNER_TEMP/reports/junit/evidence.xml"',
                      required_results)
        for name in (
            "stamped-ladder-separate-hls-fmp4.manual_quality_switch",
            "stamped-ladder-separate-hls-fmp4.manual_quality_switch_near_end",
            "stamped-audio-languages-dash.select_audio",
        ):
            self.assertIn(f"conformance.evidence.{name}", required_results.split())
        summary = next(step for step in steps if step["name"] == "Summarize")
        self.assertEqual(summary["if"], "always()")
        self.assertIn(
            'cp -R build/debug/test/conformance/evidence-runs "$RUNNER_TEMP/reports/"',
            summary["run"])
        upload = next(step for step in steps if step["name"] == "Upload reports")
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["path"], "${{ runner.temp }}/reports")

    def test_ffmpeg_multicast_playback_must_run_where_ffmpeg_is_installed(self):
        steps = self.workflow["jobs"]["build"]["steps"]
        names = [step.get("name") for step in steps]
        installed = names.index("Check playback evidence")
        played = names.index("Play FFmpeg multicast MPEG-TS")
        self.assertLess(installed, played)
        self.assertEqual(steps[played]["if"], steps[installed]["if"])
        self.assertEqual(steps[played]["env"]["LUX_RUN_FFMPEG_MULTICAST"], "1")
        self.assertIn("sudo ip route add 239.255.42.0/24 dev lo src 127.0.0.1\n", steps[played]["run"])
        self.assertIn("sudo route -n add -net 239.255.42.0/24 -interface lo0\n", steps[played]["run"])
        self.assertIn(r"ctest --preset debug -R '^lux_cli_udp_ffmpeg_multicast$' --no-tests=error",
                      steps[played]["run"])
        self.assertIn('check_required_ctest_results.py "$RUNNER_TEMP/reports/junit/ffmpeg-multicast.xml"',
                      steps[played]["run"])

    def test_only_the_pinned_clang_build_is_instrumented_for_coverage(self):
        build = self.workflow["jobs"]["build"]
        coverage = {entry["id"]: entry["coverage"]
                    for entry in build["strategy"]["matrix"]["include"]}
        self.assertEqual(coverage, {"linux-gcc": "OFF", "linux-clang": "ON",
                                    "macos-xcode": "OFF"})
        steps = {step["name"]: step for step in build["steps"]}
        self.assertIn("-DLUX_COVERAGE=${{ matrix.coverage }}",
                      steps["Configure debug"]["run"])
        self.assertEqual(steps["Test debug"]["env"]["LLVM_PROFILE_FILE"],
                         "${{ runner.temp }}/coverage-raw/%m.profraw")
        for name in ("Export C++ coverage", "Export web coverage",
                     "Upload coverage for publishing"):
            self.assertEqual(steps[name]["if"], "matrix.coverage == 'ON'")

    def test_gcc_pull_request_build_matches_the_linux_gcc_matrix_leg(self):
        build = self.workflow["jobs"]["build"]
        job = self.workflow["jobs"]["gcc-pull-request"]
        leg = next(entry for entry in build["strategy"]["matrix"]["include"]
                   if entry["id"] == "linux-gcc")
        self.assertEqual((job["env"]["CC"], job["env"]["CXX"], job["runs-on"]),
                         (leg["cc"], leg["cxx"], leg["runner"]))
        steps = {step["name"]: step for step in job["steps"]}
        matrix_steps = {step["name"]: step for step in build["steps"]}
        key = steps["Restore the vcpkg binary cache"]["with"]["key"]
        self.assertEqual(
            key, matrix_steps["Restore the vcpkg binary cache"]["with"]["key"]
            .replace("${{ matrix.id }}", leg["id"])
            .replace("${{ matrix.triplet }}", leg["triplet"]))
        self.assertEqual(steps["Build debug"]["run"], "cmake --build --preset debug -- -k 0")
        self.assertIn("'^shader_outputs_match_sources$' --no-tests=error",
                      steps["Check generated shaders"]["run"])
        self.assertEqual(steps["Upload regenerated shaders"]["if"], "failure()")

    def test_coverage_publishing_runs_no_pull_request_code(self):
        job = self.workflow["jobs"]["coverage"]
        self.assertEqual(job["needs"], "build")
        self.assertNotIn("permissions", job)
        flags = {}
        download = next(step for step in job["steps"]
                        if step["uses"].startswith("actions/download-artifact@"))
        self.assertEqual(download["id"], "download")
        self.assertEqual(download["continue-on-error"], "true")
        for step in job["steps"]:
            self.assertNotIn("run", step)
            if step["uses"].startswith("codecov/codecov-action@"):
                self.assertEqual(step["if"], "steps.download.outcome == 'success'")
                self.assertEqual(step["with"]["fail_ci_if_error"], "false")
                self.assertEqual(step["with"]["disable_search"], "true")
                flags[step["with"]["flags"]] = step["with"]["files"]
        self.assertEqual(flags, {
            "cpp": "${{ runner.temp }}/coverage-lcov/cpp.lcov",
            "web": "${{ runner.temp }}/coverage-lcov/web.lcov"})

    def test_coverage_publishes_when_another_build_job_fails(self):
        condition = self.workflow["jobs"]["coverage"]["if"]
        self.assertIn("always()", condition)
        self.assertNotIn("needs.build.result == 'success'", condition)
        self.assertIn("needs.build.result != 'skipped'", condition)
        self.assertIn("needs.build.result != 'cancelled'", condition)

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
        for name in ("tokens", "tokens_swift", "tokens_validate", "themes_official"):
            with self.subTest(job=name):
                self.assertEqual(jobs[name]["needs"], "changes")
                self.assertIn(name, jobs["ci-ok"]["needs"])
        validate_commands = "\n".join(
            step.get("run", "") for step in jobs["tokens_validate"]["steps"])
        self.assertIn("python3 tools/design/check_tokens.py", validate_commands)
        self.assertIn("python3 tools/design/check_drift.py", validate_commands)
        reference_checks = [
            step for step in jobs["tokens_validate"]["steps"]
            if step.get("run") == "python3 tools/design/generate_theme_reference.py --check"
        ]
        self.assertEqual(len(reference_checks), 1)
        self.assertNotIn("if", reference_checks[0])
        self.assertNotIn("continue-on-error", reference_checks[0])
        identifier_checks = [
            step for step in jobs["tokens_validate"]["steps"]
            if step.get("run") == "python3 tools/design/generate_theme_ids.py --check"
        ]
        self.assertEqual(len(identifier_checks), 1)
        self.assertNotIn("if", identifier_checks[0])
        self.assertNotIn("continue-on-error", identifier_checks[0])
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
        self.assertRegex(windows["env"]["LLVM_VERSION"],
                         r"\A22\.[0-9]+\.[0-9]+\Z")
        self.assertEqual(windows["name"], "Windows x64 clang-cl 22 MSVC STL")
        msvc = next(step for step in windows["steps"]
                    if "tools/ci/msvc_env.py" in step.get("run", ""))
        self.assertEqual(msvc["run"],
                         "python tools/ci/msvc_env.py --arch x64 --toolset 14.52")
        triplet = (pathlib.Path(__file__).resolve().parents[2]
                   / "cmake/triplets/x64-windows-clang.cmake").read_text()
        self.assertIn("set(VCPKG_PLATFORM_TOOLSET_VERSION 14.52)", triplet)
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
        full = "needs.changes.outputs.full_ci == 'true'"
        self.assertEqual(steps[install]["if"], full)
        self.assertEqual(
            [step["run"] for step in steps
             if step.get("if") == full and step.get("run", "").startswith(
                 ("cmake --build", "ctest"))],
            ["cmake --build --preset windows-debug",
             'ctest --preset windows-debug --output-junit '
             '"$RUNNER_TEMP/reports/junit/debug.xml"',
             "cmake --build --preset windows-release",
             'ctest --preset windows-release --output-junit '
             '"$RUNNER_TEMP/reports/junit/release.xml"'])
        pressure = next(step for step in steps
                        if step["name"] == "Build and test the desktop pressure reader")
        self.assertEqual(pressure["if"], "needs.changes.outputs.full_ci == 'false'")
        self.assertIn("--target desktop_pressure_reader_test", pressure["run"])
        self.assertIn("ctest --preset windows-debug -R", pressure["run"])
        linux_pressure = next(step for step in jobs["gcc-pull-request"]["steps"]
                              if step["name"] == "Check the desktop pressure reader")
        self.assertEqual(linux_pressure["if"], "needs.changes.outputs.desktop_pressure == 'true'")
        self.assertIn("ctest --preset debug -R", linux_pressure["run"])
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
        pack = steps["Pack and test the installed web SDK"]["run"]
        size_check = 'python3 tools/perf/budgets.py check-artifact-size size-web-npm-tarball "$tarball"'
        self.assertIn(size_check, pack)
        self.assertLess(pack.index("tools/web/pack-sdk.mjs"), pack.index(size_check))
        self.assertLess(pack.index(size_check), pack.index("LUX_WEB_SDK_TARBALL"))
        webkit = steps["Install WebKit for the ambient fill check"]
        self.assertEqual(webkit["if"], "${{ !cancelled() && steps.chromium.outcome == 'success' && "
                         "(env.WASM_CONFORMANCE == 'true' || needs.changes.outputs.ambient_fill == 'true') }}")
        ambient = "Test the ambient fill in Chromium and WebKit"
        self.assertEqual(steps[ambient]["if"], "${{ !cancelled() && steps.ambient_webkit.outcome == 'success' }}")
        self.assertEqual(steps[ambient]["env"]["LUX_AMBIENT_CADENCE"], "1")
        for name in names[names.index(conformance) + 1:]:
            if name != ambient:
                self.assertEqual(steps[name]["if"], "env.WASM_CONFORMANCE == 'true'")

    def test_pages_workflow_is_called_with_only_the_tokens_it_needs(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["site"]["uses"], "./.github/workflows/pages.yml")
        self.assertEqual(jobs["site"]["with"]["include-cpp-reference"],
                         "${{ " + jobs["cpp-reference"]["if"] + " }}")
        self.assertEqual(jobs["site"]["permissions"], {"actions": "read", "contents": "read"})
        self.assertEqual(jobs["site"]["with"]["include-dashboard"],
                         "${{ github.event_name != 'pull_request' }}")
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
    label_event = "github.event.action != 'labeled' || github.event.label.name == 'full-ci'"

    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("apple.yml")

    def test_pull_request_reports_checks_without_path_filters(self):
        trigger = self.workflow["on"]["pull_request"]
        self.assertNotIn("paths", trigger)
        self.assertNotIn("paths-ignore", trigger)

    def test_push_filter_includes_configuration_and_coverage_inputs(self):
        paths = self.workflow["on"]["push"]["paths"]
        for path in ("CMakeLists.txt", "CMakePresets.json", "cmake/**", "vcpkg.json",
                     "umbra/**", "penumbra/interface/**", "penumbra/apple/**",
                     "antumbra/generated/*.swift", "antumbra/generated/apple/**",
                     "tools/apple/**", "docs/api/swift/**",
                     "docs/architecture/apple-packaging.md", "tools/ci/classify_apple.py",
                     "tools/ci/require_apple_jobs.py", "perf/budgets.yaml",
                     "tools/perf/budgets.py",
                     "test/umbra/player_ui/caption_golden/**",
                     ".github/workflows/apple.yml"):
            self.assertIn(path, paths)

    def test_xcframework_archive_must_pass_the_size_check_before_upload(self):
        steps = self.workflow["jobs"]["apple-xcframework"]["steps"]
        names = [step.get("name") for step in steps]
        package = names.index("Package the XCFramework as a release dry run")
        check = names.index("Check the XCFramework archive size")
        upload = names.index("Upload the XCFramework release dry run")
        self.assertLess(package, check)
        self.assertLess(check, upload)
        self.assertEqual(steps[check]["run"],
                         "python3 tools/perf/budgets.py check-artifact-size size-apple-xcframework "
                         "build/apple/package/Lux.xcframework.zip")
        self.assertNotIn("if", steps[check])
        self.assertNotIn("continue-on-error", steps[check])

    def test_labelling_a_pull_request_starts_the_workflow(self):
        self.assertCountEqual(self.workflow["on"]["pull_request"]["types"],
                              ["opened", "synchronize", "reopened", "labeled"])

    def test_main_pushes_can_save_cache_without_pull_request_writes(self):
        self.assertEqual(self.workflow["on"]["push"]["branches"], ["main"])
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
        for name in ("apple-xcframework", "simulator", "port-tests"):
            with self.subTest(job=name):
                self.assertEqual(jobs[name]["runs-on"], "macos-26")
                self.assertEqual(jobs[name]["if"], "needs.gate.outputs.run == 'true'")
                self.assertIn("gate", jobs[name]["needs"])
        self.assertEqual(jobs["simulator-matrix"]["runs-on"], "ubuntu-26.04")

    def test_port_tests_run_on_both_simulator_platforms(self):
        steps = self.workflow["jobs"]["port-tests"]["steps"]
        for platform in ("ios", "tvos"):
            preset = f"apple-{platform}-simulator-tests"
            run = next(step for step in steps
                       if f"ctest --preset {preset} " in step.get("run", ""))
            self.assertEqual(run["if"], "!cancelled()")
            self.assertIn(f"cmake --preset {preset}\n", run["run"])
            self.assertIn(f"cmake --build --preset {preset}\n", run["run"])
        upload = next(step for step in steps if step.get("name") == "Upload the port test results")
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["if-no-files-found"], "error")

    def test_simulator_always_requires_a_result_artefact(self):
        steps = self.workflow["jobs"]["simulator"]["steps"]
        convert = next(step for step in steps if step.get("name") == "Convert XCTest results to JUnit")
        upload = next(step for step in steps if step.get("name") == "Upload XCTest results")
        self.assertEqual(convert["if"], "always()")
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["if-no-files-found"], "error")

    def test_summary_job_checks_every_job_against_the_gate(self):
        jobs = self.workflow["jobs"]
        summary = jobs["apple-ok"]
        self.assertEqual(summary["if"], f"always() && ({self.label_event})")
        self.assertEqual(set(summary["needs"]), set(jobs) - {"apple-ok", "duplicate-schedule"})
        step = summary["steps"][-1]
        self.assertEqual(step["env"], {"APPLE_NEEDS": "${{ toJSON(needs) }}"})
        self.assertEqual(step["run"], "python3 tools/ci/require_apple_jobs.py")
        self.assertEqual(set(ALWAYS_JOBS + MACOS_JOBS), set(jobs) - {"apple-ok", "duplicate-schedule"})

    def test_unrelated_label_cannot_publish_a_skipped_apple_ok(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["gate"]["if"], self.label_event)
        self.assertEqual(jobs["simulator-matrix"]["if"], self.label_event)
        self.assertEqual(
            jobs["apple-ok"]["name"],
            f"${{{{ ({self.label_event}) && 'apple-ok' || 'Apple check unchanged' }}}}")


class AndroidWorkflowTest(unittest.TestCase):
    label_event = "github.event.action != 'labeled' || github.event.label.name == 'full-ci'"

    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("android.yml")

    def test_pull_request_reports_checks_without_path_filters(self):
        trigger = self.workflow["on"]["pull_request"]
        self.assertNotIn("paths", trigger)
        self.assertNotIn("paths-ignore", trigger)

    def test_push_filter_includes_build_engine_and_packaging_inputs(self):
        paths = self.workflow["on"]["push"]["paths"]
        for path in ("CMakeLists.txt", "CMakePresets.json", "cmake/**", "vcpkg.json",
                     "umbra/**", "penumbra/interface/**", "penumbra/protocol/**",
                     "antumbra/android/**", "antumbra/apps/android-sample/**",
                     "antumbra/generated/**", "tools/android/**", "tools/layering/**",
                     "test/android/**", "test/umbra/base/**", "test/umbra/settings/**",
                     "test/umbra_base_smoke_test.cc",
                     "penumbra/android/**", "test/penumbra_android/**",
                     "test/penumbra_conformance/**", "test/penumbra_interface/**",
                     "test/penumbra_desktop/http_test_server.*",
                     "docs/architecture/android-packaging.md",
                     "tools/ci/classify_android.py", "tools/ci/require_android_jobs.py",
                     "perf/budgets.yaml", "tools/perf/budgets.py",
                     ".github/workflows/android.yml"):
            self.assertIn(path, paths)

    def test_release_aar_is_held_to_its_size_budget(self):
        steps = {step.get("name"): step for step in self.workflow["jobs"]["android-aar"]["steps"]}
        step = steps["Check the release AAR contents"]
        self.assertNotIn("continue-on-error", step)
        self.assertIn("set -euo pipefail", step["run"])
        command = shlex.split(step["run"].replace("\\\n", " "))
        start = command.index("check-artifact-size")
        self.assertEqual(command[start + 1:start + 3],
                         ["size-android-aar",
                          "antumbra/android/core/build/outputs/aar/lux-core-release.aar"])

    def test_aar_size_budget_cannot_skip_the_kotlin_checks(self):
        names = [step.get("name") for step in self.workflow["jobs"]["android-aar"]["steps"]]
        gate = names.index("Check the release AAR contents")
        for name in ("Run the Kotlin SDK unit tests",
                     "Check the public Kotlin API against the committed baseline",
                     "Check that an unannounced API change is rejected"):
            self.assertLess(names.index(name), gate, name)

    def test_gate_selects_android_jobs_for_main_label_and_android_paths(self):
        gate = self.workflow["jobs"]["gate"]
        self.assertEqual(
            gate["outputs"]["run"],
            "${{ github.event_name != 'pull_request' || "
            "contains(github.event.pull_request.labels.*.name, 'full-ci') || "
            "steps.classify.outputs.android == 'true' }}")
        classify = next(step for step in gate["steps"] if step.get("id") == "classify")
        self.assertEqual(classify["run"],
                         'python3 tools/ci/classify_android.py >> "$GITHUB_OUTPUT"')
        self.assertEqual(gate["steps"][0]["with"]["fetch-depth"], "0")

    def test_android_jobs_wait_for_the_gate(self):
        jobs = self.workflow["jobs"]
        for name in ANDROID_JOBS:
            with self.subTest(job=name):
                self.assertEqual(jobs[name]["if"], "needs.gate.outputs.run == 'true'")
                self.assertIn("gate", jobs[name]["needs"])
        self.assertIn("android-aar", jobs["android-smoke"]["needs"])

    def test_gradle_builds_retry_refused_downloads(self):
        builds = {"android-aar": "assembleRelease",
                  "android-test-build": ":core:assembleDebugAndroidTest"}
        for name, task in builds.items():
            with self.subTest(job=name):
                (build,) = [step["run"] for step in self.workflow["jobs"][name]["steps"]
                            if task in step.get("run", "")]
                self.assertIn("python3 ../../tools/android/retry_gradle.py ./gradlew ", build)

    def test_changed_gradle_files_restore_a_cache_of_the_same_job(self):
        caches = {}
        for name in ("android-aar", "android-test-build"):
            (caches[name],) = [step["with"] for step in self.workflow["jobs"][name]["steps"]
                               if step.get("uses", "").startswith("actions/cache/restore@")]
        for name, cache in caches.items():
            with self.subTest(job=name):
                self.assertTrue(cache["key"].startswith(cache["restore-keys"]))
                self.assertIn("vcpkg.json", cache["restore-keys"])
                self.assertNotIn("gradle.kts", cache["restore-keys"])
                others = [other["key"] for job, other in caches.items() if job != name]
                self.assertFalse([key for key in others
                                  if key.startswith(cache["restore-keys"])])

    def test_build_checks_alignment_negative_case_layering_and_every_abi(self):
        text = "\n".join(step.get("run", "")
                         for step in self.workflow["jobs"]["android-aar"]["steps"])
        for fragment in ("./gradlew --no-daemon --stacktrace assembleRelease",
                         "check_layering.py links --graph",
                         "check_layering.py includes --root .",
                         "--library liblux.so",
                         "The release AAR must not carry libc++_shared.so",
                         "liblux.so must export only JNI_OnLoad",
                         "liblux.so must link the C++ runtime statically",
                         "-Wl,-z,max-page-size=4096",
                         "The alignment check accepted a library linked for 4 KB pages",
                         ":core:testDebugUnitTest", ":core:apiCheck",
                         "The API check accepted a change the baseline does not record"):
            self.assertIn(fragment, text)
        self.assertEqual(self.workflow["jobs"]["android-aar"]["env"]["ABIS"],
                         "arm64-v8a armeabi-v7a x86_64")

    def test_smoke_runs_on_a_16_kb_page_size_emulator(self):
        smoke = self.workflow["jobs"]["android-smoke"]
        self.assertIn("ps16k", smoke["env"]["SYSTEM_IMAGE"])
        text = "\n".join(step.get("run", "") for step in smoke["steps"])
        self.assertIn("= 16384", text)

    def test_emulator_matrix_covers_phone_tv_atd_and_16_kb_images(self):
        jobs = self.workflow["jobs"]
        emulator = jobs["android-emulator"]
        self.assertIn("android-test-build", emulator["needs"])
        self.assertEqual(str(emulator["strategy"]["fail-fast"]).lower(), "false")
        matrix = emulator["strategy"]["matrix"]["include"]
        images = {entry["name"]: entry for entry in matrix}
        self.assertEqual(len(images), len(matrix))
        self.assertIn(";android-28;google_apis;", images["phone-api28"]["image"])
        self.assertIn(";android-36;google_apis;", images["phone-api36"]["image"])
        self.assertIn("ps16k", images["phone-16kb-api36"]["image"])
        self.assertEqual(int(images["phone-16kb-api36"]["page_size"]), 16384)
        self.assertIn("aosp_atd", images["atd-api36"]["image"])
        self.assertTrue(any(";android-tv;" in entry["image"] for entry in matrix))
        self.assertTrue(any(";google-tv;" in entry["image"] for entry in matrix))
        for entry in matrix:
            with self.subTest(image=entry["name"]):
                self.assertTrue(entry["image"].endswith(";x86_64"))
                self.assertEqual(int(entry["page_size"]), 16384 if "ps16k" in entry["image"] else 4096)

    def test_emulator_job_runs_native_and_instrumented_tests_and_keeps_failure_evidence(self):
        steps = self.workflow["jobs"]["android-emulator"]["steps"]
        text = "\n".join(step.get("run", "") for step in steps)
        self.assertIn("emulator_tests.py native", text)
        self.assertIn("lux_android_base_tests", text)
        self.assertIn("lux_android_settings_tests", text)
        self.assertIn("emulator_tests.py instrumented", text)
        self.assertIn("cat.lux.compose.test/androidx.test.runner.AndroidJUnitRunner", text)
        self.assertIn("cat.lux.penumbra.nettests.test/androidx.test.runner.AndroidJUnitRunner", text)
        self.assertIn("adb logcat -d", text)
        upload = next(step for step in steps if step.get("name") == "Upload the reports")
        self.assertEqual(upload["if"], "failure()")
        self.assertEqual(upload["with"]["path"], "reports")

    def test_media_session_module_is_built_unit_tested_and_run_on_emulators(self):
        jobs = self.workflow["jobs"]
        commands = {name: "\n".join(step.get("run", "") for step in jobs[name]["steps"])
                    for name in ("android-aar", "android-test-build", "android-emulator")}
        self.assertIn(":session:testDebugUnitTest", commands["android-aar"])
        self.assertIn("core compose ima session", commands["android-aar"])
        self.assertIn(":session:assembleDebugAndroidTest", commands["android-test-build"])
        self.assertIn("lux-session-debug-androidTest.apk", commands["android-test-build"])
        step = next(step for step in jobs["android-emulator"]["steps"]
                    if step.get("name") == "Run the media session instrumented tests")
        self.assertIn("cat.lux.session.test/androidx.test.runner.AndroidJUnitRunner", step["run"])
        self.assertEqual(step["if"], "!cancelled() && steps.page-size.outcome == 'success'")

    def test_instrumented_tests_run_even_when_a_native_test_failed(self):
        steps = self.workflow["jobs"]["android-emulator"]["steps"]
        page_size = next(step for step in steps if step.get("name") == "Check the page size")
        self.assertIn("emulator_tests.py page-size", page_size["run"])
        instrumented = next(step for step in steps
                            if step.get("name") == "Run the instrumented tests")
        self.assertEqual(instrumented["if"],
                         f"!cancelled() && steps.{page_size['id']}.outcome == 'success'")
        network = next(step for step in steps
                       if step.get("name") == "Run the network transport tests")
        self.assertEqual(network["if"], instrumented["if"])

    def test_failure_drill_runs_the_canary_only_on_request(self):
        inputs = self.workflow["on"]["workflow_dispatch"]["inputs"]
        self.assertEqual(str(inputs["failure_drill"]["default"]).lower(), "false")
        steps = self.workflow["jobs"]["android-emulator"]["steps"]
        canary = [step for step in steps
                  if "lux_android_canary_tests" in step.get("run", "")]
        self.assertEqual(len(canary), 1)
        self.assertEqual(
            canary[0]["if"],
            "!cancelled() && inputs.failure_drill && steps.page-size.outcome == 'success'")
        names = [step.get("name") for step in steps]
        self.assertLess(names.index(canary[0]["name"]),
                        names.index("Collect logcat and a screenshot"))

    def test_smoke_failure_publishes_logcat(self):
        steps = self.workflow["jobs"]["android-smoke"]["steps"]
        text = "\n".join(step.get("run", "") for step in steps)
        self.assertIn("adb logcat -d > reports/logcat.txt", text)
        upload = next(step for step in steps
                      if step.get("name") == "Upload the smoke test reports")
        self.assertEqual(upload["if"], "failure()")
        self.assertEqual(upload["with"]["path"], "reports")

    def test_gradle_downloads_share_the_cache_of_each_build_job(self):
        keys = set()
        for name in ("android-aar", "android-test-build"):
            with self.subTest(job=name):
                restore = next(step for step in self.workflow["jobs"][name]["steps"]
                               if step.get("id") == "cache")
                for path in ("~/.gradle/caches/modules-2", "~/.gradle/wrapper/dists",
                             "~/.gradle/lux-wrapper-bootstrap"):
                    self.assertIn(path, restore["with"]["path"])
                self.assertIn("antumbra/android/gradle/**", restore["with"]["key"])
                keys.add(restore["with"]["key"])
        self.assertEqual(len(keys), 2)

    def test_test_build_compiles_the_native_tests_and_the_instrumented_apk_for_x86_64(self):
        steps = self.workflow["jobs"]["android-test-build"]["steps"]
        text = "\n".join(step.get("run", "") for step in steps)
        for fragment in ("-DANDROID_ABI=x86_64", "-DLUX_BUILD_TESTS=ON", "-DLUX_PORT=none",
                         "--target lux_android_native_tests",
                         "-Plux.abis=x86_64 :core:assembleDebugAndroidTest",
                         ":compose:assembleDebugAndroidTest", "lux-compose-debug-androidTest.apk",
                         ":penumbra-network-tests:assembleDebugAndroidTest",
                         "penumbra-network-tests-debug-androidTest.apk",
                         "libc++_shared.so", "lux-core-debug-androidTest.apk",
                         "lux_android_canary_tests"):
            self.assertIn(fragment, text)

    def test_summary_job_checks_every_job_against_the_gate(self):
        jobs = self.workflow["jobs"]
        summary = jobs["android-ok"]
        self.assertEqual(summary["if"], f"always() && ({self.label_event})")
        self.assertEqual(set(summary["needs"]), set(jobs) - {"android-ok", "duplicate-schedule"})
        step = summary["steps"][-1]
        self.assertEqual(step["env"], {"ANDROID_NEEDS": "${{ toJSON(needs) }}"})
        self.assertEqual(step["run"], "python3 tools/ci/require_android_jobs.py")
        self.assertEqual(set(ANDROID_ALWAYS_JOBS + ANDROID_JOBS),
                         set(jobs) - {"android-ok", "duplicate-schedule"})

    def test_unrelated_label_cannot_publish_a_skipped_android_ok(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["gate"]["if"], self.label_event)
        self.assertEqual(
            jobs["android-ok"]["name"],
            f"${{{{ ({self.label_event}) && 'android-ok' || 'Android check unchanged' }}}}")


class WorkflowQueuePolicyTest(unittest.TestCase):
    workflows = tuple(sorted(path.name for path in WORKFLOWS.glob("*.yml")))
    gating = ("needs.changes.outputs.full_ci == 'true'",
              "needs.gate.outputs.run == 'true'",
              "contains(github.event.pull_request.labels.*.name, 'full-ci')")
    exempt_macos_jobs = frozenset({("ci.yml", "tokens_swift"),
                                  ("web-conformance.yml", "browsers")})
    label_aware_workflows = frozenset({
        "ad-matrix.yml", "android.yml", "apple-cxx-probe.yml", "apple.yml", "ci.yml", "dependency-scan.yml",
        "fuzz-continuous.yml", "live-acceptance.yml", "release-themes.yml", "vast-corpus.yml",
        "web-conformance.yml"})
    per_commit_workflows = frozenset({"codeql.yml"})
    pull_request_only_workflows = frozenset({"cancel-closed-pr.yml"})

    def triggered_workflows(self):
        for name in self.workflows:
            if name in self.pull_request_only_workflows:
                continue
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
                if name == "main-health.yml":
                    continue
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
                concurrency_group = workflow["concurrency"]["group"]
                if name in self.label_aware_workflows:
                    concurrency_group = concurrency_group.replace(
                        "(github.event.action != 'labeled' || github.event.label.name == 'full-ci') && ", "")
                if name in self.per_commit_workflows:
                    concurrency_group = concurrency_group.replace(
                        "format('main-{0}', github.sha)", "'main'")
                self.assertIsNotNone(group.fullmatch(concurrency_group))
                self.assertEqual(workflow["concurrency"]["cancel-in-progress"],
                                 "${{ github.event_name == 'pull_request' }}")
                self.assertEqual(workflow["on"]["push"]["branches"], ["main"])
                self.assertNotIn("pull_request_target", workflow["on"])
                if "pull_request" in workflow["on"]:
                    if name in self.per_commit_workflows:
                        self.assertNotIn("labeled", workflow["on"]["pull_request"]["types"])
                    else:
                        self.assertIn("labeled", workflow["on"]["pull_request"]["types"])
                    self.assertNotIn("branches", workflow["on"]["pull_request"])

    def test_a_label_other_than_full_ci_cancels_nothing_and_adds_no_heavy_run(self):
        label_filter = "github.event.action != 'labeled' || github.event.label.name == 'full-ci'"
        for name in sorted(self.label_aware_workflows):
            text, workflow = load(name)
            with self.subTest(workflow=name):
                self.assertIn(f"({label_filter}) && format('pr-{{0}}', github.event.pull_request.number)",
                              workflow["concurrency"]["group"])
                self.assertIn(label_filter, text.replace(workflow["concurrency"]["group"], ""))

    def test_the_full_run_decisions_ignore_a_label_other_than_full_ci(self):
        label_filter = "github.event.action != 'labeled' || github.event.label.name == 'full-ci'"
        _, ci = load("ci.yml")
        self.assertEqual(ci["jobs"]["changes"]["outputs"]["full_ci"],
                         f"${{{{ github.event_name != 'pull_request' || (({label_filter}) && "
                         "contains(github.event.pull_request.labels.*.name, 'full-ci')) }}")
        _, apple = load("apple.yml")
        self.assertEqual(apple["jobs"]["gate"]["if"], label_filter)
        _, fuzz = load("fuzz-continuous.yml")
        self.assertEqual(fuzz["jobs"]["fuzz"]["if"], label_filter)
        for name in ("apple-cxx-probe.yml", "dependency-scan.yml"):
            _, workflow = load(name)
            for job_name, job in workflow["jobs"].items():
                condition = job.get("if", "")
                if "full-ci" in condition:
                    with self.subTest(workflow=name, job=job_name):
                        self.assertIn(label_filter, condition)

    def test_main_runs_queue_only_the_newest_commit_except_codeql(self):
        for name, workflow in self.triggered_workflows():
            group = workflow["concurrency"]["group"]
            with self.subTest(workflow=name):
                if name in self.per_commit_workflows:
                    self.assertIn("format('main-{0}', github.sha)", group)
                else:
                    self.assertIn("github.event_name == 'push' && 'main'", group)
                self.assertEqual(workflow["concurrency"]["cancel-in-progress"],
                                 "${{ github.event_name == 'pull_request' }}")

    def test_closing_a_pull_request_cancels_its_runs(self):
        _, workflow = load("cancel-closed-pr.yml")
        self.assertEqual(workflow["on"], {"pull_request": {"types": ["closed"]}})
        self.assertEqual(workflow["permissions"], {"contents": "read"})
        job = workflow["jobs"]["cancel"]
        self.assertEqual(job["if"], "github.event.action == 'closed'")
        self.assertEqual(job["permissions"], {"actions": "write", "contents": "read"})
        checkout, cancel = job["steps"]
        self.assertEqual(checkout["with"]["ref"], "${{ github.event.pull_request.base.sha }}")
        self.assertEqual(checkout["with"]["sparse-checkout"], "tools/ci/cancel_runs.py")
        self.assertEqual(cancel["run"], "python3 tools/ci/cancel_runs.py pull-request")
        self.assertEqual(cancel["env"]["HEAD_REF"], "${{ github.event.pull_request.head.ref }}")
        self.assertEqual(cancel["env"]["HEAD_SHA"], "${{ github.event.pull_request.head.sha }}")
        self.assertEqual(cancel["env"]["CLOSED_AT"], "${{ github.event.pull_request.closed_at }}")
        self.assertNotIn("github.event.pull_request.head.ref", cancel["run"])

    def test_scheduled_runs_skip_commits_a_push_run_already_covers(self):
        for name in ("ci.yml", "codeql.yml", "apple.yml"):
            _, workflow = load(name)
            job = workflow["jobs"]["duplicate-schedule"]
            with self.subTest(workflow=name):
                self.assertTrue(workflow["on"]["schedule"])
                self.assertEqual(job["if"], "github.event_name == 'schedule'")
                self.assertEqual(job["permissions"], {"actions": "write", "contents": "read"})
                self.assertNotIn("needs", job)
                checkout, cancel = job["steps"]
                self.assertEqual(checkout["with"]["sparse-checkout"], "tools/ci/cancel_runs.py")
                self.assertNotIn("ref", checkout["with"])
                self.assertEqual(cancel["run"], "python3 tools/ci/cancel_runs.py duplicate-schedule")
                self.assertEqual(cancel["env"], {"GH_TOKEN": "${{ github.token }}"})
                for other, other_job in workflow["jobs"].items():
                    self.assertNotIn("duplicate-schedule", other_job.get("needs", []), other)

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


class ReleaseThemesWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("release-themes.yml")

    def test_a_published_release_and_a_dry_run_start_it(self):
        triggers = self.workflow["on"]
        self.assertEqual(triggers["release"], {"types": ["published"]})
        self.assertIn("workflow_dispatch", triggers)
        paths = triggers["pull_request"]["paths"]
        self.assertEqual(paths, triggers["push"]["paths"])
        self.assertEqual(paths, [".github/workflows/release-themes.yml", "tools/design/theme_release.py"])

    def test_only_a_published_release_can_write_or_upload(self):
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        jobs = self.workflow["jobs"]
        for name, job in jobs.items():
            with self.subTest(job=name):
                if name == "publish":
                    self.assertEqual(job["if"], "github.event_name == 'release'")
                    self.assertEqual(job["permissions"], {"contents": "write"})
                else:
                    self.assertNotIn("permissions", job)
                    self.assertNotIn("gh release", str(job["steps"]))

    def test_no_signing_step_runs(self):
        for word in ("id-token", "attestations", "cosign", "sigstore", "attest", "gpg", "codesign"):
            with self.subTest(word=word):
                self.assertNotIn(word, self.text.lower())

    def test_a_release_needs_both_host_tools(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(jobs["assemble"]["needs"], ["linux", "macos"])
        self.assertIn("github.event_name == 'pull_request' && needs.macos.result == 'skipped'",
                      jobs["assemble"]["if"])
        self.assertIn("--platform linux-x64 --platform macos-arm64", jobs["publish"]["steps"][-1]["run"])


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
        label_filter = "github.event.action != 'labeled' || github.event.label.name == 'full-ci'"
        self.assertEqual(workflow["jobs"]["browsers"]["if"], label_filter)
        self.assertIn(f"({label_filter}) && format('pr-{{0}}', github.event.pull_request.number)",
                      workflow["concurrency"]["group"])
        self.assertIn("labeled", triggers["pull_request"]["types"])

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
        self.assertIn("LUX_MSE_TRACE_DIR", workflow["env"])
        self.assertEqual(workflow["on"]["schedule"], [{"cron": "41 3 * * *"}])

    def test_safari_runs_through_safaridriver_and_keeps_failure_evidence(self):
        _, workflow = load("web-conformance.yml")
        steps = workflow["jobs"]["browsers"]["steps"]
        safari = next(step for step in steps if step.get("id") == "safari")
        self.assertEqual(safari["env"], {"LUX_TEST_WASM_BINDINGS": "1", "LUX_TEST_SAFARI": "1"})
        self.assertEqual(safari["run"].splitlines(), [
            "sudo safaridriver --enable",
            "node --test scripts/webdriver.test.mjs scripts/mse-playback.safari.test.mjs"])
        self.assertEqual(safari["if"], "!cancelled() && steps.browsers.outcome == 'success'")
        self.assertNotIn("LUX_BROWSER", safari["env"])
        mobile = next(step for step in steps if step.get("id") == "safari-simulators")
        self.assertEqual(mobile["env"], safari["env"])
        self.assertIn("(!inputs.threaded_failure_drill || inputs.failure_drill)", mobile["if"])
        self.assertIn("for device in iPhone iPad", mobile["run"])
        self.assertIn('LUX_SAFARI_SIMULATOR="$device" LUX_SAFARI_SIMULATOR_UDID="$udid"', mobile["run"])
        self.assertIn("node --test scripts/mse-playback.safari.test.mjs", mobile["run"])
        evidence = next(step for step in steps if step["name"] == "Check the progressive fixture trace for each macOS job browser")
        self.assertIn("for browser in safari safari-iphone-simulator safari-ipad-simulator", evidence["run"])
        self.assertIn("for extension in png json", evidence["run"])
        self.assertIn("$browser-progressive.mp4.$extension", evidence["run"])
        upload = next(step for step in steps if step.get("with", {}).get("name") == "mse-desktop-results")
        self.assertLess(steps.index(safari), steps.index(mobile))
        self.assertLess(steps.index(mobile), steps.index(upload))
        paths = workflow["on"]["pull_request"]["paths"]
        for path in ("tools/site/scripts/browser-evidence.mjs", "tools/site/scripts/mse-conformance.mjs",
                     "tools/site/scripts/mse-playback.safari.test.mjs", "tools/site/scripts/webdriver.mjs",
                     "tools/site/scripts/webdriver.test.mjs", "tools/apple/simulator_ci.py"):
            self.assertIn(path, paths)
            self.assertIn(path, workflow["on"]["push"]["paths"])

    def test_safari_simulators_launch_safari_before_playback_and_keep_failures(self):
        _, workflow = load("web-conformance.yml")
        steps = workflow["jobs"]["browsers"]["steps"]
        mobile = next(step for step in steps if step.get("id") == "safari-simulators")
        stubs = """
python3() {
  printf 'runtime_id=runtime\\ndevice_type=type\\n'
}
xcrun() {
  case "$2" in
    create) printf '%s\\n' "${3##* }" ;;
    launch)
      printf '%s %s %s\\n' "$2" "$3" "$4"
      [[ "$2:$3" != "$fail_at" ]]
      ;;
    spawn) printf '100\\t0\\tUIKitApplication:com.apple.mobilesafari\\n' ;;
    *)
      printf '%s %s\\n' "$2" "$3"
      [[ "$2:$3" != "$fail_at" ]]
      ;;
  esac
}
node() {
  printf 'playback %s %s\\n' "$LUX_SAFARI_SIMULATOR" "$LUX_SAFARI_SIMULATOR_UDID"
  [[ "playback:$LUX_SAFARI_SIMULATOR" != "$fail_at" ]]
}
"""
        playback_failures = ("bootstatus:iPhone", "launch:iPhone", "playback:iPhone")
        for failure in ("", *playback_failures, "delete:iPhone"):
            with self.subTest(failure=failure):
                result = subprocess.run(
                    ["bash", "-eo", "pipefail", "-c", f"fail_at={shlex.quote(failure)}\n{stubs}{mobile['run']}"],
                    check=False, capture_output=True, text=True)
                expected = ["bootstatus iPhone", "launch iPhone com.apple.mobilesafari", "playback iPhone iPhone"]
                if failure in playback_failures:
                    expected = expected[:playback_failures.index(failure) + 1]
                    expected.append("::error::Safari conformance failed on iPhone simulator iPhone")
                    expected.append("100\t0\tUIKitApplication:com.apple.mobilesafari")
                expected.extend(["shutdown iPhone", "delete iPhone"])
                if failure == "delete:iPhone":
                    expected.append("::error::Unable to delete iPhone simulator iPhone")
                expected.extend(["bootstatus iPad",
                                 "launch iPad com.apple.mobilesafari", "playback iPad iPad", "shutdown iPad",
                                 "delete iPad"])
                if failure == "delete:iPhone":
                    expected.append("delete iPhone")
                self.assertEqual(result.returncode, int(bool(failure)), result.stderr)
                self.assertEqual(result.stdout.splitlines(), expected)

    def test_playback_results_upload_after_a_test_failure(self):
        _, workflow = load("web-conformance.yml")
        cases = (
            ("browsers", "mse-desktop-results", "steps.browsers.outcome == 'success'"),
            ("android", "mse-android-results", "steps.android-playback.outcome != 'skipped'"),
        )
        for job_name, artifact, condition in cases:
            with self.subTest(job=job_name):
                job = workflow["jobs"][job_name]
                self.assertIn("LUX_MSE_RESULT_DIR", job["env"])
                steps = job["steps"]
                upload = next(step for step in steps if step.get("with", {}).get("name") == artifact)
                playback = [index for index, step in enumerate(steps) if "LUX_BROWSER" in step.get("env", {})]
                self.assertLess(max(playback), steps.index(upload))
                self.assertEqual(upload["if"],
                                 f"!cancelled() && !inputs.failure_drill && !inputs.threaded_failure_drill && {condition}")
                self.assertEqual(upload["with"]["path"], "${{ env.LUX_MSE_RESULT_DIR }}")

    def test_wasm_parity_runs_with_both_desktop_and_android_engines(self):
        _, workflow = load("web-conformance.yml")
        jobs = workflow["jobs"]
        self.assertEqual(workflow["env"]["LUX_MSE_WASM_PARITY"], "1")
        desktop_steps = jobs["browsers"]["steps"]
        build = next(step for step in desktop_steps if step["name"] == "Build the WebAssembly engine")
        engine = next(step for step in desktop_steps if step.get("id") == "engine")
        download = next(step for step in jobs["android"]["steps"]
                        if step.get("with", {}).get("name") == "mse-engine")
        self.assertEqual(download["with"]["path"], "build")
        for preset in ("wasm-release", "wasm-threaded"):
            self.assertIn(f"cmake --build --preset {preset} --target lux_web_bindings", build["run"])
            for extension in ("mjs", "wasm"):
                self.assertIn(f"src/build/{preset}/web/lux_web_bindings.{extension}",
                              engine["with"]["path"].splitlines())
        for job_name, platform in (("browsers", "desktop"), ("android", "android")):
            with self.subTest(platform=platform):
                steps = jobs[job_name]["steps"]
                upload = next(step for step in steps
                              if step.get("with", {}).get("name") == f"mse-{platform}-wasm-parity")
                playback = [index for index, step in enumerate(steps) if "LUX_BROWSER" in step.get("env", {})]
                self.assertLess(max(playback), steps.index(upload))
                self.assertIn("!cancelled() && !inputs.failure_drill", upload["if"])
                self.assertEqual(upload["with"]["path"], "${{ env.LUX_MSE_PARITY_RESULT_DIR }}")
        drill = workflow["on"]["workflow_dispatch"]["inputs"]["threaded_failure_drill"]
        self.assertEqual(drill["type"], "boolean")
        self.assertEqual(drill["default"], "false")
        self.assertEqual(workflow["env"]["LUX_MSE_THREADED_FAILURE_DRILL"],
                         "${{ inputs.threaded_failure_drill && '1' || '0' }}")

    def test_failure_drill_checks_for_progressive_traces_in_both_jobs(self):
        _, workflow = load("web-conformance.yml")
        drill = workflow["on"]["workflow_dispatch"]["inputs"]["failure_drill"]
        self.assertEqual(drill["type"], "boolean")
        self.assertEqual(drill["default"], "false")
        self.assertEqual(workflow["env"]["LUX_MSE_FAILURE_DRILL"], "${{ inputs.failure_drill && '1' || '0' }}")
        for job_name, artifact in (("browsers", "mse-desktop-traces"), ("android", "mse-android-traces")):
            with self.subTest(job=job_name):
                steps = workflow["jobs"][job_name]["steps"]
                playback = [index for index, step in enumerate(steps) if "LUX_BROWSER" in step.get("env", {})]
                check, = [step for step in steps if step.get("if") == "!cancelled() && inputs.failure_drill"]
                upload = next(step for step in steps if step.get("with", {}).get("name") == artifact)
                self.assertLess(max(playback), steps.index(check))
                self.assertLess(steps.index(check), steps.index(upload))
                self.assertIn("progressive.mp4.zip", check["run"])
                self.assertEqual(upload["if"], "failure()")
                self.assertEqual(upload["with"]["path"], "${{ env.LUX_MSE_TRACE_DIR }}")


class PagesWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("pages.yml")

    def test_runs_when_called_scheduled_or_dispatched(self):
        self.assertCountEqual(self.workflow["on"],
                              ["workflow_call", "schedule", "workflow_dispatch"])
        self.assertFalse(self.workflow["on"]["workflow_dispatch"])
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})

    def test_only_the_deploy_job_can_write_pages(self):
        jobs = self.workflow["jobs"]
        for name, job in jobs.items():
            if name == "dashboard":
                self.assertEqual(job["permissions"], {"actions": "read"})
            else:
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
        self.assertEqual(site["needs"], ["engine", "dashboard"])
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

    def test_deployments_publish_the_newest_conformance_dashboard_from_main(self):
        jobs = self.workflow["jobs"]
        self.assertEqual(self.workflow["on"]["workflow_call"]["inputs"]["include-dashboard"]["default"],
                         "false")
        dashboard = jobs["dashboard"]
        self.assertEqual(dashboard["if"], "inputs.include-dashboard")
        fetch = dashboard["steps"][0]
        self.assertIn('select(.workflow_run.head_branch == "main")', fetch["run"])
        self.assertIn("name=conformance-dashboard", fetch["run"])
        self.assertEqual(dashboard["steps"][1]["with"]["name"], "conformance-page")
        site = jobs["site"]
        self.assertEqual(site["needs"], ["engine", "dashboard"])
        self.assertEqual(site["env"]["INCLUDE_DASHBOARD"], "${{ inputs.include-dashboard == true }}")
        names = [step["name"] for step in site["steps"]]
        download = site["steps"][names.index("Download the conformance dashboard")]
        self.assertEqual(download["if"],
                         "env.INCLUDE_DASHBOARD == 'true' && needs.dashboard.outputs.found == 'true'")
        self.assertEqual(download["with"]["name"], "conformance-page")
        self.assertLess(names.index("Download the conformance dashboard"),
                        names.index("Assemble the Pages artefact"))
        assemble = site["steps"][names.index("Assemble the Pages artefact")]
        self.assertIn('--subtree "conformance=$RUNNER_TEMP/conformance-artefact"', assemble["run"])
        deploy_site = load("pages-deploy.yml")[1]["jobs"]["site"]
        self.assertEqual(deploy_site["with"]["include-dashboard"], "true")
        self.assertEqual(deploy_site["permissions"], {"actions": "read", "contents": "read"})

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

    def test_typescript_reference_is_built_and_published_under_its_route(self):
        steps = self.workflow["jobs"]["site"]["steps"]
        names = [step["name"] for step in steps]
        build = steps[names.index("Build the TypeScript API reference")]
        self.assertNotIn("if", build)
        self.assertIn('pnpm run build:typescript-api "$RUNNER_TEMP/api/typescript"', build["run"])
        assemble = steps[names.index("Assemble the Pages artefact")]
        self.assertIn('--subtree "api/typescript=$RUNNER_TEMP/api/typescript"', assemble["run"])
        self.assertLess(names.index("Install site dependencies from the lockfile"),
                        names.index("Build the TypeScript API reference"))
        self.assertLess(names.index("Build the TypeScript API reference"),
                        names.index("Assemble the Pages artefact"))

    def test_external_links_run_on_schedule_direct_dispatch_or_opt_in(self):
        job = self.workflow["jobs"]["external-links"]
        self.assertEqual(job["needs"], "site")
        self.assertEqual(
            job["if"],
            "!cancelled() && needs.site.result == 'success' && "
            "github.event_name != 'pull_request' && github.ref == 'refs/heads/main' && "
            "(github.event_name == 'schedule' || inputs.external-links || "
            "(github.event_name == 'workflow_dispatch' && "
            "github.workflow_ref == format('{0}/.github/workflows/pages.yml@{1}', "
            "github.repository, github.ref)))")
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


class FuzzContinuousWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("fuzz-continuous.yml")

    def test_it_runs_on_a_schedule_on_demand_and_on_parser_changes(self):
        triggers = self.workflow["on"]
        self.assertTrue(triggers["schedule"])
        self.assertIn("workflow_dispatch", triggers)
        for event in ("pull_request", "push"):
            paths = triggers[event]["paths"]
            with self.subTest(event=event):
                self.assertIn("umbra/**", paths)
                self.assertIn("test/fuzz/**", paths)
                self.assertIn(".github/workflows/fuzz-continuous.yml", paths)

    def test_only_the_reporting_job_can_write_issues(self):
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        jobs = self.workflow["jobs"]
        self.assertNotIn("permissions", jobs["fuzz"])
        self.assertEqual(jobs["report"]["permissions"],
                         {"contents": "read", "issues": "write"})
        self.assertIn("github.event_name == 'schedule'", jobs["report"]["if"])

    def test_scheduled_reproducers_are_private_unless_enabled(self):
        steps = self.workflow["jobs"]["fuzz"]["steps"]
        upload = [step for step in steps
                  if step.get("with", {}).get("name") == "fuzz-reproducers"]
        self.assertEqual(len(upload), 1)
        condition = upload[0]["if"]
        self.assertIn("github.event_name == 'pull_request'", condition)
        self.assertIn("vars.LUX_FUZZ_UPLOAD_REPRODUCERS == 'true'", condition)

    def test_the_corpus_is_saved_only_by_batch_runs_on_main(self):
        steps = self.workflow["jobs"]["fuzz"]["steps"]
        save = [step for step in steps
                if step.get("uses", "").startswith("actions/cache/save@")
                and "fuzz-store" in step["with"]["path"]]
        self.assertEqual(len(save), 1)
        self.assertIn("steps.plan.outputs.mode == 'batch'", save[0]["if"])
        self.assertIn("github.ref == 'refs/heads/main'", save[0]["if"])

    def test_the_fuzz_step_runs_the_batch_runner_with_the_inventory_check(self):
        runs = "\n".join(step.get("run", "")
                         for step in self.workflow["jobs"]["fuzz"]["steps"])
        self.assertIn("tools/ci/check_fuzz_inventory.py", runs)
        self.assertIn("tools/ci/fuzz_batch.py", runs)
        self.assertIn("--prune", runs)
        self.assertIn("--changed-files", runs)

    def test_both_fuzz_jobs_compare_the_preset_with_the_inventory(self):
        for name in ("ci.yml", "fuzz-continuous.yml"):
            _, workflow = load(name)
            runs = [step.get("run", "") for step in workflow["jobs"]["fuzz"]["steps"]]
            self.assertTrue(
                any("check_fuzz_inventory.py --build-dir build/fuzz" in run
                    for run in runs), name)

    def test_checkouts_do_not_persist_credentials(self):
        for job in self.workflow["jobs"].values():
            for step in job["steps"]:
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["persist-credentials"],
                                     "false")

    def test_the_inventory_check_runs_with_the_ci_helpers(self):
        _, ci = load("ci.yml")
        runs = [step.get("run", "") for job in ci["jobs"].values()
                for step in job.get("steps", [])]
        self.assertTrue(any("check_fuzz_inventory.py" in run for run in runs))


class LiveAcceptanceWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("live-acceptance.yml")
        cls.job = cls.workflow["jobs"]["live"]
        cls.steps = {step["name"]: step for step in cls.job["steps"]}

    def test_runs_on_live_changes_weekly_and_on_demand(self):
        triggers = self.workflow["on"]
        self.assertEqual(set(triggers), {"pull_request", "push", "schedule", "workflow_dispatch"})
        self.assertEqual(triggers["pull_request"]["paths"], triggers["push"]["paths"])
        for path in (".github/workflows/live-acceptance.yml", "antumbra/apps/lux-cli/**",
                     "tools/live_acceptance/**", "umbra/pipeline/live_*.cc"):
            self.assertIn(path, triggers["pull_request"]["paths"])

    def test_a_label_other_than_full_ci_runs_nothing(self):
        self.assertEqual(self.job["if"],
                         "github.event.action != 'labeled' || github.event.label.name == 'full-ci'")
        self.assertIn("github.event.label.name == 'full-ci'",
                      self.workflow["concurrency"]["group"])

    def test_servers_come_from_pinned_modules_on_the_runner(self):
        self.assertEqual(self.job["runs-on"], "ubuntu-26.04")
        install = self.steps["Build livesim2 and mediamtx from pinned modules"]["run"]
        self.assertIn("tools/live_acceptance/install_servers.sh", install)
        script = (WORKFLOWS.parents[1] / "tools/live_acceptance/install_servers.sh").read_text(
            encoding="utf-8")
        self.assertRegex(script, r"LIVESIM2_VERSION=v\d+\.\d+\.\d+\n")
        self.assertRegex(script, r"LIVESIM2_SUM=h1:[A-Za-z0-9+/]{43}=\n")
        self.assertRegex(script, r"MEDIAMTX_VERSION=v\d+\.\d+\.\d+\n")
        self.assertRegex(script, r"MEDIAMTX_SUM=h1:[A-Za-z0-9+/]{43}=\n")

    def test_checks_the_evidence_and_keeps_it(self):
        self.assertIn("python3 -m unittest discover -s tools/live_acceptance",
                      self.steps["Test the checker"]["run"])
        self.assertIn("tools/live_acceptance/live_acceptance.py",
                      self.steps["Play the live origins and check the evidence"]["run"])
        latency = self.steps["Measure latency at the desktop HLS video sink"]["run"]
        self.assertIn("tools/live_acceptance/live_frame_latency.py", latency)
        self.assertIn("$RUNNER_TEMP/live-acceptance/hls-frame-latency", latency)
        udp = self.steps["Measure latency at the desktop UDP video sink"]
        self.assertIn("tools/live_acceptance/live_frame_latency.py", udp["run"])
        self.assertIn("$RUNNER_TEMP/live-acceptance/udp-frame-latency", udp["run"])
        self.assertIn("--protocol udp", udp["run"])
        self.assertEqual(udp["if"],
                         self.steps["Measure latency at the desktop HLS video sink"]["if"])
        low_latency = self.steps["Measure latency at the desktop LL-HLS video sink"]["run"]
        self.assertIn("$RUNNER_TEMP/live-acceptance/ll-hls-frame-latency", low_latency)
        self.assertIn("--protocol ll-hls", low_latency)
        self.assertIn("--ca-bundle", low_latency)
        dash = self.steps["Measure latency at the desktop LL-DASH video sink"]
        self.assertIn("$RUNNER_TEMP/live-acceptance/ll-dash-frame-latency", dash["run"])
        self.assertIn("--protocol ll-dash", dash["run"])
        self.assertEqual(dash["if"],
                         self.steps["Measure latency at the desktop HLS video sink"]["if"])
        convergence = self.steps[
            "Check that off-target live playback converges on the target latency"]
        self.assertIn("tools/live_acceptance/live_convergence.py", convergence["run"])
        self.assertIn("$RUNNER_TEMP/live-acceptance/convergence", convergence["run"])
        self.assertEqual(convergence["if"],
                         self.steps["Measure latency at the desktop HLS video sink"]["if"])
        upload = self.steps["Upload live evidence"]
        self.assertEqual(upload["if"], "always()")
        self.assertEqual(upload["with"]["path"], "${{ runner.temp }}/live-acceptance")


class ScorecardWorkflowTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.workflow = load("scorecard.yml")
        cls.job = cls.workflow["jobs"]["analysis"]
        cls.steps = {step["name"]: step for step in cls.job["steps"]}

    def test_runs_on_main_pushes_weekly_branch_rule_changes_and_on_demand(self):
        triggers = self.workflow["on"]
        self.assertEqual(set(triggers), {"branch_protection_rule", "push", "schedule", "workflow_dispatch"})
        self.assertEqual(triggers["push"]["branches"], ["main"])
        self.assertEqual(len(triggers["schedule"]), 1)
        self.assertEqual(self.job["if"], "github.ref == 'refs/heads/main'")

    def test_permissions_are_read_only_except_for_the_two_upload_scopes(self):
        self.assertEqual(self.workflow["permissions"], {"contents": "read"})
        self.assertEqual(self.job["permissions"],
                         {"contents": "read", "security-events": "write", "id-token": "write"})
        self.assertNotIn("env", self.workflow)
        self.assertNotIn("env", self.job)

    def test_publication_runs_only_pinned_actions_and_no_shell(self):
        for step in self.job["steps"]:
            self.assertNotIn("run", step)
            self.assertRegex(step["uses"], r"@[0-9a-f]{40}$")
        self.assertEqual(self.steps["Check out"]["with"]["persist-credentials"], "false")
        analysis = self.steps["Run the analysis"]
        self.assertTrue(analysis["uses"].startswith("ossf/scorecard-action@"))
        self.assertEqual(analysis["with"]["publish_results"], "true")
        self.assertEqual(analysis["with"]["results_format"], "sarif")
        upload = self.steps["Upload the results to code scanning"]
        self.assertTrue(upload["uses"].startswith("github/codeql-action/upload-sarif@"))
        self.assertEqual(upload["with"]["sarif_file"], analysis["with"]["results_file"])


class PipRequirementsTest(unittest.TestCase):
    root = WORKFLOWS.parents[1]

    def test_requirements_pin_every_package_by_hash(self):
        lines = [line for line in (self.root / "tools/ci/requirements.txt").read_text().splitlines()
                 if line.strip() and not line.startswith("#")]
        self.assertTrue(lines)
        for line in lines:
            with self.subTest(line=line[:40]):
                self.assertRegex(line, r"^[A-Za-z0-9._-]+==[^\s;]+( --hash=sha256:[0-9a-f]{64})+$")

    def test_workflows_install_requirements_only_with_hash_checking(self):
        for path in sorted(WORKFLOWS.glob("*.yml")):
            for number, line in enumerate(path.read_text().splitlines(), 1):
                if "pip install" in line:
                    with self.subTest(workflow=path.name, line=number):
                        self.assertIn("pip install --require-hashes -r tools/ci/requirements.txt", line)


if __name__ == "__main__":
    unittest.main()
