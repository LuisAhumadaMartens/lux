#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "absl/time/time.h"
#include "element_harness.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"

namespace umbra::player::conformance {
namespace {

using AdModelConformance = ElementHarness;
using Names = std::vector<std::string>;

constexpr double kNoBreakTime = std::numeric_limits<double>::quiet_NaN();
constexpr double kPostRoll = std::numeric_limits<double>::infinity();

struct StitchedPoint {
  int64_t presentation_seconds;
  double content_time;
  std::optional<std::string> ad_break;
  double ad_break_time;
};

std::vector<StitchedAdBreak> StitchedBreaks() {
  return {{.id = "pre", .start = 0.0, .duration = 10.0},
          {.id = "mid", .start = 30.0, .duration = 15.0}};
}

std::vector<ServerGuidedAdBreak> ServerGuidedBreaks() {
  return {{.id = "pre",
           .content_start = 0.0,
           .duration = 10.0,
           .resume_offset = 0.0},
          {.id = "mid",
           .content_start = 20.0,
           .duration = 15.0,
           .resume_offset = 0.0}};
}

std::vector<ClientSideAdBreak> ClientSideBreaks() {
  return {{.id = "pre", .content_start = 0.0},
          {.id = "mid", .content_start = 20.0},
          {.id = "post", .content_start = kPostRoll}};
}

bool HasAny(const Names& names, const Names& unwanted) {
  for (const std::string& name : names) {
    for (const std::string& event : unwanted) {
      if (name == event) {
        return true;
      }
    }
  }
  return false;
}

void ExpectAdBreakTime(double actual, double expected) {
  if (std::isnan(expected)) {
    EXPECT_TRUE(std::isnan(actual));
  } else {
    EXPECT_DOUBLE_EQ(actual, expected);
  }
}

TEST_F(AdModelConformance, StitchedBreaksPlayThroughOnThePresentationTimeline) {
  ReachPlaying(60000);
  Do([this] { EXPECT_TRUE(player_->SetStitchedAdBreaks(StitchedBreaks())); });
  EXPECT_EQ(Pull(), Names{});
  const std::vector<StitchedPoint> points = {
      {.presentation_seconds = 5,
       .content_time = 0.0,
       .ad_break = "pre",
       .ad_break_time = 5.0},
      {.presentation_seconds = 12,
       .content_time = 2.0,
       .ad_break = std::nullopt,
       .ad_break_time = kNoBreakTime},
      {.presentation_seconds = 35,
       .content_time = 20.0,
       .ad_break = "mid",
       .ad_break_time = 5.0},
      {.presentation_seconds = 50,
       .content_time = 25.0,
       .ad_break = std::nullopt,
       .ad_break_time = kNoBreakTime},
  };
  for (const StitchedPoint& point : points) {
    SCOPED_TRACE(point.presentation_seconds);
    Do([this, &point] {
      Fake()->SetMediaTime(
          penumbra::MediaTime::FromSeconds(point.presentation_seconds));
    });
    env_.FastForwardBy(absl::Milliseconds(250));
    const std::vector<ObservedEvent> events = PullEvents();
    const Names names = NamesOf(events);
    EXPECT_FALSE(HasAny(names, {"seeking", "seeked", "waiting", "pause",
                                "durationchange", "emptied", "ended"}));
    const auto update =
        std::ranges::find(events.rbegin(), events.rend(),
                          std::string("timeupdate"), &ObservedEvent::name);
    ASSERT_NE(update, events.rend());
    EXPECT_DOUBLE_EQ(update->state.current_time,
                     static_cast<double>(point.presentation_seconds));
    EXPECT_DOUBLE_EQ(update->state.duration, 60.0);
    Do([this, &point] {
      EXPECT_DOUBLE_EQ(player_->current_time(),
                       static_cast<double>(point.presentation_seconds));
      EXPECT_DOUBLE_EQ(player_->content_time(), point.content_time);
      EXPECT_DOUBLE_EQ(player_->duration(), 60.0);
      const std::optional<AdBreakInfo> current = player_->current_ad_break();
      EXPECT_EQ(current.has_value(), point.ad_break.has_value());
      if (current.has_value() && point.ad_break.has_value()) {
        EXPECT_EQ(current->id, *point.ad_break);
      }
      ExpectAdBreakTime(player_->current_ad_break_time(), point.ad_break_time);
    });
  }
}

TEST_F(AdModelConformance, SeekingIntoAStitchedBreakUsesPresentationTime) {
  ReachPlaying(60000);
  Do([this] { EXPECT_TRUE(player_->SetStitchedAdBreaks(StitchedBreaks())); });
  Pull();
  source_->Hold();
  Do([this] { EXPECT_TRUE(player_->set_current_time(40.0)); });
  const std::vector<ObservedEvent> started = PullEvents();
  ASSERT_FALSE(started.empty());
  EXPECT_EQ(started.front().name, "seeking");
  EXPECT_DOUBLE_EQ(started.front().state.current_time, 40.0);
  Do([this] {
    EXPECT_DOUBLE_EQ(player_->current_time(), 40.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 20.0);
    const std::optional<AdBreakInfo> current = player_->current_ad_break();
    ASSERT_TRUE(current.has_value());
    EXPECT_EQ(current->id, "mid");
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 10.0);
  });
  CompleteSeek();
  const std::vector<ObservedEvent> finished = PullEvents();
  const Names names = NamesOf(finished);
  EXPECT_TRUE(HasAny(names, {"seeked"}));
  EXPECT_FALSE(HasAny(names, {"durationchange", "emptied"}));
  for (const ObservedEvent& event : finished) {
    if (event.name == "seeked") {
      EXPECT_DOUBLE_EQ(event.state.current_time, 40.0);
      EXPECT_DOUBLE_EQ(event.state.duration, 60.0);
    }
  }
  Do([this] {
    EXPECT_DOUBLE_EQ(player_->content_time(), 20.0);
    EXPECT_DOUBLE_EQ(player_->duration(), 60.0);
  });
}

TEST_F(AdModelConformance, ServerGuidedBreaksHoldCurrentTimeOnTheContent) {
  ReachPlaying(60000);
  Pull();
  Do([this] {
    EXPECT_TRUE(player_->SetServerGuidedAdBreaks(ServerGuidedBreaks()));
  });
  const std::vector<ObservedEvent> set = PullEvents();
  const auto change = std::ranges::find(set, std::string("durationchange"),
                                        &ObservedEvent::name);
  ASSERT_NE(change, set.end());
  EXPECT_DOUBLE_EQ(change->state.duration, 35.0);
  const std::vector<StitchedPoint> points = {
      {.presentation_seconds = 5,
       .content_time = 0.0,
       .ad_break = "pre",
       .ad_break_time = 5.0},
      {.presentation_seconds = 12,
       .content_time = 2.0,
       .ad_break = std::nullopt,
       .ad_break_time = kNoBreakTime},
      {.presentation_seconds = 35,
       .content_time = 20.0,
       .ad_break = "mid",
       .ad_break_time = 5.0},
      {.presentation_seconds = 50,
       .content_time = 25.0,
       .ad_break = std::nullopt,
       .ad_break_time = kNoBreakTime},
  };
  for (const StitchedPoint& point : points) {
    SCOPED_TRACE(point.presentation_seconds);
    Do([this, &point] {
      Fake()->SetMediaTime(
          penumbra::MediaTime::FromSeconds(point.presentation_seconds));
    });
    env_.FastForwardBy(absl::Milliseconds(250));
    const std::vector<ObservedEvent> events = PullEvents();
    const Names names = NamesOf(events);
    EXPECT_FALSE(HasAny(names, {"seeking", "seeked", "waiting", "pause",
                                "durationchange", "emptied", "ended"}));
    const auto update =
        std::ranges::find(events.rbegin(), events.rend(),
                          std::string("timeupdate"), &ObservedEvent::name);
    ASSERT_NE(update, events.rend());
    EXPECT_DOUBLE_EQ(update->state.current_time, point.content_time);
    EXPECT_DOUBLE_EQ(update->state.duration, 35.0);
    Do([this, &point] {
      EXPECT_DOUBLE_EQ(player_->current_time(), point.content_time);
      EXPECT_DOUBLE_EQ(player_->content_time(), point.content_time);
      EXPECT_DOUBLE_EQ(player_->duration(), 35.0);
      const std::optional<AdBreakInfo> current = player_->current_ad_break();
      EXPECT_EQ(current.has_value(), point.ad_break.has_value());
      if (current.has_value() && point.ad_break.has_value()) {
        EXPECT_EQ(current->id, *point.ad_break);
      }
      ExpectAdBreakTime(player_->current_ad_break_time(), point.ad_break_time);
    });
  }
}

TEST_F(AdModelConformance, SeekingWithServerGuidedBreaksUsesContentTime) {
  ReachPlaying(60000);
  Do([this] {
    EXPECT_TRUE(player_->SetServerGuidedAdBreaks(ServerGuidedBreaks()));
  });
  Pull();
  source_->Hold();
  Do([this] { EXPECT_TRUE(player_->set_current_time(25.0)); });
  const std::vector<ObservedEvent> started = PullEvents();
  ASSERT_FALSE(started.empty());
  EXPECT_EQ(started.front().name, "seeking");
  EXPECT_DOUBLE_EQ(started.front().state.current_time, 25.0);
  Do([this] {
    EXPECT_DOUBLE_EQ(player_->current_time(), 25.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 25.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());
  });
  CompleteSeek();
  const std::vector<ObservedEvent> finished = PullEvents();
  const Names names = NamesOf(finished);
  EXPECT_TRUE(HasAny(names, {"seeked"}));
  EXPECT_FALSE(HasAny(names, {"durationchange", "emptied"}));
  for (const ObservedEvent& event : finished) {
    if (event.name == "seeked") {
      EXPECT_DOUBLE_EQ(event.state.current_time, 25.0);
      EXPECT_DOUBLE_EQ(event.state.duration, 35.0);
    }
  }
}

TEST_F(AdModelConformance, ClientSideBreaksLeaveTheContentClockAlone) {
  ReachPlaying(60000);
  Pull();
  Do([this] {
    EXPECT_TRUE(player_->SetClientSideAdBreaks(ClientSideBreaks()));
    EXPECT_EQ(player_->ad_breaks().size(), 3U);
    EXPECT_DOUBLE_EQ(player_->duration(), 60.0);
  });
  EXPECT_FALSE(HasAny(NamesOf(PullEvents()), {"durationchange"}));
  Do([this] { Fake()->SetMediaTime(penumbra::MediaTime::FromSeconds(20)); });
  env_.FastForwardBy(absl::Milliseconds(250));
  Pull();
  Do([this] { player_->Pause(); });
  const Names paused = NamesOf(PullEvents());
  EXPECT_TRUE(HasAny(paused, {"pause"}));
  for (const double offset : {0.0, 4.0, 9.5}) {
    SCOPED_TRACE(offset);
    Do([this, offset] {
      EXPECT_TRUE(player_->ReportClientSideAdBreak("mid", offset));
    });
    env_.FastForwardBy(absl::Milliseconds(250));
    const Names names = NamesOf(PullEvents());
    EXPECT_FALSE(
        HasAny(names, {"seeking", "seeked", "waiting", "play", "playing",
                       "durationchange", "emptied", "ended"}));
    Do([this, offset] {
      EXPECT_DOUBLE_EQ(player_->current_time(), 20.0);
      EXPECT_DOUBLE_EQ(player_->content_time(), 20.0);
      EXPECT_DOUBLE_EQ(player_->duration(), 60.0);
      const std::optional<AdBreakInfo> current = player_->current_ad_break();
      ASSERT_TRUE(current.has_value());
      EXPECT_EQ(current->id, "mid");
      EXPECT_DOUBLE_EQ(current->content_start, 20.0);
      EXPECT_DOUBLE_EQ(current->content_resume, 20.0);
      ExpectAdBreakTime(player_->current_ad_break_time(), offset);
    });
  }
  Do([this] { player_->EndClientSideAdBreak(); });
  PlayWithMarkers();
  PortState(penumbra::PlayerState::kPresenting);
  EXPECT_TRUE(HasAny(NamesOf(PullEvents()), {"play"}));
  Do([this] { Fake()->SetMediaTime(penumbra::MediaTime::FromSeconds(30)); });
  env_.FastForwardBy(absl::Milliseconds(250));
  const std::vector<ObservedEvent> resumed = PullEvents();
  const auto update =
      std::ranges::find(resumed.rbegin(), resumed.rend(),
                        std::string("timeupdate"), &ObservedEvent::name);
  ASSERT_NE(update, resumed.rend());
  EXPECT_DOUBLE_EQ(update->state.current_time, 30.0);
  EXPECT_DOUBLE_EQ(update->state.duration, 60.0);
  Do([this] {
    EXPECT_DOUBLE_EQ(player_->content_time(), 30.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());
    ExpectAdBreakTime(player_->current_ad_break_time(), kNoBreakTime);
  });
}

}
}
