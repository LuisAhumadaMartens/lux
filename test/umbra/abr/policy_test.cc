#include "umbra/abr/policy.h"

#include <array>
#include <cstdint>

#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "umbra/abr/rendition_filter.h"
#include "umbra/base/test_support/fake_tick_clock.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::abr {
namespace {

AbrSnapshot Snapshot() {
  return {.bandwidth_estimate_bps = 1000000,
          .buffer_ms = 20000,
          .segment_duration_ms = 4000,
          .current_rendition_id = 2,
          .candidates = {{.id = 1,
                          .bitrate_bps = 300000,
                          .height = 360,
                          .frame_rate_numerator = 30,
                          .frame_rate_denominator = 1,
                          .score = 0.5,
                          .filter_id = ""},
                         {.id = 2,
                          .bitrate_bps = 700000,
                          .height = 720,
                          .frame_rate_numerator = 30,
                          .frame_rate_denominator = 1,
                          .score = 0.8,
                          .filter_id = ""},
                         {.id = 3,
                          .bitrate_bps = 1500000,
                          .height = 1080,
                          .frame_rate_numerator = 60,
                          .frame_rate_denominator = 1,
                          .score = 1.0,
                          .filter_id = ""}},
          .filter_policy = {},
          .rendition_capabilities = {},
          .force_frame_rate_change = false};
}

TEST(AbrPolicyTest, DisabledPolicyHoldsSelectedRendition) {
  AbrPolicyConfig config;
  config.enabled = false;
  const auto decision = CreateAbrPolicy(config)->Decide(Snapshot());
  EXPECT_EQ(decision.rendition_id, 2U);
  EXPECT_EQ(decision.reason, AbrReason::kDisabled);
  EXPECT_FALSE(decision.abandon_in_flight_segment);
}

TEST(AbrPolicyTest, StartupUsesConservativeBandwidthFraction) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 99;
  snapshot.bandwidth_estimate_bps = 1000000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 2U);
  EXPECT_EQ(decision.reason, AbrReason::kStartup);
}

TEST(AbrPolicyTest, CapsApplyBeforeTheHybridRule) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.filter_policy.max_height = 720;
  snapshot.filter_policy.max_bitrate_bps = 800000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_NE(decision.rendition_id, 3U);
  EXPECT_EQ(decision.reason, AbrReason::kStable);
}

TEST(AbrPolicyTest, NeverSelectsRenditionsExcludedByCapabilityFilter) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 3;
  snapshot.rendition_capabilities = {
      {.id = "1", .supported = false, .smooth = false},
      {.id = "2", .supported = true, .smooth = true},
      {.id = "3", .supported = true, .smooth = false}};

  const AbrDecision decision = CreateAbrPolicy()->Decide(snapshot);

  EXPECT_EQ(decision.rendition_id, 2U);
  ASSERT_EQ(decision.excluded_renditions.size(), 2);
  EXPECT_EQ(decision.excluded_renditions[0].id, "1");
  EXPECT_EQ(decision.excluded_renditions[0].reason, FilterReason::kUnsupported);
  EXPECT_EQ(decision.excluded_renditions[1].id, "3");
  EXPECT_EQ(decision.excluded_renditions[1].reason, FilterReason::kNotSmooth);
}

TEST(AbrPolicyTest, DoesNotChangeFrameRateWithoutAnExplicitForce) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 3;
  snapshot.bandwidth_estimate_bps = 200000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 3U);
  EXPECT_EQ(decision.reason, AbrReason::kStable);
}

TEST(AbrPolicyTest, LowBufferUsesThroughputRule) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.buffer_ms = 1000;
  snapshot.bandwidth_estimate_bps = 400000;
  AbrPolicyConfig config;
  config.emergency_down_switch = false;
  const auto decision = CreateAbrPolicy(config)->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kThroughput);
}

TEST(AbrPolicyTest, SwitchBufferBlocksUpSwitchBelowThreshold) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 1;
  snapshot.buffer_ms = 7999;
  snapshot.bandwidth_estimate_bps = 2000000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kHysteresis);
}

TEST(AbrPolicyTest, SwitchBufferAllowsUpSwitchAtThreshold) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 1;
  snapshot.buffer_ms = 8000;
  snapshot.bandwidth_estimate_bps = 2000000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 2U);
  EXPECT_EQ(decision.reason, AbrReason::kThroughput);
}

