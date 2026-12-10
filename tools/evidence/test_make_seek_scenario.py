import contextlib
import io
import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import make_seek_scenario


def generate(*arguments):
    output = io.StringIO()
    make_seek_scenario.main(list(arguments), output)
    return output.getvalue()


class SeekScenarioTest(unittest.TestCase):
    def test_same_seed_writes_the_same_file(self):
        first = generate("--seed", "1", "--count", "200", "--duration-us", "10000000")
        second = generate("--seed", "1", "--count", "200", "--duration-us", "10000000")
        self.assertEqual(first, second)

    def test_golden_positions_do_not_depend_on_the_python_version(self):
        scenario = json.loads(
            generate("--seed", "1", "--count", "3", "--duration-us", "10000000"))
        targets = [step["target_us"] for step in scenario["steps"][1:]]
        self.assertEqual(
            targets, make_seek_scenario.positions(1, 3, 10000000))
        self.assertEqual(targets, [822465, 6428519, 2890590])

    def test_other_seeds_differ(self):
        first = generate("--seed", "1", "--count", "20", "--duration-us", "10000000")
        second = generate("--seed", "2", "--count", "20", "--duration-us", "10000000")
        self.assertNotEqual(first, second)

    def test_each_seek_follows_the_previous_one(self):
        scenario = json.loads(
            generate("--seed", "7", "--count", "5", "--duration-us", "1000000"))
        steps = scenario["steps"]
        self.assertEqual(scenario["schema"], 1)
        self.assertEqual(steps[0], {"do": "play"})
        self.assertEqual(steps[1]["after"], {"event": "playing"})
        for step in steps[2:]:
            self.assertEqual(step["after"], {"event": "seeked"})
        for step in steps[1:]:
            self.assertEqual(step["do"], "seek")
            self.assertEqual(step["mode"], "accurate")
            self.assertTrue(0 <= step["target_us"] < 1000000)
        self.assertEqual(len(steps), 6)

    def test_storm_waits_for_nothing_between_seeks(self):
        steps = json.loads(
            generate(
                "--seed", "7", "--count", "5", "--duration-us", "1000000",
                "--storm", "--mode", "fast"))["steps"]
        self.assertEqual(steps[1]["after"], {"event": "playing"})
        for step in steps[2:]:
            self.assertNotIn("after", step)
            self.assertEqual(step["mode"], "fast")

    def test_settling_waits_a_fixed_time_and_quits(self):
        steps = json.loads(
            generate(
                "--seed", "7", "--count", "3", "--duration-us", "1000000",
                "--settle-ms", "80"))["steps"]
        self.assertEqual(steps[0], {"do": "play"})
        self.assertEqual(steps[1]["after"], {"event": "playing"})
        for step in steps[2:]:
            self.assertEqual(step["after"], {"ms": 80})
        self.assertEqual(steps[-1], {"after": {"ms": 80}, "do": "quit"})
        self.assertEqual(len(steps), 5)

    def test_a_paused_run_never_plays(self):
        steps = json.loads(
            generate(
                "--seed", "7", "--count", "3", "--duration-us", "1000000",
                "--settle-ms", "80", "--paused"))["steps"]
        self.assertNotIn("play", [step["do"] for step in steps])
        self.assertEqual(steps[0]["after"], {"event": "loadedmetadata"})
        self.assertEqual(steps[0]["do"], "seek")
        self.assertEqual(steps[-1]["do"], "quit")
        self.assertEqual(len(steps), 4)

    def test_settling_keeps_the_positions_of_the_same_seed(self):
        plain = json.loads(
            generate("--seed", "4", "--count", "6", "--duration-us", "9000000"))
        settled = json.loads(
            generate("--seed", "4", "--count", "6", "--duration-us", "9000000",
                     "--settle-ms", "50", "--paused"))
        self.assertEqual(
            [step["target_us"] for step in plain["steps"][1:]],
            [step["target_us"] for step in settled["steps"][:-1]])

    def test_a_settled_storm_waits_only_before_it_quits(self):
        steps = json.loads(
            generate(
                "--seed", "7", "--count", "3", "--duration-us", "1000000",
                "--storm", "--settle-ms", "80", "--paused"))["steps"]
        self.assertEqual(steps[0]["after"], {"event": "loadedmetadata"})
        for step in steps[1:-1]:
            self.assertNotIn("after", step)
        self.assertEqual(steps[-1], {"after": {"ms": 80}, "do": "quit"})

    def test_refuses_contradicting_options(self):
        for arguments in (
            ["--seed", "1", "--count", "1", "--duration-us", "10", "--paused"],
            ["--seed", "1", "--count", "1", "--duration-us", "10",
             "--settle-ms", "0"],
        ):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(
                    io.StringIO()):
                make_seek_scenario.main(arguments)

    def test_output_file(self):
        with tempfile.TemporaryDirectory() as directory:
            path = pathlib.Path(directory) / "seek.json"
            make_seek_scenario.main(
                ["--seed", "3", "--count", "2", "--duration-us", "500",
                 "--output", str(path)])
            self.assertEqual(
                path.read_text(encoding="utf-8"),
                generate("--seed", "3", "--count", "2", "--duration-us", "500"))

    def test_refuses_empty_scenarios(self):
        for arguments in (
            ["--seed", "1", "--count", "0", "--duration-us", "10"],
            ["--seed", "1", "--count", "1", "--duration-us", "0"],
            ["--seed", "-1", "--count", "1", "--duration-us", "10"],
        ):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(
                    io.StringIO()):
                make_seek_scenario.main(arguments)


if __name__ == "__main__":
    unittest.main()
