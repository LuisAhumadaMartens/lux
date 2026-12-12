#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/fetch/backoff.h"
#include "umbra/manifest/presentation.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/statistics.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline::test {
namespace {

constexpr int kRampSteps = 4;

class LimitsSink final : public SampleSink {
 public:
  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    return ticket == kTicket ? std::make_optional(penumbra::MediaTime::Zero())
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

  void OnRenditionCap(penumbra::SeekTicket ticket,
                      const std::optional<RenditionCap>& cap) override {
    caps.emplace_back(ticket, cap);
  }

  static constexpr penumbra::SeekTicket kTicket = 7;

  std::vector<std::pair<penumbra::SeekTicket, std::optional<RenditionCap>>>
      caps;

  std::optional<AdaptationLimits> limits = AdaptationLimits{};
  bool opened = false;
  int pulls = 0;
  std::size_t delivered = 0;
  std::optional<base::ErrorDetail> error;
};

class LadderCapabilities final : public penumbra::CapabilityProvider {
 public:
  [[nodiscard]] absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    ++queries;
    if (fail) {
      return absl::UnavailableError("the port cannot answer");
    }
    const auto& video = std::get<penumbra::VideoInfo>(request.stream.format);
    heights.push_back(video.coded_height);
    const bool codec_supported =
        unsupported_codec_prefix.empty() ||
        !request.stream.codec_string.starts_with(unsupported_codec_prefix);
    const bool supported = codec_supported && !nothing_supported;
    return penumbra::DecodingCapability{
        .supported = supported,
        .smooth = supported && video.coded_height <= smooth_up_to_height,
        .power_efficient = false,
        .preferred_output_mode = penumbra::OutputMode::kTexture,
        .accepts_fragments = false};
  }

  [[nodiscard]] absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

  bool fail = false;
  bool nothing_supported = false;
  std::int32_t smooth_up_to_height = std::numeric_limits<std::int32_t>::max();
  std::string unsupported_codec_prefix;
  mutable int queries = 0;
  mutable std::vector<std::int32_t> heights;
};

struct HarnessOptions {
  std::optional<settings::Snapshot> snapshot;
  std::int64_t forward_goal_ms = 60'000;
  std::shared_ptr<const penumbra::CapabilityProvider> capabilities;
  std::map<std::string, std::string> codecs;
  std::shared_ptr<const manifest::Presentation> presentation;
};

