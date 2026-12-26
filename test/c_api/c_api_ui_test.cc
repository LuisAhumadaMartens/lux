#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "c_api_test_support.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "lux/design_tokens/theme_ids.h"
#include "manifest_test_support.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/json.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/testing.h"
#include "umbra/c_api/ui_testing.h"
#include "umbra/c_api/ui_theme.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/store.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/projection.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/theme_fonts.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"

extern "C" int RunCUiConsumer(lux_handle player);

namespace {

constexpr uint32_t kAllSections = (1U << LUX_UI_VIEW_MODEL_SECTION_COUNT) - 1U;
constexpr uint32_t kEverySection = (1U << LUX_UI_SECTION_COUNT) - 1U;
constexpr uint32_t kViewModelFrameSize =
    static_cast<uint32_t>(offsetof(lux_ui_frame, section_versions) +
                          (LUX_UI_VIEW_MODEL_SECTION_COUNT * sizeof(uint64_t)));
constexpr std::string_view kUrl = "https://example.test/a.mp4";

uint32_t Bit(uint32_t section) { return 1U << section; }

uint64_t Version(const lux_ui_frame& frame, uint32_t section) {
  const std::span<const uint64_t, LUX_UI_SECTION_COUNT> versions(
      frame.section_versions);
  return versions[section];
}

penumbra::StreamConfig VideoStreamConfig(int32_t width = 640,
                                         int32_t height = 360) {
  penumbra::StreamConfig stream;
  stream.info.track_id = 7;
  stream.info.codec = penumbra::CodecId::kH264;
  stream.info.codec_string = "avc1.64001f";
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = width;
  video.coded_height = height;
  video.display_width = width;
  video.display_height = height;
  stream.info.format = video;
  return stream;
}

lux_ui_ad_event AdEvent(uint32_t type, uint32_t flags = 0, double position = -1,
                        double skip_offset = -1) {
  lux_ui_ad_event event{};
  event.struct_size = sizeof(event);
  event.type = type;
  event.flags = flags;
  event.pod_position = 1;
  event.pod_size = 3;
  event.position_seconds = position;
  event.skip_offset_seconds = skip_offset;
  return event;
}

lux_ui_intent Intent(uint32_t kind, int32_t argument = 0, double value = 0) {
  lux_ui_intent intent{};
  intent.struct_size = sizeof(intent);
  intent.kind = kind;
  intent.argument = argument;
  intent.value = value;
  return intent;
}

class CApiUiTest : public ::testing::Test {
 protected:
  void SetUp() override {
    umbra::c_api::testing::SetPlayerCreator([this](umbra::player::PlayerOptions
                                                       options) {
      options.allow_playback = [this] { return allow_playback_; };
      auto control = std::make_shared<lux::test::OptionsRunner>(options);
      ports_.push_back(std::make_shared<penumbra::test::FakePort>(control));
      umbra::player::internal::PlayerDependencies dependencies;
      dependencies.factory = lux::test::BorrowFactory(*ports_.back());
      dependencies.capabilities = lux::test::BorrowCapabilities(*ports_.back());
      dependencies.resolve_source =
          [this](std::string_view, umbra::player::TextTrackList*,
                 const umbra::player::internal::TextTrackRoutingOptions&,
                 const std::vector<std::string>&, bool,
                 const umbra::pipeline::CmcdOptions&, std::size_t,
                 const std::optional<umbra::settings::Snapshot>&) {
            return std::make_unique<umbra::pipeline::test::FakeSampleSource>(
                source_);
          };
      auto player = umbra::player::internal::PlayerAccess::Create(
          std::move(options), control, std::move(dependencies));
      player_ = player.get();
      return player;
    });
    player_handle_ = CreatePlayer();
  }

  void TearDown() override {
    if (player_handle_ != 0) {
      EXPECT_EQ(lux_player_destroy(player_handle_), LUX_STATUS_OK);
    }
    umbra::c_api::testing::SetPlayerCreator({});
  }

  lux_handle CreatePlayer() {
    lux_player_config config{};
    config.struct_size = sizeof(config);
    config.notify = [](void* data) { ++*static_cast<int*>(data); };
    config.user_data = &notifications_;
    lux_handle handle = 0;
    EXPECT_EQ(lux_player_create(&config, &handle), LUX_STATUS_OK);
    return handle;
  }

  [[nodiscard]] lux_ui_handle CreateUi(
      uint32_t layout = LUX_UI_LAYOUT_DESKTOP) const {
    lux_ui_config config{};
    config.struct_size = sizeof(config);
    config.layout = layout;
    lux_ui_handle ui = 0;
    EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
    EXPECT_NE(ui, 0U);
    return ui;
  }

  [[nodiscard]] lux_ui_handle CreateDrawingUi(
      uint32_t layout = LUX_UI_LAYOUT_DESKTOP) const {
    lux_ui_config config{};
    config.struct_size = sizeof(config);
    config.layout = layout;
    config.draws_theme_layout = 1;
    lux_ui_handle ui = 0;
    EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
    EXPECT_NE(ui, 0U);
    return ui;
  }

  void SetSource() const {
    ASSERT_EQ(lux_player_set_source(player_handle_, kUrl.data(), kUrl.size()),
              LUX_STATUS_OK);
  }

  static lux_ui_frame Take(lux_ui_handle ui) {
    lux_ui_frame frame{};
    frame.struct_size = sizeof(frame);
    EXPECT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK);
    return frame;
  }

  static std::string Read(lux_ui_handle ui, uint32_t section) {
    size_t size = 0;
    const lux_status probe = lux_ui_read_section(ui, section, nullptr, &size);
    EXPECT_EQ(probe, LUX_STATUS_BUFFER_TOO_SMALL);
    std::string text(size, '\0');
    EXPECT_EQ(lux_ui_read_section(ui, section, text.data(), &size),
              LUX_STATUS_OK);
    EXPECT_EQ(size, text.size());
    return text;
  }

  static bool Has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
  }

  struct Polled {
    lux_status status = LUX_STATUS_OK;
    uint8_t available = 0;
    lux_ui_effect effect{};
    std::string text;
  };

  static Polled Poll(lux_ui_handle ui) {
    Polled polled;
    polled.effect.struct_size = sizeof(polled.effect);
    size_t size = 0;
    polled.status = lux_ui_poll_effect(ui, &polled.effect, nullptr, &size,
                                       &polled.available);
    if (polled.status == LUX_STATUS_BUFFER_TOO_SMALL) {
      polled.text.resize(size);
      polled.status = lux_ui_poll_effect(ui, &polled.effect, polled.text.data(),
                                         &size, &polled.available);
    }
    return polled;
  }

  void SettlePlayback(lux_ui_handle ui) {
    lux_event discarded{};
    discarded.struct_size = sizeof(discarded);
    uint8_t available = 0;
    ASSERT_EQ(lux_player_poll_event(player_handle_, &discarded, &available),
              LUX_STATUS_OK);
    penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
    ASSERT_NE(port_player, nullptr);
    ASSERT_TRUE(port_player->RequestData(7, 3).ok());
    const auto pending = source_->queued;
    source_->queued.clear();
    for (const auto& request : pending) {
      if (request.ticket == port_player->Ticket()) {
        source_->Deliver(request);
      }
    }
    ASSERT_TRUE(port_player->EmitState(penumbra::PlayerState::kReady).ok());
    Take(ui);
  }

  [[nodiscard]] double CurrentTime() const {
    double seconds = -1;
    EXPECT_EQ(lux_player_get_current_time(player_handle_, &seconds),
              LUX_STATUS_OK);
    return seconds;
  }

  std::vector<std::shared_ptr<penumbra::test::FakePort>> ports_;
  umbra::player::Player* player_ = nullptr;
  lux_handle player_handle_ = 0;
  bool allow_playback_ = true;
  int notifications_ = 0;
  std::shared_ptr<umbra::pipeline::test::SourceControl> source_ =
      std::make_shared<umbra::pipeline::test::SourceControl>();
};

TEST_F(CApiUiTest, CreateValidatesItsArguments) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle ui = 77;
  EXPECT_EQ(lux_ui_create(0, &config, &ui), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(ui, 0U);
  ui = 77;
  EXPECT_EQ(lux_ui_create(player_handle_, nullptr, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ui, 0U);
  EXPECT_EQ(lux_ui_create(player_handle_, &config, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  config.struct_size = offsetof(lux_ui_config, right_to_left) +
                       sizeof(config.right_to_left) - 1U;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  config.struct_size = sizeof(config);
  config.layout = LUX_UI_LAYOUT_TV + 1U;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  config.layout = LUX_UI_LAYOUT_TV;
  config.right_to_left = 2;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ui, 0U);
  config.right_to_left = 1;
  ASSERT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
  Take(ui);
  const std::string modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("layout":"tv")"));
  EXPECT_TRUE(Has(modes, R"("rtl":true)"));
}

TEST_F(CApiUiTest, RightToLeftLayoutChangesTheBarAtTheNextFrame) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  config.right_to_left = 1;
  lux_ui_handle ui = 0;
  ASSERT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("control_bar_rtl":true)"));

  constexpr std::string_view kKey = "ui.controls.rtl_layout";
  constexpr std::string_view kMode = "menus-only";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kMode.data(), kMode.size()),
            LUX_STATUS_OK);
  Take(ui);
  const std::string modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("rtl":true)"));
  EXPECT_TRUE(Has(modes, R"("control_bar_rtl":false)"));
}

TEST_F(CApiUiTest, TheVideoFitFollowsTheSettingAtTheNextFrame) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("video_fit":"contain")"));

  constexpr std::string_view kKey = "ui.video.fit";
  constexpr std::string_view kCover = "cover";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kCover.data(), kCover.size()),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("video_fit":"cover")"));

  constexpr std::string_view kStretch = "stretch";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kStretch.data(), kStretch.size()),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("video_fit":"stretch")"));
}

TEST_F(CApiUiTest, TheVideoFillFollowsTheSettingsAtTheNextFrame) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string initial = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(initial, R"("video_fill_mode":"solid")"));
  EXPECT_TRUE(Has(initial, R"("video_fill_color":"{player.video.backdrop}")"));

  constexpr std::string_view kColourKey = "ui.video.fill.color";
  constexpr std::string_view kColour = "#336699";
  ASSERT_EQ(lux_settings_set(player_handle_, kColourKey.data(),
                             kColourKey.size(), kColour.data(), kColour.size()),
            LUX_STATUS_OK);
  constexpr std::string_view kModeKey = "ui.video.fill.mode";
  constexpr std::string_view kAmbient = "ambient";
  ASSERT_EQ(lux_settings_set(player_handle_, kModeKey.data(), kModeKey.size(),
                             kAmbient.data(), kAmbient.size()),
            LUX_STATUS_OK);
  Take(ui);
  const std::string changed = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(changed, R"("video_fill_mode":"ambient")"));
  EXPECT_TRUE(Has(changed, R"("video_fill_color":"#336699")"));
}

TEST_F(CApiUiTest, APlayerHasAtMostOneUi) {
  const lux_ui_handle first = CreateUi();
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle second = 5;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &second),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(second, 0U);
  ASSERT_EQ(lux_ui_destroy(first), LUX_STATUS_OK);
  EXPECT_EQ(lux_ui_destroy(first), LUX_STATUS_INVALID_HANDLE);
  const lux_ui_handle third = CreateUi();
  EXPECT_NE(third, first);
  lux_ui_frame frame{};
  frame.struct_size = sizeof(frame);
  EXPECT_EQ(lux_ui_take_frame(first, &frame), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_take_frame(third, &frame), LUX_STATUS_OK);
}

TEST_F(CApiUiTest, EachPlayerHasItsOwnUi) {
  const lux_handle other = CreatePlayer();
  ASSERT_NE(other, 0U);
  const lux_ui_handle first = CreateUi();
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle second = 0;
  ASSERT_EQ(lux_ui_create(other, &config, &second), LUX_STATUS_OK);
  EXPECT_NE(first, second);
  const lux_ui_intent mute = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
  ASSERT_EQ(lux_ui_dispatch(second, &mute), LUX_STATUS_OK);
  uint8_t muted = 0;
  ASSERT_EQ(lux_player_get_muted(other, &muted), LUX_STATUS_OK);
  EXPECT_EQ(muted, 1);
  ASSERT_EQ(lux_player_get_muted(player_handle_, &muted), LUX_STATUS_OK);
  EXPECT_EQ(muted, 0);
  EXPECT_EQ(lux_player_destroy(other), LUX_STATUS_OK);
  lux_ui_frame frame{};
  frame.struct_size = sizeof(frame);
  EXPECT_EQ(lux_ui_take_frame(second, &frame), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_take_frame(first, &frame), LUX_STATUS_OK);
}

TEST_F(CApiUiTest, DestroyingThePlayerReleasesItsUi) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  ASSERT_EQ(lux_player_destroy(player_handle_), LUX_STATUS_OK);
  player_handle_ = 0;
  lux_ui_frame frame{};
  frame.struct_size = sizeof(frame);
  const lux_ui_intent intent = Intent(LUX_UI_INTENT_TOGGLE_PLAY);
  uint8_t flag = 0;
  size_t size = 0;
  lux_ui_effect effect{};
  effect.struct_size = sizeof(effect);
  int64_t now_us = 0;
  EXPECT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_dispatch(ui, &intent), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_dispatch_key(ui, "m", 1, &flag), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_INLINE),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, &size, &flag),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_get_time(ui, &now_us), LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_ui_destroy(ui), LUX_STATUS_INVALID_HANDLE);
}

