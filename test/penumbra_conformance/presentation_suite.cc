#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

constexpr absl::Duration kLimit = absl::Seconds(30);

std::vector<PlayerState> WholePlayer(const std::vector<PlayerEvent>& events,
                                     SeekTicket ticket) {
  std::vector<PlayerState> states;
  for (const PlayerEvent& event : events) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    if (state != nullptr && !state->track_id.has_value() &&
        event.ticket == ticket) {
      states.push_back(state->state);
    }
  }
  return states;
}

size_t CountState(const std::vector<PlayerState>& states, PlayerState wanted) {
  return static_cast<size_t>(std::ranges::count(states, wanted));
}

bool HasState(const std::vector<PlayerState>& states, PlayerState wanted) {
  return CountState(states, wanted) != 0;
}

std::optional<size_t> IndexOf(const std::vector<PlayerState>& states,
                              PlayerState wanted, size_t from = 0) {
  for (size_t i = from; i < states.size(); ++i) {
    if (states[i] == wanted) {
      return i;
    }
  }
  return std::nullopt;
}

bool TrackEnded(const std::vector<PlayerEvent>& events, uint32_t track_id) {
  return std::ranges::any_of(events, [track_id](const PlayerEvent& event) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    return state != nullptr && state->state == PlayerState::kEndOfStream &&
           state->track_id == track_id;
  });
}

PlayerConfig ConfigFor(const PresentationFixture& fixture) {
  PlayerConfig config;
  config.streams = {fixture.video, fixture.audio};
  config.playback_rate = 0;
  config.allow_preroll = true;
  return config;
}

uint32_t VideoId(const PresentationFixture& fixture) {
  return fixture.video.info.track_id;
}

uint32_t AudioId(const PresentationFixture& fixture) {
  return fixture.audio.info.track_id;
}

}

#define LUX_PRESENTATION_FIXTURE(name)                               \
  LUX_PORT_REQUIRE(Capability::kPresentationFixture);                \
  LUX_PORT_REQUIRE_GRANTS();                                         \
  auto name##_result = Harness().LoadPresentationFixture();          \
  ASSERT_TRUE(name##_result.ok()) << name##_result.status();         \
  const PresentationFixture& name = *name##_result;                  \
  ASSERT_GT(name.video_samples.size(), name.video_preroll_samples);  \
  ASSERT_GT(name.audio_samples.size(), name.audio_preroll_samples);  \
  ASSERT_TRUE(name.steppable_clock || Has(Capability::kAsyncGrants)) \
      << "a presentation fixture without a steppable clock needs "   \
         "kAsyncGrants so waits can advance time"

TEST_P(PresentationConformance, ReadyArrivesOnceAfterPrerollAndHoldsTheClock) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  Settle();
  EXPECT_FALSE(
      HasState(WholePlayer(Receiver().Events(), Ticket()), PlayerState::kReady))
      << "ready before the audio stream held its preroll";
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(WaitForEvents([this](const std::vector<PlayerEvent>& events) {
    return HasState(WholePlayer(events, Ticket()), PlayerState::kReady);
  }));
  const std::optional<PlaybackSnapshot> before = Snapshot();
  ASSERT_TRUE(before.has_value());
  Pass(fixture, absl::Seconds(1));
  const std::optional<PlaybackSnapshot> after = Snapshot();
  ASSERT_TRUE(after.has_value());
  const auto states = WholePlayer(Receiver().Events(), Ticket());
  EXPECT_EQ(CountState(states, PlayerState::kReady), 1U);
  EXPECT_FALSE(HasState(states, PlayerState::kPresenting));
  EXPECT_FALSE(HasState(states, PlayerState::kStarved));
  EXPECT_EQ(after->media_time, before->media_time);
}

TEST_P(PresentationConformance, PresentingNeverPrecedesReady) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kPresenting);
      }));
  const auto states = WholePlayer(Receiver().Events(), Ticket());
  const auto ready = IndexOf(states, PlayerState::kReady);
  const auto presenting = IndexOf(states, PlayerState::kPresenting);
  ASSERT_TRUE(ready.has_value());
  ASSERT_TRUE(presenting.has_value());
  EXPECT_LT(*ready, *presenting);
  EXPECT_EQ(CountState(states, PlayerState::kReady), 1U);
  EXPECT_EQ(CountState(states, PlayerState::kPresenting), 1U);
}

TEST_P(PresentationConformance, StarvationIsReportedWhenTheMasterRunsOut) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()), PlayerState::kStarved);
      }));
  const auto states = WholePlayer(Receiver().Events(), Ticket());
  const auto presenting = IndexOf(states, PlayerState::kPresenting);
  const auto starved = IndexOf(states, PlayerState::kStarved);
  ASSERT_TRUE(presenting.has_value());
  ASSERT_TRUE(starved.has_value());
  EXPECT_LT(*presenting, *starved);
  const std::optional<PlaybackSnapshot> held = Snapshot();
  ASSERT_TRUE(held.has_value());
  Pass(fixture, absl::Milliseconds(500));
  const std::optional<PlaybackSnapshot> later = Snapshot();
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->media_time, held->media_time);
  EXPECT_FALSE(HasState(WholePlayer(Receiver().Events(), Ticket()),
                        PlayerState::kEndOfStream));
}

