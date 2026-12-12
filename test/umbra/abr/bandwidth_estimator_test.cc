#include "umbra/abr/bandwidth_estimator.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <variant>
#include <vector>

#include "absl/time/time.h"
#include "absl/types/span.h"
#include "gtest/gtest.h"
#include "umbra/observability/metrics.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::abr {
namespace {

constexpr std::uint64_t kSampleBytes = 1000000;

class CapturingMetricsSink final : public observability::MetricsSink {
 public:
  void OnMetricsEvent(const observability::MetricsRecord& record) override {
    records.push_back(record);
  }

  std::vector<observability::MetricsRecord> records;
};

BandwidthEstimatorConfig TestConfig() {
  return {.default_bandwidth_bps = 4000000,
          .fast_half_life_ms = 1000,
          .slow_half_life_ms = 5000,
          .min_sample_bytes = 1024};
}

void AddThroughput(BandwidthEstimator& estimator, std::int64_t bps,
                   absl::Duration ttfb = absl::Milliseconds(100)) {
  const auto transfer = absl::Seconds(static_cast<double>(kSampleBytes) * 8.0 /
                                      static_cast<double>(bps));
  estimator.AddSample(kSampleBytes, ttfb, transfer);
}

TEST(BandwidthEstimatorTest, StartsWithConfiguredEstimate) {
  const auto estimator = CreateBandwidthEstimator(TestConfig());
  const BandwidthEstimate estimate = estimator->GetEstimate();
  EXPECT_EQ(estimate.bandwidth_bps, 4000000);
  EXPECT_EQ(estimate.sample_count, 0U);
  EXPECT_FALSE(estimate.has_samples);
}

TEST(BandwidthEstimatorTest, IgnoresSmallAndInvalidSamples) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  estimator->AddSample(1023, absl::Milliseconds(10), absl::Milliseconds(1));
  estimator->AddSample(kSampleBytes, absl::Milliseconds(10),
                       absl::ZeroDuration());
  estimator->AddSample(kSampleBytes, absl::Milliseconds(-1), absl::Seconds(1));
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, 4000000);
  EXPECT_EQ(estimator->GetEstimate().sample_count, 0U);
}

TEST(BandwidthEstimatorTest, IgnoresCacheHits) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  estimator->AddSample(kSampleBytes, absl::Milliseconds(1),
                       absl::Milliseconds(1), true);
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, 4000000);
  EXPECT_EQ(estimator->GetEstimate().sample_count, 0U);
}

TEST(BandwidthEstimatorTest, IgnoresManifestAndKeySizedRequests) {
  BandwidthEstimatorConfig config = TestConfig();
  config.min_sample_bytes = 16384;
  auto estimator = CreateBandwidthEstimator(config);
  estimator->AddSample(2000, absl::Milliseconds(50), absl::Milliseconds(5));
  estimator->AddSample(8000, absl::Milliseconds(50), absl::Milliseconds(20));
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, 4000000);
  EXPECT_EQ(estimator->GetEstimate().sample_count, 0U);
}

TEST(BandwidthEstimatorTest, ConstantThroughputConverges) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  for (int i = 0; i < 12; ++i) {
    AddThroughput(*estimator, 8000000);
  }
  EXPECT_NEAR(estimator->GetEstimate().bandwidth_bps, 8000000, 100000);
}

TEST(BandwidthEstimatorTest, StepDownReactsWithinBoundedSamples) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  for (int i = 0; i < 8; ++i) {
    AddThroughput(*estimator, 16000000);
  }
  const std::int64_t before = estimator->GetEstimate().bandwidth_bps;
  for (int i = 0; i < 5; ++i) {
    AddThroughput(*estimator, 2000000);
  }
  const std::int64_t after = estimator->GetEstimate().bandwidth_bps;
  EXPECT_LT(after, before / 2);
  EXPECT_GT(after, 2000000);
}

TEST(BandwidthEstimatorTest, StepUpRaisesEstimateWithinBoundedSamples) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  AddThroughput(*estimator, 2000000);
  for (int i = 0; i < 5; ++i) {
    AddThroughput(*estimator, 16000000);
  }
  EXPECT_GT(estimator->GetEstimate().bandwidth_bps, 4000000);
  EXPECT_LT(estimator->GetEstimate().bandwidth_bps, 16000000);
}

