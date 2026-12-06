import pathlib
import unittest

import yaml

import dependency_scan_matrix


class DependencyScanMatrixTest(unittest.TestCase):
    def test_extended_matrix_adds_distinct_target_configurations(self):
        baseline = dependency_scan_matrix.matrices(False)
        extended = dependency_scan_matrix.matrices(True)
        base_rows = [row for matrix in baseline for row in matrix["include"]]
        all_rows = [row for matrix in extended for row in matrix["include"]]
        self.assertEqual(len({row["id"] for row in all_rows}), len(all_rows))
        self.assertTrue(all(row in all_rows for row in base_rows))
        by_id = {row["id"]: row for row in all_rows}
        self.assertEqual(by_id["arm64-linux"]["host"], "arm64-linux")
        self.assertIn("decoder-fuzz", by_id["x64-linux-asan-fuzz"]["features"].split())
        self.assertIn("patent-free-ffmpeg", by_id["x64-osx-patent-free"]["features"].split())
        self.assertEqual(by_id["x64-osx-patent-free"]["host"], "x64-osx")
        self.assertEqual(by_id["x64-osx-patent-free"]["runner"], "macos-26-intel")
        self.assertIn("desktop", by_id["x64-windows-clang-desktop"]["features"].split())
        self.assertTrue(by_id["x64-linux-tsan"]["clang"])
        self.assertTrue(by_id["x64-linux-asan-fuzz"]["clang"])

    def test_all_repo_triplets_have_a_selected_configuration(self):
        root = pathlib.Path(__file__).resolve().parents[2]
        files = list((root / "cmake/triplets").glob("*.cmake"))
        triplets = {path.stem for path in files}
        layers = {stem for stem in triplets
                  if any(f"/{stem}.cmake" in path.read_text(encoding="utf-8")
                         for path in files if path.stem != stem)}
        triplets -= layers
        matrices = dependency_scan_matrix.matrices(True)
        selected = {row["triplet"] for matrix in matrices for row in matrix["include"]}
        selected.add("arm64-osx")
        self.assertFalse(triplets - selected, f"unselected triplets: {triplets - selected}")
        self.assertIn("wasm32-emscripten", selected)

    def test_daily_matrix_omits_expensive_extended_jobs(self):
        daily = dependency_scan_matrix.matrices(False)
        expanded = dependency_scan_matrix.matrices(True)
        self.assertEqual(sum(len(matrix["include"]) for matrix in daily), 8)
        self.assertGreater(sum(len(matrix["include"]) for matrix in expanded), 8)

    def test_windows_scan_uses_the_llvm_pin_of_the_engine_job(self):
        workflows = pathlib.Path(__file__).resolve().parents[2] / ".github/workflows"
        scan = yaml.load((workflows / "dependency-scan.yml").read_text(encoding="utf-8"),
                         Loader=yaml.BaseLoader)
        ci = yaml.load((workflows / "ci.yml").read_text(encoding="utf-8"),
                       Loader=yaml.BaseLoader)
        scan_env = scan["jobs"]["windows-dependencies"]["env"]
        ci_env = ci["jobs"]["windows"]["env"]
        for key in ("LLVM_VERSION", "LLVM_SHA256"):
            self.assertEqual(scan_env[key], ci_env[key])
        self.assertRegex(scan_env["LLVM_SHA256"], r"\A[0-9a-f]{64}\Z")


if __name__ == "__main__":
    unittest.main()
