import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import shlex
import subprocess
import sys
import threading

from quality import ROOT, is_source, source_files, translation_units

EXEMPT = ("tools/cxx-probe/", "test/build/")


LINE_MARKER = re.compile(r'^#\s+(\d+)\s+"((?:\\.|[^"\\])*)"')


def base_command(entry, compiler):
    command = entry.get("arguments") or shlex.split(entry["command"])
    result = [compiler]
    skip = False
    for arg in command[1:]:
        if skip:
            skip = False
        elif arg in {"-o", "-MF", "-MT", "-MQ"}:
            skip = True
        elif arg not in {"-c", "-MD", "-MMD"} and not arg.startswith("-std="):
            result.append(arg)
    return result


def compatibility_command(entry, compiler):
    return [*base_command(entry, compiler), "-std=c++20", "-fsyntax-only",
            "-pedantic-errors", "-Werror=c++23-extensions",
            "-Werror=unknown-attributes", *resource_arguments()]


def preprocess_command(entry, compiler, standard):
    return [*base_command(entry, compiler), f"-std={standard}", "-E",
            *resource_arguments()]


def owned_path(name, directory):
    path = pathlib.Path(name)
    if not path.is_absolute():
        path = pathlib.Path(directory) / path
    try:
        relative = path.resolve().relative_to(ROOT).as_posix()
    except (OSError, ValueError):
        return None
    if not is_source(relative) or relative.startswith(EXEMPT):
        return None
    return relative


def owned_source_lines(preprocessed, directory):
    lines = set()
    current = None
    number = 0
    for text in preprocessed.splitlines():
        marker = LINE_MARKER.match(text)
        if marker:
            number = int(marker.group(1))
            current = owned_path(marker.group(2), directory)
            continue
        if current is not None and text.strip():
            lines.add((current, number))
        number += 1
    return lines


STANDARDS = ("c++20", "c++23")


def preprocessed(entry, compiler, standard):
    return subprocess.run(
        preprocess_command(entry, compiler, standard),
        cwd=entry["directory"], capture_output=True, text=True).stdout


def version_dependent_lines(entry, compiler, texts=None):
    if texts is None:
        texts = {standard: preprocessed(entry, compiler, standard)
                 for standard in STANDARDS}
    lines = [owned_source_lines(texts[standard], entry["directory"])
             for standard in STANDARDS]
    differences = {}
    for name, number in sorted(lines[0] ^ lines[1]):
        differences.setdefault(name, []).append(number)
    return differences


def included_files(text, directory):
    files = set()
    for line in text.splitlines():
        marker = LINE_MARKER.match(line)
        if not marker:
            continue
        path = pathlib.Path(marker.group(2).replace("\\\\", "\\"))
        if not path.is_absolute():
            path = pathlib.Path(directory) / path
        if path.is_file():
            files.add(path.resolve())
    return files


class ResultCache:
    def __init__(self, directory, compiler):
        self.directory = pathlib.Path(directory)
        self.directory.mkdir(parents=True, exist_ok=True)
        self.version = subprocess.check_output(
            [compiler, "--version"], text=True)
        self.digests = {}
        self.lock = threading.Lock()

    @staticmethod
    def portable(path):
        try:
            return "ROOT/" + pathlib.Path(path).relative_to(ROOT).as_posix()
        except ValueError:
            return str(path)

    @staticmethod
    def local(name):
        return ROOT / name[5:] if name.startswith("ROOT/") else pathlib.Path(
            name)

    def digest(self, path):
        with self.lock:
            known = self.digests.get(path)
        if known is None:
            try:
                known = hashlib.sha256(path.read_bytes()).hexdigest()
            except OSError:
                known = ""
            with self.lock:
                self.digests[path] = known
        return known

    def record(self, file, entry, compiler):
        command = [*compatibility_command(entry, compiler),
                   *preprocess_command(entry, compiler, "both")]
        text = "\0".join(
            [self.version, self.portable(file),
             *[argument.replace(str(ROOT), "ROOT") for argument in command]])
        return self.directory / (
            hashlib.sha256(text.encode()).hexdigest() + ".json")

    def passed(self, file, entry, compiler):
        try:
            dependencies = json.loads(
                self.record(file, entry, compiler).read_text())
        except (OSError, ValueError):
            return False
        return bool(dependencies) and all(
            self.digest(self.local(name)) == digest and digest
            for name, digest in dependencies.items())

    def store(self, file, entry, compiler, texts):
        files = {pathlib.Path(file).resolve()}
        for text in texts.values():
            files |= included_files(text, entry["directory"])
        dependencies = {self.portable(path): self.digest(path)
                        for path in sorted(files)}
        if not all(dependencies.values()):
            return
        record = self.record(file, entry, compiler)
        temporary = record.with_suffix(f".{os.getpid()}.{threading.get_ident()}")
        temporary.write_text(json.dumps(dependencies))
        temporary.replace(record)