TEST_F(CApiUiTest, EveryCallChecksTheOwnerThread) {
  const lux_ui_handle ui = CreateUi();
  lux_status take = LUX_STATUS_OK;
  lux_status dispatch = LUX_STATUS_OK;
  lux_status create = LUX_STATUS_OK;
  lux_status destroy = LUX_STATUS_OK;
  std::thread other([&] {
    lux_ui_frame frame{};
    frame.struct_size = sizeof(frame);
    take = lux_ui_take_frame(ui, &frame);
    const lux_ui_intent intent = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
    dispatch = lux_ui_dispatch(ui, &intent);
    lux_ui_config config{};
    config.struct_size = sizeof(config);
    lux_ui_handle second = 0;
    create = lux_ui_create(player_handle_, &config, &second);
    destroy = lux_ui_destroy(ui);
  });
  other.join();
  EXPECT_EQ(take, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(dispatch, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(create, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(destroy, LUX_STATUS_WRONG_THREAD);
  uint8_t muted = 1;
  ASSERT_EQ(lux_player_get_muted(player_handle_, &muted), LUX_STATUS_OK);
  EXPECT_EQ(muted, 0);
  EXPECT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
}

TEST_F(CApiUiTest, TheFirstFrameReportsEverySection) {
  const lux_ui_handle ui = CreateUi();
  size_t size = 0;
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_SIZE, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  lux_ui_frame small{};
  small.struct_size = kViewModelFrameSize - 1U;
  EXPECT_EQ(lux_ui_take_frame(ui, &small), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_take_frame(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
  const lux_ui_frame first = Take(ui);
  EXPECT_EQ(first.changed_sections, kEverySection);
  for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
       ++section) {
    const std::string text = Read(ui, section);
    const std::string prefix =
        "{\"version\":" + std::to_string(Version(first, section));
    EXPECT_EQ(text.substr(0, prefix.size()), prefix) << section;
    EXPECT_EQ(text.back(), '}') << section;
    EXPECT_EQ(text.find('\n'), std::string::npos) << section;
  }
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("phase":"idle")"));
  const lux_ui_frame second = Take(ui);
  EXPECT_EQ(second.changed_sections, 0U);
  for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
       ++section) {
    EXPECT_EQ(Version(second, section), Version(first, section));
  }
  EXPECT_GE(second.now_us, first.now_us);
}

TEST_F(CApiUiTest, ReadSectionFollowsTheSizeProtocol) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  size_t size = 0;
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_COUNT, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 4;
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 0;
  ASSERT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  const size_t needed = size;
  ASSERT_GT(needed, 2U);
  std::string text(needed + 4U, '#');
  size = needed - 1U;
  EXPECT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, text.data(), &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(size, needed);
  EXPECT_EQ(text, std::string(needed + 4U, '#'));
  size = text.size();
  ASSERT_EQ(lux_ui_read_section(ui, LUX_UI_SECTION_MODES, text.data(), &size),
            LUX_STATUS_OK);
  EXPECT_EQ(size, needed);
  EXPECT_EQ(text[needed - 1U], '}');
  EXPECT_EQ(text.substr(needed), "####");
}

TEST_F(CApiUiTest, APinnedFrameIsConsistentAcrossDispatches) {
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame first = Take(ui);
  const std::string controls_before = Read(ui, LUX_UI_SECTION_CONTROLS);
  const std::string modes_before = Read(ui, LUX_UI_SECTION_MODES);
  const lux_ui_intent mute = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
  ASSERT_EQ(lux_ui_dispatch(ui, &mute), LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_OK);
  EXPECT_EQ(Read(ui, LUX_UI_SECTION_CONTROLS), controls_before);
  EXPECT_EQ(Read(ui, LUX_UI_SECTION_MODES), modes_before);
  const lux_ui_frame second = Take(ui);
  EXPECT_NE(second.changed_sections & Bit(LUX_UI_SECTION_CONTROLS), 0U);
  EXPECT_NE(second.changed_sections & Bit(LUX_UI_SECTION_MODES), 0U);
  EXPECT_GT(Version(second, LUX_UI_SECTION_CONTROLS),
            Version(first, LUX_UI_SECTION_CONTROLS));
  for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
       ++section) {
    EXPECT_EQ((second.changed_sections & Bit(section)) != 0U,
              Version(second, section) != Version(first, section))
        << section;
  }
  EXPECT_NE(Read(ui, LUX_UI_SECTION_CONTROLS), controls_before);
  EXPECT_TRUE(
      Has(Read(ui, LUX_UI_SECTION_MODES), R"("presentation":"fullscreen")"));
}

TEST_F(CApiUiTest, InvalidIntentsReduceNothing) {
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame before = Take(ui);
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double infinity = std::numeric_limits<double>::infinity();
  const std::vector<lux_ui_intent> invalid = {
      Intent(LUX_UI_INTENT_CYCLE_TIME_MODE + 1U),
      Intent(LUX_UI_INTENT_NAVIGATE, LUX_UI_DIRECTION_RIGHT + 1),
      Intent(LUX_UI_INTENT_NAVIGATE, -1),
      Intent(LUX_UI_INTENT_MOVE_FOCUS, 9),
      Intent(LUX_UI_INTENT_MENU_NAVIGATE, 4),
      Intent(LUX_UI_INTENT_ACTIVATE, 0),
      Intent(LUX_UI_INTENT_ACTIVATE, 65536),
      Intent(LUX_UI_INTENT_FOCUS_CONTROL, -3),
      Intent(LUX_UI_INTENT_ACTIVATE_CUSTOM, 0),
      Intent(LUX_UI_INTENT_FOCUS_TRAVERSE, 2),
      Intent(LUX_UI_INTENT_MENU_PICK, -1),
      Intent(LUX_UI_INTENT_SEEK_TO_FRACTION, 0, nan),
      Intent(LUX_UI_INTENT_SCRUB_BEGIN, 0, infinity),
      Intent(LUX_UI_INTENT_SCRUB_MOVE, 0, -infinity),
      Intent(LUX_UI_INTENT_SET_VOLUME, 0, nan),
      Intent(LUX_UI_INTENT_POINTER_TRACK_DISTANCE, 0, nan),
      Intent(LUX_UI_INTENT_POINTER_TRACK_DISTANCE, 0, infinity)};
  for (const lux_ui_intent& intent : invalid) {
    EXPECT_EQ(lux_ui_dispatch(ui, &intent), LUX_STATUS_INVALID_ARGUMENT)
        << intent.kind << " " << intent.argument;
  }
  EXPECT_EQ(lux_ui_dispatch(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
  lux_ui_intent small = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
  small.struct_size = sizeof(small) - 1U;
  EXPECT_EQ(lux_ui_dispatch(ui, &small), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_notify_presentation(
                ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE + 1U),
            LUX_STATUS_INVALID_ARGUMENT);
  const lux_ui_frame after = Take(ui);
  EXPECT_EQ(after.changed_sections, 0U);
  for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
       ++section) {
    EXPECT_EQ(Version(after, section), Version(before, section));
  }
  uint8_t muted = 1;
  ASSERT_EQ(lux_player_get_muted(player_handle_, &muted), LUX_STATUS_OK);
  EXPECT_EQ(muted, 0);
}

TEST_F(CApiUiTest, EveryIntentKindIsAccepted) {
  const lux_ui_handle ui = CreateUi();
  SetSource();
  for (uint32_t kind = 0; kind <= LUX_UI_INTENT_CYCLE_TIME_MODE; ++kind) {
    int32_t argument = 0;
    if (kind == LUX_UI_INTENT_ACTIVATE || kind == LUX_UI_INTENT_FOCUS_CONTROL ||
        kind == LUX_UI_INTENT_ACTIVATE_CUSTOM) {
      argument = 64;
    }
    const lux_ui_intent intent = Intent(kind, argument, 0.5);
    EXPECT_EQ(lux_ui_dispatch(ui, &intent), LUX_STATUS_OK) << kind;
  }
  Take(ui);
}

TEST_F(CApiUiTest, IntentsReachThePlayerBeforeDispatchReturns) {
  const lux_ui_handle ui = CreateUi();
  SetSource();
  int volume_events = 0;
  const umbra::player::Subscription subscription =
      player_->AddEventListener<umbra::player::VolumeChangeEvent>(
          [&volume_events](const umbra::player::VolumeChangeEvent&) {
            ++volume_events;
          });
  const lux_ui_intent volume = Intent(LUX_UI_INTENT_SET_VOLUME, 0, 0.25);
  ASSERT_EQ(lux_ui_dispatch(ui, &volume), LUX_STATUS_OK);
  EXPECT_EQ(volume_events, 1);
  EXPECT_DOUBLE_EQ(player_->volume(), 0.25);
  const lux_ui_intent play = Intent(LUX_UI_INTENT_PLAY);
  ASSERT_EQ(lux_ui_dispatch(ui, &play), LUX_STATUS_OK);
  EXPECT_FALSE(player_->paused());
  const lux_ui_intent pause = Intent(LUX_UI_INTENT_PAUSE);
  ASSERT_EQ(lux_ui_dispatch(ui, &pause), LUX_STATUS_OK);
  EXPECT_TRUE(player_->paused());
}

TEST_F(CApiUiTest, ToggleCaptionsShowsAndHidesATextTrack) {
  const lux_ui_handle ui = CreateUi();
  SetSource();
  const std::shared_ptr<umbra::player::TextTrack> track = player_->AddTextTrack(
      umbra::player::TextTrackKind::kSubtitles, "English", "en");
  const lux_ui_intent toggle = Intent(LUX_UI_INTENT_TOGGLE_CAPTIONS);
  ASSERT_EQ(lux_ui_dispatch(ui, &toggle), LUX_STATUS_OK);
  EXPECT_EQ(track->mode(), umbra::player::TextTrackMode::kShowing);
  ASSERT_EQ(lux_ui_dispatch(ui, &toggle), LUX_STATUS_OK);
  EXPECT_EQ(track->mode(), umbra::player::TextTrackMode::kDisabled);
  uint8_t handled = 0;
  ASSERT_EQ(lux_ui_dispatch_key(ui, "c", 1, &handled), LUX_STATUS_OK);
  EXPECT_EQ(handled, 1);
  EXPECT_EQ(track->mode(), umbra::player::TextTrackMode::kShowing);
}

TEST_F(CApiUiTest, PlayerEventsReachTheSections) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("phase":"idle")"));
  SetSource();
  const lux_ui_frame loading = Take(ui);
  EXPECT_NE(loading.changed_sections & Bit(LUX_UI_SECTION_MODES), 0U);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("phase":"loading")"));
  ASSERT_EQ(lux_player_set_volume(player_handle_, 0.5), LUX_STATUS_OK);
  const lux_ui_frame volume = Take(ui);
  EXPECT_NE(volume.changed_sections & Bit(LUX_UI_SECTION_CONTROLS), 0U);
}

TEST_F(CApiUiTest, AUiCreatedOverALoadingPlayerStartsThere) {
  SetSource();
  ASSERT_EQ(lux_player_set_muted(player_handle_, 1), LUX_STATUS_OK);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("phase":"loading")"));
  const lux_ui_intent mute = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
  ASSERT_EQ(lux_ui_dispatch(ui, &mute), LUX_STATUS_OK);
  EXPECT_FALSE(player_->muted());
}

TEST_F(CApiUiTest, KeysUseTheSharedMap) {
  const lux_ui_handle ui = CreateUi();
  uint8_t handled = 7;
  ASSERT_EQ(lux_ui_dispatch_key(ui, "m", 1, &handled), LUX_STATUS_OK);
  EXPECT_EQ(handled, 1);
  EXPECT_TRUE(player_->muted());
  const std::string_view unknown = "F13";
  ASSERT_EQ(lux_ui_dispatch_key(ui, unknown.data(), unknown.size(), &handled),
            LUX_STATUS_OK);
  EXPECT_EQ(handled, 0);
  handled = 7;
  ASSERT_EQ(lux_ui_dispatch_key(ui, nullptr, 0, &handled), LUX_STATUS_OK);
  EXPECT_EQ(handled, 0);
  EXPECT_EQ(lux_ui_dispatch_key(ui, nullptr, 1, &handled),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_dispatch_key(ui, "m", 1, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_TRUE(player_->muted());
}

TEST_F(CApiUiTest, SettingsChangedThroughTheApiReachTheRunningUi) {
  const lux_ui_handle ui = CreateUi();
  const umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS), R"("name":"mute")"));
  EXPECT_EQ(driver->Config().auto_hide_ms, 3000);
  const std::string_view delay_key = "ui.controls.auto_hide_ms";
  ASSERT_EQ(lux_settings_set(player_handle_, delay_key.data(), delay_key.size(),
                             "1200", 4),
            LUX_STATUS_OK);
  const lux_ui_intent activity = Intent(LUX_UI_INTENT_POINTER_ACTIVITY);
  ASSERT_EQ(lux_ui_dispatch(ui, &activity), LUX_STATUS_OK);
  EXPECT_EQ(driver->Config().auto_hide_ms, 1200);
  const std::string_view hidden_key = "ui.controls.hidden";
  ASSERT_EQ(lux_settings_set(player_handle_, hidden_key.data(),
                             hidden_key.size(), "mute", 4),
            LUX_STATUS_OK);
  const lux_ui_frame changed = Take(ui);
  EXPECT_NE(changed.changed_sections & Bit(LUX_UI_SECTION_CONTROLS), 0U);
  EXPECT_FALSE(Has(Read(ui, LUX_UI_SECTION_CONTROLS), R"("name":"mute")"));
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS), R"("name":"volume")"));
  ASSERT_EQ(lux_settings_set(player_handle_, hidden_key.data(),
                             hidden_key.size(), "", 0),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS), R"("name":"mute")"));
}