TEST(AbrPolicyTest, SwitchBufferDoesNotBlockDownSwitchBelowThreshold) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 2;
  snapshot.buffer_ms = 1000;
  snapshot.segment_duration_ms = 0;
  snapshot.bandwidth_estimate_bps = 400000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kThroughput);
}

TEST(AbrPolicyTest, HealthyBufferUsesBufferRule) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 1;
  snapshot.buffer_ms = 30000;
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 2U);
  EXPECT_EQ(decision.reason, AbrReason::kBuffer);
}

AbrSnapshot LadderSnapshot() {
  AbrSnapshot snapshot;
  snapshot.bandwidth_estimate_bps = 1;
  snapshot.buffer_ms = 20000;
  snapshot.segment_duration_ms = 4000;
  snapshot.current_rendition_id = 1;
  const std::array<std::int64_t, 5> bitrates = {200000, 700000, 1500000,
                                                4000000, 12000000};
  std::uint64_t id = 1;
  for (const std::int64_t bitrate : bitrates) {
    snapshot.candidates.push_back({.id = id,
                                   .bitrate_bps = bitrate,
                                   .height = 0,
                                   .frame_rate_numerator = 30,
                                   .frame_rate_denominator = 1,
                                   .score = 0.0,
                                   .filter_id = ""});
    ++id;
  }
  return snapshot;
}

AbrPolicyConfig BufferOnlyConfig() {
  AbrPolicyConfig config;
  config.switch_buffer_ms = 0;
  config.minimum_switch_interval_ms = 0;
  config.emergency_down_switch = false;
  return config;
}

TEST(AbrPolicyTest, CalibratedBufferRuleChoosesTheLowestRungAtTheLowThreshold) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.current_rendition_id = 3;
  snapshot.buffer_ms = 10000;
  const AbrDecision decision =
      CreateAbrPolicy(BufferOnlyConfig())->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
}

TEST(AbrPolicyTest, CalibratedBufferRuleChoosesTheHighestRungAtTheTarget) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.buffer_ms = 30000;
  const AbrDecision decision =
      CreateAbrPolicy(BufferOnlyConfig())->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 5U);
  EXPECT_EQ(decision.reason, AbrReason::kBuffer);
}

TEST(AbrPolicyTest, CalibratedBufferRuleStaysAtTheHighestRungAboveTheTarget) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.buffer_ms = 60000;
  EXPECT_EQ(CreateAbrPolicy(BufferOnlyConfig())->Decide(snapshot).rendition_id,
            5U);
}

TEST(AbrPolicyTest, CalibratedBufferRuleRisesMonotonicallyWithTheBuffer) {
  const auto policy = CreateAbrPolicy(BufferOnlyConfig());
  std::uint64_t previous = 0;
  std::uint64_t distinct = 0;
  for (std::int64_t buffer_ms = 10000; buffer_ms <= 30000; buffer_ms += 250) {
    AbrSnapshot snapshot = LadderSnapshot();
    snapshot.buffer_ms = buffer_ms;
    const std::uint64_t chosen = policy->Decide(snapshot).rendition_id;
    EXPECT_GE(chosen, previous) << "buffer " << buffer_ms;
    if (chosen != previous) {
      ++distinct;
    }
    previous = chosen;
  }
  EXPECT_EQ(distinct, 5U);
}

TEST(AbrPolicyTest, ThroughputChoiceIsAFloorForEveryHealthyBufferLevel) {
  const auto policy = CreateAbrPolicy(BufferOnlyConfig());
  for (std::int64_t buffer_ms = 10000; buffer_ms <= 60000; buffer_ms += 500) {
    AbrSnapshot snapshot = LadderSnapshot();
    snapshot.bandwidth_estimate_bps = 20000000;
    snapshot.buffer_ms = buffer_ms;
    EXPECT_EQ(policy->Decide(snapshot).rendition_id, 5U)
        << "buffer " << buffer_ms;
    snapshot.bandwidth_estimate_bps = 2000000;
    EXPECT_GE(policy->Decide(snapshot).rendition_id, 3U)
        << "buffer " << buffer_ms;
  }
}