class LadderHarness {
 public:
  explicit LadderHarness(std::optional<settings::Snapshot> snapshot = {},
                         std::int64_t forward_goal_ms = 60'000)
      : LadderHarness(HarnessOptions{.snapshot = std::move(snapshot),
                                     .forward_goal_ms = forward_goal_ms,
                                     .capabilities = nullptr,
                                     .codecs = {},
                                     .presentation = nullptr}) {}

  explicit LadderHarness(HarnessOptions options)
      : transport_(
            std::make_shared<LadderTransport>(ReadLadderSegmentFixture(), 2)),
        sink_(std::make_shared<LimitsSink>()) {
    AdaptiveSourceConfig config;
    config.presentation = options.presentation != nullptr
                              ? options.presentation
                              : MakeLadderPresentation(false, options.codecs);
    config.manifest_url = "https://cdn.example/manifest.mpd";
    config.transport = transport_;
    runner_ =
        environment_.CreateSequencedTaskRunner(base::TaskPriority::kControl);
    config.runner = runner_;
    config.clock = &environment_.clock();
    config.jitter = std::make_shared<fetch::SeededJitter>(1);
    config.fetch.max_concurrent_requests = 1;
    config.buffer.forward_goal_ms = options.forward_goal_ms;
    config.settings = std::move(options.snapshot);
    config.capabilities = std::move(options.capabilities);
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
    for (int step = 0; step < count + kRampSteps; ++step) {
      Step();
    }
  }

  void UpdatePresentation(const std::map<std::string, std::string>& codecs) {
    runner_->PostTask(
        [this, presentation = MakeLadderPresentation(false, codecs)] {
          EXPECT_TRUE(source_->UpdatePresentation(presentation).ok());
        });
    environment_.RunUntilIdle();
  }

  bool Restart(int64_t earliest_seconds, int64_t latest_seconds) {
    bool restarted = false;
    runner_->PostTask([&] {
      restarted = source_->RestartTrack(
          LimitsSink::kTicket, 1,
          {.earliest = penumbra::MediaTime::FromSeconds(earliest_seconds),
           .latest = penumbra::MediaTime::FromSeconds(latest_seconds)});
    });
    environment_.RunUntilIdle();
    return restarted;
  }

  VideoReplacement ReplacementBelow(std::int32_t height) {
    VideoReplacement replacement = VideoReplacement::kUnavailable;
    runner_->PostTask(
        [&] { replacement = source_->VideoReplacementBelow(height); });
    environment_.RunUntilIdle();
    return replacement;
  }

  bool Select(const std::string& id) {
    bool selected = false;
    runner_->PostTask([&] { selected = source_->SelectVideoTrack(id); });
    environment_.RunUntilIdle();
    return selected;
  }

  LimitsSink& Sink() { return *sink_; }
  AdaptiveSource& Source() { return *source_; }
  [[nodiscard]] const std::vector<std::string>& Urls() const {
    return transport_->Urls();
  }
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

constexpr std::size_t kBeforeTheFirstDecision = 2 + kRampSteps;

void ExpectSettledOn(const LadderHarness& harness, const std::string& id) {
  const std::vector<std::string> renditions = harness.Renditions();
  ASSERT_GT(renditions.size(), kBeforeTheFirstDecision + 2);
  for (const std::string& rendition : After(renditions, 3 + kRampSteps)) {
    EXPECT_EQ(rendition, id);
  }
}

TEST(AdaptationLimitsTest, WithoutLimitsTheTopRenditionIsChosen) {
  LadderHarness harness;
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  EXPECT_GT(harness.Sink().pulls, 0);
}

TEST(AdaptationLimitsTest, ASinkWithoutAnAnswerMeansDefaultLimits) {
  LadderHarness harness;
  harness.Sink().limits = std::nullopt;
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
}

TEST(AdaptationLimitsTest, ADisplayOf1280By720NeverSelectsAbove720) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1280, 720);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, APhoneInPortraitNeverSelectsAbove720) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1179, 2556);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, ADisplayJustAbove720PlaysTheNextRendition) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1300, 900);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadOf1080NeverSelects1080OrAbove) {
  LadderHarness harness;
  harness.Sink().limits = Limits(0, 0, 1080);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadOf2160CapsAt1080) {
  LadderHarness harness;
  harness.Sink().limits = Limits(0, 0, 2160);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, AnOverloadAtTheLowestHeightKeepsTheLowest) {
  LadderHarness harness;
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  harness.Sink().limits = Limits(0, 0, 360);
  harness.Steps(4);
  const std::vector<std::string> renditions = harness.Renditions();
  EXPECT_EQ(After(renditions, renditions.size() - 2),
            (std::vector<std::string>{"p360", "p360"}));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p360");
}

TEST(AdaptationLimitsTest, AnOverloadStillAppliesWithTheDisplayCapOff) {
  LadderHarness harness;
  harness.Sink().limits = Limits(0, 0, 1080, false);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
}

TEST(AdaptationLimitsTest, TheDisplayCapIsReportedToTheSink) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1280, 720);
  harness.Start();
  harness.Steps(6);
  ASSERT_FALSE(harness.Sink().caps.empty());
  for (const auto& [ticket, cap] : harness.Sink().caps) {
    EXPECT_EQ(ticket, LimitsSink::kTicket);
    ASSERT_TRUE(cap.has_value());
    EXPECT_EQ(cap->height, 720);
    EXPECT_EQ(cap->reason, player::RenditionCapReason::kDisplay);
  }
}

