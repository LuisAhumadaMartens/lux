#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "c_api_test_support.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/testing.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/store.h"

namespace {

bool Has(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

class CApiCaptionTest : public ::testing::Test {
 protected:
  void SetUp() override {
    umbra::c_api::testing::SetPlayerCreator([this](umbra::player::PlayerOptions
                                                       options) {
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
    lux_player_config config{};
    config.struct_size = sizeof(config);
    ASSERT_EQ(lux_player_create(&config, &handle_), LUX_STATUS_OK);
  }

  void TearDown() override {
    if (handle_ != 0) {
      EXPECT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
    }
    umbra::c_api::testing::SetPlayerCreator({});
  }

  static lux_caption_frame NewFrame() {
    lux_caption_frame frame{};
    frame.struct_size = sizeof(frame);
    return frame;
  }

  [[nodiscard]] lux_caption_frame Take() const {
    lux_caption_frame frame = NewFrame();
    EXPECT_EQ(lux_player_take_caption_frame(handle_, &frame), LUX_STATUS_OK);
    return frame;
  }

  [[nodiscard]] std::string Read() const {
    size_t size = 0;
    EXPECT_EQ(lux_player_read_caption_frame(handle_, nullptr, &size),
              LUX_STATUS_BUFFER_TOO_SMALL);
    std::string text(size, '\0');
    EXPECT_EQ(lux_player_read_caption_frame(handle_, text.data(), &size),
              LUX_STATUS_OK);
    EXPECT_EQ(size, text.size());
    return text;
  }

  [[nodiscard]] std::shared_ptr<umbra::player::TextTrack> AddShowingTrack(
      std::string_view text) const {
    auto track = std::make_shared<umbra::player::TextTrack>(
        umbra::player::TextTrackKind::kCaptions, "", "", 1U << 20U);
    track->set_mode(umbra::player::TextTrackMode::kShowing);
    umbra::player::TextCue cue;
    cue.start_time = 0;
    cue.end_time = 10;
    umbra::player::StyledTextRun run;
    run.text = std::string(text);
    cue.runs.push_back(std::move(run));
    EXPECT_TRUE(track->AddCue(std::move(cue)));
    track->Update(1.0);
    player_->text_tracks().Add(track);
    return track;
  }

  std::vector<std::shared_ptr<penumbra::test::FakePort>> ports_;
  umbra::player::Player* player_ = nullptr;
  lux_handle handle_ = 0;
  std::shared_ptr<umbra::pipeline::test::SourceControl> source_ =
      std::make_shared<umbra::pipeline::test::SourceControl>();
};

TEST_F(CApiCaptionTest, ReadingBeforeTheFirstTakeIsInvalid) {
  size_t size = 0;
  EXPECT_EQ(lux_player_read_caption_frame(handle_, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
}

TEST_F(CApiCaptionTest, TakeValidatesItsArguments) {
  lux_caption_frame frame = NewFrame();
  EXPECT_EQ(lux_player_take_caption_frame(0, &frame),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_take_caption_frame(handle_, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  frame.struct_size = sizeof(frame) - 1U;
  EXPECT_EQ(lux_player_take_caption_frame(handle_, &frame),
            LUX_STATUS_INVALID_ARGUMENT);
  size_t size = 0;
  EXPECT_EQ(lux_player_read_caption_frame(0, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
  EXPECT_EQ(lux_player_read_caption_frame(handle_, nullptr, nullptr),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 4;
  char byte = 0;
  static_cast<void>(Take());
  EXPECT_EQ(lux_player_read_caption_frame(handle_, nullptr, &size),
            LUX_STATUS_INVALID_ARGUMENT);
  size = 0;
  EXPECT_EQ(lux_player_read_caption_frame(handle_, &byte, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_GT(size, 0U);
}

TEST_F(CApiCaptionTest, AFrameWithNothingShowingIsEmpty) {
  const lux_caption_frame frame = Take();
  EXPECT_EQ(frame.version, 1U);
  EXPECT_EQ(frame.changed, 1U);
  EXPECT_EQ(frame.showing, 0U);
  EXPECT_EQ(frame.cue_count, 0U);
  EXPECT_TRUE(Has(Read(), R"("cues":[])"));
}

TEST_F(CApiCaptionTest, ACueChangesTheVersionOnce) {
  static_cast<void>(Take());
  const auto track = AddShowingTrack("Hello");
  const lux_caption_frame shown = Take();
  EXPECT_EQ(shown.version, 2U);
  EXPECT_EQ(shown.changed, 1U);
  EXPECT_EQ(shown.showing, 1U);
  EXPECT_EQ(shown.cue_count, 1U);
  const std::string json = Read();
  EXPECT_TRUE(Has(json, R"("version":2)"));
  EXPECT_TRUE(Has(json, "Hello"));
  const lux_caption_frame again = Take();
  EXPECT_EQ(again.version, 2U);
  EXPECT_EQ(again.changed, 0U);
  EXPECT_EQ(Read(), json);
  track->set_mode(umbra::player::TextTrackMode::kHidden);
  const lux_caption_frame hidden = Take();
  EXPECT_EQ(hidden.version, 3U);
  EXPECT_EQ(hidden.showing, 0U);
  EXPECT_EQ(hidden.cue_count, 0U);
}

TEST_F(CApiCaptionTest, ThePinnedDocumentIsStableUntilTheNextTake) {
  const auto track = AddShowingTrack("One");
  static_cast<void>(Take());
  const std::string first = Read();
  track->set_mode(umbra::player::TextTrackMode::kHidden);
  EXPECT_EQ(Read(), first);
  static_cast<void>(Take());
  EXPECT_NE(Read(), first);
}

TEST_F(CApiCaptionTest, ASettingChangeReachesThePreferences) {
  static_cast<void>(Take());
  ASSERT_EQ(lux_settings_set(handle_, "text.font_size_percent", 22, "150", 3),
            LUX_STATUS_OK);
  const lux_caption_frame frame = Take();
  EXPECT_EQ(frame.changed, 1U);
  EXPECT_TRUE(Has(Read(), R"("font_size_scale":1.5)"));
}

TEST_F(CApiCaptionTest, TheSizeProtocolMatchesTheSections) {
  static_cast<void>(Take());
  size_t size = 0;
  ASSERT_EQ(lux_player_read_caption_frame(handle_, nullptr, &size),
            LUX_STATUS_BUFFER_TOO_SMALL);
  std::string text(size - 1U, '\0');
  size_t capacity = text.size();
  EXPECT_EQ(lux_player_read_caption_frame(handle_, text.data(), &capacity),
            LUX_STATUS_BUFFER_TOO_SMALL);
  EXPECT_EQ(capacity, size);
}

TEST_F(CApiCaptionTest, AnOtherThreadIsRefused) {
  lux_status take = LUX_STATUS_OK;
  lux_status read = LUX_STATUS_OK;
  std::thread other([&] {
    lux_caption_frame frame = NewFrame();
    take = lux_player_take_caption_frame(handle_, &frame);
    size_t size = 0;
    read = lux_player_read_caption_frame(handle_, nullptr, &size);
  });
  other.join();
  EXPECT_EQ(take, LUX_STATUS_WRONG_THREAD);
  EXPECT_EQ(read, LUX_STATUS_WRONG_THREAD);
}

TEST_F(CApiCaptionTest, DestroyingThePlayerReleasesItsProjector) {
  static_cast<void>(Take());
  const lux_handle destroyed = handle_;
  EXPECT_EQ(lux_player_destroy(handle_), LUX_STATUS_OK);
  handle_ = 0;
  size_t size = 0;
  EXPECT_EQ(lux_player_read_caption_frame(destroyed, nullptr, &size),
            LUX_STATUS_INVALID_HANDLE);
}

}