TEST(BandwidthEstimatorTest, FastEstimateTracksBurstsAndSlowEstimateSmooths) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  AddThroughput(*estimator, 2000000);
  const std::int64_t steady = estimator->GetEstimate().bandwidth_bps;
  AddThroughput(*estimator, 20000000);
  EXPECT_GT(estimator->GetEstimate().bandwidth_bps, steady);
  EXPECT_LT(estimator->GetEstimate().bandwidth_bps, 20000000);
}

TEST(BandwidthEstimatorTest, ChunkSamplesUseActiveTransferDuration) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  estimator->AddChunkSample(kSampleBytes, absl::Milliseconds(300),
                            absl::Milliseconds(500));
  const BandwidthEstimate estimate = estimator->GetEstimate();
  EXPECT_EQ(estimate.bandwidth_bps, 16000000);
  EXPECT_EQ(estimate.ttfb_ms, 300);
  EXPECT_EQ(estimate.sample_count, 1U);
}

TEST(BandwidthEstimatorTest, SaturatesExtremelyFastChunkSamples) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  estimator->AddChunkSample(std::numeric_limits<std::uint64_t>::max(),
                            absl::Milliseconds(1), absl::Nanoseconds(1));
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps,
            std::numeric_limits<std::int64_t>::max());
}

TEST(ActiveTransferMeasurementTest, CombinesOnlyObservedIntervalsAcrossBursts) {
  const std::vector<internal::ChunkArrival> chunks = {
      {900000, absl::Milliseconds(0)},
      {200000, absl::Milliseconds(100)},
      {300000, absl::Milliseconds(200)},
      {800000, absl::Milliseconds(1200)},
      {500000, absl::Milliseconds(1300)}};
  const auto measurement =
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(100), 500000);
  ASSERT_TRUE(measurement.has_value());
  EXPECT_EQ(measurement->bytes, 1000000U);
  EXPECT_EQ(measurement->active_transfer_time, absl::Milliseconds(300));

  auto estimator = CreateBandwidthEstimator(TestConfig());
  estimator->AddChunkSample(measurement->bytes, absl::Milliseconds(50),
                            measurement->active_transfer_time);
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, 26666666);
}

TEST(ActiveTransferMeasurementTest, DiscardsSmallBurstsIndividually) {
  const std::vector<internal::ChunkArrival> chunks = {
      {1000, absl::Milliseconds(0)},  {99, absl::Milliseconds(1)},
      {1000, absl::Milliseconds(20)}, {100, absl::Milliseconds(21)},
      {1000, absl::Milliseconds(40)}, {99, absl::Milliseconds(41)}};
  const auto measurement =
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 100);
  ASSERT_TRUE(measurement.has_value());
  EXPECT_EQ(measurement->bytes, 100U);
  EXPECT_EQ(measurement->active_transfer_time, absl::Milliseconds(1));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 101));
}

TEST(ActiveTransferMeasurementTest, DoesNotCountFirstChunkAfterIdle) {
  const std::vector<internal::ChunkArrival> chunks = {
      {1, absl::Milliseconds(0)},
      {100, absl::Milliseconds(10)},
      {10000, absl::Milliseconds(21)}};
  const auto measurement =
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(10), 100);
  ASSERT_TRUE(measurement.has_value());
  EXPECT_EQ(measurement->bytes, 100U);
  EXPECT_EQ(measurement->active_transfer_time, absl::Milliseconds(10));
  EXPECT_FALSE(internal::MeasureActiveTransfer(
      std::vector<internal::ChunkArrival>{{100, absl::ZeroDuration()},
                                          {10000, absl::Milliseconds(11)}},
      absl::Milliseconds(10), 1));
}

TEST(ActiveTransferMeasurementTest, RejectsInvalidParametersAndLittleEvidence) {
  const std::vector<internal::ChunkArrival> chunks = {
      {100, absl::ZeroDuration()}, {1, absl::Milliseconds(1)}};
  EXPECT_FALSE(internal::MeasureActiveTransfer({}, absl::Milliseconds(1), 1));
  EXPECT_FALSE(internal::MeasureActiveTransfer(
      absl::MakeConstSpan(chunks).first(1), absl::Milliseconds(1), 1));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::ZeroDuration(), 1));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(-1), 1));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::InfiniteDuration(), 1));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 0));
  EXPECT_FALSE(
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 2));
  EXPECT_TRUE(
      internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 1));
}

