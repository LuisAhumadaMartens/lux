#include "gtest/gtest.h"
#include "penumbra/desktop/video/ambient_fill.h"

namespace penumbra::desktop {
namespace {

TEST(DesktopPressureReaderTest, LeavesUnavailableSignalsClear) {
  const AmbientConditions conditions = ReadSystemAmbientConditions();
  EXPECT_FALSE(conditions.thermal_pressure);
  EXPECT_FALSE(conditions.reduced_motion);
  EXPECT_FALSE(conditions.reduced_transparency);
  EXPECT_FALSE(conditions.high_contrast);
#ifdef __linux__
  EXPECT_FALSE(conditions.low_memory);
#endif
}

}
}