TEST(AdaptationLimitsTest, AnOverloadBelowTheDisplayIsReportedAsDecode) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1920, 1080, 720);
  harness.Start();
  harness.Steps(6);
  ASSERT_FALSE(harness.Sink().caps.empty());
  const auto& cap = harness.Sink().caps.back().second;
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 360);
  EXPECT_EQ(cap->reason, player::RenditionCapReason::kDecode);
}

TEST(AdaptationLimitsTest, NoLimitReportsNoCap) {
  LadderHarness harness;
  harness.Start();
  harness.Steps(6);
  ASSERT_FALSE(harness.Sink().caps.empty());
  for (const auto& entry : harness.Sink().caps) {
    EXPECT_FALSE(entry.second.has_value());
  }
}

TEST(AdaptationLimitsTest, AManualSelectionReportsNothing) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Sink().limits = Limits(1280, 720, 0, true, false);
  harness.Start();
  harness.Steps(6);
  EXPECT_TRUE(harness.Sink().caps.empty());
}

TEST(AdaptationLimitsTest, ManualSelectionIsKeptThroughTenTransfers) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Sink().limits = Limits(0, 0, 0, true, false);
  harness.Start();
  harness.Steps(10);
  const std::vector<std::string> renditions = harness.Renditions();
  ASSERT_GE(renditions.size(), 10U);
  EXPECT_EQ(std::ranges::count(renditions, "p360"),
            static_cast<std::ptrdiff_t>(renditions.size()));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p360");
}

TEST(AdaptationLimitsTest, WithTheDisplayCapOffTheDisplayIsIgnored) {
  LadderHarness harness;
  harness.Sink().limits = Limits(1280, 720, 0, false);
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
}

TEST(AdaptationLimitsTest, ALimitThatChangesAppliesToTheNextRequest) {
  LadderHarness harness(std::nullopt, 120'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  const std::size_t before = harness.Renditions().size();
  harness.Sink().limits = Limits(1280, 720);
  harness.Steps(4);
  const std::vector<std::string> later = After(harness.Renditions(), before);
  ASSERT_GE(later.size(), 3U);
  EXPECT_EQ(later.back(), "p720");
  EXPECT_EQ(later[later.size() - 2], "p720");
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p720");
  const std::size_t lowered = harness.Renditions().size();
  harness.Sink().limits = Limits(3840, 2160);
  harness.Steps(4);
  EXPECT_EQ(harness.Renditions().back(), "p2160");
  EXPECT_GT(harness.Renditions().size(), lowered);
}

TEST(AdaptationLimitsTest, ARestartDecidesAgainUnderTheCurrentLimits) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  harness.Sink().limits = Limits(0, 0, 1080);
  const std::size_t before = harness.Urls().size();
  ASSERT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p720");
  harness.Steps(2);
  const std::vector<std::string> later = After(harness.Urls(), before);
  ASSERT_FALSE(later.empty());
  EXPECT_EQ(later.front(), "https://cdn.example/p720/1.m4s");
  for (const std::string& url : later) {
    EXPECT_TRUE(url.starts_with("https://cdn.example/p720/")) << url;
  }
}

TEST(AdaptationLimitsTest, ARestartRequestsNothingAtTheOldFrontier) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  harness.Sink().limits = Limits(0, 0, 1080);
  const std::size_t before = harness.Urls().size();
  ASSERT_TRUE(harness.Restart(20, 28));
  const std::vector<std::string> later = After(harness.Urls(), before);
  ASSERT_FALSE(later.empty());
  EXPECT_EQ(later.front(), "https://cdn.example/p720/5.m4s");
}

TEST(AdaptationLimitsTest, ARefusedRestartLeavesTheRenditionAlone) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  harness.Sink().limits = Limits(0, 0, 1080);
  const std::size_t before = harness.Urls().size();
  EXPECT_FALSE(harness.Restart(-1, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  EXPECT_EQ(harness.Urls().size(), before);
  EXPECT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p720");
}

TEST(AdaptationLimitsTest, AReplacementBelowTheOverloadIsAvailable) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  harness.Sink().limits = Limits(0, 0, 1080);
  EXPECT_EQ(harness.ReplacementBelow(1080), VideoReplacement::kAvailable);
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
}