TEST_F(CApiUiTest, ASettingChangeKeepsTheLayoutAndDirectionGivenAtCreation) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  config.layout = LUX_UI_LAYOUT_TV;
  config.right_to_left = 1;
  lux_ui_handle ui = 0;
  ASSERT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
  const umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  const std::string_view key = "ui.controls.seek_step_ms";
  ASSERT_EQ(
      lux_settings_set(player_handle_, key.data(), key.size(), "10000", 5),
      LUX_STATUS_OK);
  const lux_ui_intent activity = Intent(LUX_UI_INTENT_POINTER_ACTIVITY);
  ASSERT_EQ(lux_ui_dispatch(ui, &activity), LUX_STATUS_OK);
  EXPECT_EQ(driver->Config().seek_step_ms, 10'000);
  EXPECT_EQ(driver->Config().layout, umbra::ui::Layout::kTv);
  EXPECT_TRUE(driver->Config().rtl);
}

TEST_F(CApiUiTest, TheDefaultSeekModeSettingChoosesTheNextSeek) {
  const lux_ui_handle ui = CreateUi();
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  source_->keyframe_interval_ms = 4000;
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const lux_ui_intent forward = Intent(LUX_UI_INTENT_SEEK_STEPS, 1);
  ASSERT_EQ(lux_ui_dispatch(ui, &forward), LUX_STATUS_OK);
  SettlePlayback(ui);
  EXPECT_DOUBLE_EQ(CurrentTime(), 5.0);
  const std::string_view key = "playback.seek.default_mode";
  ASSERT_EQ(lux_settings_set(player_handle_, key.data(), key.size(), "fast", 4),
            LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_dispatch(ui, &forward), LUX_STATUS_OK);
  SettlePlayback(ui);
  EXPECT_DOUBLE_EQ(CurrentTime(), 8.0);
}

void SetSetting(lux_handle player, std::string_view key,
                std::string_view value) {
  ASSERT_EQ(lux_settings_set(player, key.data(), key.size(), value.data(),
                             value.size()),
            LUX_STATUS_OK)
      << key;
}

umbra::ui::PictureGeometry Picture(int32_t width, int32_t height,
                                   uint64_t period) {
  return umbra::ui::PictureGeometry{.display_width = width,
                                    .display_height = height,
                                    .sar_width = 1,
                                    .sar_height = 1,
                                    .rotation_degrees = 0,
                                    .period = period};
}

TEST_F(CApiUiTest, TheSizeSectionReportsTheFixedRatioBeforeAnyPicture) {
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame first = Take(ui);
  EXPECT_NE(first.changed_sections & Bit(LUX_UI_SECTION_SIZE), 0U);
  EXPECT_EQ(
      Read(ui, LUX_UI_SECTION_SIZE),
      "{\"version\":" + std::to_string(Version(first, LUX_UI_SECTION_SIZE)) +
          ",\"active\":true,\"mode\":\"fixed\",\"latched\":false,"
          "\"aspect_ratio\":{\"width\":16,\"height\":9}}");
  EXPECT_EQ(Take(ui).changed_sections, 0U);
}

TEST_F(CApiUiTest, TheSizeSectionFollowsTheSizeSettings) {
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame first = Take(ui);
  SetSetting(player_handle_, "ui.size.aspect_ratio", "4:3");
  const lux_ui_frame second = Take(ui);
  EXPECT_EQ(second.changed_sections, Bit(LUX_UI_SECTION_SIZE));
  EXPECT_GT(Version(second, LUX_UI_SECTION_SIZE),
            Version(first, LUX_UI_SECTION_SIZE));
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE),
                  R"("aspect_ratio":{"width":4,"height":3})"));
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("latched":false)"));
  SetSetting(player_handle_, "ui.size.mode", "dynamic");
  const lux_ui_frame third = Take(ui);
  EXPECT_EQ(third.changed_sections, Bit(LUX_UI_SECTION_SIZE));
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("mode":"dynamic")"));
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("latched":false)"));
}

TEST_F(CApiUiTest, ADynamicSizeSectionLatchesTheRatioOfTheSourcePicture) {
  SetSetting(player_handle_, "ui.size.mode", "dynamic");
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame before = Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("latched":false)"));
  source_->description.streams = {VideoStreamConfig(1440, 1080)};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const lux_ui_frame after = Take(ui);
  EXPECT_GT(Version(after, LUX_UI_SECTION_SIZE),
            Version(before, LUX_UI_SECTION_SIZE));
  const std::string text = Read(ui, LUX_UI_SECTION_SIZE);
  EXPECT_TRUE(Has(text, R"("latched":true)")) << text;
  EXPECT_TRUE(Has(text, R"("aspect_ratio":{"width":4,"height":3})")) << text;
}

TEST_F(CApiUiTest, ASizeSectionOf1080pReportsSixteenByNine) {
  SetSetting(player_handle_, "ui.size.mode", "dynamic");
  SetSetting(player_handle_, "ui.size.aspect_ratio", "4:3");
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  source_->description.streams = {VideoStreamConfig(1920, 1080)};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  Take(ui);
  const std::string text = Read(ui, LUX_UI_SECTION_SIZE);
  EXPECT_TRUE(Has(text, R"("latched":true)")) << text;
  EXPECT_TRUE(Has(text, R"("aspect_ratio":{"width":16,"height":9})")) << text;
}

TEST_F(CApiUiTest, TheSizeVersionRisesOncePerLatchAndNotForARenditionSwitch) {
  SetSetting(player_handle_, "ui.size.mode", "dynamic");
  const lux_ui_handle ui = CreateUi();
  umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  Take(ui);
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::PictureChanged{
      .geometry = Picture(1600, 900, 1), .new_period = true}});
  const lux_ui_frame latched = Take(ui);
  EXPECT_EQ(latched.changed_sections, Bit(LUX_UI_SECTION_SIZE));
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::PictureChanged{
      .geometry = Picture(1604, 900, 1), .new_period = false}});
  const lux_ui_frame switched = Take(ui);
  EXPECT_EQ(switched.changed_sections, 0U);
  EXPECT_EQ(Version(switched, LUX_UI_SECTION_SIZE),
            Version(latched, LUX_UI_SECTION_SIZE));
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::PictureChanged{
      .geometry = Picture(1440, 1080, 2), .new_period = true}});
  const lux_ui_frame next = Take(ui);
  EXPECT_EQ(next.changed_sections, Bit(LUX_UI_SECTION_SIZE));
  EXPECT_EQ(Version(next, LUX_UI_SECTION_SIZE),
            Version(latched, LUX_UI_SECTION_SIZE) + 1U);
}

TEST_F(CApiUiTest, TheSizeSectionIsInactiveInFullScreen) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("active":true)"));
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_OK);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & Bit(LUX_UI_SECTION_SIZE), 0U);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("active":false)"));
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_INLINE),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE), R"("active":true)"));
}

TEST_F(CApiUiTest, ARendererThatDoesNotCoverTheSizeSectionNeverSeesIt) {
  const lux_ui_handle ui = CreateUi();
  constexpr size_t kHeader = offsetof(lux_ui_frame, section_versions);
  lux_ui_frame frame{};
  frame.struct_size =
      static_cast<uint32_t>(kHeader + (LUX_UI_SECTION_SIZE * sizeof(uint64_t)));
  frame.section_versions[LUX_UI_SECTION_SIZE] = 0xDEADBEEF;
  ASSERT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK);
  EXPECT_EQ(frame.changed_sections >> LUX_UI_SECTION_SIZE, 0U);
  EXPECT_EQ(frame.section_versions[LUX_UI_SECTION_SIZE], 0xDEADBEEF);
}

TEST_F(CApiUiTest, ASmallerFrameStillRefreshesTheSizeSection) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE),
                  R"("aspect_ratio":{"width":16,"height":9})"));
  SetSetting(player_handle_, "ui.size.aspect_ratio", "4:3");
  lux_ui_frame frame{};
  frame.struct_size = kViewModelFrameSize;
  ASSERT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_SIZE),
                  R"("aspect_ratio":{"width":4,"height":3})"));
}

TEST_F(CApiUiTest, ADestroyedUiStopsListeningToSettings) {
  const lux_ui_handle ui = CreateUi();
  ASSERT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
  const std::string_view key = "ui.controls.auto_hide_ms";
  EXPECT_EQ(lux_settings_set(player_handle_, key.data(), key.size(), "900", 3),
            LUX_STATUS_OK);
  lux_event event{};
  event.struct_size = sizeof(event);
  uint8_t available = 0;
  EXPECT_EQ(lux_player_poll_event(player_handle_, &event, &available),
            LUX_STATUS_OK);
}

TEST_F(CApiUiTest, PresentationIsRequestedThenConfirmed) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const Polled none = Poll(ui);
  EXPECT_EQ(none.status, LUX_STATUS_OK);
  EXPECT_EQ(none.available, 0);
  const lux_ui_intent fullscreen = Intent(LUX_UI_INTENT_TOGGLE_FULLSCREEN);
  ASSERT_EQ(lux_ui_dispatch(ui, &fullscreen), LUX_STATUS_OK);
  const Polled request = Poll(ui);
  ASSERT_EQ(request.status, LUX_STATUS_OK);
  ASSERT_EQ(request.available, 1);
  EXPECT_EQ(request.effect.kind,
            static_cast<uint32_t>(LUX_UI_EFFECT_REQUEST_PRESENTATION));
  EXPECT_EQ(request.effect.presentation,
            static_cast<uint32_t>(LUX_UI_PRESENTATION_FULLSCREEN));
  EXPECT_EQ(request.effect.struct_size, sizeof(lux_ui_effect));
  EXPECT_GT(request.effect.sequence, 0U);
  EXPECT_TRUE(request.text.empty());
  EXPECT_EQ(Poll(ui).available, 0);
  Take(ui);
  EXPECT_TRUE(
      Has(Read(ui, LUX_UI_SECTION_MODES), R"("presentation":"inline")"));
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_OK);
  const lux_ui_frame confirmed = Take(ui);
  EXPECT_NE(confirmed.changed_sections & Bit(LUX_UI_SECTION_MODES), 0U);
  EXPECT_TRUE(
      Has(Read(ui, LUX_UI_SECTION_MODES), R"("presentation":"fullscreen")"));
  ASSERT_EQ(lux_ui_dispatch(ui, &fullscreen), LUX_STATUS_OK);
  const Polled leave = Poll(ui);
  ASSERT_EQ(leave.available, 1);
  EXPECT_EQ(leave.effect.presentation,
            static_cast<uint32_t>(LUX_UI_PRESENTATION_INLINE));
  EXPECT_GT(leave.effect.sequence, request.effect.sequence);
}

TEST_F(CApiUiTest, AnEffectWithTextStaysQueuedUntilTheBufferFits) {
  const lux_ui_handle ui = CreateUi();
  umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  driver->Dispatch(umbra::ui::CatalogChange{
      umbra::ui::RegisterControl{.name = "share",
                                 .label_key = "control.share",
                                 .icon_token = "icon.share",
                                 .slot = umbra::ui::Slot::kTrailing}});
  Take(ui);
  const std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  ASSERT_TRUE(Has(controls, R"({"control_id":64,"name":"share")"));
  const lux_ui_intent activate = Intent(LUX_UI_INTENT_ACTIVATE_CUSTOM, 64);
  ASSERT_EQ(lux_ui_dispatch(ui, &activate), LUX_STATUS_OK);

  lux_ui_effect effect{};
  effect.struct_size = sizeof(effect);
  effect.kind = 99;
  uint8_t available = 0;
  size_t size = 0;
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, &size, &available),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(size, 5U);
  EXPECT_EQ(effect.kind, 99U);
  std::string text(8, '#');
  size = 4;
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, text.data(), &size, &available),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(size, 5U);
  EXPECT_EQ(text, "########");
  size = text.size();
  ASSERT_EQ(lux_ui_poll_effect(ui, &effect, text.data(), &size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 1);
  EXPECT_EQ(size, 5U);
  EXPECT_EQ(text, "share###");
  EXPECT_EQ(effect.kind, static_cast<uint32_t>(LUX_UI_EFFECT_CUSTOM_ACTION));
  size = text.size();
  ASSERT_EQ(lux_ui_poll_effect(ui, &effect, text.data(), &size, &available),
            LUX_STATUS_OK);
  EXPECT_EQ(available, 0);
  EXPECT_EQ(size, 0U);
}

TEST_F(CApiUiTest, ARegisteredControlActivatesThroughItsControlId) {
  const lux_ui_handle ui = CreateUi();
  constexpr std::string_view kName = "share";
  constexpr std::string_view kLabel = "control.share";
  constexpr std::string_view kIcon = "icon.share";
  uint32_t control_id = 0;
  ASSERT_EQ(lux_ui_register_control(
                ui, kName.data(), kName.size(), kLabel.data(), kLabel.size(),
                kIcon.data(), kIcon.size(), LUX_UI_SLOT_TRAILING, &control_id),
            LUX_STATUS_OK);
  EXPECT_GE(control_id, 64U);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS),
                  R"({"control_id":64,"name":"share","kind":"custom",)"
                  R"("role":"button","slot":"trailing","visible":true,)"
                  R"("enabled":true,"focusable":true,"pressed":null,)"
                  R"("expanded":null,"label_key":"control.share",)"
                  R"("icon_token":"icon.share"})"));

  constexpr std::string_view kSecond = "chapters";
  uint32_t second_id = 0;
  ASSERT_EQ(
      lux_ui_register_control(ui, kSecond.data(), kSecond.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_LEADING, &second_id),
      LUX_STATUS_OK);
  EXPECT_EQ(second_id, control_id + 1U);

  const lux_ui_intent activate =
      Intent(LUX_UI_INTENT_ACTIVATE_CUSTOM, static_cast<int32_t>(control_id));
  ASSERT_EQ(lux_ui_dispatch(ui, &activate), LUX_STATUS_OK);
  const Polled action = Poll(ui);
  ASSERT_EQ(action.available, 1);
  EXPECT_EQ(action.effect.kind,
            static_cast<uint32_t>(LUX_UI_EFFECT_CUSTOM_ACTION));
  EXPECT_EQ(action.text, kName);
}