TEST(ActiveTransferMeasurementTest, RejectsInvalidArrivalTimesAndEmptyChunks) {
  const auto measure = [](const std::vector<internal::ChunkArrival>& chunks) {
    return internal::MeasureActiveTransfer(chunks, absl::Milliseconds(10), 1);
  };
  EXPECT_FALSE(
      measure({{1, absl::Milliseconds(-1)}, {1, absl::Milliseconds(1)}}));
  EXPECT_FALSE(measure({{1, absl::ZeroDuration()}, {1, absl::ZeroDuration()}}));
  EXPECT_FALSE(
      measure({{1, absl::Milliseconds(2)}, {1, absl::Milliseconds(1)}}));
  EXPECT_FALSE(
      measure({{1, absl::ZeroDuration()}, {1, absl::InfiniteDuration()}}));
  EXPECT_FALSE(
      measure({{1, absl::InfiniteDuration()}, {1, absl::InfiniteDuration()}}));
  EXPECT_FALSE(
      measure({{0, absl::ZeroDuration()}, {1, absl::Milliseconds(1)}}));
  EXPECT_FALSE(
      measure({{1, absl::ZeroDuration()}, {0, absl::Milliseconds(1)}}));
  EXPECT_FALSE(measure({{1, absl::ZeroDuration()},
                        {1, absl::Milliseconds(1)},
                        {1, absl::ZeroDuration()}}));
}

TEST(ActiveTransferMeasurementTest, RejectsByteOverflowWithinAndAcrossBursts) {
  constexpr auto max = std::numeric_limits<std::uint64_t>::max();
  const auto measure = [](const std::vector<internal::ChunkArrival>& chunks) {
    return internal::MeasureActiveTransfer(chunks, absl::Milliseconds(1), 1);
  };
  EXPECT_FALSE(measure({{1, absl::Milliseconds(0)},
                        {max, absl::Milliseconds(1)},
                        {1, absl::Milliseconds(2)}}));
  EXPECT_FALSE(measure({{1, absl::Milliseconds(0)},
                        {max, absl::Milliseconds(1)},
                        {1, absl::Milliseconds(3)},
                        {1, absl::Milliseconds(4)}}));
  const auto measurement =
      measure({{1, absl::Milliseconds(0)}, {max, absl::Milliseconds(1)}});
  ASSERT_TRUE(measurement.has_value());
  EXPECT_EQ(measurement->bytes, max);
}

TEST(BandwidthEstimatorTest, PublishesEstimateForQoeMetrics) {
  auto sink = std::make_shared<CapturingMetricsSink>();
  observability::SetMetricsSink(sink);
  auto estimator = CreateBandwidthEstimator(TestConfig());
  AddThroughput(*estimator, 8000000);
  observability::SetMetricsSink(nullptr);
  ASSERT_EQ(sink->records.size(), 1U);
  ASSERT_TRUE(std::holds_alternative<observability::BandwidthEstimateMetric>(
      sink->records.front().event));
  const auto& metric = std::get<observability::BandwidthEstimateMetric>(
      sink->records.front().event);
  EXPECT_EQ(metric.bandwidth_bps, 8000000);
  EXPECT_EQ(metric.sample_count, 1U);
}

settings::Snapshot SnapshotWith(
    const std::function<void(settings::Store&)>& configure) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  configure(store);
  return store.TakeSnapshot();
}

