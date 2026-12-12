import copy
import contextlib
import io
import pathlib
import unittest
from unittest import mock

import abi
import generate


ROOT = pathlib.Path(__file__).resolve().parents[2]


class AbiGeneratorTest(unittest.TestCase):
    def setUp(self):
        self.source = abi.load(ROOT / abi.SCHEMA)
        self.outputs = abi.render(self.source)

    def test_committed_abi_outputs_are_current(self):
        self.assertEqual(generate.main(["--check", "--profile", "abi"]), 0)

    def test_check_rejects_a_stale_generated_language_output(self):
        rendered = dict(self.outputs)
        path = abi.OUTPUTS["typescript"]
        rendered[path] += "\n"
        with mock.patch.object(abi, "render_from_path", return_value=rendered):
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(
                    generate.main(["--check", "--profile", "abi"]), 1)

    def test_rendering_is_deterministic_for_all_languages(self):
        self.assertEqual(self.outputs, abi.render(copy.deepcopy(self.source)))
        self.assertEqual(set(self.outputs), set(abi.OUTPUTS.values()))

    def test_generated_c_constants_preserve_the_public_abi(self):
        expected = {
            "LUX_STATUS_OK": "((lux_status)0)",
            "LUX_STATUS_INVALID_ARGUMENT": "((lux_status)1)",
            "LUX_STATUS_INVALID_HANDLE": "((lux_status)2)",
            "LUX_STATUS_UNSUPPORTED": "((lux_status)3)",
            "LUX_STATUS_BUFFER_TOO_SMALL": "((lux_status)4)",
            "LUX_STATUS_WRONG_THREAD": "((lux_status)5)",
        }
        groups = [
            ("LUX_EVENT_", (
                "LOADSTART PROGRESS SUSPEND ABORT ERROR EMPTIED STALLED "
                "LOADEDMETADATA LOADEDDATA CANPLAY CANPLAYTHROUGH PLAYING "
                "WAITING SEEKING SEEKED ENDED DURATIONCHANGE TIMEUPDATE PLAY "
                "PAUSE RATECHANGE RESIZE VOLUMECHANGE WARNING")),
            ("LUX_TEXT_TRACK_",
             "SUBTITLES CAPTIONS DESCRIPTIONS CHAPTERS METADATA"),
            ("LUX_TEXT_TRACK_", "DISABLED HIDDEN SHOWING"),
            ("LUX_PRELOAD_", "NONE METADATA AUTO"),
            ("LUX_TIME_RANGES_", "BUFFERED SEEKABLE"),
            ("LUX_STATISTIC_", (
                "AVERAGE_INITIAL_STARTUP_TIME STARTUP_FAILURES "
                "PLAYBACK_FAILURE_PERCENTAGE AVERAGE_PLAYBACK_STALLED_COUNT "
                "AVERAGE_STALLED_TIME_PERCENTAGE AVERAGE_PLAYBACK_BITRATE "
                "AVERAGE_SEGMENT_BITRATE RENDITION_SWITCH_COUNT DROPPED_FRAMES "
                "LIVE_LATENCY DISPLAY_WIDTH DISPLAY_HEIGHT OVERLOAD_HEIGHT "
                "RENDITION_CAP_HEIGHT RENDITION_CAP_REASON")),
            ("LUX_RENDITION_CAP_REASON_", "DISPLAY DECODE SETTING"),
            ("LUX_UI_LAYOUT_", "DESKTOP MOBILE TV"),
            ("LUX_UI_SECTION_",
             "CONTROLS MENU SEEK_BAR FOCUS ANNOUNCEMENTS MODES"),
            ("LUX_UI_PRESENTATION_", "INLINE FULLSCREEN PICTURE_IN_PICTURE"),
            ("LUX_UI_DIRECTION_", "UP DOWN LEFT RIGHT"),
            ("LUX_UI_EFFECT_", (
                "REQUEST_PRESENTATION BACK_TO_APP CUSTOM_ACTION MENU_CHOICE "
                "SKIP_AD SET_CAPTION_MIRRORING")),
            ("LUX_UI_INTENT_", (
                "TOGGLE_PLAY PLAY PAUSE SEEK_STEPS SEEK_TO_FRACTION "
                "SCRUB_BEGIN SCRUB_MOVE SCRUB_END SCRUB_CANCEL SET_VOLUME "
                "VOLUME_STEPS TOGGLE_MUTE TOGGLE_FULLSCREEN SHOW_CONTROLS "
                "HIDE_CONTROLS TOGGLE_CONTROLS POINTER_ACTIVITY "
                "POINTER_ENTERED POINTER_LEFT NAVIGATE BACK ACTIVATE_FOCUSED "
                "ACTIVATE FOCUS_CONTROL FOCUS_TRAVERSE FOCUS_CHROME "
                "MOVE_FOCUS OPEN_MENU MENU_NAVIGATE MENU_BACK MENU_ACTIVATE "
                "MENU_PICK SKIP_AD ACTIVATE_CUSTOM PASS_BACK ENTER_PIP "
                "EXIT_PIP TOGGLE_PIP CANCEL_PIP APP_BACKGROUNDED "
                "APP_FOREGROUNDED TOGGLE_CAPTIONS")),
        ]
        for prefix, names in groups:
            expected.update({prefix + name: str(index)
                             for index, name in enumerate(names.split())})
        c_header = self.outputs[abi.OUTPUTS["c"]]
        actual = {
            line.split()[1]: " ".join(line.split()[2:])
            for line in c_header.splitlines() if line.startswith("#define LUX_")
        }
        self.assertEqual(actual, expected)

    def test_event_layout_and_typed_payloads_are_preserved(self):
        c_header = self.outputs[abi.OUTPUTS["c"]]
        self.assertIn(
            "typedef struct lux_event {\n"
            "  uint32_t struct_size;\n"
            "  uint32_t type;\n"
            "  uint64_t sequence;\n"
            "  double current_time;\n"
            "  double duration;\n"
            "  uint32_t error_code;\n"
            "} lux_event;",
            c_header)
        typescript = self.outputs[abi.OUTPUTS["typescript"]]
        kotlin = self.outputs[abi.OUTPUTS["kotlin"]]
        swift = self.outputs[abi.OUTPUTS["swift"]]
        for content in (typescript, kotlin, swift):
            self.assertIn("LuxEventType", content)
            self.assertIn("currentTime", content)
            self.assertIn("duration", content)
            self.assertNotIn("ErrorCode", content)
            self.assertNotIn("//", content)
            self.assertNotIn("/*", content)
        self.assertIn("readonly sequence: bigint;", typescript)
        self.assertIn("readonly errorCode: number;", typescript)
        self.assertIn("override val sequence: ULong", kotlin)
        self.assertIn("override val errorCode: UInt", kotlin)
        self.assertIn("val errorCode: UInt?", kotlin)
        self.assertIn("data class LuxErrorEvent(", kotlin)
        self.assertIn("data class LuxPlayEvent(", kotlin)
        self.assertIn("data class LuxWarningEvent(", kotlin)
        self.assertNotIn("data class Error(", kotlin)
        self.assertNotIn("data class Play(", kotlin)
        self.assertNotIn("data class Warning(", kotlin)
        self.assertIn("sequence: UInt64", swift)
        self.assertIn("errorCode: UInt32", swift)

    def test_kotlin_error_property_uses_schema_name(self):
        source = copy.deepcopy(self.source)
        field = next(field for field in source["event_struct"]["fields"]
                     if field["name"] == "error_code")
        field["kotlin_name"] = "failureCode"
        with mock.patch.object(abi.tomllib, "load", return_value=source):
            source = abi.load(ROOT / abi.SCHEMA)
        kotlin = abi.render(source)[abi.OUTPUTS["kotlin"]]
        self.assertIn("  val failureCode: UInt?", kotlin)
        self.assertIn("override val failureCode: UInt", kotlin)
        self.assertNotIn("errorCode", kotlin)

    def test_c_api_includes_generated_declarations_without_replacing_other_types(self):
        header = (ROOT / "umbra/c_api/include/umbra/c_api/c_api.h").read_text(
            encoding="utf-8")
        self.assertIn('#include "abi.h"', header)
        self.assertIn('#include "error_codes.h"', header)
        self.assertNotIn("#define LUX_STATUS_", header)
        self.assertNotIn("#define LUX_EVENT_", header)
        self.assertIn("typedef struct lux_statistics {", header)
        self.assertIn("lux_status lux_player_poll_event", header)

    def test_source_validation_rejects_drifted_or_incomplete_contracts(self):
        changes = []

        invalid = copy.deepcopy(self.source)
        invalid["enums"][1]["values"][0]["value"] = 1
        changes.append(invalid)

        invalid = copy.deepcopy(self.source)
        invalid["event_struct"]["fields"].reverse()
        changes.append(invalid)

        invalid = copy.deepcopy(self.source)
        invalid["events"].pop()
        changes.append(invalid)

        invalid = copy.deepcopy(self.source)
        invalid["events"][4]["payload_fields"].remove("error_code")
        changes.append(invalid)

        for index, source in enumerate(changes):
            with self.subTest(case=index):
                with mock.patch.object(abi.tomllib, "load",
                                       return_value=source):
                    with self.assertRaises(abi.AbiError):
                        abi.load(ROOT / abi.SCHEMA)

    def test_missing_event_field_name_reports_schema_error(self):
        source = copy.deepcopy(self.source)
        source["event_struct"]["fields"][0].pop("name")
        with mock.patch.object(abi.tomllib, "load", return_value=source):
            with self.assertRaisesRegex(abi.AbiError, "missing name"):
                abi.load(ROOT / abi.SCHEMA)


if __name__ == "__main__":
    unittest.main()