TEST(AdaptationLimitsTest, AnOverloadAtTheLowestRenditionHasNoReplacement) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  harness.Sink().limits = Limits(0, 0, 360);
  EXPECT_EQ(harness.ReplacementBelow(360), VideoReplacement::kUnavailable);
}

TEST(AdaptationLimitsTest, AManualChoiceHasNoReplacement) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_TRUE(harness.Select("p1080"));
  harness.Sink().limits = Limits(0, 0, 1080);
  EXPECT_EQ(harness.ReplacementBelow(1080), VideoReplacement::kUnavailable);
}

TEST(AdaptationLimitsTest, AutomaticSelectionOffHasNoReplacement) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  harness.Sink().limits = Limits(0, 0, 1080, true, false);
  EXPECT_EQ(harness.ReplacementBelow(1080), VideoReplacement::kUnavailable);
}

TEST(AdaptationLimitsTest, ALowerRenditionInAnotherSetIsNotAReplacement) {
  manifest::Presentation presentation = *MakeLadderPresentation();
  const manifest::Period& source_period = *presentation.periods.front();
  manifest::Period period;
  period.id = source_period.id;
  period.start = source_period.start;
  period.duration = source_period.duration;
  const auto& tracks = source_period.switching_sets.front()->tracks;
  manifest::SwitchingSet high;
  high.id = manifest::SwitchingSetId("high");
  high.type = penumbra::StreamType::kVideo;
  high.tracks.push_back(tracks[2]);
  manifest::SwitchingSet low;
  low.id = manifest::SwitchingSetId("low");
  low.type = penumbra::StreamType::kVideo;
  low.tracks.push_back(tracks[0]);
  period.switching_sets.push_back(manifest::Freeze(std::move(high)));
  period.switching_sets.push_back(manifest::Freeze(std::move(low)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  LadderHarness harness(HarnessOptions{
      .snapshot = std::nullopt,
      .forward_goal_ms = 60'000,
      .capabilities = nullptr,
      .codecs = {},
      .presentation = std::make_shared<const manifest::Presentation>(
          std::move(presentation))});
  harness.Start();
  harness.Steps(2);
  ASSERT_EQ(harness.Source().SelectedVideoTrackId(), "p1080");
  harness.Sink().limits = Limits(0, 0, 1080);
  EXPECT_EQ(harness.ReplacementBelow(1080), VideoReplacement::kUnavailable);
  const std::size_t before = harness.Urls().size();
  EXPECT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p1080");
  EXPECT_GT(harness.Urls().size(), before);
}

TEST(AdaptationLimitsTest, ARestartWithUnchangedLimitsKeepsTheRendition) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
}

TEST(AdaptationLimitsTest, ARestartKeepsAManualVideoChoice) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  ASSERT_TRUE(harness.Select("p1080"));
  harness.Sink().limits = Limits(0, 0, 360);
  ASSERT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p1080");
}

TEST(AdaptationLimitsTest, ARestartWithAutomaticSelectionOffKeepsTheRendition) {
  LadderHarness harness(std::nullopt, 60'000);
  harness.Start();
  harness.Steps(3);
  harness.Sink().limits = Limits(0, 0, 1080, true, false);
  ASSERT_TRUE(harness.Restart(4, 12));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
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
  harness.Sink().limits = Limits(1920, 1080);
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p720");
}

HarnessOptions WithCapabilities(
    const std::shared_ptr<LadderCapabilities>& capabilities,
    std::map<std::string, std::string> codecs = {}) {
  return {.snapshot = std::nullopt,
          .forward_goal_ms = 60'000,
          .capabilities = capabilities,
          .codecs = std::move(codecs),
          .presentation = nullptr};
}

TEST(AdaptationLimitsTest,
     ARenditionTheDecoderCannotPlaySmoothlyIsNeverChosen) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->smooth_up_to_height = 1080;
  LadderHarness harness(WithCapabilities(capabilities));
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p1080");
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p1080");
}

