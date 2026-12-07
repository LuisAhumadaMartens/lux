#undef LUX_LOG_FLOOR_LEVEL
#define LUX_LOG_FLOOR_LEVEL 3

#include <memory>

#include "capturing_sink.h"
#include "gtest/gtest.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"

namespace umbra::observability {
namespace {

int Evaluate(int& counter) { return ++counter; }

TEST(LogFloorTest, RuntimeSettingsCannotEnableSeveritiesBelowTheFloor) {
  auto sink = std::make_shared<CapturingSink>();
  SetSink(sink);
  SetLogCategoryMask(kAllCategories);
  SetLogLevel(Level::kVerbose);
  int evaluations = 0;
  LUX_LOG(kNet, kVerbose) << Evaluate(evaluations);
  LUX_LOG(kNet, kDebug) << Evaluate(evaluations);
  LUX_LOG(kNet, kInfo) << Evaluate(evaluations);
  EXPECT_EQ(evaluations, 0);
  EXPECT_TRUE(sink->Records().empty());
  LUX_LOG(kNet, kWarning) << "warning";
  LUX_LOG(kNet, kError) << "error";
  EXPECT_EQ(sink->Records().size(), 2U);
  SetLogLevel(Level::kError);
  LUX_LOG(kNet, kWarning) << "restricted further";
  EXPECT_EQ(sink->Records().size(), 2U);
  SetSink(nullptr);
  SetLogLevel(Level::kInfo);
}

}
}
