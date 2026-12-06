import argparse
import collections
import json
import math
import pathlib
import subprocess
import xml.etree.ElementTree as ET


def xml_text(value):
    return "".join(
        char for char in str(value)
        if ord(char) in (9, 10, 13)
        or 0x20 <= ord(char) <= 0xD7FF
        or 0xE000 <= ord(char) <= 0xFFFD
        or 0x10000 <= ord(char) <= 0x10FFFF
    )


def messages(node, kind):
    found = []
    for child in node.get("children", []):
        if child.get("nodeType") == kind:
            text = child.get("name") or child.get("details") or kind
            location = child.get("sourceLocation", {})
            if location.get("filePath"):
                text += f" ({location['filePath']}:{location.get('lineNumber', '?')})"
            found.append(xml_text(text))
        found.extend(messages(child, kind))
    return found


def cases(nodes, parents=()):
    for node in nodes:
        kind = node.get("nodeType")
        if kind == "Test Case":
            yield parents, node
        else:
            next_parents = parents
            if kind in ("Unit test bundle", "UI test bundle", "Test Suite"):
                next_parents = (*parents, xml_text(node["name"]))
            yield from cases(node.get("children", []), next_parents)


def convert(report):
    grouped = collections.defaultdict(list)
    for parents, node in cases(report["testNodes"]):
        result = node["result"]
        if result not in ("Passed", "Failed", "Skipped", "Expected Failure"):
            raise ValueError(f"Unknown XCTest result: {result}")
        duration = node.get("durationInSeconds", 0)
        if not isinstance(duration, (int, float)) or not math.isfinite(duration) or duration < 0:
            raise ValueError(f"Invalid test duration: {duration}")
        grouped[".".join(parents) or "XCTest"].append((node, result, duration))
    if not grouped:
        raise ValueError("No XCTest cases in result bundle")

    root = ET.Element("testsuites")
    total_tests = total_failures = total_skipped = 0
    total_time = 0.0
    for name, entries in grouped.items():
        failures = sum(result == "Failed" for _, result, _ in entries)
        skipped = sum(result in ("Skipped", "Expected Failure") for _, result, _ in entries)
        elapsed = sum(duration for _, _, duration in entries)
        suite = ET.SubElement(root, "testsuite", {
            "name": name, "tests": str(len(entries)), "failures": str(failures),
            "errors": "0", "skipped": str(skipped), "time": str(elapsed),
        })
        for node, result, duration in entries:
            case = ET.SubElement(suite, "testcase", {
                "name": xml_text(node["name"]), "classname": name, "time": str(duration),
            })
            if result == "Failed":
                details = messages(node, "Failure Message")
                failure = ET.SubElement(case, "failure", {"message": details[0] if details else "XCTest failed"})
                failure.text = "\n".join(details) if details else "XCTest failed"
            elif result in ("Skipped", "Expected Failure"):
                details = messages(node, "Skip Message" if result == "Skipped" else "Expected Failure")
                skipped_node = ET.SubElement(case, "skipped", {"message": details[0] if details else result})
                skipped_node.text = "\n".join(details) if details else result
        total_tests += len(entries)
        total_failures += failures
        total_skipped += skipped
        total_time += elapsed
    root.attrib.update({
        "tests": str(total_tests), "failures": str(total_failures), "errors": "0",
        "skipped": str(total_skipped), "time": str(total_time),
    })
    return ET.tostring(root, encoding="utf-8", xml_declaration=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("bundle", type=pathlib.Path)
    parser.add_argument("output", type=pathlib.Path)
    args = parser.parse_args()
    raw = subprocess.check_output([
        "xcrun", "xcresulttool", "get", "test-results", "tests", "--path", str(args.bundle)
    ])
    args.output.write_bytes(convert(json.loads(raw)))


if __name__ == "__main__":
    main()
