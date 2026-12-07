#include "umbra/ui/view_model_json.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <string>

#include "gtest/gtest.h"
#include "harness.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {
namespace {

TEST(JsonWriterTest, CompactOutputHasNoWhitespace) {
  JsonWriter out(JsonStyle::kCompact);
  out.Begin('{');
  out.Key("a");
  out.Int(-3);
  out.Key("b");
  out.Begin('[');
  out.Bool(true);
  out.Null();
  out.Double(0.5);
  out.End(']');
  out.Key("c");
  out.Begin('{');
  out.End('}');
  out.End('}');
  EXPECT_EQ(out.Take(), R"({"a":-3,"b":[true,null,0.5],"c":{}})");
}

TEST(JsonWriterTest, IndentedOutputEndsWithANewline) {
  JsonWriter out(JsonStyle::kIndented);
  out.Begin('{');
  out.Key("a");
  out.Begin('[');
  out.Int(1);
  out.Int(2);
  out.End(']');
  out.End('}');
  EXPECT_EQ(out.Take(), "{\n  \"a\": [\n    1,\n    2\n  ]\n}\n");
}

TEST(JsonWriterTest, EscapesQuotesBackslashesAndControlCharacters) {
  JsonWriter out(JsonStyle::kCompact);
  out.String(std::string("a\"b\\c\n\x01", 7));
  EXPECT_EQ(out.Take(), R"("a\"b\\c\u000a\u0001")");
}

TEST(JsonWriterTest, KeepsValidUtf8AndReplacesInvalidBytes) {
  JsonWriter out(JsonStyle::kCompact);
  out.String(
      "Espa\xc3\xb1ol \xe6\x97\xa5 \xf0\x9f\x8e\xac \xff\xc3 \xed\xa0\x80");
  EXPECT_EQ(out.Take(),
            "\"Espa\xc3\xb1ol \xe6\x97\xa5 \xf0\x9f\x8e\xac "
            "\\ufffd\\ufffd \\ufffd\\ufffd\\ufffd\"");
}

TEST(JsonWriterTest, WritesNonFiniteNumbersAsNull) {
  JsonWriter out(JsonStyle::kCompact);
  out.Begin('[');
  out.Double(std::numeric_limits<double>::infinity());
  out.Double(std::numeric_limits<double>::quiet_NaN());
  out.End(']');
  EXPECT_EQ(out.Take(), "[null,null]");
}

TEST(SectionJsonTest, NamesAndVersionsFollowTheSectionOrder) {
  EXPECT_EQ(SectionName(Section::kControls), "controls");
  EXPECT_EQ(SectionName(Section::kMenu), "menu");
  EXPECT_EQ(SectionName(Section::kSeekBar), "seek_bar");
  EXPECT_EQ(SectionName(Section::kFocus), "focus");
  EXPECT_EQ(SectionName(Section::kAnnouncements), "announcements");
  EXPECT_EQ(SectionName(Section::kModes), "modes");
  ViewModel view_model;
  view_model.controls.version = 1;
  view_model.menu.version = 2;
  view_model.seek_bar.version = 3;
  view_model.focus.version = 4;
  view_model.announcements.version = 5;
  view_model.modes.version = 6;
  std::uint64_t expected = 1;
  for (const Section section : kSections) {
    EXPECT_EQ(SectionVersion(view_model, section), expected++);
  }
}

TEST(SectionJsonTest, ControlsCarryTheNumericIdentifierUsedByIntents) {
  Harness harness;
  harness.Prepare(false);
  const std::string json =
      SectionToJson(*harness.Snapshot(), Section::kControls);
  EXPECT_NE(json.find(R"({"control_id":1,"name":"play_pause")"),
            std::string::npos);
  EXPECT_NE(json.find(R"({"control_id":6,"name":"fullscreen")"),
            std::string::npos);
  EXPECT_EQ(json.find('\n'), std::string::npos);
}

TEST(SectionJsonTest, MenuLabelsFromTheStreamAreEscaped) {
  Harness harness;
  MenuNode root;
  root.children.push_back(
      MenuNode{.id = "audio:\"1\"",
               .label_key = "menu.literal",
               .kind = MenuItemKind::kChoice,
               .selected = true,
               .children = {},
               .label_args = {TextArg{.name = "text",
                                      .value = std::string("Caf\xe9 \"A\"")}}});
  harness.Send(SetMenu{.root = std::make_shared<const MenuNode>(root)});
  const std::string json = SectionToJson(*harness.Snapshot(), Section::kMenu);
  EXPECT_NE(json.find(R"("id":"audio:\"1\"")"), std::string::npos);
  EXPECT_NE(json.find("\"text\":\"Caf\\ufffd \\\"A\\\"\""), std::string::npos);
}

TEST(SectionJsonTest, ModesReportThePresentationByName) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PresentationChanged{.mode = PresentationMode::kFullscreen});
  const std::string json = SectionToJson(*harness.Snapshot(), Section::kModes);
  EXPECT_NE(json.find(R"("presentation":"fullscreen")"), std::string::npos);
  EXPECT_NE(json.find(R"("phase":"playing")"), std::string::npos);
  EXPECT_EQ(PresentationName(PresentationMode::kPictureInPicture),
            "picture_in_picture");
}

}
}