TEST_P(PresentationConformance, ReadyPrecedesPresentingAfterStarvation) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()), PlayerState::kStarved);
      }));
  const size_t seen = WholePlayer(Receiver().Events(), Ticket()).size();
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Elapse(
      fixture, kLimit, [this, seen](const std::vector<PlayerEvent>& events) {
        const auto states = WholePlayer(events, Ticket());
        return states.size() > seen &&
               HasState({states.begin() + static_cast<std::ptrdiff_t>(seen),
                         states.end()},
                        PlayerState::kPresenting);
      }));
  const auto states = WholePlayer(Receiver().Events(), Ticket());
  const std::vector<PlayerState> recovery(
      states.begin() + static_cast<std::ptrdiff_t>(seen), states.end());
  const auto ready = IndexOf(recovery, PlayerState::kReady);
  const auto presenting = IndexOf(recovery, PlayerState::kPresenting);
  ASSERT_TRUE(ready.has_value()) << "no kReady after starvation";
  ASSERT_TRUE(presenting.has_value());
  EXPECT_LT(*ready, *presenting);
}

TEST_P(PresentationConformance, VideoWithoutDataDoesNotStarveWhileAudioPlays) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(EndInput(AudioId(fixture)));
  const uint32_t audio_track = AudioId(fixture);
  ASSERT_TRUE(Elapse(fixture, kLimit,
                     [audio_track](const std::vector<PlayerEvent>& events) {
                       return TrackEnded(events, audio_track);
                     }));
  bool audio_ended = false;
  for (const PlayerEvent& event : Receiver().Events()) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    if (state == nullptr) {
      continue;
    }
    if (state->state == PlayerState::kEndOfStream &&
        state->track_id == audio_track) {
      audio_ended = true;
    }
    if (state->state == PlayerState::kStarved && !audio_ended) {
      ADD_FAILURE() << "playback starved while audio still had output";
    }
  }
  EXPECT_TRUE(audio_ended);
}

TEST_P(PresentationConformance, EndOfStreamFollowsTheLastOutput) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(EndInput(VideoId(fixture)));
  ASSERT_TRUE(EndInput(AudioId(fixture)));
  if (fixture.steppable_clock) {
    Settle();
    EXPECT_FALSE(HasState(WholePlayer(Receiver().Events(), Ticket()),
                          PlayerState::kEndOfStream))
        << "ended before the clock reached the last output";
  }
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kEndOfStream);
      }));
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_GE(snapshot->media_time, fixture.video_end);
  EXPECT_GE(snapshot->media_time, fixture.audio_end);
  const auto events = Receiver().Events();
  const auto states = WholePlayer(events, Ticket());
  EXPECT_EQ(CountState(states, PlayerState::kEndOfStream), 1U);
  EXPECT_EQ(states.back(), PlayerState::kEndOfStream);
  EXPECT_TRUE(TrackEnded(events, VideoId(fixture)));
  EXPECT_TRUE(TrackEnded(events, AudioId(fixture)));
  size_t after = 0;
  bool aggregate_seen = false;
  for (const PlayerEvent& event : events) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    if (aggregate_seen) {
      ++after;
    }
    if (state != nullptr && state->state == PlayerState::kEndOfStream &&
        !state->track_id.has_value()) {
      aggregate_seen = true;
    }
  }
  EXPECT_EQ(after, 0U) << "events followed the end of the player";
}

TEST_P(PresentationConformance, SeekAbandonsTheOldGenerationAndPrerollsAgain) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kPresenting);
      }));
  const SeekTicket old_ticket = Ticket();
  ASSERT_TRUE(DoSeek(old_ticket + 1, MediaTime::Zero()).ok());
  const SeekTicket ticket = Ticket();
  ASSERT_GT(ticket, old_ticket);
  Settle();
  EXPECT_TRUE(WholePlayer(Receiver().Events(), ticket).empty())
      << "the new generation reported a state before any output";
  video = 0;
  audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  Settle();
  EXPECT_FALSE(
      HasState(WholePlayer(Receiver().Events(), ticket), PlayerState::kReady))
      << "ready before the audio stream of the new generation was prerolled";
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [ticket](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, ticket), PlayerState::kPresenting);
      }));
  const auto states = WholePlayer(Receiver().Events(), ticket);
  const auto ready = IndexOf(states, PlayerState::kReady);
  const auto presenting = IndexOf(states, PlayerState::kPresenting);
  ASSERT_TRUE(ready.has_value());
  ASSERT_TRUE(presenting.has_value());
  EXPECT_LT(*ready, *presenting);
  for (const PlayerEvent& event : Receiver().Events()) {
    EXPECT_LE(event.ticket, ticket);
  }
}

TEST_P(PresentationConformance, OutputThatWasNotLateIsNeverCountedAsDropped) {
  LUX_PRESENTATION_FIXTURE(fixture);
  ASSERT_TRUE(Create(ConfigFor(fixture)).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  const std::optional<PlaybackSnapshot> prerolling = Snapshot();
  ASSERT_TRUE(prerolling.has_value());
  EXPECT_EQ(prerolling->frames.dropped, 0U);
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(WaitForEvents([this](const std::vector<PlayerEvent>& events) {
    return HasState(WholePlayer(events, Ticket()), PlayerState::kReady);
  }));
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples + 1));
  Pass(fixture, absl::Seconds(1));
  const std::optional<PlaybackSnapshot> ready = Snapshot();
  ASSERT_TRUE(ready.has_value());
  EXPECT_EQ(ready->frames.dropped, 0U);
  EXPECT_EQ(ready->frames.corrupted, 0U);
}

}
