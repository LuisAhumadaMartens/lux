#include <SDL3/SDL_stdinc.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <variant>

#include "antumbra/apps/lux-cli/task_queue.h"
#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/draw_list.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/interface/media_time.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/text_track.h"

namespace lux::desktop_ui {
namespace {

constexpr std::size_t kDurationSeconds = 6;
constexpr double kBoundaryMargin = 0.15;

TEST(DashStppWindowConformance, PlaysAuthoredCaptionsAtTheirMediaTimes) {
  const char* const source = SDL_getenv("LUX_DASH_STPP_TEST_URL");
  if (source == nullptr) {
    GTEST_SKIP() << "Run through the DASH stpp conformance test";
  }

  cli::TaskQueue queue;
  umbra::player::PlayerOptions options;
  options.post_task = [&queue](std::function<void()> task,
                               std::chrono::microseconds delay) {
    queue.Post(std::move(task), delay);
  };
  options.runs_on_sequence = [&queue] { return queue.RunsOnCurrentSequence(); };
  auto player = umbra::player::Player::Create(std::move(options));
  ASSERT_NE(player, nullptr);
  ASSERT_FALSE(
      player->settings().Set("decode.prefer_hardware", std::string("never")));
  ASSERT_FALSE(player->settings().SetUser("text.enabled", true));
  ASSERT_FALSE(
      player->settings().SetUser("text.text_colour", std::string("#00FF80")));
  queue.RunReady();
  auto window = DesktopWindow::Create(*player);
  ASSERT_NE(window, nullptr);
  const auto port = umbra::player::internal::PlayerAccess::GetPort(*player);
  ASSERT_NE(port, nullptr);
  const auto* control = penumbra::desktop::GetDesktopWindowControl(*port);
  ASSERT_NE(control, nullptr);

  std::array<bool, kDurationSeconds> caption_seen{};
  bool started = false;
  player->set_src(source);
  using Clock = std::chrono::steady_clock;
  const auto deadline = Clock::now() + std::chrono::seconds(25);
  while (!player->ended() && Clock::now() < deadline) {
    queue.RunReady();
    player->DispatchEvents();
    const auto error = player->error();
    ASSERT_FALSE(error.has_value()) << error->message();
    const auto track = player->text_tracks().item(0);
    if (!started && track != nullptr &&
        track->cues().size() == kDurationSeconds) {
      started = true;
      track->set_mode(umbra::player::TextTrackMode::kShowing);
      player->Play([](const auto&) {});
    }

    const double before = player->current_time();
    const auto previous = control->GetPresenterStatistics();
    ASSERT_TRUE(window->PumpEvents());
    static_cast<void>(window->RenderFrame());
    const double after = player->current_time();
    if (before < 0 || after >= static_cast<double>(kDurationSeconds) ||
        before > after || std::floor(before) != std::floor(after)) {
      continue;
    }
    const auto second = static_cast<std::size_t>(before);
    const auto start = static_cast<double>(second);
    if (caption_seen.at(second) || before < start + kBoundaryMargin ||
        after > start + 1 - kBoundaryMargin) {
      continue;
    }
    const auto statistics = control->GetPresenterStatistics();
    if (!statistics.has_value() || !previous.has_value() ||
        statistics->stats.submitted_refreshes <=
            previous->stats.submitted_refreshes) {
      continue;
    }
    const auto presented = statistics->stats.last_presented_media_time;
    const auto cue_second = static_cast<std::int64_t>(second);
    if (!presented.is_finite() ||
        presented < penumbra::MediaTime::FromSeconds(cue_second) ||
        presented >= penumbra::MediaTime::FromSeconds(cue_second + 1)) {
      continue;
    }

    SCOPED_TRACE(after);
    ASSERT_NE(track, nullptr);
    const auto cues = track->active_cues();
    ASSERT_EQ(cues.size(), 1U);
    EXPECT_DOUBLE_EQ(cues.front().start_time, start);
    EXPECT_DOUBLE_EQ(cues.front().end_time, start + 1);
    ASSERT_EQ(cues.front().runs.size(), 1U);
    EXPECT_EQ(cues.front().runs.front().text,
              "eng : 00:00:0" + std::to_string(second) + ".000");
    const auto* draw = internal::DesktopWindowAccess::DrawCommands(*window);
    ASSERT_NE(draw, nullptr);
    EXPECT_TRUE(std::ranges::any_of(draw->Commands(), [](const auto& command) {
      const auto* glyph = std::get_if<GlyphCommand>(&command);
      return glyph != nullptr && glyph->color.red == 0 &&
             glyph->color.green == 1 && glyph->color.blue == 128.0F / 255.0F;
    }));
    caption_seen.at(second) = true;
  }

  const auto track = player->text_tracks().item(0);
  EXPECT_TRUE(player->ended())
      << "Media time " << player->current_time() << ", playback started "
      << started << ", text cues "
      << (track == nullptr ? 0 : track->cues().size());
  for (std::size_t second = 0; second < caption_seen.size(); ++second) {
    EXPECT_TRUE(caption_seen.at(second))
        << "Missing rendered caption at " << second << " seconds";
  }
}

}
}