TEST_F(CApiUiTest, UpdateControlChangesOnlyTheFieldsItSets) {
  const lux_ui_handle ui = CreateUi();
  constexpr std::string_view kName = "cast";
  uint32_t control_id = 0;
  ASSERT_EQ(
      lux_ui_register_control(ui, kName.data(), kName.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
      LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_update_control(ui, kName.data(), kName.size(),
                                  LUX_UI_TRISTATE_UNCHANGED,
                                  LUX_UI_TRISTATE_OFF, LUX_UI_TRISTATE_ON),
            LUX_STATUS_OK);
  Take(ui);
  std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  EXPECT_TRUE(Has(controls,
                  R"("name":"cast","kind":"custom","role":"button",)"
                  R"("slot":"trailing","visible":true,"enabled":false,)"));
  EXPECT_TRUE(Has(controls, R"("pressed":true,"expanded":null,)"
                            R"("label_key":"","icon_token":""})"));
  ASSERT_EQ(
      lux_ui_update_control(ui, kName.data(), kName.size(), LUX_UI_TRISTATE_OFF,
                            LUX_UI_TRISTATE_UNCHANGED, LUX_UI_TRISTATE_OFF),
      LUX_STATUS_OK);
  Take(ui);
  controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  EXPECT_TRUE(Has(controls,
                  R"("name":"cast","kind":"custom","role":"button",)"
                  R"("slot":"trailing","visible":false,"enabled":false,)"));
  EXPECT_TRUE(Has(controls, R"("pressed":false,"expanded":null,)"
                            R"("label_key":"","icon_token":""})"));
}

TEST_F(CApiUiTest, ControlRegistrationAndUpdatesValidateTheirArguments) {
  const lux_ui_handle ui = CreateUi();
  constexpr std::string_view kName = "share";
  constexpr std::string_view kUnknown = "missing";
  uint32_t control_id = 99;
  ASSERT_EQ(
      lux_ui_register_control(ui, kName.data(), kName.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
      LUX_STATUS_OK);
  uint32_t ignored = 7;
  EXPECT_EQ(lux_ui_register_control(ui, kName.data(), kName.size(), nullptr, 0,
                                    nullptr, 0, LUX_UI_SLOT_LEADING, &ignored),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_ui_register_control(ui, kUnknown.data(), kUnknown.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING + 1, &ignored),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_register_control(ui, nullptr, 0, nullptr, 0, nullptr, 0,
                                    LUX_UI_SLOT_TRAILING, &ignored),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_register_control(ui, nullptr, 3, nullptr, 0, nullptr, 0,
                                    LUX_UI_SLOT_TRAILING, &ignored),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_ui_register_control(ui, kUnknown.data(), kUnknown.size(), nullptr, 1,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &ignored),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_ui_register_control(ui, kUnknown.data(), kUnknown.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, nullptr),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ignored, 7U);
  EXPECT_EQ(lux_ui_update_control(ui, kUnknown.data(), kUnknown.size(),
                                  LUX_UI_TRISTATE_ON, LUX_UI_TRISTATE_UNCHANGED,
                                  LUX_UI_TRISTATE_UNCHANGED),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_update_control(
                ui, kName.data(), kName.size(), LUX_UI_TRISTATE_UNCHANGED + 1,
                LUX_UI_TRISTATE_UNCHANGED, LUX_UI_TRISTATE_UNCHANGED),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_update_control(ui, nullptr, 2, LUX_UI_TRISTATE_ON,
                                  LUX_UI_TRISTATE_ON, LUX_UI_TRISTATE_ON),
            LUX_STATUS_INVALID_ARGUMENT);
  Take(ui);
  const std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  EXPECT_TRUE(Has(controls, R"("name":"share","kind":"custom")"));
  EXPECT_FALSE(Has(controls, R"("name":"missing")"));
  EXPECT_FALSE(Has(controls, R"("control_id":65)"));
  EXPECT_EQ(lux_ui_register_control(0, kName.data(), kName.size(), nullptr, 0,
                                    nullptr, 0, LUX_UI_SLOT_TRAILING, &ignored),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(
      lux_ui_update_control(0, kName.data(), kName.size(), LUX_UI_TRISTATE_ON,
                            LUX_UI_TRISTATE_ON, LUX_UI_TRISTATE_ON),
      LUX_STATUS_INVALID_HANDLE);
}

TEST_F(CApiUiTest, ABuiltInControlNameCannotBeRegistered) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const std::string before = Read(ui, LUX_UI_SECTION_CONTROLS);
  for (const std::string_view name :
       {"seek_bar", "play_pause", "mute", "volume", "settings", "fullscreen",
        "skip_ad"}) {
    uint32_t control_id = 7;
    EXPECT_EQ(
        lux_ui_register_control(ui, name.data(), name.size(), nullptr, 0,
                                nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
        LUX_STATUS_INVALID_ARGUMENT)
        << name;
    EXPECT_EQ(control_id, 7U) << name;
  }
  const lux_ui_frame frame = Take(ui);
  EXPECT_EQ(frame.changed_sections, 0U);
  EXPECT_EQ(Read(ui, LUX_UI_SECTION_CONTROLS), before);
  constexpr std::string_view kName = "play_pause_2";
  uint32_t control_id = 0;
  ASSERT_EQ(
      lux_ui_register_control(ui, kName.data(), kName.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
      LUX_STATUS_OK);
  EXPECT_EQ(control_id, 64U);
}

TEST_F(CApiUiTest, ControlRegistrationStopsAtSixtyFourControls) {
  const lux_ui_handle ui = CreateUi();
  uint32_t control_id = 0;
  for (uint32_t index = 0; index < 64U; ++index) {
    const std::string name = "app_" + std::to_string(index);
    ASSERT_EQ(
        lux_ui_register_control(ui, name.data(), name.size(), nullptr, 0,
                                nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
        LUX_STATUS_OK)
        << name;
    ASSERT_EQ(control_id, 64U + index);
  }
  constexpr std::string_view kExtra = "one_too_many";
  uint32_t refused = 7;
  EXPECT_EQ(
      lux_ui_register_control(ui, kExtra.data(), kExtra.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &refused),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(refused, 7U);
  Take(ui);
  const std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  EXPECT_TRUE(Has(controls, R"({"control_id":127,"name":"app_63",)"));
  EXPECT_FALSE(Has(controls, R"("name":"one_too_many")"));
  EXPECT_FALSE(Has(controls, R"("control_id":128)"));
  constexpr std::string_view kLast = "app_63";
  EXPECT_EQ(lux_ui_update_control(
                ui, kLast.data(), kLast.size(), LUX_UI_TRISTATE_OFF,
                LUX_UI_TRISTATE_UNCHANGED, LUX_UI_TRISTATE_UNCHANGED),
            LUX_STATUS_OK);
  EXPECT_EQ(lux_ui_update_control(
                ui, kExtra.data(), kExtra.size(), LUX_UI_TRISTATE_OFF,
                LUX_UI_TRISTATE_UNCHANGED, LUX_UI_TRISTATE_UNCHANGED),
            LUX_STATUS_INVALID_ARGUMENT);
}

TEST_F(CApiUiTest, AdPlaybackIntentsPollProviderEffectsEvenWithIdleContent) {
  const lux_ui_handle ui = CreateUi();
  auto* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  driver->Dispatch(umbra::ui::AdBreakStarted{});
  const auto pause = Intent(LUX_UI_INTENT_PAUSE);
  const auto play = Intent(LUX_UI_INTENT_PLAY);
  ASSERT_EQ(lux_ui_dispatch(ui, &play), LUX_STATUS_OK);
  EXPECT_FALSE(Poll(ui).available);
  ASSERT_EQ(lux_ui_dispatch(ui, &pause), LUX_STATUS_OK);
  const Polled held = Poll(ui);
  ASSERT_TRUE(held.available);
  EXPECT_EQ(held.effect.kind, static_cast<uint32_t>(LUX_UI_EFFECT_AD_PAUSE));
  driver->Dispatch(umbra::ui::AdPlaybackPaused{});
  ASSERT_EQ(lux_ui_dispatch(ui, &pause), LUX_STATUS_OK);
  EXPECT_FALSE(Poll(ui).available);
  ASSERT_EQ(lux_ui_dispatch(ui, &play), LUX_STATUS_OK);
  const Polled resumed = Poll(ui);
  ASSERT_TRUE(resumed.available);
  EXPECT_EQ(resumed.effect.kind,
            static_cast<uint32_t>(LUX_UI_EFFECT_AD_RESUME));
  EXPECT_GT(resumed.effect.sequence, held.effect.sequence);
}

TEST_F(CApiUiTest, ReportedAdEventsDriveAdMode) {
  const lux_ui_handle ui = CreateUi();
  constexpr uint32_t kFlags = LUX_UI_AD_FLAG_PROVIDER_RENDERS_UI;
  const auto start = AdEvent(LUX_UI_AD_EVENT_AD_START, kFlags, -1, 5);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &start), LUX_STATUS_OK);
  Take(ui);
  std::string modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("ad":{"active":true)")) << modes;
  EXPECT_TRUE(Has(modes, R"("skip":"waiting")")) << modes;
  EXPECT_TRUE(Has(modes, R"("countdown_seconds":5)")) << modes;
  EXPECT_TRUE(Has(modes, R"("pod_index":2,"pod_size":3)")) << modes;

  const auto progress = AdEvent(LUX_UI_AD_EVENT_PROGRESS, kFlags, 2.5);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &progress), LUX_STATUS_OK);
  Take(ui);
  modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("phase":"playing")")) << modes;
  EXPECT_TRUE(Has(modes, R"("countdown_seconds":3)")) << modes;

  const auto skippable = AdEvent(LUX_UI_AD_EVENT_SKIPPABLE_STATE_CHANGE,
                                 kFlags | LUX_UI_AD_FLAG_SKIPPABLE);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &skippable), LUX_STATUS_OK);
  Take(ui);
  modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("skip":"available")")) << modes;

  uint8_t handled = 0;
  ASSERT_EQ(lux_ui_dispatch_key(ui, "k", 1, &handled), LUX_STATUS_OK);
  EXPECT_EQ(handled, 1);
  Polled polled = Poll(ui);
  ASSERT_TRUE(polled.available);
  EXPECT_EQ(polled.effect.kind, static_cast<uint32_t>(LUX_UI_EFFECT_AD_PAUSE));
  uint8_t paused = 0;
  ASSERT_EQ(lux_player_get_paused(player_handle_, &paused), LUX_STATUS_OK);
  EXPECT_EQ(paused, 1);

  const auto pause = AdEvent(LUX_UI_AD_EVENT_PAUSE, kFlags);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &pause), LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_dispatch_key(ui, "k", 1, &handled), LUX_STATUS_OK);
  polled = Poll(ui);
  ASSERT_TRUE(polled.available);
  EXPECT_EQ(polled.effect.kind, static_cast<uint32_t>(LUX_UI_EFFECT_AD_RESUME));
  const auto resume = AdEvent(LUX_UI_AD_EVENT_RESUME, kFlags);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &resume), LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("phase":"playing")"));

  const auto end = AdEvent(LUX_UI_AD_EVENT_BREAK_END);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &end), LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_MODES), R"("ad":{"active":false)"));
}

TEST_F(CApiUiTest, ABreakStartOffersNoSkipUntilTheCreativeStarts) {
  const lux_ui_handle ui = CreateUi();
  const auto start = AdEvent(LUX_UI_AD_EVENT_BREAK_START,
                             LUX_UI_AD_FLAG_PROVIDER_OWNS_SKIP, -1, 5);
  ASSERT_EQ(lux_ui_report_ad_event(ui, &start), LUX_STATUS_OK);
  Take(ui);
  const std::string modes = Read(ui, LUX_UI_SECTION_MODES);
  EXPECT_TRUE(Has(modes, R"("ad":{"active":true)")) << modes;
  EXPECT_TRUE(Has(modes, R"("skip":"not_skippable")")) << modes;
  EXPECT_TRUE(Has(modes, R"("phase":"loading")")) << modes;
}

