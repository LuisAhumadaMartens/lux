import unittest
import xml.etree.ElementTree as ET

import xcresult_junit


class XcresultJUnitTest(unittest.TestCase):
    def test_nested_cases_results_messages_and_xml_escaping(self):
        report = {"testNodes": [{
            "nodeType": "Test Plan", "name": "plan", "children": [{
                "nodeType": "Unit test bundle", "name": "A&B", "children": [{
                    "nodeType": "Test Suite", "name": 'Suite "<one>"', "children": [
                        {"nodeType": "Test Case", "name": "passes & works", "result": "Passed",
                         "durationInSeconds": 0.25},
                        {"nodeType": "Test Case", "name": "fails <bad>", "result": "Failed",
                         "durationInSeconds": 1.5, "children": [
                             {"nodeType": "Repetition", "name": "run", "children": [{
                                 "nodeType": "Failure Message", "name": "expected <A> & B",
                                 "sourceLocation": {"filePath": "test&file.swift", "lineNumber": 42}
                             }]}
                         ]},
                        {"nodeType": "Test Case", "name": "skip", "result": "Skipped", "children": [
                            {"nodeType": "Skip Message", "name": "unavailable & skipped"}
                        ]},
                        {"nodeType": "Test Case", "name": "known", "result": "Expected Failure"},
                    ]
                }]
            }]
        }]}
        root = ET.fromstring(xcresult_junit.convert(report))
        self.assertEqual(root.attrib["tests"], "4")
        self.assertEqual(root.attrib["failures"], "1")
        self.assertEqual(root.attrib["skipped"], "2")
        self.assertEqual(root.attrib["time"], "1.75")
        cases = {case.attrib["name"]: case for case in root.iter("testcase")}
        self.assertEqual(cases["passes & works"].attrib["classname"], 'A&B.Suite "<one>"')
        self.assertEqual(cases["fails <bad>"].find("failure").text,
                         "expected <A> & B (test&file.swift:42)")
        self.assertEqual(cases["skip"].find("skipped").attrib["message"], "unavailable & skipped")
        self.assertEqual(cases["known"].find("skipped").attrib["message"], "Expected Failure")

    def test_empty_unknown_and_invalid_results_are_rejected(self):
        with self.assertRaises(ValueError):
            xcresult_junit.convert({"testNodes": []})
        for node in (
            {"nodeType": "Test Case", "name": "x", "result": "unknown"},
            {"nodeType": "Test Case", "name": "x", "result": "Passed", "durationInSeconds": -1},
        ):
            with self.subTest(node=node), self.assertRaises(ValueError):
                xcresult_junit.convert({"testNodes": [node]})

    def test_failure_without_details_and_xml_invalid_characters(self):
        report = {"testNodes": [{"nodeType": "Test Case", "name": "a\x00b", "result": "Failed"}]}
        case = ET.fromstring(xcresult_junit.convert(report)).find(".//testcase")
        self.assertEqual(case.attrib["name"], "ab")
        self.assertEqual(case.find("failure").text, "XCTest failed")


if __name__ == "__main__":
    unittest.main()
