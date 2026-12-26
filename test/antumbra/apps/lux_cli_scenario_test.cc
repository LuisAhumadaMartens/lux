#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <string>

#include "gtest/gtest.h"
#include "lux/cli/scenario.h"

namespace lux::cli {
namespace {

constexpr const char* kExample = R"({"schema": 1, "steps": [
  {"after": {"event": "playing"}, "do": "seek", "target_us": 5000000, "mode": "accurate"},
  {"after": {"event": "seeked"}, "do": "rate", "rate": 2.0},
  {"after": {"ms": 500}, "do": "pause"},
  {"do": "play"},
  {"after": {"position_us": 8000000}, "do": "quit"}
]})";

std::string Error(const std::string& steps) {
  const ScenarioParseResult result =
      ParseScenario(R"({"schema":1,"steps":[)" + steps + "]}");
  EXPECT_FALSE(result.error.empty()) << steps;
  EXPECT_TRUE(result.scenario.steps.empty());
  return result.error;
}

TEST(ScenarioParserTest, ParsesTheExampleOfTheArchitecturePage) {
  const ScenarioParseResult result = ParseScenario(kExample);
  ASSERT_TRUE(result.error.empty()) << result.error;
  ASSERT_EQ(result.scenario.steps.size(), 5U);
  const auto& steps = result.scenario.steps;
  EXPECT_EQ(steps[0].wait, ScenarioWait::kEvent);
  EXPECT_EQ(steps[0].event, "playing");
  EXPECT_EQ(steps[0].action, ScenarioAction::kSeek);
  EXPECT_EQ(steps[0].target_us, 5000000);
  EXPECT_FALSE(steps[0].fast);
  EXPECT_EQ(steps[1].action, ScenarioAction::kRate);
  EXPECT_DOUBLE_EQ(steps[1].rate, 2.0);
  EXPECT_EQ(steps[2].wait, ScenarioWait::kDelay);
  EXPECT_EQ(steps[2].wait_value, 500);
  EXPECT_EQ(steps[2].action, ScenarioAction::kPause);
  EXPECT_EQ(steps[3].wait, ScenarioWait::kNone);
  EXPECT_EQ(steps[3].action, ScenarioAction::kPlay);
  EXPECT_EQ(steps[4].wait, ScenarioWait::kPosition);
  EXPECT_EQ(steps[4].wait_value, 8000000);
  EXPECT_EQ(steps[4].action, ScenarioAction::kQuit);
}

TEST(ScenarioParserTest, ParsesEveryActionAndSeekMode) {
  const ScenarioParseResult result = ParseScenario(
      R"({"schema":1,"steps":[
        {"do":"seek","target_us":0,"mode":"fast"},
        {"do":"seek","target_us":12},
        {"do":"select_audio","index":2},
        {"do":"select_quality","index":0},
        {"do":"select_quality","index":"auto"},
        {"do":"rate","rate":0.5},
        {"do":"rate","rate":1e0},
        {"do":"theme","id":"cat.lux.theme.edge"},
        {"do":"pause"}]})");
  ASSERT_TRUE(result.error.empty()) << result.error;
  const auto& steps = result.scenario.steps;
  ASSERT_EQ(steps.size(), 9U);
  EXPECT_EQ(steps[7].action, ScenarioAction::kTheme);
  EXPECT_EQ(steps[7].theme, "cat.lux.theme.edge");
  EXPECT_TRUE(steps[0].fast);
  EXPECT_FALSE(steps[1].fast);
  EXPECT_EQ(steps[2].action, ScenarioAction::kSelectAudio);
  EXPECT_EQ(steps[2].index, 2);
  EXPECT_EQ(steps[3].action, ScenarioAction::kSelectQuality);
  EXPECT_FALSE(steps[3].automatic);
  EXPECT_TRUE(steps[4].automatic);
  EXPECT_DOUBLE_EQ(steps[5].rate, 0.5);
  EXPECT_DOUBLE_EQ(steps[6].rate, 1.0);
}

TEST(ScenarioParserTest, AcceptsEveryElementEventAsACondition) {
  for (const std::string_view name : kScenarioEvents) {
    const ScenarioParseResult result =
        ParseScenario(R"({"schema":1,"steps":[{"after":{"event":")" +
                      std::string(name) + R"("},"do":"pause"}]})");
    ASSERT_TRUE(result.error.empty()) << name << ": " << result.error;
    EXPECT_EQ(result.scenario.steps.front().event, name);
  }
}

