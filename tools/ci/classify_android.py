import os
import sys

from classify_changes import changed_files

ANDROID_FILES = frozenset({
    ".github/workflows/android.yml",
    "CMakeLists.txt",
    "CMakePresets.json",
    "docs/api/kotlin/sdk.md",
    "docs/architecture/android-packaging.md",
    "perf/budgets.yaml",
    "test/fixtures/media_error_codes.txt",
    "test/penumbra_desktop/http_test_server.cc",
    "test/penumbra_desktop/http_test_server.h",
    "test/umbra_base_smoke_test.cc",
    "tools/ci/classify_android.py",
    "tools/ci/require_android_jobs.py",
    "tools/layering/allowlist.json",
    "tools/layering/check_layering.py",
    "tools/perf/budgets.py",
    "vcpkg.json",
})
ANDROID_PREFIXES = (
    "antumbra/android/",
    "antumbra/apps/android-sample/",
    "antumbra/generated/",
    "cmake/",
    "penumbra/android/",
    "penumbra/interface/",
    "penumbra/protocol/",
    "penumbra/reference_player/",
    "test/android/",
    "test/penumbra_android/",
    "test/penumbra_android_capability/",
    "test/penumbra_android_captions/",
    "test/penumbra_android_audio/",
    "test/penumbra_android_video/",
    "test/penumbra_conformance/",
    "test/penumbra_interface/",
    "test/umbra/base/",
    "test/umbra/settings/",
    "test/umbra/ui/golden/",
    "tools/android/",
    "umbra/",
)


def is_android_input(path):
    return path in ANDROID_FILES or path.startswith(ANDROID_PREFIXES)


def touches_android(files):
    return files is None or not files or any(is_android_input(path) for path in files)


def main():
    if os.environ.get("EVENT") != "pull_request":
        android = True
    else:
        android = touches_android(changed_files())
    print(f"android={'true' if android else 'false'}")


if __name__ == "__main__":
    sys.exit(main())