TEST(AbrPolicyTest,
     ThroughputFloorKeepsTheCurrentRungWhenTheBufferRuleIsLower) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.current_rendition_id = 5;
  snapshot.bandwidth_estimate_bps = 20000000;
  snapshot.buffer_ms = 12000;
  const AbrDecision decision =
      CreateAbrPolicy(BufferOnlyConfig())->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 5U);
  EXPECT_EQ(decision.reason, AbrReason::kStable);
}

TEST(AbrPolicyTest, BufferRuleCanRaiseTheChoiceAboveTheThroughputChoice) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.bandwidth_estimate_bps = 300000;
  snapshot.buffer_ms = 30000;
  const AbrDecision decision =
      CreateAbrPolicy(BufferOnlyConfig())->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 5U);
  EXPECT_EQ(decision.reason, AbrReason::kBuffer);
}

TEST(AbrPolicyTest, TargetAtTheLowThresholdTreatsAHealthyBufferAsFull) {
  AbrPolicyConfig config = BufferOnlyConfig();
  config.target_buffer_ms = config.low_buffer_ms;
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.bandwidth_estimate_bps = 1000000;
  snapshot.buffer_ms = 9999;
  EXPECT_EQ(CreateAbrPolicy(config)->Decide(snapshot).rendition_id, 2U);
  snapshot.buffer_ms = 10000;
  EXPECT_EQ(CreateAbrPolicy(config)->Decide(snapshot).rendition_id, 5U);
}

TEST(AbrPolicyTest, UnknownBufferUsesTheThroughputRule) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.bandwidth_estimate_bps = 2000000;
  snapshot.buffer_ms = -1;
  snapshot.current_rendition_id = 5;
  const AbrDecision decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 3U);
  EXPECT_EQ(decision.reason, AbrReason::kThroughput);
  EXPECT_FALSE(decision.abandon_in_flight_segment);
}

TEST(AbrPolicyTest, UnknownBufferNeverTriggersTheEmergencyRule) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.current_rendition_id = 5;
  snapshot.bandwidth_estimate_bps = 100000;
  snapshot.buffer_ms = -1;
  const AbrDecision decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_NE(decision.reason, AbrReason::kEmergencyDownSwitch);
  EXPECT_FALSE(decision.abandon_in_flight_segment);
  EXPECT_EQ(decision.rendition_id, 1U);
}

TEST(AbrPolicyTest, UnknownBufferIsNotBlockedByTheUpSwitchGate) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.bandwidth_estimate_bps = 20000000;
  snapshot.buffer_ms = -1;
  const AbrDecision decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 5U);
  EXPECT_EQ(decision.reason, AbrReason::kThroughput);
}

TEST(AbrPolicyTest, KnownEmptyBufferStillBlocksUpSwitches) {
  AbrSnapshot snapshot = LadderSnapshot();
  snapshot.bandwidth_estimate_bps = 20000000;
  snapshot.buffer_ms = 0;
  const AbrDecision decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kHysteresis);
}

TEST(AbrPolicyTest, SelectsAudioBitratesFromTheProvidedGroup) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 2;
  snapshot.buffer_ms = 1000;
  snapshot.bandwidth_estimate_bps = 100000;
  snapshot.candidates = {{.id = 1,
                          .bitrate_bps = 64000,
                          .height = 0,
                          .frame_rate_numerator = 0,
                          .frame_rate_denominator = 1,
                          .score = 0.0,
                          .filter_id = ""},
                         {.id = 2,
                          .bitrate_bps = 128000,
                          .height = 0,
                          .frame_rate_numerator = 0,
                          .frame_rate_denominator = 1,
                          .score = 0.0,
                          .filter_id = ""}};
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kEmergencyDownSwitch);
}

TEST(AbrPolicyTest, HlsScoreRanksCandidatesAfterTheOtherRulesTie) {
  AbrSnapshot snapshot = Snapshot();
  snapshot.current_rendition_id = 1;
  snapshot.buffer_ms = 30000;
  snapshot.candidates = {{.id = 1,
                          .bitrate_bps = 500000,
                          .height = 480,
                          .frame_rate_numerator = 30,
                          .frame_rate_denominator = 1,
                          .score = 0.4,
                          .filter_id = ""},
                         {.id = 2,
                          .bitrate_bps = 500000,
                          .height = 480,
                          .frame_rate_numerator = 30,
                          .frame_rate_denominator = 1,
                          .score = 0.9,
                          .filter_id = ""}};
  const auto decision = CreateAbrPolicy()->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 2U);
  EXPECT_EQ(decision.reason, AbrReason::kBuffer);
}