TEST(ScenarioParserTest, RefusesAnUnknownEventAndNamesIt) {
  EXPECT_EQ(Error(R"({"after":{"event":"seeking2"},"do":"play"})"),
            R"(scenario step 1 has an unknown event "seeking2")");
  EXPECT_EQ(Error(R"({"after":{"event":"addtrack"},"do":"play"})"),
            R"(scenario step 1 has an unknown event "addtrack")");
  EXPECT_EQ(Error(R"({"after":{"event":7},"do":"play"})"),
            R"(scenario step 1 "event" must be a string)");
}

TEST(ScenarioParserTest, RefusesAnUnknownActionAndNamesIt) {
  EXPECT_EQ(Error(R"({"do":"play"},{"do":"jump"})"),
            R"(scenario step 2 has an unknown action "jump")");
  EXPECT_EQ(Error(R"({"do":3})"), R"(scenario step 1 "do" must be a string)");
  EXPECT_EQ(Error(R"({"after":{"ms":1}})"),
            R"(scenario step 1 needs a "do" field)");
}

TEST(ScenarioParserTest, RefusesAnUnknownConditionAndNamesIt) {
  EXPECT_EQ(Error(R"({"after":{"frames":3},"do":"play"})"),
            R"(scenario step 1 has an unknown condition "frames")");
  EXPECT_EQ(
      Error(R"({"after":{},"do":"play"})"),
      R"(scenario step 1 "after" needs exactly one of "event", "ms" or "position_us")");
  EXPECT_EQ(
      Error(R"({"after":{"ms":1,"event":"seeked"},"do":"play"})"),
      R"(scenario step 1 "after" needs exactly one of "event", "ms" or "position_us")");
  EXPECT_EQ(Error(R"({"after":5,"do":"play"})"),
            R"(scenario step 1 "after" must be an object)");
}

TEST(ScenarioParserTest, RefusesAnUnknownFieldAndNamesIt) {
  EXPECT_EQ(Error(R"({"do":"play","speed":2})"),
            R"(scenario step 1 has an unknown field "speed")");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":1,"rate":2})"),
      R"(scenario step 1 has the field "rate", which does not apply to "seek")");
  EXPECT_EQ(
      Error(R"({"do":"pause","index":1})"),
      R"(scenario step 1 has the field "index", which does not apply to "pause")");
  const ScenarioParseResult top_level =
      ParseScenario(R"({"schema":1,"steps":[{"do":"play"}],"loop":true})");
  EXPECT_EQ(top_level.error, R"(scenario has an unknown field "loop")");
}

TEST(ScenarioParserTest, RefusesMissingAndMalformedParameters) {
  EXPECT_EQ(Error(R"({"do":"seek"})"),
            R"(scenario step 1 needs a "target_us" field)");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":-1})"),
      R"(scenario step 1 "target_us" must be an integer from 0 to 1000000000000000)");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":1.5})"),
      R"(scenario step 1 "target_us" must be an integer from 0 to 1000000000000000)");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":1e3})"),
      R"(scenario step 1 "target_us" must be an integer from 0 to 1000000000000000)");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":"5"})"),
      R"(scenario step 1 "target_us" must be an integer from 0 to 1000000000000000)");
  EXPECT_EQ(
      Error(R"({"do":"seek","target_us":1,"mode":"slow"})"),
      R"(scenario step 1 has an unknown seek mode; use "accurate" or "fast")");
  EXPECT_EQ(Error(R"({"do":"rate"})"),
            R"(scenario step 1 needs a "rate" field)");
  EXPECT_EQ(Error(R"({"do":"rate","rate":0})"),
            R"(scenario step 1 "rate" must be a number above zero)");
  EXPECT_EQ(Error(R"({"do":"rate","rate":-2})"),
            R"(scenario step 1 "rate" must be a number above zero)");
  EXPECT_EQ(Error(R"({"do":"rate","rate":"2"})"),
            R"(scenario step 1 "rate" must be a number above zero)");
  EXPECT_EQ(Error(R"({"do":"theme"})"),
            R"(scenario step 1 needs an "id" field)");
  EXPECT_EQ(Error(R"({"do":"theme","id":3})"),
            R"(scenario step 1 "id" must be a string)");
  EXPECT_EQ(
      Error(R"({"do":"pause","id":"x"})"),
      R"(scenario step 1 has the field "id", which does not apply to "pause")");
  EXPECT_EQ(Error(R"({"do":"select_audio"})"),
            R"(scenario step 1 needs a "index" field)");
  EXPECT_EQ(Error(R"({"do":"select_audio","index":"auto"})"),
            R"(scenario step 1 "index" must be an integer from 0 to 1000000)");
  EXPECT_EQ(Error(R"({"do":"select_quality"})"),
            R"(scenario step 1 needs an "index" field)");
  EXPECT_EQ(Error(R"({"do":"select_quality","index":"best"})"),
            R"(scenario step 1 "index" must be an integer or "auto")");
  EXPECT_EQ(Error(R"({"do":"select_quality","index":-1})"),
            R"(scenario step 1 "index" must be an integer from 0 to 1000000)");
  EXPECT_EQ(
      Error(R"({"do":"pause","after":{"ms":-5}})"),
      R"(scenario step 1 "ms" must be an integer from 0 to 1000000000000)");
  EXPECT_EQ(
      Error(R"({"do":"pause","after":{"position_us":1.0}})"),
      R"(scenario step 1 "position_us" must be an integer from 0 to 1000000000000000)");
}

