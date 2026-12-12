#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/abr/link_meter.h"
#include "umbra/abr/policy.h"
#include "umbra/abr/rendition_filter.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::abr {
namespace {

constexpr std::int64_t kSegmentMs = 4000;
constexpr std::int64_t kRoundTripMs = 40;
constexpr std::uint64_t kChunkBytes = 65536;
constexpr std::int64_t kPlayedMs = 120000;
constexpr std::int64_t kFiftyMegabits = 50000000;
constexpr std::int64_t kBigBuckBunnyTop = 9914554;
constexpr std::int64_t kTearsOfSteelTop = 2200000;

struct Rung {
  std::int32_t height;
  std::int64_t bitrate_bps;
};

const std::vector<Rung>& BigBuckBunnyLadder() {
  static const std::vector<Rung> ladder = {
      {.height = 180, .bitrate_bps = 254320},
      {.height = 180, .bitrate_bps = 507246},
      {.height = 270, .bitrate_bps = 759798},
      {.height = 360, .bitrate_bps = 1013310},
      {.height = 360, .bitrate_bps = 1254758},
      {.height = 432, .bitrate_bps = 1883700},
      {.height = 576, .bitrate_bps = 3134488},
      {.height = 720, .bitrate_bps = 4952892},
      {.height = 1080, .bitrate_bps = 9914554}};
  return ladder;
}

const std::vector<Rung>& TearsOfSteelLadder() {
  static const std::vector<Rung> ladder = {
      {.height = 100, .bitrate_bps = 401000},
      {.height = 200, .bitrate_bps = 751000},
      {.height = 350, .bitrate_bps = 1001000},
      {.height = 750, .bitrate_bps = 1501000},
      {.height = 750, .bitrate_bps = 2200000}};
  return ladder;
}

settings::Snapshot DefaultSettings() {
  const settings::Store store(settings::GetRegistry(),
                              settings::Platform::kLinux);
  return store.TakeSnapshot();
}

std::int64_t ClimbBoundMs() {
  return absl::ToInt64Milliseconds(
             DefaultSettings().Get(settings::kAbrSwitchBufferMs)) +
         (2 * kSegmentMs);
}

struct SegmentRecord {
  std::int64_t media_start_ms;
  std::size_t rung;
  AbrReason reason;
  std::int64_t buffer_ms;
  std::int64_t estimate_bps;
};

struct RunResult {
  std::vector<SegmentRecord> segments;
  std::int64_t stalled_ms = 0;
};

RunResult RunSteadyLink(const std::vector<Rung>& ladder, std::int64_t link_bps,
                        std::int32_t viewport_height,
                        std::int64_t concurrent_requests = 1) {
  const settings::Snapshot snapshot_settings = DefaultSettings();
  const BandwidthEstimatorConfig estimator_config =
      ReadBandwidthEstimatorConfig(snapshot_settings);
  auto estimator = CreateBandwidthEstimator(estimator_config);
  const auto policy = CreateAbrPolicy(ReadAbrPolicyConfig(snapshot_settings));
  LinkMeter meter(estimator_config.min_sample_bytes);
  const std::int64_t goal_ms = absl::ToInt64Milliseconds(
      snapshot_settings.Get(settings::kBufferForwardGoalMs));
  const std::int64_t start_ms = absl::ToInt64Milliseconds(
      snapshot_settings.Get(settings::kBufferStartThresholdMs));

  std::vector<Rendition> candidates;
  candidates.reserve(ladder.size());
  for (std::size_t index = 0; index < ladder.size(); ++index) {
    candidates.push_back({.id = index + 1,
                          .bitrate_bps = ladder[index].bitrate_bps,
                          .height = ladder[index].height,
                          .frame_rate_numerator = 30,
                          .frame_rate_denominator = 1,
                          .score = 0.0,
                          .filter_id = ""});
  }
  const FilterPolicy filter =
      ReadFilterPolicy(snapshot_settings, true, viewport_height);

  RunResult result;
  std::int64_t wall_ms = 0;
  std::int64_t buffer_ms = 0;
  bool playing = false;
  std::int64_t last_switch_ms = -1;
  std::uint64_t current = 0;
  std::uint64_t transfer = 0;
  for (std::int64_t media_ms = 0; media_ms < kPlayedMs;
       media_ms += kSegmentMs) {
    if (buffer_ms >= goal_ms) {
      const std::int64_t wait_ms = buffer_ms - goal_ms + 1;
      wall_ms += wait_ms;
      buffer_ms -= wait_ms;
    }
    const AbrSnapshot snapshot{
        .bandwidth_estimate_bps = estimator->GetEstimate().bandwidth_bps,
        .buffer_ms = media_ms == 0 ? -1 : buffer_ms,
        .now_ms = wall_ms,
        .last_switch_ms = last_switch_ms,
        .segment_duration_ms = kSegmentMs,
        .current_rendition_id = current,
        .candidates = candidates,
        .filter_policy = filter,
        .rendition_capabilities = {},
        .force_frame_rate_change = true};
    const AbrDecision decision = policy->Decide(snapshot);
    if (decision.rendition_id == 0 || decision.rendition_id > ladder.size()) {
      ADD_FAILURE() << "invalid rendition " << decision.rendition_id
                    << " at media time " << media_ms << " ms";
      return result;
    }
    if (current != 0 && decision.rendition_id > current) {
      last_switch_ms = wall_ms;
    }
    current = decision.rendition_id;
    result.segments.push_back(
        {.media_start_ms = media_ms,
         .rung = static_cast<std::size_t>(current - 1),
         .reason = decision.reason,
         .buffer_ms = snapshot.buffer_ms,
         .estimate_bps = snapshot.bandwidth_estimate_bps});

    const auto bytes = static_cast<std::uint64_t>(
        ladder[current - 1].bitrate_bps * kSegmentMs / 8000);
    const auto body_bits_ms = static_cast<std::int64_t>(bytes) * 8000;
    const std::int64_t body_ms = (body_bits_ms + (link_bps / 2)) / link_bps;
    const std::int64_t request_ms = wall_ms;
    const std::int64_t first_byte_ms = request_ms + kRoundTripMs;
    ++transfer;
    std::uint64_t sent = 0;
    while (sent < bytes) {
      const std::uint64_t chunk = std::min(kChunkBytes, bytes - sent);
      sent += chunk;
      const std::int64_t arrival =
          first_byte_ms + (static_cast<std::int64_t>(sent) * body_ms /
                           static_cast<std::int64_t>(bytes));
      meter.OnBytes(transfer, chunk, absl::Milliseconds(arrival));
    }
    const std::int64_t done_ms = first_byte_ms + body_ms;
    const auto sample = meter.OnComplete(
        transfer, {.request_start = absl::Milliseconds(request_ms),
                   .response_start = absl::Milliseconds(first_byte_ms),
                   .completion = absl::Milliseconds(done_ms),
                   .cache_hit = false});
    if (sample.has_value()) {
      estimator->AddSample(sample->bytes, sample->time_to_first_byte,
                           sample->busy_time * concurrent_requests);
    }

    const std::int64_t elapsed_ms = done_ms - wall_ms;
    wall_ms = done_ms;
    if (playing) {
      const std::int64_t drained = std::min(buffer_ms, elapsed_ms);
      result.stalled_ms += elapsed_ms - drained;
      buffer_ms -= drained;
    }
    buffer_ms += kSegmentMs;
    if (!playing && buffer_ms >= start_ms) {
      playing = true;
    }
  }
  return result;
}

std::size_t FirstSegmentAtRung(const RunResult& run, std::size_t rung) {
  for (std::size_t index = 0; index < run.segments.size(); ++index) {
    if (run.segments[index].rung == rung) {
      return index;
    }
  }
  return run.segments.size();
}

void ExpectClimbsQuicklyAndNeverDrops(const RunResult& run,
                                      std::size_t startup_rung,
                                      std::size_t top_rung) {
  ASSERT_FALSE(run.segments.empty());
  EXPECT_EQ(run.segments.front().rung, startup_rung);
  EXPECT_EQ(run.segments.front().reason, AbrReason::kStartup);
  for (std::size_t index = 1; index < run.segments.size(); ++index) {
    EXPECT_GE(run.segments[index].rung, run.segments[index - 1].rung)
        << "down-switch at media time " << run.segments[index].media_start_ms
        << " ms, reason " << ToString(run.segments[index].reason) << ", buffer "
        << run.segments[index].buffer_ms << " ms, estimate "
        << run.segments[index].estimate_bps << " bit/s";
  }
  const std::size_t first_top = FirstSegmentAtRung(run, top_rung);
  ASSERT_LT(first_top, run.segments.size()) << "the top rung is never chosen";
  EXPECT_LE(run.segments[first_top].media_start_ms, ClimbBoundMs());
  EXPECT_EQ(run.segments.back().rung, top_rung);
  EXPECT_EQ(run.stalled_ms, 0);
}

TEST(SteadyLinkTest,
     BigBuckBunnyOnFiftyMegabitsClimbsToTheTopRungAndStaysThere) {
  const RunResult run = RunSteadyLink(BigBuckBunnyLadder(), kFiftyMegabits, 0);
  ExpectClimbsQuicklyAndNeverDrops(run, 1, 8);
}

TEST(SteadyLinkTest, BigBuckBunnyInA720pElementStopsAtTheCapWithoutDropping) {
  const RunResult run =
      RunSteadyLink(BigBuckBunnyLadder(), kFiftyMegabits, 720);
  ExpectClimbsQuicklyAndNeverDrops(run, 1, 7);
}

TEST(SteadyLinkTest, BigBuckBunnyOnTwiceTheTopRungClimbsAndNeverDrops) {
  const RunResult run =
      RunSteadyLink(BigBuckBunnyLadder(), 2 * kBigBuckBunnyTop, 0);
  ExpectClimbsQuicklyAndNeverDrops(run, 1, 8);
}

TEST(SteadyLinkTest, TearsOfSteelOnTwiceTheTopRungClimbsAndNeverDrops) {
  const RunResult run =
      RunSteadyLink(TearsOfSteelLadder(), 2 * kTearsOfSteelTop, 0);
  ExpectClimbsQuicklyAndNeverDrops(run, 0, 4);
}

TEST(SteadyLinkTest, TearsOfSteelOnFiftyMegabitsClimbsAndNeverDrops) {
  const RunResult run =
      RunSteadyLink(TearsOfSteelLadder(), kFiftyMegabits, 720);
  ExpectClimbsQuicklyAndNeverDrops(run, 0, 4);
}

TEST(SteadyLinkTest, ASampleThatMeasuresAShareOfTheLinkMissesTheClimbBound) {
  const RunResult run =
      RunSteadyLink(TearsOfSteelLadder(), 2 * kTearsOfSteelTop, 0, 4);
  const std::size_t first_top = FirstSegmentAtRung(run, 4);
  ASSERT_LT(first_top, run.segments.size());
  EXPECT_GT(run.segments[first_top].media_start_ms, ClimbBoundMs());
}

}
}