TEST(BandwidthEstimatorSettingsTest, ReadsEveryKeyOfTheEstimatorConfiguration) {
  const BandwidthEstimatorConfig defaults =
      ReadBandwidthEstimatorConfig(SnapshotWith([](settings::Store&) {}));
  EXPECT_EQ(defaults.default_bandwidth_bps, 1000000);
  EXPECT_EQ(defaults.fast_half_life_ms, 2000);
  EXPECT_EQ(defaults.slow_half_life_ms, 5000);
  EXPECT_EQ(defaults.min_sample_bytes, 16384U);

  const BandwidthEstimatorConfig configured =
      ReadBandwidthEstimatorConfig(SnapshotWith([](settings::Store& store) {
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kAbrDefaultBandwidthBps,
                             std::int64_t{10000000})
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kAbrEstimatorFastHalfLifeMs,
                             absl::Milliseconds(500))
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kAbrEstimatorSlowHalfLifeMs,
                             absl::Milliseconds(8000))
                        .ok());
        EXPECT_TRUE(store
                        .Set(settings::Layer::kIntegrator,
                             settings::kAbrBandwidthMinSampleBytes,
                             std::uint64_t{4096})
                        .ok());
      }));
  EXPECT_EQ(configured.default_bandwidth_bps, 10000000);
  EXPECT_EQ(configured.fast_half_life_ms, 500);
  EXPECT_EQ(configured.slow_half_life_ms, 8000);
  EXPECT_EQ(configured.min_sample_bytes, 4096U);
}

TEST(BandwidthEstimatorSettingsTest, TheFastHalfLifeChangesTheResponseToADrop) {
  const auto respond = [](absl::Duration fast_half_life) {
    const BandwidthEstimatorConfig config =
        ReadBandwidthEstimatorConfig(SnapshotWith([&](settings::Store& store) {
          EXPECT_TRUE(store
                          .Set(settings::Layer::kIntegrator,
                               settings::kAbrEstimatorFastHalfLifeMs,
                               fast_half_life)
                          .ok());
          EXPECT_TRUE(store
                          .Set(settings::Layer::kIntegrator,
                               settings::kAbrEstimatorSlowHalfLifeMs,
                               absl::Seconds(600))
                          .ok());
        }));
    const auto estimator = CreateBandwidthEstimator(config);
    AddThroughput(*estimator, 16000000);
    for (int sample = 0; sample < 4; ++sample) {
      AddThroughput(*estimator, 2000000);
    }
    return estimator->GetEstimate().bandwidth_bps;
  };
  const std::int64_t quick = respond(absl::Milliseconds(100));
  const std::int64_t slow = respond(absl::Seconds(60));
  EXPECT_LT(quick, slow);
  EXPECT_LT(quick, 2100000);
}

TEST(BandwidthEstimatorTest,
     ReconfigureKeepsTheEstimateAndAppliesTheNewLimits) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  AddThroughput(*estimator, 8000000);
  const BandwidthEstimate before = estimator->GetEstimate();
  ASSERT_TRUE(before.has_samples);

  BandwidthEstimatorConfig next = TestConfig();
  next.default_bandwidth_bps = 100000;
  next.min_sample_bytes = 2 * kSampleBytes;
  estimator->Reconfigure(next);
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, before.bandwidth_bps);
  EXPECT_EQ(estimator->GetEstimate().sample_count, before.sample_count);

  AddThroughput(*estimator, 1000000);
  EXPECT_EQ(estimator->GetEstimate().sample_count, before.sample_count);
}

TEST(BandwidthEstimatorTest, ReconfigureChangesTheEstimateBeforeAnySample) {
  auto estimator = CreateBandwidthEstimator(TestConfig());
  BandwidthEstimatorConfig next = TestConfig();
  next.default_bandwidth_bps = 9000000;
  estimator->Reconfigure(next);
  EXPECT_EQ(estimator->GetEstimate().bandwidth_bps, 9000000);
  EXPECT_FALSE(estimator->GetEstimate().has_samples);
}

TEST(BandwidthEstimatorTest, AShorterHalfLifeAfterReconfigureReactsFaster) {
  const auto drop = [](bool shorten) {
    BandwidthEstimatorConfig config = TestConfig();
    config.fast_half_life_ms = 60000;
    config.slow_half_life_ms = 600000;
    auto estimator = CreateBandwidthEstimator(config);
    AddThroughput(*estimator, 16000000);
    if (shorten) {
      config.fast_half_life_ms = 100;
      config.slow_half_life_ms = 100;
      estimator->Reconfigure(config);
    }
    AddThroughput(*estimator, 2000000);
    return estimator->GetEstimate().bandwidth_bps;
  };
  EXPECT_LT(drop(true), drop(false));
}

}
}