TEST(ScenarioParserTest, RefusesAStepThatIsNotAnObject) {
  EXPECT_EQ(Error(R"({"do":"play"},"pause")"),
            "scenario step 2 must be an object");
}

TEST(ScenarioParserTest, RefusesTheWrongDocumentShape) {
  EXPECT_EQ(ParseScenario("[]").error, "scenario must be a JSON object");
  EXPECT_EQ(ParseScenario(R"({"steps":[{"do":"play"}]})").error,
            R"(scenario needs a "schema" field)");
  EXPECT_EQ(ParseScenario(R"({"schema":2,"steps":[{"do":"play"}]})").error,
            R"(scenario "schema" must be 1)");
  EXPECT_EQ(ParseScenario(R"({"schema":"1","steps":[{"do":"play"}]})").error,
            R"(scenario "schema" must be 1)");
  EXPECT_EQ(ParseScenario(R"({"schema":1})").error,
            R"(scenario needs a "steps" field)");
  EXPECT_EQ(ParseScenario(R"({"schema":1,"steps":{}})").error,
            R"(scenario "steps" must be an array)");
  EXPECT_EQ(ParseScenario(R"({"schema":1,"steps":[]})").error,
            "scenario needs at least one step");
}

TEST(ScenarioParserTest, RefusesStepsAfterQuit) {
  EXPECT_EQ(Error(R"({"do":"quit"},{"do":"play"})"),
            R"(scenario step 1 is "quit", which must be the last step)");
}

TEST(ScenarioParserTest, RefusesInvalidJsonAndNamesThePosition) {
  const auto invalid = [](const std::string& text) {
    return ParseScenario(text).error;
  };
  EXPECT_EQ(invalid(""),
            "scenario is not valid JSON: the document ends early at byte 0");
  EXPECT_EQ(invalid(R"({"schema":1,)"),
            "scenario is not valid JSON: expected a string at byte 12");
  EXPECT_EQ(invalid(R"({"schema" 1})"),
            "scenario is not valid JSON: expected a colon at byte 10");
  EXPECT_EQ(invalid(R"({"schema":1 "steps":[]})"),
            "scenario is not valid JSON: expected a comma or a closing brace "
            "at byte 12");
  EXPECT_EQ(invalid(R"({"schema":1,"steps":[1 2]})"),
            "scenario is not valid JSON: expected a comma or a closing "
            "bracket at byte 23");
  EXPECT_EQ(invalid(R"({"schema":1,"schema":1})"),
            "scenario is not valid JSON: duplicate field \"schema\" at byte "
            "21");
  EXPECT_EQ(invalid(R"({"schema":1} x)"),
            "scenario is not valid JSON: unexpected text after the document "
            "at byte 13");
  EXPECT_EQ(invalid(R"({"schema":tru})"),
            "scenario is not valid JSON: expected a value at byte 10");
  EXPECT_NE(invalid("{\"a\":\"\x01\"}").find("a control character"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":"\q"})").find("an unknown escape"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":"\ud800"})").find("a surrogate"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":"\u12"})").find("unicode escape"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":"open)").find("a string is not closed"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":01})").find("scenario is not valid JSON"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":1.})").find("digits after the point"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":1e})").find("digits in its exponent"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":99999999999999999999})").find("out of range"),
            std::string::npos);
  EXPECT_NE(invalid(R"({"a":1e999})").find("out of range"), std::string::npos);
}

TEST(ScenarioParserTest, RefusesDeepNesting) {
  const std::string deep = std::string(40, '[') + std::string(40, ']');
  EXPECT_NE(ParseScenario(deep).error.find("nested too deeply"),
            std::string::npos);
}

TEST(ScenarioParserTest, AcceptsWhitespaceAndEscapes) {
  const ScenarioParseResult result = ParseScenario(
      "\t{ \"schema\" : 1 ,\r\n \"steps\" : [ { \"do\" : \"pl\\u0061y\" } ] "
      "}\n");
  ASSERT_TRUE(result.error.empty()) << result.error;
  EXPECT_EQ(result.scenario.steps.front().action, ScenarioAction::kPlay);
}