TEST_F(CApiUiTest, AdEventsValidateTheirArguments) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(lux_ui_report_ad_event(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
  auto event = AdEvent(LUX_UI_AD_EVENT_BREAK_START);
  event.struct_size = sizeof(event) - 1U;
  EXPECT_EQ(lux_ui_report_ad_event(ui, &event), LUX_STATUS_INVALID_ARGUMENT);
  event = AdEvent(LUX_UI_AD_EVENT_BREAK_END + 1);
  EXPECT_EQ(lux_ui_report_ad_event(ui, &event), LUX_STATUS_INVALID_ARGUMENT);
  event = AdEvent(LUX_UI_AD_EVENT_BREAK_START, 8);
  EXPECT_EQ(lux_ui_report_ad_event(ui, &event), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(Take(ui).changed_sections, 0U);
  event = AdEvent(LUX_UI_AD_EVENT_BREAK_START);
  EXPECT_EQ(lux_ui_report_ad_event(0, &event), LUX_STATUS_INVALID_HANDLE);
}

TEST_F(CApiUiTest, ACustomControlIsHiddenDuringAnAdBreak) {
  const lux_ui_handle ui = CreateUi();
  constexpr std::string_view kName = "share";
  uint32_t control_id = 0;
  ASSERT_EQ(
      lux_ui_register_control(ui, kName.data(), kName.size(), nullptr, 0,
                              nullptr, 0, LUX_UI_SLOT_TRAILING, &control_id),
      LUX_STATUS_OK);
  umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::AdBreakStarted{
      .owner = umbra::ui::AdInputOwner::kUi, .pod_index = 1, .pod_size = 1}});
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS),
                  R"("name":"share","kind":"custom","role":"button",)"
                  R"("slot":"trailing","visible":false,)"));
  ASSERT_EQ(lux_ui_update_control(ui, kName.data(), kName.size(),
                                  LUX_UI_TRISTATE_ON, LUX_UI_TRISTATE_UNCHANGED,
                                  LUX_UI_TRISTATE_UNCHANGED),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS),
                  R"("name":"share","kind":"custom","role":"button",)"
                  R"("slot":"trailing","visible":false,)"));
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::AdBreakEnded{}});
  Take(ui);
  EXPECT_TRUE(Has(Read(ui, LUX_UI_SECTION_CONTROLS),
                  R"("name":"share","kind":"custom","role":"button",)"
                  R"("slot":"trailing","visible":true,)"));
}

TEST_F(CApiUiTest, PollEffectValidatesItsArguments) {
  const lux_ui_handle ui = CreateUi();
  lux_ui_effect effect{};
  effect.struct_size = sizeof(effect);
  uint8_t available = 0;
  size_t size = 0;
  EXPECT_EQ(lux_ui_poll_effect(ui, nullptr, nullptr, &size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, nullptr, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, &size, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 3;
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, &size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 0;
  effect.struct_size = sizeof(effect) - 1U;
  EXPECT_EQ(lux_ui_poll_effect(ui, &effect, nullptr, &size, &available),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_get_time(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
}

TEST_F(CApiUiTest, AChangedSnapshotNotifiesOncePerTake) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const int before = notifications_;
  const lux_ui_intent mute = Intent(LUX_UI_INTENT_TOGGLE_MUTE);
  ASSERT_EQ(lux_ui_dispatch(ui, &mute), LUX_STATUS_OK);
  EXPECT_GT(notifications_, before);
  Take(ui);
  const int after_take = notifications_;
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_INLINE),
            LUX_STATUS_OK);
  EXPECT_EQ(notifications_, after_take + 1);
}

TEST_F(CApiUiTest, TheClockIsSharedWithFrames) {
  const lux_ui_handle ui = CreateUi();
  int64_t before = 0;
  ASSERT_EQ(lux_ui_get_time(ui, &before), LUX_STATUS_OK);
  const lux_ui_frame frame = Take(ui);
  int64_t after = 0;
  ASSERT_EQ(lux_ui_get_time(ui, &after), LUX_STATUS_OK);
  EXPECT_LE(before, frame.now_us);
  EXPECT_LE(frame.now_us, after);
}

class CApiUiThemeTest : public CApiUiTest {
 protected:
  using Json = umbra::base::JsonValue;

  static std::map<std::string, std::string> PassingColours() {
    const auto quote = [](const char* hex) {
      return std::string("\"") + hex + "\"";
    };
    return {{"color.surface.base", quote("#101010")},
            {"color.surface.backdrop", quote("#336699")},
            {"color.surface.elevated", quote("#1c1c1c")},
            {"color.text.primary", quote("#ffffff")},
            {"color.text.secondary", quote("#d0d0d0")},
            {"color.control.background", quote("#202020")},
            {"color.control.foreground", quote("#ffffff")},
            {"color.control.hover", quote("#303030")},
            {"color.control.pressed", quote("#101010")},
            {"color.control.disabled", quote("#404040")},
            {"color.text.disabled", quote("#808080")},
            {"color.focus.ring", quote("#80c0ff")},
            {"color.accent.played",
             R"({"colorSpace":"display-p3","components":[0.2,0.8,0.4]})"}};
  }

  static std::unique_ptr<umbra::theme::ThemeFeed> MakeFeed(
      std::string_view replaced = {}, std::string_view replacement = {},
      const umbra::theme::ThemeFiles& extra = {},
      const umbra::theme::ThemeFonts& fonts = {}) {
    const umbra::theme::Contract& contract = umbra::theme::EmbeddedContract();
    std::string manifest = umbra::theme::manifest_testing::ReadText(
        std::string(LUX_THEME_FIXTURES) + "/harbour.theme.json");
    if (!replaced.empty()) {
      const std::size_t at = manifest.find(replaced);
      EXPECT_NE(at, std::string::npos) << replaced;
      manifest.replace(at, replaced.size(), replacement);
    }
    umbra::theme::ThemeFiles files = umbra::theme::manifest_testing::FilesFor(
        manifest, contract, PassingColours());
    for (auto& [path, content] : files) {
      if (path.starts_with("icons/") && path.ends_with(".svg")) {
        constexpr std::string_view kFixture = R"(d="M 1 1 L 5 1 L 5 5 Z")";
        constexpr std::string_view kTriangle = R"(d="M2 2L22 2L22 22Z")";
        for (std::size_t at = content.find(kFixture); at != std::string::npos;
             at = content.find(kFixture, at + kTriangle.size())) {
          content.replace(at, kFixture.size(), kTriangle);
        }
      }
    }
    for (const auto& [path, content] : extra) {
      files[path] = content;
    }
    std::vector<umbra::theme::Diagnostic> diagnostics;
    std::unique_ptr<umbra::theme::ThemeResolver> resolver =
        umbra::theme::ThemeResolver::Create(std::move(files), contract,
                                            diagnostics);
    EXPECT_NE(resolver, nullptr);
    return umbra::theme::MakeThemeFeed(
        std::move(resolver), umbra::theme::Selection{}, diagnostics, fonts);
  }

  static void ShowControlsAgain(lux_ui_handle ui) {
    umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
    ASSERT_NE(driver, nullptr);
    driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::LoadStarted{}});
    driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::CanPlay{}});
    driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::PlaybackStarted{}});
    const lux_ui_intent hide = Intent(LUX_UI_INTENT_HIDE_CONTROLS);
    ASSERT_EQ(lux_ui_dispatch(ui, &hide), LUX_STATUS_OK);
    Take(ui);
    const lux_ui_intent show = Intent(LUX_UI_INTENT_SHOW_CONTROLS);
    ASSERT_EQ(lux_ui_dispatch(ui, &show), LUX_STATUS_OK);
  }

  static const Json* StartOf(const Json& section, std::string_view slot) {
    const Json* found = nullptr;
    for (const Json& start : ArrayOf(section.Find("starts"))) {
      if (StringOf(start.Find("slot")) == slot) {
        found = &start;
      }
    }
    return found;
  }

  static void Attach(lux_ui_handle ui) {
    std::unique_ptr<umbra::theme::ThemeFeed> feed = MakeFeed();
    ASSERT_NE(feed, nullptr);
    ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
              LUX_STATUS_OK);
  }

  static Json Parsed(const std::string& text) {
    absl::StatusOr<Json> parsed =
        umbra::base::ParseJson(text, umbra::base::JsonLimits{});
    EXPECT_TRUE(parsed.ok()) << text;
    return parsed.ok() ? *std::move(parsed) : Json{};
  }

  static const Json::Array& ArrayOf(const Json* value) {
    static const Json::Array kEmpty;
    const auto* array =
        value == nullptr ? nullptr : std::get_if<Json::Array>(&value->value);
    EXPECT_NE(array, nullptr);
    return array == nullptr ? kEmpty : *array;
  }

  static bool BoolOf(const Json* value) {
    const bool* flag =
        value == nullptr ? nullptr : std::get_if<bool>(&value->value);
    EXPECT_NE(flag, nullptr);
    return flag != nullptr && *flag;
  }

  static std::string StringOf(const Json* value) {
    const auto* text =
        value == nullptr ? nullptr : std::get_if<std::string>(&value->value);
    EXPECT_NE(text, nullptr);
    return text == nullptr ? std::string() : *text;
  }

  static double NumberOf(const Json* value) {
    const auto* number =
        value == nullptr ? nullptr
                         : std::get_if<umbra::base::JsonNumber>(&value->value);
    EXPECT_NE(number, nullptr);
    return number == nullptr ? 0 : number->AsDouble().value_or(0);
  }

  void SetApp(std::string_view key, std::string_view value) const {
    ASSERT_EQ(lux_settings_set_app(player_handle_, key.data(), key.size(),
                                   value.data(), value.size()),
              LUX_STATUS_OK)
        << key;
  }

  [[nodiscard]] std::string Setting(std::string_view key) const {
    std::array<char, 128> value{};
    std::size_t size = value.size();
    EXPECT_EQ(lux_settings_get(player_handle_, key.data(), key.size(),
                               value.data(), &size),
              LUX_STATUS_OK)
        << key;
    return {value.data(), std::min(size, value.size())};
  }

  static lux_ui_contexts Contexts() {
    lux_ui_contexts contexts{};
    contexts.struct_size = sizeof(contexts);
    return contexts;
  }

  static std::string ContextOf(lux_ui_handle ui, std::string_view name) {
    const Json palette = Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE));
    return StringOf(palette.Find("contexts")->Find(name));
  }

  static std::string LayoutName(lux_ui_handle ui) {
    return StringOf(Parsed(Read(ui, LUX_UI_SECTION_LAYOUT)).Find("name"));
  }

  static std::string_view TypeName(lux::design_tokens::TokenType type) {
    using lux::design_tokens::TokenType;
    switch (type) {
      case TokenType::kColor:
        return "color";
      case TokenType::kDimension:
        return "dimension";
      case TokenType::kDuration:
        return "duration";
      case TokenType::kNumber:
        return "number";
      case TokenType::kFontWeight:
        return "fontWeight";
      case TokenType::kFontFamily:
        return "fontFamily";
      case TokenType::kCubicBezier:
        return "cubicBezier";
      case TokenType::kShadow:
        return "shadow";
    }
    return {};
  }

  static void CollectSpaces(const Json& value,
                            std::vector<std::string>& spaces) {
    if (const auto* object = std::get_if<Json::Object>(&value.value)) {
      for (const umbra::base::JsonMember& member : *object) {
        if (member.key == "space") {
          spaces.push_back(StringOf(&member.value));
        }
        CollectSpaces(member.value, spaces);
      }
    } else if (const auto* array = std::get_if<Json::Array>(&value.value)) {
      for (const Json& item : *array) {
        CollectSpaces(item, spaces);
      }
    }
  }

  static std::vector<std::string> ColourSpaces(lux_ui_handle ui) {
    std::vector<std::string> spaces;
    for (const uint32_t section :
         {LUX_UI_SECTION_THEME_TOKENS, LUX_UI_SECTION_THEME_ANIMATIONS,
          LUX_UI_SECTION_THEME_SURFACES}) {
      std::vector<std::string> found;
      CollectSpaces(Parsed(Read(ui, section)), found);
      EXPECT_FALSE(found.empty()) << section;
      spaces.insert(spaces.end(), found.begin(), found.end());
    }
    return spaces;
  }

  void SetThemeId(const std::string& id) const {
    constexpr std::string_view kKey = "ui.theme.id";
    ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                               id.data(), id.size()),
              LUX_STATUS_OK);
  }

  static constexpr uint32_t kColourBits =
      (1U << LUX_UI_SECTION_THEME_PALETTE) |
      (1U << LUX_UI_SECTION_THEME_TOKENS) |
      (1U << LUX_UI_SECTION_THEME_ANIMATIONS) |
      (1U << LUX_UI_SECTION_THEME_SURFACES);
  static constexpr uint32_t kThemeBits =
      kColourBits | (1U << LUX_UI_SECTION_THEME_ICONS);
};

TEST_F(CApiUiThemeTest,
       EveryTokenOfTheResolvedThemeIsReadByGeneratedIdentifier) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  const lux_ui_frame frame = Take(ui);
  EXPECT_EQ(frame.changed_sections, kEverySection | kThemeBits);
  const Json document = Parsed(Read(ui, LUX_UI_SECTION_THEME_TOKENS));
  const Json* tokens = document.Find("tokens");
  ASSERT_NE(tokens, nullptr);
  EXPECT_EQ(StringOf(document.Find("palette")), "srgb");
  for (const lux::design_tokens::TokenId id : lux::design_tokens::kTokenIds) {
    const std::string name(lux::design_tokens::TokenName(id));
    const Json* token = tokens->Find(name);
    ASSERT_NE(token, nullptr) << name;
    EXPECT_EQ(StringOf(token->Find("type")),
              TypeName(lux::design_tokens::TokenTypeOf(id)))
        << name;
    ASSERT_NE(token->Find("value"), nullptr) << name;
  }
  const Json* text = tokens->Find("color.text.primary")->Find("value");
  EXPECT_EQ(StringOf(text->Find("space")), "srgb");
  EXPECT_EQ(NumberOf(text->Find("red")), 1);
  EXPECT_EQ(NumberOf(text->Find("alpha")), 1);
}

