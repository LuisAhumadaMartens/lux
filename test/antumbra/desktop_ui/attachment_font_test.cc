#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_port.h"
#include "golden_image.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/caption_frame.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/text_shaper.h"
#include "offscreen_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "scenarios.h"
#include "ui_rig.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"
#include "umbra/player/caption_fonts.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/text_track.h"

namespace lux::desktop_ui {
namespace {

class FallbackLog final : public umbra::observability::Sink {
 public:
  void Write(const umbra::observability::LogRecord& record) override {
    if (record.category == umbra::observability::Category::kText &&
        record.level == umbra::observability::Level::kWarning &&
        record.message.find("fallback") != std::string::npos) {
      ++count;
    }
  }
  std::atomic<int> count = 0;
};

std::size_t RedPixels(const penumbra::desktop::RgbaImage& image) {
  std::size_t count = 0;
  for (std::size_t i = 0; i + 3 < image.pixels.size(); i += 4) {
    if (image.pixels[i] > 180 && image.pixels[i + 1] < 80 &&
        image.pixels[i + 2] < 80) {
      ++count;
    }
  }
  return count;
}

class AttachmentFontTest : public testing::UiGpuTest {
 protected:
  void OnControl(std::function<void()> task) {
    ASSERT_TRUE(runner_->PostTask(std::move(task)));
    environment_.RunUntilIdle();
  }

  void LoadFixture() {
    const auto bytes = testing::ReadFile(
        std::string(LUX_UI_CAPTION_FIXTURE_DIR) + "/attached_font.mkv");
    ASSERT_TRUE(bytes.has_value());
    auto fake = std::make_unique<penumbra::test::FakePort>(nullptr);
    port_ = fake.get();
    penumbra::test::ByteStreamScript script;
    script.info.size = bytes->size();
    script.info.seekable = true;
    script.info.content_type = "video/x-matroska";
    script.info.final_url = "fake://media/attached_font.mkv";
    script.chunks.push_back({
        .data = penumbra::SharedBytes::Adopt({bytes->begin(), bytes->end()}),
        .arrival_time = absl::ZeroDuration(),
    });
    port_->ByteStreams().SetScript(std::move(script));

    umbra::player::PlayerOptions options;
    options.post_task = [this](std::function<void()> task,
                               std::chrono::microseconds delay) {
      EXPECT_TRUE(
          runner_->PostDelayedTask(std::move(task), absl::FromChrono(delay)));
    };
    options.runs_on_sequence = [this] {
      return runner_->RunsTasksInCurrentSequence();
    };
    OnControl([&] {
      player_ = umbra::player::internal::PlayerAccess::CreateWithPort(
          std::move(options), std::move(fake));
      ASSERT_NE(player_, nullptr);
      player_->set_src("fake://media/attached_font.mkv");
    });
    ASSERT_NE(player_, nullptr);
    while (port_->ByteStreams().Pump() != 0) {
      environment_.RunUntilIdle();
    }
    ASSERT_NE(port_->LatestPlayer(), nullptr);
    OnControl([this] {
      ASSERT_TRUE(port_->LatestPlayer()->RequestData(1, 10).ok());
    });
    while (port_->ByteStreams().Pump() != 0) {
      environment_.RunUntilIdle();
    }
  }

  void ShowAt(double seconds, testing::Rig& rig) {
    OnControl([&] {
      auto track = player_->text_tracks().item(0);
      ASSERT_NE(track, nullptr);
      track->set_mode(umbra::player::TextTrackMode::kShowing);
      track->Update(seconds);
      ASSERT_EQ(track->active_cues().size(), 1U);
      penumbra::CaptionPreferences platform;
      RefreshCaptionFrame(*player_, *port_, *rig.ui, seconds, platform);
    });
  }

  void TearDown() override {
    umbra::observability::SetSink(nullptr);
    OnControl([this] { player_.reset(); });
  }