def resource_arguments():
    if sys.platform != "darwin":
        return []
    resource = subprocess.check_output(
        ["xcrun", "clang", "-print-resource-dir"], text=True).strip()
    return [f"-resource-dir={resource}"]


def source_violations(text):
    text = re.sub(r"\\\r?\n", " ", text)
    text = re.sub(
        r"#ifdef __cplusplus\s+extern\s+\"C\"\s*\{\s+#endif|"
        r"#ifdef __cplusplus\s+\}\s+#endif",
        "", text)
    text = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"', "", text,
                  flags=re.DOTALL)
    violations = []
    for pattern, name in [
        (r"(?:^|\n)\s*(?:export\s+)?(?:import|module)\s+[^;]+;",
         "C++ modules"),
        (r"\[\[\s*(?:assume|gnu::assume)\b", "[[assume]]"),
        (r"\bstd\s*::\s*to_underlying\b", "std::to_underlying"),
        (r"\bstd\s*::\s*(?:v?format(?:_to(?:_n)?)?|formatted_size)\b",
         "std::format (Apple-floor gated; use absl::StrFormat)"),
        (r"(?:^|\n)[ \t]*#[ \t]*"
         r"(?:if|elif|ifdef|ifndef|elifdef|elifndef|define)\b"
         r"[^\n]*\b(?:__cplusplus|__cpp_\w+)\b",
         "conditional compilation on the language version or feature-test "
         "macros (hides code from the C++20 replay)"),
    ]:
        for match in re.finditer(pattern, text):
            violations.append(name)
    return violations


def main():
    parser = argparse.ArgumentParser(description="Enforce ADR-0013 fail-closed")
    parser.add_argument("-p", type=pathlib.Path, required=True)
    parser.add_argument("--compiler", required=True)
    parser.add_argument("-j", "--jobs", type=int, default=default_jobs())
    args = parser.parse_args()
    policy = (ROOT / "docs/cpp-features.md").read_text()
    table = policy.split("## Probed features\n", 1)[1].split("\n## ", 1)[0]
    if re.search(r"\|\s*allowed\s*\|", table):
        raise RuntimeError(
            "Allowing a feature requires updating the compatibility gate "
            "with its reviewed, exact-toolchain probe evidence")
    failed = False
    for name in source_files():
        if name.startswith(EXEMPT):
            continue
        for violation in source_violations((ROOT / name).read_text()):
            print(f"{name}: prohibited feature: {violation}", flush=True)
            failed = True
    seen = set()
    units = []
    for file, entry in translation_units(args.p.resolve()):
        if file in seen:
            continue
        seen.add(file)
        units.append((file, entry))
    directory = os.environ.get("LUX_POLICY_CACHE_DIR", "")
    cache = ResultCache(directory, args.compiler) if directory else None
    with concurrent.futures.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        results = pool.map(
            lambda unit: check_unit(*unit, args.compiler, cache), units)
        for unit_failed, messages in results:
            for message in messages:
                print(message, flush=True)
            failed |= unit_failed
    return int(failed)


def default_jobs():
    configured = os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL", "")
    if configured.isdigit() and int(configured) > 0:
        return int(configured)
    return os.cpu_count() or 1


def check_unit(file, entry, compiler, cache=None):
    messages = [f"C++20 compatibility: {file.relative_to(ROOT)}"]
    if cache is not None and cache.passed(file, entry, compiler):
        return False, messages
    texts = None
    if cache is not None:
        texts = {standard: preprocessed(entry, compiler, standard)
                 for standard in STANDARDS}
    result = subprocess.run(
        compatibility_command(entry, compiler), cwd=entry["directory"],
        capture_output=True, text=True)
    messages += [text.rstrip("\n") for text in (result.stdout, result.stderr)
                 if text.strip()]
    failed = result.returncode != 0
    for name, numbers in version_dependent_lines(
            entry, compiler, texts).items():
        shown = ", ".join(str(number) for number in numbers[:5])
        messages.append(
            f"{name}: lines {shown} preprocess differently in C++20 and "
            "C++23; version-dependent code hides from the C++20 replay")
        failed = True
    if cache is not None and not failed:
        cache.store(file, entry, compiler, texts)
    return failed, messages


if __name__ == "__main__":
    sys.exit(main())