TEST(AbrPolicyTest, FakeClockTriggersEmergencyAbandonmentBeforeBufferDrains) {
  base::FakeTickClock clock;
  AbrSnapshot snapshot = Snapshot();
  snapshot.bandwidth_estimate_bps = 500000;
  snapshot.buffer_ms = 3000;
  snapshot.segment_duration_ms = 4000;
  snapshot.now_ms = absl::ToInt64Milliseconds(clock.NowTicks().SinceOrigin());
  const auto policy = CreateAbrPolicy();
  const auto decision = policy->Decide(snapshot);
  EXPECT_EQ(decision.rendition_id, 1U);
  EXPECT_EQ(decision.reason, AbrReason::kEmergencyDownSwitch);
  EXPECT_TRUE(decision.abandon_in_flight_segment);
  clock.Advance(absl::Seconds(2));
  snapshot.now_ms = absl::ToInt64Milliseconds(clock.NowTicks().SinceOrigin());
  snapshot.buffer_ms = 1000;
  const auto before_drain_decision = policy->Decide(snapshot);
  EXPECT_LT(snapshot.now_ms, 3000);
  EXPECT_EQ(before_drain_decision.reason, AbrReason::kEmergencyDownSwitch);
  EXPECT_TRUE(before_drain_decision.abandon_in_flight_segment);
}

TEST(AbrPolicyTest, ManualRenditionPinHoldsUntilClearedThenAbrResumes) {
  base::FakeTickClock clock;
  AbrSnapshot snapshot = Snapshot();
  snapshot.bandwidth_estimate_bps = 300000;
  snapshot.buffer_ms = 1000;
  snapshot.filter_policy.manual_selection = "3";
  const auto policy = CreateAbrPolicy();

  const AbrDecision pinned = policy->Decide(snapshot);

  EXPECT_EQ(pinned.rendition_id, 3U);
  EXPECT_EQ(pinned.reason, AbrReason::kCurrentCapped);

  clock.Advance(absl::Seconds(4));
  snapshot.now_ms = absl::ToInt64Milliseconds(clock.NowTicks().SinceOrigin());
  snapshot.filter_policy.manual_selection.reset();
  const AbrDecision automatic = policy->Decide(snapshot);

  EXPECT_EQ(automatic.rendition_id, 1U);
  EXPECT_EQ(automatic.reason, AbrReason::kEmergencyDownSwitch);
  EXPECT_TRUE(automatic.abandon_in_flight_segment);
}

TEST(AbrPolicyTest, SwitchHistoryBoundsBoundaryOscillation) {
  AbrPolicyConfig config;
  config.switch_buffer_ms = 0;
  const auto policy = CreateAbrPolicy(config);
  std::uint64_t current_id = 1;
  std::int64_t last_switch_ms = -1;
  std::int32_t switches = 0;
  for (std::int64_t step = 0; step < 100; ++step) {
    AbrSnapshot snapshot = Snapshot();
    snapshot.current_rendition_id = current_id;
    snapshot.buffer_ms = 1000;
    snapshot.segment_duration_ms = 0;
    snapshot.bandwidth_estimate_bps = step % 2 == 0 ? 850000 : 800000;
    snapshot.now_ms = step * 100;
    snapshot.last_switch_ms = last_switch_ms;
    const auto decision = policy->Decide(snapshot);
    if (decision.rendition_id != current_id) {
      ++switches;
      current_id = decision.rendition_id;
      last_switch_ms = snapshot.now_ms;
    }
  }
  EXPECT_GT(switches, 0);
  EXPECT_LE(switches, 4);
}

TEST(AbrPolicyTest, ReasonCodeHasStableText) {
  EXPECT_EQ(ToString(AbrReason::kEmergencyDownSwitch), "emergency_down_switch");
}

TEST(AbrPolicyTest, SwitchBufferComesFromTheSettingsSnapshot) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_EQ(ReadAbrPolicyConfig(store.TakeSnapshot()).switch_buffer_ms, 8000);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kAbrSwitchBufferMs, absl::Milliseconds(15000))
                  .ok());
  EXPECT_EQ(ReadAbrPolicyConfig(store.TakeSnapshot()).switch_buffer_ms, 15000);
}

}
}
