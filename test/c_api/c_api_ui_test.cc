#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "c_api_test_support.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/testing.h"
#include "umbra/c_api/ui_testing.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/store.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"

extern "C" int RunCUiConsumer(lux_handle player);

namespace {

constexpr uint32_t kAllSections = (1U << LUX_UI_SECTION_COUNT) - 1U;
constexpr std::string_view kUrl = "https://example.test/a.mp4";

uint32_t Bit(uint32_t section) { return 1U << section; }

uint64_t Version(const lux_ui_frame& frame, uint32_t section) {
  const std::span<const uint64_t, LUX_UI_SECTION_COUNT> versions(
      frame.section_versions);
  return versions[section];
}

penumbra::StreamConfig VideoStreamConfig() {
  penumbra::StreamConfig stream;
  stream.info.track_id = 7;
  stream.info.codec = penumbra::CodecId::kH264;
  stream.info.codec_string = "avc1.64001f";
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = 640;
  video.coded_height = 360;
  video.display_width = 640;
  video.display_height = 360;
  stream.info.format = video;
  return stream;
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
  config.struct_size = sizeof(config) - 1U;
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
  lux_ui_frame small{};
  small.struct_size = sizeof(small) - 1U;
  EXPECT_EQ(lux_ui_take_frame(ui, &small), LUX_STATUS_INVALID_ARGUMENT);
  EXPECT_EQ(lux_ui_take_frame(ui, nullptr), LUX_STATUS_INVALID_ARGUMENT);
  const lux_ui_frame first = Take(ui);
  EXPECT_EQ(first.changed_sections, kAllSections);
  for (uint32_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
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
  for (uint32_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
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
  for (uint32_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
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
      Intent(LUX_UI_INTENT_TOGGLE_CAPTIONS + 1U),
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
      Intent(LUX_UI_INTENT_SET_VOLUME, 0, nan)};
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
  for (uint32_t section = 0; section < LUX_UI_SECTION_COUNT; ++section) {
    EXPECT_EQ(Version(after, section), Version(before, section));
  }
  uint8_t muted = 1;
  ASSERT_EQ(lux_player_get_muted(player_handle_, &muted), LUX_STATUS_OK);
  EXPECT_EQ(muted, 0);
}

TEST_F(CApiUiTest, EveryIntentKindIsAccepted) {
  const lux_ui_handle ui = CreateUi();
  SetSource();
  for (uint32_t kind = 0; kind <= LUX_UI_INTENT_TOGGLE_CAPTIONS; ++kind) {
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

TEST_F(CApiUiTest, APureCConsumerDrivesTheUi) {
  EXPECT_EQ(RunCUiConsumer(player_handle_), 0);
}

}
