#include "frame_stamp_tool.h"

#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/reference_player/frame_stamp.h"

namespace penumbra {
namespace {

constexpr int32_t kWidth = 160;
constexpr int32_t kHeight = 90;

struct ToolRun {
  int status = 0;
  std::string output;
  std::string errors;
};

std::string Stamped(FrameStamp stamp) {
  std::vector<uint8_t> luma(static_cast<size_t>(kWidth) * kHeight, 128);
  EXPECT_TRUE(DrawFrameStamp(PackFrameStamp(stamp).value_or(0), luma, kWidth,
                             kHeight, kWidth));
  return {luma.begin(), luma.end()};
}

std::string Plain() {
  std::string plain(static_cast<size_t>(kWidth) * kHeight, '\x80');
  return plain;
}

ToolRun Execute(const std::string& input,
                const std::vector<std::string_view>& arguments = {"160",
                                                                  "90"}) {
  std::istringstream in(input);
  std::ostringstream out;
  std::ostringstream err;
  ToolRun run;
  run.status = RunFrameStampTool(arguments, in, out, err);
  run.output = out.str();
  run.errors = err.str();
  return run;
}

TEST(FrameStampToolTest, PrintsTheStreamAndFrameOfEveryFrameInOrder) {
  const std::string input = Stamped({.stream = 0, .frame = 0}) +
                            Stamped({.stream = 2, .frame = 1}) +
                            Stamped({.stream = 63, .frame = 16'777'215});
  const ToolRun run = Execute(input);
  EXPECT_EQ(run.status, kFrameStampToolStamped);
  EXPECT_EQ(run.output, "0 0 0\n1 2 1\n2 63 16777215\n");
  EXPECT_TRUE(run.errors.empty());
}

TEST(FrameStampToolTest, RefusesAFrameWithoutAStampAndPrintsNothingForIt) {
  const std::string input = Stamped({.stream = 1, .frame = 7}) + Plain() +
                            Stamped({.stream = 1, .frame = 9});
  const ToolRun run = Execute(input);
  EXPECT_EQ(run.status, kFrameStampToolUnstamped);
  EXPECT_EQ(run.output, "0 1 7\n2 1 9\n");
  EXPECT_NE(run.errors.find("1 of 3 frames"), std::string::npos);
  EXPECT_NE(run.errors.find("first is frame 1"), std::string::npos);
}

TEST(FrameStampToolTest, APictureWithoutAnyStampPrintsNothing) {
  const ToolRun run = Execute(Plain() + Plain());
  EXPECT_EQ(run.status, kFrameStampToolUnstamped);
  EXPECT_TRUE(run.output.empty());
}

TEST(FrameStampToolTest, AFrameCutShortIsAnInputError) {
  std::string input = Stamped({.stream = 0, .frame = 3});
  input += Stamped({.stream = 0, .frame = 4}).substr(0, 1000);
  const ToolRun run = Execute(input);
  EXPECT_EQ(run.status, kFrameStampToolInput);
  EXPECT_EQ(run.output, "0 0 3\n");
  EXPECT_NE(run.errors.find("frame 1 is truncated"), std::string::npos);
}

TEST(FrameStampToolTest, EmptyInputHasNoFramesToRefuse) {
  const ToolRun run = Execute("");
  EXPECT_EQ(run.status, kFrameStampToolStamped);
  EXPECT_TRUE(run.output.empty());
}

TEST(FrameStampToolTest, RefusesArgumentsItCannotUse) {
  const std::vector<std::vector<std::string_view>> bad = {
      {},           {"160"},         {"160", "90", "1"},
      {"0", "90"},  {"160", "0"},    {"-160", "90"},
      {"160", "x"}, {"16385", "90"}, {"160", "90x"}};
  for (const auto& arguments : bad) {
    const ToolRun run = Execute(Stamped({.stream = 0, .frame = 0}), arguments);
    EXPECT_EQ(run.status, kFrameStampToolUsage) << arguments.size();
    EXPECT_TRUE(run.output.empty());
    EXPECT_NE(run.errors.find("usage:"), std::string::npos);
  }
}

TEST(FrameStampToolTest, ASmallPictureHasNoStamp) {
  const std::string tiny(static_cast<size_t>(32) * 32, '\x80');
  const ToolRun run = Execute(tiny, {"32", "32"});
  EXPECT_EQ(run.status, kFrameStampToolUnstamped);
  EXPECT_TRUE(run.output.empty());
}

}
}