TEST(ScenarioParserTest, NamesInMessagesAreQuotedSafely) {
  const std::string error =
      Error(R"({"do":")" + std::string(100, 'x') + R"(\n\u00e9"})");
  EXPECT_EQ(error.find('\n'), std::string::npos);
  EXPECT_NE(error.find("..."), std::string::npos);
  EXPECT_EQ(Error(R"({"do":"a\u00e9\""})"),
            R"(scenario step 1 has an unknown action "a???")");
}

TEST(ScenarioParserTest, ParsesTwoHundredSeeksFast) {
  std::string text = R"({"schema":1,"steps":[{"do":"play"})";
  for (int index = 0; index < 200; ++index) {
    text += R"(,{"after":{"event":"seeked"},"do":"seek","target_us":)" +
            std::to_string(index * 1000) + "}";
  }
  text += "]}";
  const ScenarioParseResult result = ParseScenario(text);
  ASSERT_TRUE(result.error.empty()) << result.error;
  EXPECT_EQ(result.scenario.steps.size(), 201U);
}

TEST(ScenarioParserTest, RefusesMoreStepsThanTheLimit) {
  std::string text = R"({"schema":1,"steps":[{"do":"pause"})";
  for (std::size_t index = 0; index < kMaxScenarioSteps; ++index) {
    text += R"(,{"do":"pause"})";
  }
  text += "]}";
  EXPECT_NE(ParseScenario(text).error.find("an array is too long"),
            std::string::npos);
}

TEST(ScenarioFileTest, ReadsAFileAndReportsAMissingOne) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "lux_cli_scenario_test.json";
  {
    std::ofstream file(path, std::ios::binary);
    file << kExample;
  }
  const ScenarioParseResult result = ReadScenarioFile(path.string());
  EXPECT_TRUE(result.error.empty()) << result.error;
  EXPECT_EQ(result.scenario.steps.size(), 5U);
  std::filesystem::remove(path);
  EXPECT_EQ(ReadScenarioFile(path.string()).error,
            "cannot read the scenario file: " + path.string());
}

TEST(ScenarioParserTest, ParsesTheSeekOrigin) {
  const ScenarioParseResult result = ParseScenario(
      R"({"schema":1,"steps":[
        {"do":"seek","target_us":2000000,"from":"seekable_start"},
        {"do":"seek","target_us":0,"from":"zero"},
        {"do":"seek","target_us":0}]})");
  ASSERT_TRUE(result.error.empty()) << result.error;
  EXPECT_TRUE(result.scenario.steps[0].from_seekable_start);
  EXPECT_FALSE(result.scenario.steps[1].from_seekable_start);
  EXPECT_FALSE(result.scenario.steps[2].from_seekable_start);
  EXPECT_EQ(
      ParseScenario(
          R"({"schema":1,"steps":[{"do":"seek","target_us":0,"from":"live"}]})")
          .error,
      R"(scenario step 1 has an unknown seek origin; use "zero" or "seekable_start")");
  EXPECT_EQ(
      ParseScenario(R"({"schema":1,"steps":[{"do":"pause","from":"zero"}]})")
          .error,
      R"(scenario step 1 has the field "from", which does not apply to "pause")");
}

TEST(ScenarioParserTest, ParsesSeekToLiveWithoutFields) {
  const ScenarioParseResult result = ParseScenario(
      R"({"schema":1,"steps":[{"after":{"ms":40000},"do":"seek_to_live"}]})");
  ASSERT_TRUE(result.error.empty()) << result.error;
  ASSERT_EQ(result.scenario.steps.size(), 1U);
  EXPECT_EQ(result.scenario.steps[0].action, ScenarioAction::kSeekToLive);
  EXPECT_EQ(result.scenario.steps[0].wait, ScenarioWait::kDelay);
  EXPECT_EQ(result.scenario.steps[0].wait_value, 40000);
  EXPECT_EQ(
      ParseScenario(
          R"({"schema":1,"steps":[{"do":"seek_to_live","target_us":1}]})")
          .error,
      R"(scenario step 1 has the field "target_us", which does not apply to "seek_to_live")");
}

TEST(ScenarioActionNameTest, NamesEveryAction) {
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kPlay), "play");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kPause), "pause");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kSeek), "seek");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kSeekToLive), "seek_to_live");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kRate), "rate");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kSelectAudio), "select_audio");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kSelectQuality),
            "select_quality");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kTheme), "theme");
  EXPECT_EQ(ScenarioActionName(ScenarioAction::kQuit), "quit");
}

}
}