TEST(AdaptationLimitsTest, AnUnsupportedCodecInAMixedSetIsNeverChosen) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->unsupported_codec_prefix = "hvc1";
  LadderHarness harness(
      WithCapabilities(capabilities, {{"p360", "avc1.64001f"},
                                      {"p720", "avc1.64001f"},
                                      {"p1080", "hvc1.1.6.L93.B0"},
                                      {"p2160", "hvc1.1.6.L153.B0"}}));
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
  EXPECT_FALSE(Requested(harness.Renditions(), "p1080"));
  EXPECT_FALSE(Requested(harness.Renditions(), "p2160"));
}

TEST(AdaptationLimitsTest, TheProviderIsAskedOncePerRenditionNotPerDecision) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  LadderHarness harness(WithCapabilities(capabilities));
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p2160");
  EXPECT_GT(harness.Sink().pulls, 4);
  EXPECT_EQ(capabilities->queries, 4);
  std::ranges::sort(capabilities->heights);
  EXPECT_EQ(capabilities->heights,
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(AdaptationLimitsTest, AChangedCodecIsQueriedWhenTheTrackIdIsReused) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->unsupported_codec_prefix = "hvc1";
  LadderHarness harness(
      WithCapabilities(capabilities, {{"p2160", "hvc1.1.6.L153.B0"}}));
  harness.Start();
  harness.Steps(4);
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p1080");
  EXPECT_EQ(capabilities->queries, 4);

  harness.UpdatePresentation({});
  harness.Steps(4);
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p2160");
  EXPECT_EQ(capabilities->queries, 5);
}

TEST(AdaptationLimitsTest, ATrackWithNoCodecStaysEligible) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  LadderHarness harness(WithCapabilities(capabilities, {{"p2160", ""}}));
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
  EXPECT_EQ(capabilities->queries, 3);
}

TEST(AdaptationLimitsTest,
     AFailedQueryLeavesEveryRenditionEligibleAndIsNotRepeated) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->fail = true;
  LadderHarness harness(WithCapabilities(capabilities));
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p2160");
  EXPECT_EQ(capabilities->queries, 1);
  EXPECT_FALSE(harness.Sink().error.has_value());

  capabilities->fail = false;
  harness.UpdatePresentation({});
  harness.Steps(3);
  EXPECT_EQ(capabilities->queries, 5);
}

TEST(AdaptationLimitsTest, ASetWithNoSupportedRenditionKeepsTheCurrentOne) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->nothing_supported = true;
  LadderHarness harness(WithCapabilities(capabilities));
  harness.Start();
  harness.Steps(6);
  EXPECT_EQ(harness.Source().SelectedVideoTrackId(), "p360");
  EXPECT_EQ(std::ranges::count(harness.Renditions(), "p360"),
            static_cast<std::ptrdiff_t>(harness.Renditions().size()));
  EXPECT_FALSE(harness.Sink().error.has_value());
}

TEST(AdaptationLimitsTest, CapabilitiesAndTheDisplayCapTheLowerWins) {
  auto capabilities = std::make_shared<LadderCapabilities>();
  capabilities->smooth_up_to_height = 1080;
  LadderHarness harness(WithCapabilities(capabilities));
  harness.Sink().limits = Limits(1280, 720);
  harness.Start();
  harness.Steps(8);
  ExpectSettledOn(harness, "p720");
}

TEST(AdaptationLimitsTest, WithoutAProviderEveryRenditionIsEligible) {
  LadderHarness harness(WithCapabilities(nullptr));
  harness.Start();
  harness.Steps(6);
  ExpectSettledOn(harness, "p2160");
}

}
}
