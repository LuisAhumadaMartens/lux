#include <sstream>

#include "gtest/gtest.h"
#include "progress_recorder.h"

namespace lux::cli {
namespace {

TEST(ProgressRecorderTest, StartsEmptyAndMonotonic) {
  const ProgressRecorder recorder;
  EXPECT_EQ(recorder.Events(), 0U);
  EXPECT_TRUE(recorder.Monotonic());
  EXPECT_DOUBLE_EQ(recorder.LastSeconds(), 0.0);
}

TEST(ProgressRecorderTest, KeepsTheLastPositionAndDuration) {
  ProgressRecorder recorder;
  recorder.Record(0.25, 2.0);
  recorder.Record(0.25, 2.0);
  recorder.Record(2.0, 2.0);
  EXPECT_EQ(recorder.Events(), 3U);
  EXPECT_TRUE(recorder.Monotonic());
  EXPECT_DOUBLE_EQ(recorder.LastSeconds(), 2.0);
  EXPECT_DOUBLE_EQ(recorder.DurationSeconds(), 2.0);
}

TEST(ProgressRecorderTest, RemembersThatAPositionWentBackwards) {
  ProgressRecorder recorder;
  recorder.Record(1.0, 2.0);
  recorder.Record(0.5, 2.0);
  recorder.Record(1.5, 2.0);
  EXPECT_FALSE(recorder.Monotonic());
}

TEST(ProgressRecorderTest, PrintsOneLinePerStatisticAndKeepsStreamFormat) {
  ProgressRecorder recorder;
  recorder.Record(1.0, 2.0);
  recorder.Record(2.0, 2.0);
  std::ostringstream output;
  recorder.Print(output);
  EXPECT_EQ(output.str(),
            "timeupdate_events=2\n"
            "timeupdate_monotonic=true\n"
            "timeupdate_last_seconds=2.000\n"
            "duration_seconds=2.000\n");
  output << 0.5;
  EXPECT_EQ(output.str().substr(output.str().size() - 3), "0.5");
}

}
}
