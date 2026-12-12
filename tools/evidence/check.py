#!/usr/bin/env python3
import argparse
import functools
import importlib
import json
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import evidence

EXIT_PASSED = 0
EXIT_FAILED = 1
EXIT_USAGE = 2


def load_checks(directory=HERE, *, audio_capture=None):
    checks = {}
    for path in sorted(pathlib.Path(directory).glob("rules_*.py")):
        module = importlib.import_module(path.stem)
        for identifier, check in module.CHECKS.items():
            if identifier not in evidence.RULE_IDS:
                raise evidence.EvidenceError(
                    f"{path.name} checks an unknown rule: {identifier}")
            if identifier in checks:
                raise evidence.EvidenceError(
                    f"{path.name} checks {identifier} a second time")
            checks[identifier] = check
    if audio_capture is not None and "C16" in checks:
        checks["C16"] = functools.partial(checks["C16"], capture=audio_capture)
    return checks


def check_text(log_text, expectation, checks):
    try:
        log = evidence.read_log(log_text)
    except evidence.EvidenceError as error:
        return evidence.unreadable(str(error))
    return evidence.evaluate(log, expectation, checks)


def render(results, expectation):
    lines = []
    for info, outcome in results:
        marker = "required" if info.identifier in expectation.require else "optional"
        line = f"{info.identifier} {outcome.status} ({marker}): {info.title}"
        if outcome.message:
            line += f": {outcome.message}"
        if outcome.lines:
            shown = ", ".join(str(number) for number in outcome.lines[:8])
            line += f" [lines {shown}]"
        lines.append(line)
    lines.append(f"evidence: {evidence.verdict(results, expectation)}")
    return "\n".join(lines) + "\n"


def main(arguments=None, output=sys.stdout, errors=sys.stderr):
    parser = argparse.ArgumentParser(
        description="Check a playback evidence log against an expectation.")
    parser.add_argument("--log", required=True, type=pathlib.Path)
    parser.add_argument("--expect", required=True, type=pathlib.Path)
    parser.add_argument("--report", type=pathlib.Path)
    parser.add_argument("--audio-capture", type=pathlib.Path)
    try:
        options = parser.parse_args(arguments)
    except SystemExit:
        return EXIT_USAGE
    try:
        expectation = evidence.read_expectation(
            options.expect.read_text(encoding="utf-8"))
        checks = load_checks(audio_capture=options.audio_capture)
    except (OSError, UnicodeDecodeError, evidence.EvidenceError) as error:
        errors.write(f"check.py: {error}\n")
        return EXIT_USAGE
    try:
        text = options.log.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as error:
        results = evidence.unreadable(f"the log cannot be read: {error}")
    else:
        results = check_text(text, expectation, checks)
    output.write(render(results, expectation))
    if options.report is not None:
        options.report.write_text(
            json.dumps(evidence.report(results, expectation), indent=2) + "\n",
            encoding="utf-8")
    if evidence.verdict(results, expectation) == evidence.PASSED:
        return EXIT_PASSED
    return EXIT_FAILED


if __name__ == "__main__":
    sys.exit(main())