  umbra::base::TestTaskEnvironment environment_;
  std::shared_ptr<umbra::base::SequencedTaskRunner> runner_ =
      environment_.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl);
  penumbra::test::FakePort* port_ = nullptr;
  std::unique_ptr<umbra::player::Player> player_;
};

TEST(CaptionFontCollectionTest, SelectsAndRasterisesBothOutlineFormats) {
  const auto bytes = testing::ReadFile(LUX_UI_FONT_COLLECTION);
  ASSERT_TRUE(bytes.has_value());
  const CaptionFonts fonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(std::vector{
          penumbra::SharedBytes::Adopt({bytes->begin(), bytes->end()})}));
  const auto* cff = fonts.Match("Lux Test CFF Squares", false, false);
  const auto* truetype = fonts.Match("Lux Test Squares", false, false);
  ASSERT_NE(cff, nullptr);
  ASSERT_NE(truetype, nullptr);
  EXPECT_EQ(fonts.Find(1), cff);
  EXPECT_EQ(fonts.Find(2), truetype);
  for (const auto* face : {cff, truetype}) {
    const auto shaped = face->shaper->Shape("X", TextDirection::kLeftToRight);
    ASSERT_EQ(shaped.glyphs.size(), 1U);
    const auto bitmap =
        face->rasteriser->Rasterise(shaped.glyphs.front().glyph, 20.0F);
    ASSERT_TRUE(bitmap.has_value());
    EXPECT_GT(std::ranges::count(bitmap->pixels, 255), 0);
  }
}

TEST(CaptionFontCollectionTest, KeepsTheSecondFaceWhenTheFirstCannotOpen) {
  auto bytes = testing::ReadFile(LUX_UI_FONT_COLLECTION);
  ASSERT_TRUE(bytes.has_value());
  const auto cff = bytes->find("OTTO");
  ASSERT_NE(cff, std::string::npos);
  bytes->replace(cff, 4, "TEST");
  const CaptionFonts fonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(std::vector{
          penumbra::SharedBytes::Adopt({bytes->begin(), bytes->end()})}));
  EXPECT_EQ(fonts.Match("Lux Test CFF Squares", false, false), nullptr);
  const auto* face = fonts.Match("Lux Test Squares", false, false);
  ASSERT_NE(face, nullptr);
  EXPECT_EQ(fonts.Find(1), face);
  EXPECT_EQ(fonts.Find(2), nullptr);
  const auto fallback = TextShaper::Create(EmbeddedFontData());
  ASSERT_TRUE(fallback.ok());
  const auto shaped = face->Shape("X", TextDirection::kAuto, **fallback);
  ASSERT_EQ(shaped.glyphs.size(), 1U);
  ASSERT_EQ(shaped.glyphs.front().face_id, face->id);
  const auto bitmap =
      face->rasteriser->Rasterise(shaped.glyphs.front().glyph, 20.0F);
  ASSERT_TRUE(bitmap.has_value());
  EXPECT_GT(std::ranges::count(bitmap->pixels, 255), 0);
}

TEST(CaptionFontCollectionTest, ShapesAdjacentMissingClustersTogether) {
  const auto bytes = testing::ReadFile(LUX_UI_FONT_COLLECTION);
  ASSERT_TRUE(bytes.has_value());
  const CaptionFonts fonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(std::vector{
          penumbra::SharedBytes::Adopt({bytes->begin(), bytes->end()})}));
  const auto* face = fonts.Match("Lux Test Squares", false, false);
  ASSERT_NE(face, nullptr);
  const auto fallback = TextShaper::Create(EmbeddedFontData());
  ASSERT_TRUE(fallback.ok());
  for (const auto direction :
       {TextDirection::kLeftToRight, TextDirection::kRightToLeft}) {
    const auto expected = (*fallback)->Shape("AV", direction);
    const auto adjacent = face->Shape("XAVX", direction, **fallback);
    ASSERT_EQ(expected.glyphs.size(), 2U);
    ASSERT_EQ(adjacent.glyphs.size(), 4U);
    EXPECT_EQ(adjacent.glyphs.front().face_id, face->id);
    EXPECT_EQ(adjacent.glyphs.back().face_id, face->id);
    for (std::size_t index = 0; index < expected.glyphs.size(); ++index) {
      const auto& glyph = adjacent.glyphs.at(1 + index);
      EXPECT_EQ(glyph.face_id, 0U);
      EXPECT_EQ(glyph.glyph, expected.glyphs.at(index).glyph);
      EXPECT_EQ(glyph.cluster, 1 + expected.glyphs.at(index).cluster);
      EXPECT_FLOAT_EQ(glyph.x_advance, expected.glyphs.at(index).x_advance);
    }
  }
}

