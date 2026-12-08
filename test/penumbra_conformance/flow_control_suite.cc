#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

MediaFragment MakeFragment(std::vector<uint32_t> tracks) {
  MediaFragment fragment;
  fragment.data = SharedBytes::Adopt({1, 2, 3, 4});
  fragment.track_ids = std::move(tracks);
  fragment.presentation_time = MediaTime::Zero();
  fragment.duration = TimeDelta::FromSeconds(2);
  return fragment;
}

}

TEST_P(FlowControlConformance, WriteWithoutGrantIsAFailedPrecondition) {
  LUX_PORT_REQUIRE(Capability::kDataRequestHook);
  ASSERT_TRUE(Create().ok());
  const auto sample = MakeSample(kVideoTrack, 0);
  Run([&] {
    EXPECT_EQ(CurrentPlayer()
                  .WriteSamples(Ticket(), kVideoTrack, {&sample, 1})
                  .code(),
              absl::StatusCode::kFailedPrecondition);
  });
}

TEST_P(FlowControlConformance, GrantNamesAKnownTrackWithAPositiveMaximum) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(Grant(kVideoTrack, 3));
  if (Has(Capability::kDataRequestHook)) {
    Run([this] {
      EXPECT_TRUE(Harness().RequestData(CurrentPlayer(), kAudioTrack, 2).ok());
    });
  } else {
    ASSERT_TRUE(Grant(kAudioTrack, 2));
  }
  size_t seen = 0;
  for (const auto& event : Receiver().Events()) {
    if (const auto* needs = std::get_if<NeedsData>(&event.detail)) {
      EXPECT_GT(needs->max_samples, 0U);
      EXPECT_TRUE(needs->track_id == kVideoTrack ||
                  needs->track_id == kAudioTrack);
      ++seen;
    }
  }
  if (Has(Capability::kDataRequestHook)) {
    EXPECT_EQ(seen, 2U);
  } else {
    EXPECT_GE(seen, 2U);
  }
}

TEST_P(FlowControlConformance, OneGrantIsConsumedByOneWrite) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(Grant(kVideoTrack, 2));
  const auto sample = MakeSample(kVideoTrack, 0);
  Run([&] {
    EXPECT_TRUE(
        CurrentPlayer().WriteSamples(Ticket(), kVideoTrack, {&sample, 1}).ok());
    EXPECT_EQ(CurrentPlayer()
                  .WriteSamples(Ticket(), kVideoTrack, {&sample, 1})
                  .code(),
              absl::StatusCode::kFailedPrecondition);
  });
}