TEST_F(CApiUiThemeTest, TheBackdropTokenReachesThePlayerAsItsVideoFill) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  const penumbra::VideoFill fill = port_player->Config().display.fill;
  EXPECT_EQ(fill.mode, penumbra::VideoFillMode::kAmbient);
  EXPECT_EQ(fill.colour,
            (penumbra::VideoColour{
                .red = 0x33, .green = 0x66, .blue = 0x99, .alpha = 255}));
}

TEST_F(CApiUiThemeTest, ReportedContextsMoveTheBackdropTokenInTheVideoFill) {
  const lux_ui_handle ui = CreateUi();
  std::unique_ptr<umbra::theme::ThemeFeed> feed =
      MakeFeed({}, {},
               {{"tokens/contrast-high.tokens.json",
                 R"({"color":{"surface":{"backdrop":)"
                 R"({"$type":"color","$value":"#ff0000"}}}})"}});
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  lux_ui_contexts contexts = Contexts();
  contexts.contrast = LUX_UI_CONTRAST_HIGH;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SettlePlayback(ui);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  ASSERT_FALSE(port_player->DisplayUpdates().empty());
  EXPECT_EQ(port_player->DisplayUpdates().back().fill.colour,
            (penumbra::VideoColour{
                .red = 0xff, .green = 0, .blue = 0, .alpha = 255}));
}

TEST_F(CApiUiThemeTest, ReportedHighContrastOrReducedMotionDrawsTheFillSolid) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  constexpr std::string_view kKey = "ui.video.fill.mode";
  constexpr std::string_view kAmbient = "ambient";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kAmbient.data(), kAmbient.size()),
            LUX_STATUS_OK);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  const auto mode = [port_player] {
    return port_player->DisplayUpdates().empty()
               ? port_player->Config().display.fill.mode
               : port_player->DisplayUpdates().back().fill.mode;
  };
  EXPECT_EQ(mode(), penumbra::VideoFillMode::kAmbient);

  lux_ui_contexts contexts = Contexts();
  contexts.contrast = LUX_UI_CONTRAST_HIGH;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SettlePlayback(ui);
  EXPECT_EQ(mode(), penumbra::VideoFillMode::kSolid);

  contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SettlePlayback(ui);
  EXPECT_EQ(mode(), penumbra::VideoFillMode::kSolid);

  contexts = Contexts();
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SettlePlayback(ui);
  EXPECT_EQ(mode(), penumbra::VideoFillMode::kAmbient);
}

TEST_F(CApiUiThemeTest, AFillColourSetInTheSettingsNeedsNoToken) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  constexpr std::string_view kKey = "ui.video.fill.color";
  constexpr std::string_view kColour = "#102030";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kColour.data(), kColour.size()),
            LUX_STATUS_OK);
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  EXPECT_EQ(port_player->Config().display.fill.colour,
            (penumbra::VideoColour{
                .red = 0x10, .green = 0x20, .blue = 0x30, .alpha = 255}));
}

TEST_F(CApiUiThemeTest, AThemeStackReachesThePortOnlyWhenAmbientCanUseIt) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  const auto set = [this](std::string_view key, std::string_view value) {
    ASSERT_EQ(lux_settings_set(player_handle_, key.data(), key.size(),
                               value.data(), value.size()),
              LUX_STATUS_OK);
  };
  set("ui.video.fill.mode", "ambient");
  set("ui.video.fill.filter", "ambient");
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  SettlePlayback(ui);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  const penumbra::VideoFill fill = port_player->Config().display.fill;
  EXPECT_EQ(fill.mode, penumbra::VideoFillMode::kAmbient);
  EXPECT_FLOAT_EQ(fill.filter.blur_percent, 6.0F);
  EXPECT_EQ(fill.filter.operation_count, 3);

  set("ui.video.fill.filter", "frost");
  SettlePlayback(ui);
  ASSERT_FALSE(port_player->DisplayUpdates().empty());
  EXPECT_EQ(port_player->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kSolid);
}

TEST_F(CApiUiThemeTest, TheDocumentsStartWithTheirVersionAndSchema) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  const lux_ui_frame frame = Take(ui);
  for (uint32_t section = LUX_UI_SECTION_THEME_PALETTE;
       section < LUX_UI_SECTION_LAYOUT; ++section) {
    EXPECT_EQ(Version(frame, section), 2U) << section;
    const std::string text = Read(ui, section);
    EXPECT_EQ(text.rfind("{\"version\":2,\"schema\":1,", 0), 0U) << text;
    EXPECT_EQ(text.find('\n'), std::string::npos);
    EXPECT_EQ(Parsed(text).Find("version") != nullptr, true);
  }
  const Json palette = Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE));
  EXPECT_EQ(StringOf(palette.Find("theme")), "cat.lux.theme.harbour");
  EXPECT_EQ(StringOf(palette.Find("palette")), "srgb");
  EXPECT_EQ(StringOf(palette.Find("contexts")->Find("scheme")), "dark");
  EXPECT_EQ(StringOf(palette.Find("contexts")->Find("contrast")), "normal");
  EXPECT_EQ(StringOf(palette.Find("contexts")->Find("dynamic_range")), "sdr");
}

TEST_F(CApiUiThemeTest,
       ReportingTheGamutSwitchesEveryColourSectionInOneSnapshot) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  const lux_ui_frame first = Take(ui);
  for (const std::string& space : ColourSpaces(ui)) {
    EXPECT_EQ(space, "srgb");
  }
  const Json before = Parsed(Read(ui, LUX_UI_SECTION_THEME_TOKENS));
  EXPECT_NEAR(NumberOf(before.Find("tokens")
                           ->Find("color.accent.played")
                           ->Find("value")
                           ->Find("green")),
              0.80323, 1.5e-5);
  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3), LUX_STATUS_OK);
  const lux_ui_frame second = Take(ui);
  EXPECT_EQ(second.changed_sections, kColourBits);
  EXPECT_GT(Version(second, LUX_UI_SECTION_THEME_PALETTE),
            Version(first, LUX_UI_SECTION_THEME_PALETTE));
  EXPECT_GT(Version(second, LUX_UI_SECTION_THEME_TOKENS),
            Version(first, LUX_UI_SECTION_THEME_TOKENS));
  EXPECT_EQ(Version(second, LUX_UI_SECTION_THEME_ICONS),
            Version(first, LUX_UI_SECTION_THEME_ICONS));
  const std::vector<std::string> spaces = ColourSpaces(ui);
  EXPECT_FALSE(spaces.empty());
  for (const std::string& space : spaces) {
    EXPECT_EQ(space, "display-p3");
  }
  const Json after = Parsed(Read(ui, LUX_UI_SECTION_THEME_TOKENS));
  const Json* accent =
      after.Find("tokens")->Find("color.accent.played")->Find("value");
  EXPECT_EQ(NumberOf(accent->Find("green")), 0.8);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("palette")),
      "display-p3");

  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_REC2020), LUX_STATUS_OK);
  EXPECT_EQ(Take(ui).changed_sections, kColourBits);
  for (const std::string& space : ColourSpaces(ui)) {
    EXPECT_EQ(space, "rec2020");
  }
  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_REC2020), LUX_STATUS_OK);
  EXPECT_EQ(Take(ui).changed_sections, 0U);
}

TEST_F(CApiUiThemeTest, PresentationControlsFollowTheHostReport) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  const auto visible = [ui](std::string_view name) {
    const Json controls = Parsed(Read(ui, LUX_UI_SECTION_CONTROLS));
    const Json* items = controls.Find("items");
    const auto* list =
        items == nullptr ? nullptr : std::get_if<Json::Array>(&items->value);
    if (list != nullptr) {
      for (const Json& item : *list) {
        if (StringOf(item.Find("name")) == name) {
          const Json* visible = item.Find("visible");
          return visible != nullptr && std::get<bool>(visible->value);
        }
      }
    }
    ADD_FAILURE() << "no control named " << name;
    return false;
  };
  EXPECT_FALSE(visible("pip"));
  ASSERT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE, 1U),
            LUX_STATUS_OK);
  EXPECT_NE(Take(ui).changed_sections & Bit(LUX_UI_SECTION_CONTROLS), 0U);
  EXPECT_TRUE(visible("pip"));
  ASSERT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE, 0U),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_FALSE(visible("pip"));
  EXPECT_TRUE(visible("fullscreen"));
  ASSERT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_FULLSCREEN, 0U),
            LUX_STATUS_OK);
  EXPECT_NE(Take(ui).changed_sections & Bit(LUX_UI_SECTION_CONTROLS), 0U);
  EXPECT_FALSE(visible("fullscreen"));
  ASSERT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_FULLSCREEN, 1U),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_TRUE(visible("fullscreen"));
  EXPECT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE, 2U),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(
      lux_ui_report_presentation_available(ui, LUX_UI_PRESENTATION_INLINE, 1U),
      LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_report_presentation_available(
                ui, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE + 1U, 1U),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_report_presentation_available(
                0, LUX_UI_PRESENTATION_PICTURE_IN_PICTURE, 1U),
            LUX_STATUS_INVALID_HANDLE);
}

TEST_F(CApiUiThemeTest, AGamutReportedBeforeTheThemeAppliesWhenItAttaches) {
  const lux_ui_handle ui = CreateUi();
  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3), LUX_STATUS_OK);
  Attach(ui);
  Take(ui);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("palette")),
      "display-p3");
}

TEST_F(CApiUiThemeTest, ReportGamutRejectsAnUnknownGamut) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  EXPECT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_REC2020 + 1U),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_report_gamut(ui, std::numeric_limits<uint32_t>::max()),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_report_gamut(0, LUX_UI_GAMUT_SRGB),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(Take(ui).changed_sections, 0U);
}

TEST_F(CApiUiThemeTest,
       ARendererOfAnEarlierSectionCountIgnoresTheNewerSections) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  constexpr size_t kHeader = offsetof(lux_ui_frame, section_versions);
  for (size_t sections = LUX_UI_VIEW_MODEL_SECTION_COUNT;
       sections <= LUX_UI_SECTION_COUNT; ++sections) {
    lux_ui_frame frame{};
    frame.struct_size =
        static_cast<uint32_t>(kHeader + (sections * sizeof(uint64_t)));
    const std::span<uint64_t, LUX_UI_SECTION_COUNT> versions(
        frame.section_versions);
    for (uint64_t& version : versions) {
      version = 0xDEADBEEF;
    }
    ASSERT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK) << sections;
    EXPECT_EQ(frame.changed_sections >> sections, 0U) << sections;
    for (size_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
      if (section < sections) {
        EXPECT_NE(versions[section], 0xDEADBEEF) << section;
      } else {
        EXPECT_EQ(versions[section], 0xDEADBEEF) << section;
      }
    }
    for (uint32_t section = 0; section < LUX_UI_VIEW_MODEL_SECTION_COUNT;
         ++section) {
      EXPECT_EQ(Read(ui, section).back(), '}') << section;
    }
  }
  lux_ui_frame short_frame{};
  short_frame.struct_size = static_cast<uint32_t>(
      kHeader + ((LUX_UI_VIEW_MODEL_SECTION_COUNT - 1U) * sizeof(uint64_t)));
  EXPECT_EQ(lux_ui_take_frame(ui, &short_frame), LUX_STATUS_INVALID_ARGUMENT);
}

TEST_F(CApiUiThemeTest, TheNewerSectionsStayChangedForARendererThatAsksLater) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  lux_ui_frame old_frame{};
  old_frame.struct_size = kViewModelFrameSize;
  ASSERT_EQ(lux_ui_take_frame(ui, &old_frame), LUX_STATUS_OK);
  EXPECT_EQ(old_frame.changed_sections, kAllSections);
  size_t size = 0;
  EXPECT_EQ(
      lux_ui_read_section(ui, LUX_UI_SECTION_THEME_TOKENS, nullptr, &size),
      LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_GT(size, 0U);
}

TEST_F(CApiUiThemeTest, ARendererBuiltForThreeThemeSectionsSeesNoLaterSection) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  lux_ui_frame frame{};
  frame.struct_size = static_cast<uint32_t>(
      offsetof(lux_ui_frame, section_versions) +
      ((LUX_UI_SECTION_THEME_ICONS + 1U) * sizeof(uint64_t)));
  ASSERT_EQ(lux_ui_take_frame(ui, &frame), LUX_STATUS_OK);
  EXPECT_EQ(frame.changed_sections, kAllSections |
                                        Bit(LUX_UI_SECTION_THEME_PALETTE) |
                                        Bit(LUX_UI_SECTION_THEME_TOKENS) |
                                        Bit(LUX_UI_SECTION_THEME_ICONS));
  EXPECT_EQ(Version(frame, LUX_UI_SECTION_THEME_ANIMATIONS), 0U);
  EXPECT_EQ(Version(frame, LUX_UI_SECTION_THEME_SURFACES), 0U);
  EXPECT_EQ(Version(frame, LUX_UI_SECTION_THEME_FONTS), 0U);
}

TEST_F(CApiUiThemeTest, TheAnimationAndSurfaceSectionsCrossTheAbi) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  const Json animations = Parsed(Read(ui, LUX_UI_SECTION_THEME_ANIMATIONS));
  EXPECT_NE(animations.Find("animations")->Find("controls.show"), nullptr);
  const Json surfaces = Parsed(Read(ui, LUX_UI_SECTION_THEME_SURFACES));
  EXPECT_EQ(StringOf(surfaces.Find("surfaces")->Find("dock")->Find("filter")),
            "frost");
  EXPECT_NE(surfaces.Find("filters")->Find("frost"), nullptr);
}