TEST_P(AttachmentFontTest, MatchesLocalisedNamesAndShapesJoinedArabic) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture());
  OnControl([this] {
    const CaptionFonts fonts(
        umbra::player::internal::GetCaptionFonts(*player_));
    const auto* face = fonts.Match("テスト角", false, false);
    ASSERT_NE(face, nullptr);
    EXPECT_EQ(fonts.Match("Lux Test Squares", false, false), face);
    const auto isolated = face->shaper->Shape("ب", TextDirection::kRightToLeft);
    const auto joined = face->shaper->Shape("بب", TextDirection::kRightToLeft);
    ASSERT_EQ(isolated.glyphs.size(), 1U);
    ASSERT_EQ(joined.glyphs.size(), 2U);
    EXPECT_EQ(isolated.glyphs.front().glyph, 2U);
    EXPECT_EQ(joined.glyphs.front().glyph, 4U);
    EXPECT_EQ(joined.glyphs.back().glyph, 3U);
    auto fallback = TextShaper::Create(EmbeddedFontData());
    ASSERT_TRUE(fallback.ok());
    const auto mixed = face->Shape("بYب", TextDirection::kAuto, **fallback);
    ASSERT_EQ(mixed.direction, TextDirection::kRightToLeft);
    ASSERT_EQ(mixed.glyphs.size(), 3U);
    EXPECT_EQ(mixed.glyphs.front().cluster, 3U);
    EXPECT_EQ(mixed.glyphs.at(1).cluster, 2U);
    EXPECT_EQ(mixed.glyphs.at(1).face_id, 0U);
    EXPECT_EQ(mixed.glyphs.back().cluster, 0U);
  });
  auto rig = MakeRig({});
  if (rig == nullptr) {
    return;
  }
  testing::ControlsHidden(rig->harness);
  ASSERT_NO_FATAL_FAILURE(ShowAt(1.875, *rig));
  rig->ui->Frame(rig->harness.NowMicros());
  std::vector<std::uint32_t> attached_glyphs;
  for (const auto& command : rig->ui->GetDrawList().Commands()) {
    const auto* glyph = std::get_if<GlyphCommand>(&command);
    if (glyph != nullptr && glyph->face_id != 0) {
      attached_glyphs.push_back(glyph->glyph);
    }
  }
  EXPECT_EQ(attached_glyphs, (std::vector<std::uint32_t>{4, 3}));
}

TEST_P(AttachmentFontTest, RendersTheAttachedFaceAndLogsTheMissingFamily) {
  ASSERT_NO_FATAL_FAILURE(LoadFixture());
  auto rig = MakeRig({});
  if (rig == nullptr) {
    return;
  }
  testing::ControlsHidden(rig->harness);
  const auto log = std::make_shared<FallbackLog>();
  umbra::observability::SetSink(log);
  ASSERT_NO_FATAL_FAILURE(ShowAt(0.5, *rig));
  const auto square = RedPixels(rig->Render());
  EXPECT_EQ(log->count.load(), 0);
  EXPECT_GT(square, 1000U);
  ASSERT_NO_FATAL_FAILURE(ShowAt(1.5, *rig));
  const auto fallback = RedPixels(rig->Render());
  EXPECT_GT(fallback, 0U);
  EXPECT_LT(fallback, square / 2);
  EXPECT_EQ(log->count.load(), 1);
  OnControl([this] {
    const auto previous = umbra::player::internal::GetCaptionFonts(*player_);
    ASSERT_NE(previous, nullptr);
    ASSERT_EQ(previous->size(), 1U);
    player_->set_src("");
    const auto next = umbra::player::internal::GetCaptionFonts(*player_);
    ASSERT_NE(next, nullptr);
    EXPECT_TRUE(next->empty());
    ASSERT_GE(previous->front().size(), 4U);
    EXPECT_EQ(previous->front().span()[1], 1U);
  });
}

INSTANTIATE_TEST_SUITE_P(
    Presenters, AttachmentFontTest,
    ::testing::ValuesIn(penumbra::desktop::testing::AvailableBackends()),
    [](const ::testing::TestParamInfo<
        penumbra::desktop::testing::PresenterBackend>& info) {
      return penumbra::desktop::testing::BackendName(info.param);
    });

}
}