TEST_P(FlowControlConformance, InvalidWritesDoNotConsumeTheGrant) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  const auto granted = TakeGrant(kVideoTrack, 1);
  ASSERT_TRUE(granted.has_value());
  std::vector<EncodedSample> oversized;
  for (size_t i = 0; i <= *granted; ++i) {
    oversized.push_back(MakeSample(kVideoTrack, static_cast<int64_t>(i)));
  }
  const auto sample = MakeSample(kVideoTrack, 0);
  const auto wrong_track = MakeSample(kAudioTrack, 0);
  Run([&] {
    EXPECT_EQ(
        CurrentPlayer().WriteSamples(Ticket(), kVideoTrack, oversized).code(),
        absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(CurrentPlayer().WriteSamples(Ticket(), kVideoTrack, {}).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(CurrentPlayer()
                  .WriteSamples(Ticket(), kVideoTrack, {&wrong_track, 1})
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(CurrentPlayer().WriteSamples(Ticket(), 99, {&sample, 1}).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(
        CurrentPlayer().WriteSamples(Ticket(), kVideoTrack, {&sample, 1}).ok());
  });
}

TEST_P(FlowControlConformance, EndOfStreamIsPerTrackAndEventuallyAggregate) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  if (Has(Capability::kDataRequestHook)) {
    Run([this] {
      EXPECT_EQ(CurrentPlayer().EndOfStream(Ticket(), kVideoTrack).code(),
                absl::StatusCode::kFailedPrecondition);
    });
  }
  ASSERT_TRUE(Grant(kVideoTrack));
  const auto sample = MakeSample(kVideoTrack, 0);
  Run([&] {
    EXPECT_TRUE(CurrentPlayer().EndOfStream(Ticket(), kVideoTrack).ok());
    EXPECT_EQ(CurrentPlayer().EndOfStream(Ticket(), kVideoTrack).code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(CurrentPlayer()
                  .WriteSamples(Ticket(), kVideoTrack, {&sample, 1})
                  .code(),
              absl::StatusCode::kFailedPrecondition);
    EXPECT_FALSE(Harness().RequestData(CurrentPlayer(), kVideoTrack, 1).ok());
  });
  ASSERT_TRUE(Grant(kAudioTrack));
  Run([this] {
    EXPECT_TRUE(CurrentPlayer().EndOfStream(Ticket(), kAudioTrack).ok());
  });

  EXPECT_TRUE(WaitForEvents([](const std::vector<PlayerEvent>& events) {
    return std::ranges::any_of(events, [](const PlayerEvent& event) {
      const auto* state = std::get_if<StateChanged>(&event.detail);
      return state != nullptr && state->state == PlayerState::kEndOfStream &&
             !state->track_id.has_value();
    });
  }));
  std::optional<size_t> video_end;
  std::optional<size_t> audio_end;
  std::vector<size_t> aggregate_ends;
  const auto events = Receiver().Events();
  for (size_t i = 0; i < events.size(); ++i) {
    const auto* state = std::get_if<StateChanged>(&events[i].detail);
    if (state == nullptr || state->state != PlayerState::kEndOfStream) {
      continue;
    }
    if (!state->track_id.has_value()) {
      aggregate_ends.push_back(i);
    } else if (*state->track_id == kVideoTrack) {
      video_end = i;
    } else if (*state->track_id == kAudioTrack) {
      audio_end = i;
    }
  }
  ASSERT_TRUE(video_end.has_value());
  ASSERT_TRUE(audio_end.has_value());
  ASSERT_EQ(aggregate_ends.size(), 1U);
  EXPECT_GT(aggregate_ends[0], *video_end);
  EXPECT_GT(aggregate_ends[0], *audio_end);
}

TEST_P(FlowControlConformance, TimelineChangesNeverDisturbDelivery) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  const Timeline finite{.duration = MediaTime::FromSeconds(60),
                        .seekable = std::nullopt};
  const Timeline live{.duration = MediaTime::Unknown(),
                      .seekable = TimeRange{.start = MediaTime::FromSeconds(10),
                                            .end = MediaTime::FromSeconds(70)}};
  Run([&] { EXPECT_TRUE(CurrentPlayer().SetTimeline(finite).ok()); });
  ASSERT_TRUE(Grant(kVideoTrack));
  Run([&] {
    EXPECT_TRUE(CurrentPlayer().SetTimeline(live).ok());
    EXPECT_TRUE(CurrentPlayer().EndOfStream(Ticket(), kVideoTrack).ok());
    EXPECT_TRUE(CurrentPlayer().SetTimeline(finite).ok());
  });
  ASSERT_TRUE(Grant(kAudioTrack));
  Run([this] {
    EXPECT_TRUE(CurrentPlayer().EndOfStream(Ticket(), kAudioTrack).ok());
  });
  EXPECT_TRUE(WaitForEvents([](const std::vector<PlayerEvent>& events) {
    return std::ranges::any_of(events, [](const PlayerEvent& event) {
      const auto* state = std::get_if<StateChanged>(&event.detail);
      return state != nullptr && state->state == PlayerState::kEndOfStream &&
             !state->track_id.has_value();
    });
  }));
  Run([&] {
    EXPECT_TRUE(CurrentPlayer().SetTimeline(live).ok());
    EXPECT_TRUE(CurrentPlayer().SetTimeline(Timeline{}).ok());
  });
  for (const auto& event : Receiver().Events()) {
    EXPECT_FALSE(std::holds_alternative<PortError>(event.detail));
  }
}

TEST_P(FlowControlConformance, FragmentPlayersTakeOneGrantPerFragment) {
  LUX_PORT_REQUIRE(Capability::kFragmentInput);
  LUX_PORT_REQUIRE_GRANTS();
  auto config = DefaultPlayerConfig();
  config.input_mode = InputMode::kFragments;
  ASSERT_TRUE(Create(std::move(config)).ok());
  ASSERT_TRUE(Grant(kVideoTrack));
  const auto sample = MakeSample(kVideoTrack, 0);
  const auto fragment = MakeFragment({kVideoTrack, kAudioTrack});
  Run([&] {
    EXPECT_FALSE(
        CurrentPlayer().WriteSamples(Ticket(), kVideoTrack, {&sample, 1}).ok());
    EXPECT_EQ(
        CurrentPlayer().WriteFragment(Ticket(), kAudioTrack, fragment).code(),
        absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ(CurrentPlayer().WriteFragment(Ticket(), 99, fragment).code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_EQ(CurrentPlayer()
                  .WriteFragment(Ticket(), kVideoTrack, MakeFragment({}))
                  .code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(
        CurrentPlayer().WriteFragment(Ticket(), kVideoTrack, fragment).ok());
    EXPECT_EQ(
        CurrentPlayer().WriteFragment(Ticket(), kVideoTrack, fragment).code(),
        absl::StatusCode::kFailedPrecondition);
  });
}

TEST_P(FlowControlConformance, SamplePlayersRejectFragments) {
  LUX_PORT_REQUIRE_GRANTS();
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(Grant(kVideoTrack));
  const auto fragment = MakeFragment({kVideoTrack});
  Run([&] {
    EXPECT_EQ(
        CurrentPlayer().WriteFragment(Ticket(), kVideoTrack, fragment).code(),
        absl::StatusCode::kInvalidArgument);
  });
}

}