TEST_F(CApiUiThemeTest, WithoutAThemeTheAnimationSectionSchedulesNothing) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  ShowControlsAgain(ui);
  const lux_ui_frame frame = Take(ui);
  EXPECT_EQ(frame.changed_sections & Bit(LUX_UI_SECTION_ANIMATION), 0U);
  const Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  EXPECT_TRUE(ArrayOf(section.Find("starts")).empty());
  EXPECT_TRUE(ArrayOf(section.Find("loops")).empty());
}

TEST_F(CApiUiThemeTest, AnAttachedThemeSchedulesTheSlotsItAnimates) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  ShowControlsAgain(ui);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & Bit(LUX_UI_SECTION_ANIMATION), 0U);
  const Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  EXPECT_EQ(NumberOf(section.Find("version")),
            static_cast<double>(Version(frame, LUX_UI_SECTION_ANIMATION)));
  const Json* show = StartOf(section, "controls.show");
  ASSERT_NE(show, nullptr);
  EXPECT_FALSE(BoolOf(show->Find("at_end")));
  EXPECT_FALSE(BoolOf(show->Find("reduced")));
  EXPECT_EQ(StartOf(section, "controls.hide"), nullptr);
}

TEST_F(CApiUiThemeTest, AReportedMotionPreferenceAppliesAtTheNextSlotStart) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  lux_ui_contexts contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  ShowControlsAgain(ui);
  Take(ui);
  Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  const Json* show = StartOf(section, "controls.show");
  ASSERT_NE(show, nullptr);
  EXPECT_TRUE(BoolOf(show->Find("reduced")));
  EXPECT_FALSE(BoolOf(show->Find("at_end")));
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_FULLSCREEN),
            LUX_STATUS_OK);
  Take(ui);
  section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  const Json* toggle = StartOf(section, "fullscreenToggle");
  ASSERT_NE(toggle, nullptr);
  EXPECT_TRUE(BoolOf(toggle->Find("at_end")));
  EXPECT_FALSE(BoolOf(toggle->Find("reduced")));

  contexts.motion = LUX_UI_MOTION_FULL;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  ASSERT_EQ(lux_ui_notify_presentation(ui, LUX_UI_PRESENTATION_INLINE),
            LUX_STATUS_OK);
  Take(ui);
  section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  toggle = StartOf(section, "fullscreenToggle");
  ASSERT_NE(toggle, nullptr);
  EXPECT_FALSE(BoolOf(toggle->Find("at_end")));
}

TEST_F(CApiUiThemeTest, AMotionPreferenceReportedBeforeTheThemeIsKept) {
  const lux_ui_handle ui = CreateUi();
  lux_ui_contexts contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  Attach(ui);
  Take(ui);
  ShowControlsAgain(ui);
  Take(ui);
  const Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  const Json* show = StartOf(section, "controls.show");
  ASSERT_NE(show, nullptr);
  EXPECT_TRUE(BoolOf(show->Find("reduced")));
}

TEST_F(CApiUiThemeTest, TheMotionSettingOverridesTheMotionOfSlotStarts) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  lux_ui_contexts contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SetApp("ui.motion.reduce", "never");
  Take(ui);
  ShowControlsAgain(ui);
  Take(ui);
  const Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  const Json* show = StartOf(section, "controls.show");
  ASSERT_NE(show, nullptr);
  EXPECT_FALSE(BoolOf(show->Find("reduced")));
  EXPECT_FALSE(BoolOf(show->Find("at_end")));
}

TEST_F(CApiUiThemeTest, ALoopWithoutAReducedFormShowsItsStaticIcon) {
  const lux_ui_handle ui = CreateUi();
  std::unique_ptr<umbra::theme::ThemeFeed> feed =
      MakeFeed(R"("animations": {)",
               R"("animations": {"loading": {"duration_ms": 1200, "tracks": [)"
               R"({"target": "icon", "property": "rotate", "keyframes": [)"
               R"({"at": 0, "value": 0}, {"at": 1, "value": 360}]}]},)");
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  driver->Dispatch(umbra::ui::EngineEvent{umbra::ui::LoadStarted{}});
  const auto* loading =
      std::get_if<umbra::ui::playback::Loading>(&driver->State().playback);
  ASSERT_NE(loading, nullptr);
  driver->Dispatch(umbra::ui::TimerFired{.kind = umbra::ui::TimerKind::kSpinner,
                                         .generation = loading->timer});
  Take(ui);
  Json section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  ASSERT_EQ(ArrayOf(section.Find("loops")).size(), 1U);
  EXPECT_EQ(StringOf(ArrayOf(section.Find("loops")).at(0).Find("slot")),
            "loading");
  EXPECT_FALSE(
      BoolOf(ArrayOf(section.Find("loops")).at(0).Find("static_icon")));

  lux_ui_contexts contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & Bit(LUX_UI_SECTION_ANIMATION), 0U);
  section = Parsed(Read(ui, LUX_UI_SECTION_ANIMATION));
  ASSERT_EQ(ArrayOf(section.Find("loops")).size(), 1U);
  EXPECT_TRUE(BoolOf(ArrayOf(section.Find("loops")).at(0).Find("static_icon")));
  EXPECT_FALSE(BoolOf(ArrayOf(section.Find("loops")).at(0).Find("reduced")));
}

TEST_F(CApiUiThemeTest, TheFontSectionCrossesTheAbiAndKeepsItsVersion) {
  const lux_ui_handle ui = CreateUi();
  umbra::theme::ThemeFonts fonts;
  fonts.families.push_back(umbra::theme::ThemeFontFamily{
      .key = "text",
      .family = "Example Sans",
      .licence = "OFL-1.1",
      .faces = {umbra::theme::ThemeFontFace{.file = "fonts/regular.woff2",
                                            .weight_low = 400,
                                            .weight_high = 700,
                                            .italic = false,
                                            .bytes = "face"}}});
  std::unique_ptr<umbra::theme::ThemeFeed> feed = MakeFeed({}, {}, {}, fonts);
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  const lux_ui_frame first = Take(ui);
  EXPECT_NE(first.changed_sections & Bit(LUX_UI_SECTION_THEME_FONTS), 0U);
  const Json section = Parsed(Read(ui, LUX_UI_SECTION_THEME_FONTS));
  EXPECT_EQ(NumberOf(section.Find("version")),
            static_cast<double>(Version(first, LUX_UI_SECTION_THEME_FONTS)));
  const Json* text = section.Find("fonts")->Find("text");
  ASSERT_NE(text, nullptr);
  EXPECT_EQ(StringOf(text->Find("family")), "Example Sans");
  const auto* faces = std::get_if<Json::Array>(&text->Find("faces")->value);
  ASSERT_NE(faces, nullptr);
  ASSERT_EQ(faces->size(), 1U);
  EXPECT_EQ(StringOf(faces->front().Find("data")), "ZmFjZQ==");

  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3), LUX_STATUS_OK);
  const lux_ui_frame second = Take(ui);
  EXPECT_NE(second.changed_sections & Bit(LUX_UI_SECTION_THEME_TOKENS), 0U);
  EXPECT_EQ(second.changed_sections & Bit(LUX_UI_SECTION_THEME_FONTS), 0U);
  EXPECT_EQ(Version(second, LUX_UI_SECTION_THEME_FONTS),
            Version(first, LUX_UI_SECTION_THEME_FONTS));
}

TEST_F(CApiUiThemeTest, APinnedFrameKeepsItsPaletteWhileTheGamutChanges) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3), LUX_STATUS_OK);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("palette")),
      "srgb");
  for (const std::string& space : ColourSpaces(ui)) {
    EXPECT_EQ(space, "srgb");
  }
  Take(ui);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("palette")),
      "display-p3");
}

TEST_F(CApiUiThemeTest, TheIconSectionCarriesPathsAndNoRawGeometry) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  const Json document = Parsed(Read(ui, LUX_UI_SECTION_THEME_ICONS));
  const Json* icons = document.Find("icons");
  ASSERT_NE(icons, nullptr);
  for (const lux::design_tokens::IconId id : lux::design_tokens::kIconIds) {
    const std::string name(lux::design_tokens::IconName(id));
    if (name == "airplay" || name == "cast") {
      EXPECT_EQ(icons->Find(name), nullptr) << name;
      continue;
    }
    const Json* icon = icons->Find(name);
    ASSERT_NE(icon, nullptr) << name;
    EXPECT_EQ(std::get<Json::Array>(icon->Find("view_box")->value).size(), 4U);
    bool drawn = false;
    for (const Json& node : std::get<Json::Array>(icon->Find("nodes")->value)) {
      const Json* attributes = node.Find("attributes");
      EXPECT_EQ(attributes->Find("d"), nullptr) << name;
      for (const Json& command :
           std::get<Json::Array>(node.Find("commands")->value)) {
        drawn = true;
        const std::string verb =
            StringOf(&std::get<Json::Array>(command.value).front());
        EXPECT_TRUE(verb == "M" || verb == "L" || verb == "C" || verb == "Z")
            << verb;
      }
    }
    EXPECT_TRUE(drawn) << name;
  }
}

TEST_F(CApiUiThemeTest, AnAttachedThemeWithTheSameContentPublishesNothingNew) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  Attach(ui);
  EXPECT_EQ(Take(ui).changed_sections, 0U);
}

TEST_F(CApiUiThemeTest, ANewUiCarriesTheBuildsDefaultTheme) {
  const lux_ui_handle ui = CreateUi();
  const lux_ui_frame frame = Take(ui);
  EXPECT_EQ(frame.changed_sections, kEverySection);
  for (uint32_t section = LUX_UI_SECTION_THEME_PALETTE;
       section < LUX_UI_SECTION_LAYOUT; ++section) {
    EXPECT_EQ(Version(frame, section), 1U) << section;
    EXPECT_FALSE(Read(ui, section).empty()) << section;
  }
  const Json palette = Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE));
  EXPECT_EQ(StringOf(palette.Find("theme")), "cat.lux.theme.classic");
  EXPECT_EQ(StringOf(palette.Find("palette")), "srgb");
  EXPECT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_REC2020), LUX_STATUS_OK);
  EXPECT_NE(Take(ui).changed_sections & (1U << LUX_UI_SECTION_THEME_PALETTE),
            0U);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("palette")),
      "rec2020");
}

TEST_F(CApiUiThemeTest, UiThemeIdNamingTheDefaultSelectsIt) {
  SetThemeId("cat.lux.theme.classic");
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("theme")),
      "cat.lux.theme.classic");
}

TEST_F(CApiUiThemeTest, UiThemeIdNamingNoEmbeddedThemeRefusesTheUi) {
  SetThemeId("cat.lux.theme.missing");
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  lux_ui_handle ui = 9;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ui, 0U);
  SetThemeId("");
  EXPECT_NE(CreateUi(), 0U);
}

TEST_F(CApiUiThemeTest, AnUnusableFeedIsRefusedAndKeepsTheBuildsDefaultTheme) {
  const lux_ui_handle ui = CreateUi();
  EXPECT_EQ(umbra::c_api::internal::AttachUiTheme(ui, nullptr),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(umbra::c_api::internal::AttachUiTheme(0, MakeFeed()),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(Take(ui).changed_sections, kEverySection);
  EXPECT_EQ(
      StringOf(Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE)).Find("theme")),
      "cat.lux.theme.classic");
}

TEST_F(CApiUiThemeTest, ANewUiLaysOutTheBuildsDefaultTheme) {
  const lux_ui_handle ui = CreateDrawingUi();
  Take(ui);
  const Json layout = Parsed(Read(ui, LUX_UI_SECTION_LAYOUT));
  EXPECT_TRUE(std::get<bool>(layout.Find("active")->value));
  EXPECT_EQ(StringOf(layout.Find("name")), "two_row");
}

TEST_F(CApiUiThemeTest, ANewUiFallsBackFromALayoutTheThemeLacks) {
  SetApp("ui.layout.desktop", "nowhere");
  const lux_ui_handle ui = CreateDrawingUi();
  Take(ui);
  EXPECT_EQ(LayoutName(ui), "two_row");
}

TEST_F(CApiUiThemeTest, TheProgressSectionFollowsItsSettings) {
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(StringOf(Parsed(Read(ui, LUX_UI_SECTION_PROGRESS)).Find("rest")),
            "buffered");
  SetApp("ui.progress.rest", "line");
  const lux_ui_frame frame = Take(ui);
  EXPECT_EQ(frame.changed_sections, Bit(LUX_UI_SECTION_PROGRESS));
  EXPECT_EQ(StringOf(Parsed(Read(ui, LUX_UI_SECTION_PROGRESS)).Find("rest")),
            "line");
}

TEST_F(CApiUiThemeTest, AUiInstallsTheSettingsOfItsThemeAndRemovesThem) {
  SetApp("ui.theme.id", "cat.lux.theme.edge");
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");
  EXPECT_EQ(Setting("ui.progress.rest"), "buffered");
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(Setting("ui.time.mode"), "remaining");
  EXPECT_EQ(Setting("ui.progress.rest"), "line");
  EXPECT_EQ(StringOf(Parsed(Read(ui, LUX_UI_SECTION_PROGRESS)).Find("rest")),
            "line");
  const umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  EXPECT_EQ(driver->Config().time_mode, umbra::ui::TimeMode::kRemaining);
  EXPECT_EQ(driver->Config().progress_rest, umbra::ui::ProgressRest::kLine);
  ASSERT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");
  EXPECT_EQ(Setting("ui.progress.rest"), "buffered");
}

