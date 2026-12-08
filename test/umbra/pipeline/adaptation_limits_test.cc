#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/fetch/backoff.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline::test {
namespace {

class LimitsSink final : public SampleSink {
 public:
  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    return ticket == kTicket
               ? std::make_optional(penumbra::MediaTime::FromSeconds(-7))
               : std::nullopt;
  }

  [[nodiscard]] std::optional<AdaptationLimits> AdaptationLimitsFor(
      penumbra::SeekTicket ticket) override {
    ++pulls;
    if (ticket != kTicket) {
      return std::nullopt;
    }
    return limits;
  }

  void OnOpened(SourceDescription description) override {
    static_cast<void>(description);
    opened = true;
  }
  void OnOpenFailed(base::ErrorDetail detail) override {
    error = std::move(detail);
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    static_cast<void>(duration);
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    delivered += samples.size();
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
  }
  void OnSourceError(base::ErrorDetail detail) override {
    error = std::move(detail);
  }

  static constexpr penumbra::SeekTicket kTicket = 7;

  std::optional<AdaptationLimits> limits = AdaptationLimits{};
  bool opened = false;
  int pulls = 0;
  std::size_t delivered = 0;
  std::optional<base::ErrorDetail> error;
};

class LadderHarness {
 public:
  explicit LadderHarness(std::optional<settings::Snapshot> snapshot = {},
                         std::int64_t forward_goal_ms = 30'000)
      : transport_(
            std::make_shared<LadderTransport>(ReadLadderSegmentFixture())),
        sink_(std::make_shared<LimitsSink>()) {
    AdaptiveSourceConfig config;
    config.presentation = MakeLadderPresentation();
    config.manifest_url = "https://cdn.example/manifest.mpd";
    config.transport = transport_;
    runner_ =
        environment_.CreateSequencedTaskRunner(base::TaskPriority::kControl);
    config.runner = runner_;
    config.clock = &environment_.clock();
    config.jitter = std::make_shared<fetch::SeededJitter>(1);
    config.fetch.max_concurrent_requests = 1;
    config.buffer.forward_goal_ms = forward_goal_ms;
    config.settings = std::move(snapshot);
    auto created = AdaptiveSource::Create(std::move(config));
    EXPECT_TRUE(created.ok()) << created.status();
    if (created.ok()) {
      source_ = std::move(*created);
    }
  }

  LadderHarness(const LadderHarness&) = delete;
  LadderHarness& operator=(const LadderHarness&) = delete;

  ~LadderHarness() {
    if (source_ != nullptr) {
      runner_->PostTask([this] { source_->Close(); });
      environment_.RunUntilIdle();
    }
  }

  void Start() {
    runner_->PostTask([this] { source_->Open(sink_); });
    environment_.RunUntilIdle();
    Request();
  }

  void Step() {
    transport_->Pump();
    environment_.RunUntilIdle();
    environment_.FastForwardBy(absl::Seconds(4));
    Request();
  }

  void Steps(int count) {
    for (int step = 0; step < count; ++step) {
      Step();
    }
  }

  LimitsSink& sink() { return *sink_; }
  AdaptiveSource& source() { return *source_; }
  [[nodiscard]] std::vector<std::string> Renditions() const {
    return LadderRenditions(transport_->Urls());
  }

 private:
  void Request() {
    runner_->PostTask([this] {
      source_->RequestSamples(LimitsSink::kTicket, 1,
                              std::numeric_limits<std::size_t>::max());
    });
    environment_.RunUntilIdle();
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<LadderTransport> transport_;
  std::shared_ptr<LimitsSink> sink_;
  std::unique_ptr<AdaptiveSource> source_;
};

AdaptationLimits Limits(std::int32_t display_width, std::int32_t display_height,
                        std::int32_t overload_height = 0,
                        bool cap_to_display = true, bool automatic = true) {
  return {.automatic = automatic,
          .cap_to_display = cap_to_display,
          .output = {.display_width = display_width,
                     .display_height = display_height,
                     .overload_height = overload_height}};
}

std::vector<std::string> After(const std::vector<std::string>& renditions,
                               std::size_t skip) {
  return {renditions.begin() + static_cast<std::ptrdiff_t>(skip),
          renditions.end()};
}

bool Requested(const std::vector<std::string>& renditions,
               const std::string& id) {
  return std::ranges::find(renditions, id) != renditions.end();
}

constexpr std::size_t kBeforeTheFirstDecision = 2;

void ExpectSettledOn(const LadderHarness& harness, const std::string& id) {
  const std::vector<std::string> renditions = harness.Renditions();
  ASSERT_GT(renditions.size(), kBeforeTheFirstDecision + 2);
  for (const std::string& rendition : After(renditions, 3)) {
    EXPECT_EQ(rendition, id);
  }
}

TEST(AdaptationLimitsTest, WithoutLimitsTheTopRenditionIsChosen) {
  LadderHarness harness;
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
  EXPECT_EQ(harness.source().SelectedVideoTrackId(), "p2160");
  EXPECT_GT(harness.sink().pulls, 0);
}

TEST(AdaptationLimitsTest, ASinkWithoutAnAnswerMeansDefaultLimits) {
  LadderHarness harness;
  harness.sink().limits = std::nullopt;
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
}

TEST(AdaptationLimitsTest, ADisplayOf1280By720NeverSelectsAbove720) {
  LadderHarness harness;
  harness.sink().limits = Limits(1280, 720);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, APhoneInPortraitNeverSelectsAbove720) {
  LadderHarness harness;
  harness.sink().limits = Limits(1179, 2556);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, ADisplayJustAbove720PlaysTheNextRendition) {
  LadderHarness harness;
  harness.sink().limits = Limits(1300, 900);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadOf1080NeverSelects1080OrAbove) {
  LadderHarness harness;
  harness.sink().limits = Limits(0, 0, 1080);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadOf2160CapsAt1080) {
  LadderHarness harness;
  harness.sink().limits = Limits(0, 0, 2160);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadAtTheLowestHeightKeepsTheLowest) {
  LadderHarness harness;
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.source().SelectedVideoTrackId(), "p2160");
  harness.sink().limits = Limits(0, 0, 360);
  harness.Steps(4);
  const std::vector<std::string> renditions = harness.Renditions();
  EXPECT_EQ(After(renditions, renditions.size() - 2),
            (std::vector<std::string>{"p360", "p360"}));
  EXPECT_EQ(harness.source().SelectedVideoTrackId(), "p360");
}

TEST(AdaptationLimitsTest, AnOverloadStillAppliesWithTheDisplayCapOff) {
  LadderHarness harness;
  harness.sink().limits = Limits(0, 0, 1080, false);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
}

TEST(AdaptationLimitsTest, ManualSelectionIsKeptThroughTenTransfers) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.sink().limits = Limits(0, 0, 0, true, false);
  harness.Start();
  harness.Steps(10);
  const std::vector<std::string> renditions = harness.Renditions();
  ASSERT_GE(renditions.size(), 10U);
  EXPECT_EQ(std::ranges::count(renditions, "p360"),
            static_cast<std::ptrdiff_t>(renditions.size()));
  EXPECT_EQ(harness.source().SelectedVideoTrackId(), "p360");
}

