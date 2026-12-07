#include <cstddef>
#include <cstdint>

#include "gtest/gtest.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"

namespace {

TEST(CApiUiUnsupportedTest, EveryFunctionReportsUnsupported) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle ui = 9;
  EXPECT_EQ(lux_ui_create(1, &config, &ui), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(ui, 0U);
  EXPECT_EQ(lux_ui_create(1, &config, nullptr), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(lux_ui_destroy(1), LUX_STATUS_UNSUPPORTED);

  lux_ui_intent intent{};
  intent.struct_size = sizeof(intent);
  EXPECT_EQ(lux_ui_dispatch(1, &intent), LUX_STATUS_UNSUPPORTED);
  uint8_t handled = 1;
  EXPECT_EQ(lux_ui_dispatch_key(1, "m", 1, &handled), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(handled, 0);
  EXPECT_EQ(lux_ui_dispatch_key(1, "m", 1, nullptr), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(lux_ui_notify_presentation(1, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_UNSUPPORTED);

  lux_ui_frame frame{};
  frame.struct_size = sizeof(frame);
  frame.changed_sections = 7;
  EXPECT_EQ(lux_ui_take_frame(1, &frame), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(frame.changed_sections, 7U);
  size_t size = 12;
  EXPECT_EQ(lux_ui_read_section(1, LUX_UI_SECTION_MODES, nullptr, &size),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(size, 0U);
  EXPECT_EQ(lux_ui_read_section(1, LUX_UI_SECTION_MODES, nullptr, nullptr),
            LUX_STATUS_UNSUPPORTED);

  lux_ui_effect effect{};
  effect.struct_size = sizeof(effect);
  uint8_t available = 1;
  size = 12;
  EXPECT_EQ(lux_ui_poll_effect(1, &effect, nullptr, &size, &available),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(size, 0U);
  EXPECT_EQ(lux_ui_poll_effect(1, nullptr, nullptr, nullptr, nullptr),
            LUX_STATUS_UNSUPPORTED);
  int64_t now_us = 5;
  EXPECT_EQ(lux_ui_get_time(1, &now_us), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(now_us, 5);
  EXPECT_EQ(lux_ui_get_time(1, nullptr), LUX_STATUS_UNSUPPORTED);
}

TEST(CApiUiUnsupportedTest, CaptionFramesReportUnsupported) {
  lux_caption_frame frame{};
  frame.struct_size = sizeof(frame);
  frame.changed = 1;
  frame.version = 4;
  frame.showing = 2;
  frame.cue_count = 3;
  EXPECT_EQ(lux_player_take_caption_frame(1, &frame), LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(frame.changed, 0U);
  EXPECT_EQ(frame.version, 0U);
  EXPECT_EQ(frame.showing, 0U);
  EXPECT_EQ(frame.cue_count, 0U);
  EXPECT_EQ(lux_player_take_caption_frame(1, nullptr), LUX_STATUS_UNSUPPORTED);
  size_t size = 9;
  EXPECT_EQ(lux_player_read_caption_frame(1, nullptr, &size),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(size, 0U);
  EXPECT_EQ(lux_player_read_caption_frame(1, nullptr, nullptr),
            LUX_STATUS_UNSUPPORTED);
}

TEST(CApiUiUnsupportedTest, ReleasingAPlayerUiDoesNothing) {
  umbra::c_api::internal::ReleasePlayerUi(1);
  umbra::c_api::internal::ReleasePlayerUi(0);
  umbra::c_api::internal::ReleasePlayerCaptions(1);
  umbra::c_api::internal::ReleasePlayerCaptions(0);
}

}