TEST_F(CApiUiThemeTest, TheThemeSettingsReachTheEngineBeforeTheCallReturns) {
  source_->description.streams = {VideoStreamConfig()};
  source_->description.duration = penumbra::MediaTime::FromSeconds(60);
  SetSource();
  source_->CompleteOpen();
  const lux_ui_handle first = CreateUi();
  SettlePlayback(first);
  ASSERT_EQ(lux_ui_destroy(first), LUX_STATUS_OK);
  const penumbra::test::FakePlayer* port_player = ports_.back()->LatestPlayer();
  ASSERT_NE(port_player, nullptr);
  SetApp("ui.theme.id", "cat.lux.theme.edge");
  const std::size_t before = port_player->DisplayUpdates().size();
  const lux_ui_handle ui = CreateUi();
  ASSERT_GT(port_player->DisplayUpdates().size(), before);
  EXPECT_EQ(port_player->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kAmbient);
  ASSERT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
  EXPECT_EQ(port_player->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kSolid);
}

TEST_F(CApiUiThemeTest, IntegratorAndUserValuesOutrankTheThemeOfAUi) {
  SetApp("ui.theme.id", "cat.lux.theme.edge");
  SetApp("ui.time.mode", "elapsed_total");
  constexpr std::string_view kKey = "ui.progress.rest";
  constexpr std::string_view kValue = "hidden";
  ASSERT_EQ(lux_settings_set(player_handle_, kKey.data(), kKey.size(),
                             kValue.data(), kValue.size()),
            LUX_STATUS_OK);
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");
  EXPECT_EQ(Setting("ui.progress.rest"), "hidden");
  EXPECT_EQ(Setting("ui.progress.knob"), "never");
  EXPECT_EQ(StringOf(Parsed(Read(ui, LUX_UI_SECTION_PROGRESS)).Find("rest")),
            "hidden");
}

TEST_F(CApiUiThemeTest, AnAttachedThemeReplacesTheSettingsLayer) {
  SetApp("ui.theme.id", "cat.lux.theme.edge");
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  std::unique_ptr<umbra::theme::ThemeFeed> feed = MakeFeed(
      R"("ui.time.mode": "remaining",)", R"("ui.time.mode": "split_total",)");
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_EQ(Setting("ui.time.mode"), "split_total");
  const umbra::ui::UiDriver* driver = umbra::c_api::testing::FindUiDriver(ui);
  ASSERT_NE(driver, nullptr);
  EXPECT_EQ(driver->Config().time_mode, umbra::ui::TimeMode::kSplitTotal);
}

TEST_F(CApiUiThemeTest, AThemeWithARejectedSettingLeavesNoThemeLayer) {
  SetApp("ui.theme.id", "cat.lux.theme.edge");
  const lux_ui_handle ui = CreateUi();
  Take(ui);
  std::unique_ptr<umbra::theme::ThemeFeed> feed = MakeFeed(
      R"("ui.time.mode": "remaining",)", R"("ui.time.mode": "sideways",)");
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  Take(ui);
  EXPECT_EQ(Setting("ui.time.mode"), "elapsed_total");
  EXPECT_EQ(Setting("ui.progress.rest"), "buffered");
}

TEST_F(CApiUiThemeTest, ARendererThatDrawsNoLayoutKeepsTheSlotArrangement) {
  SetApp("ui.layout.tv", "nowhere");
  const lux_ui_handle ui = CreateUi(LUX_UI_LAYOUT_TV);
  Take(ui);
  const std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  const std::string focus = Read(ui, LUX_UI_SECTION_FOCUS);
  EXPECT_FALSE(std::get<bool>(
      Parsed(Read(ui, LUX_UI_SECTION_LAYOUT)).Find("active")->value));
  EXPECT_FALSE(Read(ui, LUX_UI_SECTION_THEME_PALETTE).empty());
  ASSERT_EQ(lux_ui_destroy(ui), LUX_STATUS_OK);
  SetApp("ui.layout.tv", "");
  const lux_ui_handle drawing = CreateDrawingUi(LUX_UI_LAYOUT_TV);
  Take(drawing);
  EXPECT_NE(Read(drawing, LUX_UI_SECTION_CONTROLS), controls);
  EXPECT_NE(Read(drawing, LUX_UI_SECTION_FOCUS), focus);
}

TEST_F(CApiUiThemeTest, AnAttachedThemeMovesNoControlOfARendererThatDrawsNone) {
  const lux_ui_handle ui = CreateUi(LUX_UI_LAYOUT_TV);
  Take(ui);
  const std::string controls = Read(ui, LUX_UI_SECTION_CONTROLS);
  SetApp("ui.layout.tv", "nowhere");
  Attach(ui);
  SetApp("ui.layout.tv", "edge");
  Take(ui);
  EXPECT_EQ(Read(ui, LUX_UI_SECTION_CONTROLS), controls);
  EXPECT_FALSE(std::get<bool>(
      Parsed(Read(ui, LUX_UI_SECTION_LAYOUT)).Find("active")->value));
  const Json palette = Parsed(Read(ui, LUX_UI_SECTION_THEME_PALETTE));
  EXPECT_NE(StringOf(palette.Find("theme")), "cat.lux.theme.classic");
}

TEST_F(CApiUiThemeTest, AConfigurationThatEndsBeforeTheLayoutFlagDrawsNone) {
  lux_ui_config config{};
  config.struct_size = offsetof(lux_ui_config, draws_theme_layout);
  config.draws_theme_layout = 7;
  lux_ui_handle ui = 0;
  ASSERT_EQ(lux_ui_create(player_handle_, &config, &ui), LUX_STATUS_OK);
  Take(ui);
  EXPECT_FALSE(std::get<bool>(
      Parsed(Read(ui, LUX_UI_SECTION_LAYOUT)).Find("active")->value));
}

TEST_F(CApiUiThemeTest, AnUnknownLayoutFlagRefusesTheUi) {
  lux_ui_config config{};
  config.struct_size = sizeof(config);
  config.draws_theme_layout = 2;
  lux_ui_handle ui = 9;
  EXPECT_EQ(lux_ui_create(player_handle_, &config, &ui),
            LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(ui, 0U);
}

TEST_F(CApiUiThemeTest, AnAttachedThemeLaysOutTheClassOfTheUi) {
  const lux_ui_handle desktop = CreateDrawingUi(LUX_UI_LAYOUT_DESKTOP);
  Attach(desktop);
  Take(desktop);
  const Json layout = Parsed(Read(desktop, LUX_UI_SECTION_LAYOUT));
  EXPECT_TRUE(std::get<bool>(layout.Find("active")->value));
  EXPECT_EQ(StringOf(layout.Find("name")), "edge");
  const auto& regions = std::get<Json::Array>(layout.Find("regions")->value);
  ASSERT_FALSE(regions.empty());
  EXPECT_FALSE(
      std::get<Json::Array>(regions.front().Find("rows")->value).empty());
  ASSERT_EQ(lux_ui_destroy(desktop), LUX_STATUS_OK);
  const lux_ui_handle mobile = CreateDrawingUi(LUX_UI_LAYOUT_MOBILE);
  Attach(mobile);
  Take(mobile);
  EXPECT_EQ(LayoutName(mobile), "hybrid");
  EXPECT_EQ(ContextOf(mobile, "density"), "phone");
}

TEST_F(CApiUiThemeTest, TheLayoutSettingSwitchesTheLayoutLive) {
  const lux_ui_handle ui = CreateDrawingUi(LUX_UI_LAYOUT_MOBILE);
  Attach(ui);
  Take(ui);
  SetApp("ui.layout.mobile", "edge");
  const lux_ui_frame switched = Take(ui);
  EXPECT_NE(switched.changed_sections & Bit(LUX_UI_SECTION_LAYOUT), 0U);
  EXPECT_EQ(LayoutName(ui), "edge");
  SetApp("ui.layout.mobile", "nowhere");
  EXPECT_EQ(Take(ui).changed_sections & Bit(LUX_UI_SECTION_LAYOUT), 0U);
  EXPECT_EQ(LayoutName(ui), "edge");
  SetApp("ui.layout.mobile", "");
  Take(ui);
  EXPECT_EQ(LayoutName(ui), "hybrid");
}

TEST_F(CApiUiThemeTest, ALayoutThatDoesNotServeTheClassRefusesTheTheme) {
  SetApp("ui.layout.desktop", "hybrid");
  const lux_ui_handle ui = CreateDrawingUi();
  EXPECT_EQ(umbra::c_api::internal::AttachUiTheme(ui, MakeFeed()),
            LUX_STATUS_UNSUPPORTED);
  EXPECT_EQ(Take(ui).changed_sections, kEverySection);
}

TEST_F(CApiUiThemeTest, ReportedContextsSelectTheOverlays) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  lux_ui_contexts contexts = Contexts();
  contexts.scheme = LUX_UI_SCHEME_LIGHT;
  contexts.contrast = LUX_UI_CONTRAST_HIGH;
  contexts.density = LUX_UI_DENSITY_TABLET;
  contexts.motion = LUX_UI_MOTION_REDUCED;
  contexts.dynamic_range = LUX_UI_DYNAMIC_RANGE_HDR;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  const lux_ui_frame frame = Take(ui);
  EXPECT_NE(frame.changed_sections & Bit(LUX_UI_SECTION_THEME_PALETTE), 0U);
  EXPECT_EQ(ContextOf(ui, "scheme"), "light");
  EXPECT_EQ(ContextOf(ui, "contrast"), "high");
  EXPECT_EQ(ContextOf(ui, "density"), "tablet");
  EXPECT_EQ(ContextOf(ui, "motion"), "reduced");
  EXPECT_EQ(ContextOf(ui, "dynamic_range"), "hdr");
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  EXPECT_EQ(Take(ui).changed_sections, 0U);
  ASSERT_EQ(lux_ui_report_gamut(ui, LUX_UI_GAMUT_DISPLAY_P3), LUX_STATUS_OK);
  Take(ui);
  EXPECT_EQ(ContextOf(ui, "scheme"), "light");
}

TEST_F(CApiUiThemeTest, ContextsReportedBeforeTheThemeApplyWhenItAttaches) {
  const lux_ui_handle ui = CreateUi();
  lux_ui_contexts contexts = Contexts();
  contexts.scheme = LUX_UI_SCHEME_LIGHT;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  Attach(ui);
  Take(ui);
  EXPECT_EQ(ContextOf(ui, "scheme"), "light");
}

TEST_F(CApiUiThemeTest, ASchemeTheThemeLacksFallsBackToItsDefaultScheme) {
  const lux_ui_handle ui = CreateUi();
  std::unique_ptr<umbra::theme::ThemeFeed> feed =
      MakeFeed("\"schemes\": [\n    \"dark\",\n    \"light\"\n  ]",
               R"("schemes": ["dark"])");
  ASSERT_NE(feed, nullptr);
  ASSERT_EQ(umbra::c_api::internal::AttachUiTheme(ui, std::move(feed)),
            LUX_STATUS_OK);
  lux_ui_contexts contexts = Contexts();
  contexts.scheme = LUX_UI_SCHEME_LIGHT;
  contexts.contrast = LUX_UI_CONTRAST_HIGH;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  Take(ui);
  EXPECT_EQ(ContextOf(ui, "scheme"), "dark");
  EXPECT_EQ(ContextOf(ui, "contrast"), "high");
}

TEST_F(CApiUiThemeTest, TheMotionSettingOverridesTheReportedMotion) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  SetApp("ui.motion.reduce", "always");
  EXPECT_NE(Take(ui).changed_sections & Bit(LUX_UI_SECTION_THEME_PALETTE), 0U);
  EXPECT_EQ(ContextOf(ui, "motion"), "reduced");
  lux_ui_contexts contexts = Contexts();
  contexts.motion = LUX_UI_MOTION_REDUCED;
  ASSERT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_OK);
  SetApp("ui.motion.reduce", "never");
  Take(ui);
  EXPECT_EQ(ContextOf(ui, "motion"), "full");
  SetApp("ui.motion.reduce", "platform");
  Take(ui);
  EXPECT_EQ(ContextOf(ui, "motion"), "reduced");
}

TEST_F(CApiUiThemeTest, ASettingThatChangesOnlyTheThemeWakesTheRenderer) {
  const lux_ui_handle ui = CreateUi();
  Attach(ui);
  Take(ui);
  const int before = notifications_;
  SetApp("ui.motion.reduce", "always");
  EXPECT_GT(notifications_, before);
}

TEST_F(CApiUiThemeTest, ContextsAreValidated) {
  const lux_ui_handle ui = CreateUi();
  EXPECT_EQ(lux_ui_report_contexts(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
  const lux_ui_contexts valid = Contexts();
  EXPECT_EQ(lux_ui_report_contexts(0, &valid), LUX_STATUS_INVALID_HANDLE);
  lux_ui_contexts contexts = valid;
  contexts.struct_size = sizeof(contexts) - 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
  contexts = valid;
  contexts.scheme = LUX_UI_SCHEME_LIGHT + 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
  contexts = valid;
  contexts.contrast = LUX_UI_CONTRAST_HIGH + 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
  contexts = valid;
  contexts.density = LUX_UI_DENSITY_TV + 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
  contexts = valid;
  contexts.motion = LUX_UI_MOTION_REDUCED + 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
  contexts = valid;
  contexts.dynamic_range = LUX_UI_DYNAMIC_RANGE_HDR + 1U;
  EXPECT_EQ(lux_ui_report_contexts(ui, &contexts), LUX_STATUS_INVALID_ARGUMENT);
}

TEST_F(CApiUiTest, APureCConsumerDrivesTheUi) {
  EXPECT_EQ(RunCUiConsumer(player_handle_), 0);
}

}