TEST(AdaptationLimitsTest, WithTheDisplayCapOffTheDisplayIsIgnored) {
  LadderHarness harness;
  harness.sink().limits = Limits(1280, 720, 0, false);
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
}

TEST(AdaptationLimitsTest, ALimitThatChangesAppliesToTheNextRequest) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.source().SelectedVideoTrackId(), "p2160");
  const std::size_t before = harness.Renditions().size();
  harness.sink().limits = Limits(1280, 720);
  harness.Steps(4);
  const std::vector<std::string> later = After(harness.Renditions(), before);
  ASSERT_GE(later.size(), 3U);
  EXPECT_EQ(later.back(), "p720");
  EXPECT_EQ(later[later.size() - 2], "p720");
  EXPECT_EQ(harness.source().SelectedVideoTrackId(), "p720");
  const std::size_t lowered = harness.Renditions().size();
  harness.sink().limits = Limits(3840, 2160);
  harness.Steps(4);
  EXPECT_EQ(harness.Renditions().back(), "p2160");
  EXPECT_GT(harness.Renditions().size(), lowered);
}

settings::Snapshot SnapshotWith(std::int64_t max_height,
                                std::int64_t max_bitrate_bps) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator, settings::kAbrMaxHeight,
                       max_height)
                  .ok());
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kAbrMaxBitrateBps, max_bitrate_bps)
                  .ok());
  return store.TakeSnapshot();
}

TEST(AdaptationLimitsTest, TheLoadSettingsCapTheHeight) {
  LadderHarness harness(SnapshotWith(1080, 0));
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, TheLoadSettingsCapTheBitrate) {
  LadderHarness harness(SnapshotWith(0, 3'000'000));
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p720");
}

TEST(AdaptationLimitsTest, TheLoadCapAndTheDisplayCapTheLowerWins) {
  LadderHarness harness(SnapshotWith(720, 0));
  harness.sink().limits = Limits(1920, 1080);
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p720");
}

}
}
