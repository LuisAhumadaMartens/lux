import os
import sys

from classify_changes import changed_files

APPLE_FILES = frozenset({
    ".github/workflows/apple.yml",
    "docs/architecture/apple-packaging.md",
})
APPLE_PREFIXES = (
    "tools/apple/",
    "penumbra/apple/",
    "antumbra/generated/apple/",
    "docs/api/swift/",
)
GENERATED_DIRECTORY = "antumbra/generated/"


def is_apple_input(path):
    if path in APPLE_FILES or path.startswith(APPLE_PREFIXES):
        return True
    name = path.removeprefix(GENERATED_DIRECTORY)
    return name != path and "/" not in name and name.endswith(".swift")


def touches_apple(files):
    return files is None or not files or any(is_apple_input(path) for path in files)


def main():
    if os.environ.get("EVENT") != "pull_request":
        apple = True
    else:
        apple = touches_apple(changed_files())
    print(f"apple={'true' if apple else 'false'}")


if __name__ == "__main__":
    sys.exit(main())
