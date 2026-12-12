#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_port.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "player_fixture.h"
#include "umbra/fetch/backoff.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/player.h"

namespace umbra::player::test {
namespace {

constexpr std::size_t kUncappedRequests = 3;
constexpr uint32_t kLadderVideoTrack = 1;

class AdaptationLimitsPlayerTest : public PlayerFixture {
 protected:
  void SetUp() override {
    transport_ = std::make_shared<pipeline::test::LadderTransport>(
        pipeline::test::ReadLadderSegmentFixture());
    source_factory_ = [this](std::string_view) {
      pipeline::AdaptiveSourceConfig config;
      config.presentation = pipeline::test::MakeLadderPresentation(true);
      config.manifest_url = "https://cdn.example/manifest.mpd";
      config.transport = transport_;
      config.runner = sequence_runner_;
      config.clock = &env_.clock();
      config.jitter = std::make_shared<fetch::SeededJitter>(1);
      config.fetch.max_concurrent_requests = 1;
      config.buffer.forward_goal_ms = 60'000;
      config.settings = resolved_settings_.back();
      auto created = pipeline::AdaptiveSource::Create(std::move(config));
      EXPECT_TRUE(created.ok());
      return created.ok()
                 ? std::unique_ptr<pipeline::SampleSource>(std::move(*created))
                 : nullptr;
    };
    Create();
  }

  void Start() {
    Do([this] {
      ASSERT_FALSE(player_->settings().Set("abr.default_bandwidth_bps",
                                           std::int64_t{1'000'000'000}));
    });
    SetSrc("https://cdn.example/manifest.mpd");
    for (int attempt = 0; attempt < 3 && Fake() == nullptr; ++attempt) {
      transport_->Pump();
      env_.RunUntilIdle();
    }
    ASSERT_NE(Fake(), nullptr);
    Preroll(1);
    Do([this] { Fake()->SetMediaTime(penumbra::MediaTime::Zero()); });
  }

  void SetOutput(std::int32_t width, std::int32_t height,
                 std::int32_t overload) {
    Do([this, width, height, overload] {
      Fake()->SetOutputConditions({.display_width = width,
                                   .display_height = height,
                                   .overload_height = overload});
    });
  }

  void Step() {
    Do([this] {
      static_cast<void>(Fake()->RequestData(kLadderVideoTrack, 50));
    });
    transport_->Pump();
    env_.RunUntilIdle();
    env_.FastForwardBy(absl::Seconds(4));
  }

  void Steps(int count) {
    for (int step = 0; step < count; ++step) {
      Step();
    }
  }

  [[nodiscard]] std::vector<std::string> Renditions() const {
    return pipeline::test::LadderRenditions(transport_->Urls());
  }

  [[nodiscard]] std::vector<std::string> Settled(std::size_t skip) const {
    const std::vector<std::string> all = Renditions();
    EXPECT_GT(all.size(), skip);
    return {
        all.begin() + static_cast<std::ptrdiff_t>(std::min(skip, all.size())),
        all.end()};
  }

  static void ExpectOnly(const std::vector<std::string>& renditions,
                         const std::string& id) {
    ASSERT_FALSE(renditions.empty());
    for (const std::string& rendition : renditions) {
      EXPECT_EQ(rendition, id);
    }
  }

  std::shared_ptr<pipeline::test::LadderTransport> transport_;
};

TEST_F(AdaptationLimitsPlayerTest, TheFirstRequestsAreNotCappedByTheDisplay) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(1);
  EXPECT_EQ(Renditions().front(), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       RequestsAfterTheFirstSegmentStayWithinTheDisplayCap) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p720");
  const std::vector<std::string> renditions = Renditions();
  EXPECT_EQ(std::ranges::count(renditions, "p1080"), 0);
}

TEST_F(AdaptationLimitsPlayerTest, LoweringTheOverloadMovesTheNextRequestDown) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  ASSERT_EQ(Renditions().back(), "p720");
  const std::size_t before = Renditions().size();
  SetOutput(1280, 720, 720);
  Steps(3);
  const std::vector<std::string> after = Settled(before + 1);
  ExpectOnly(after, "p360");
}

TEST_F(AdaptationLimitsPlayerTest, AnOverloadIsNotLiftedByALaterHigherReport) {
  Start();
  SetOutput(0, 0, 1080);
  Steps(3);
  SetOutput(0, 0, 2160);
  Steps(3);
  ExpectOnly(Settled(kUncappedRequests), "p720");
}

TEST_F(AdaptationLimitsPlayerTest, TheMaxHeightSettingCapsALoad) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.max_height", std::int64_t{1080}));
  });
  Start();
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p1080");
}

TEST_F(AdaptationLimitsPlayerTest, TheMaxHeightSettingAppliesFromTheNextLoad) {
  Start();
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.max_height", std::int64_t{1080}));
  });
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest, TheDisplayCapCanBeSwitchedOffBeforeTheLoad) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.cap_to_viewport", false));
  });
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(0), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       TurningAdaptationOffKeepsTheSelectedRendition) {
  Do([this] { ASSERT_FALSE(player_->settings().Set("abr.enabled", false)); });
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(0), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       TurningAdaptationOffDuringPlaybackKeepsTheCurrentRendition) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  ASSERT_EQ(Renditions().back(), "p720");
  Do([this] { ASSERT_FALSE(player_->settings().Set("abr.enabled", false)); });
  SetOutput(1280, 720, 720);
  const std::size_t before = Renditions().size();
  Steps(4);
  ExpectOnly(Settled(before), "p720");
}

std::vector<uint8_t> ReadFixture(const std::string& name) {
  std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/" + name,
                      std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

class RenditionTransport final : public penumbra::HttpTransport {
 public:
  void Serve(std::string rendition, std::vector<uint8_t> body) {
    bodies_[std::move(rendition)] = std::move(body);
  }

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls_.push_back(request.url);
    const std::string rendition =
        pipeline::test::LadderRenditions({request.url}).front();
    penumbra::test::HttpScript script;
    script.request_start = absl::ZeroDuration();
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(2);
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(bodies_.at(rendition)),
         .arrival_time = absl::Milliseconds(2)});
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

  [[nodiscard]] const std::vector<std::string>& Urls() const { return urls_; }

 private:
  std::map<std::string, std::vector<uint8_t>> bodies_;
  std::vector<std::string> urls_;
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
};

constexpr pipeline::test::LadderStep kSmall = {
    .id = "p90", .width = 160, .height = 90, .bandwidth_bps = 400'000};
constexpr pipeline::test::LadderStep kLarge = {
    .id = "p180", .width = 320, .height = 180, .bandwidth_bps = 1'500'000};

std::shared_ptr<const manifest::Presentation> MakeTwoRungPresentation() {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kDash;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration =
      penumbra::TimeDelta::FromSeconds(pipeline::test::kLadderSegmentCount * 4);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(pipeline::test::MakeLadderTrack(kLarge, "avc1.64001f"));
  set.tracks.push_back(pipeline::test::MakeLadderTrack(kSmall, "avc1.64001f"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

class OverloadReplacementPlayerTest : public PlayerFixture {
 protected:
  void SetUp() override {
    transport_ = std::make_shared<RenditionTransport>();
    transport_->Serve("p90", ReadFixture("abr_baseline_160x90.mp4"));
    transport_->Serve("p180", ReadFixture("abr_high_320x180.mp4"));
    source_factory_ = [this](std::string_view) {
      pipeline::AdaptiveSourceConfig config;
      config.presentation = MakeTwoRungPresentation();
      config.manifest_url = "https://cdn.example/manifest.mpd";
      config.transport = transport_;
      config.runner = sequence_runner_;
      config.clock = &env_.clock();
      config.jitter = std::make_shared<fetch::SeededJitter>(1);
      config.fetch.max_concurrent_requests = 1;
      config.buffer.forward_goal_ms = 60'000;
      config.settings = resolved_settings_.back();
      auto created = pipeline::AdaptiveSource::Create(std::move(config));
      EXPECT_TRUE(created.ok());
      return created.ok()
                 ? std::unique_ptr<pipeline::SampleSource>(std::move(*created))
                 : nullptr;
    };
    Create();
    Do([this] {
      ASSERT_FALSE(player_->settings()
                       .Set("buffer.forward_goal_ms", std::int64_t{30'000})
                       .has_value());
      ASSERT_FALSE(
          player_->settings()
              .Set("abr.default_bandwidth_bps", std::int64_t{100'000'000})
              .has_value());
    });
  }

  void Start() {
    SetSrc("https://cdn.example/manifest.mpd");
    for (int attempt = 0; attempt < 3 && Fake() == nullptr; ++attempt) {
      transport_->Pump();
      env_.RunUntilIdle();
    }
    ASSERT_NE(Fake(), nullptr);
    Preroll(1);
    Do([this] { Fake()->SetMediaTime(penumbra::MediaTime::Zero()); });
    StartPlayback();
    PortState(penumbra::PlayerState::kPresenting);
  }

  void Step() {
    Do([this] {
      static_cast<void>(Fake()->RequestData(kLadderVideoTrack, 50));
    });
    transport_->Pump();
    env_.RunUntilIdle();
    env_.FastForwardBy(absl::Seconds(4));
  }

  void Steps(int count) {
    for (int step = 0; step < count; ++step) {
      Step();
    }
  }

  [[nodiscard]] std::vector<std::string> Renditions() const {
    return pipeline::test::LadderRenditions(transport_->Urls());
  }

  [[nodiscard]] std::vector<int32_t> AnnouncedHeights() {
    std::vector<int32_t> heights;
    for (const penumbra::EncodedSample& sample : Fake()->Samples()) {
      if (sample.track_id == kLadderVideoTrack &&
          sample.config_change != nullptr) {
        heights.push_back(
            std::get<penumbra::VideoInfo>(sample.config_change->format)
                .coded_height);
      }
    }
    return heights;
  }

  std::shared_ptr<RenditionTransport> transport_;
};

TEST_F(OverloadReplacementPlayerTest, AnOverloadReplacesTheBufferedRendition) {
  Start();
  Steps(1);
  ASSERT_TRUE(AnnouncedHeights().empty());
  const std::size_t before = Renditions().size();
  ASSERT_GT(before, 0U);
  for (const std::string& rendition : Renditions()) {
    ASSERT_EQ(rendition, "p180");
  }
  Do([this] {
    Fake()->SetOutputConditions(
        {.display_width = 0, .display_height = 0, .overload_height = 180});
  });
  env_.FastForwardBy(absl::Seconds(1));
  Steps(6);
  const std::vector<std::string> renditions = Renditions();
  ASSERT_GT(renditions.size(), before);
  for (std::size_t index = before; index < renditions.size(); ++index) {
    EXPECT_EQ(renditions[index], "p90");
  }
  EXPECT_EQ(AnnouncedHeights(), (std::vector<int32_t>{96}));
  EXPECT_EQ(port_.PlayersCreated(), 1);
}

TEST_F(OverloadReplacementPlayerTest,
       WithoutAnOverloadTheBufferedRenditionStays) {
  Start();
  Steps(7);
  for (const std::string& rendition : Renditions()) {
    EXPECT_EQ(rendition, "p180");
  }
  EXPECT_TRUE(AnnouncedHeights().empty());
}

class AdaptationLimitsHookTest : public PlayerFixture {
 protected:
  void SetUp() override {
    Create();
    SetSrc("https://example.test/a.mpd");
    Open();
  }

  std::optional<pipeline::AdaptationLimits> Limits() {
    std::optional<pipeline::AdaptationLimits> limits;
    Do([&] { limits = source_->sink->AdaptationLimitsFor(Fake()->Ticket()); });
    return limits;
  }

  void SetBoolean(std::string_view key, bool value) {
    Do([&] { ASSERT_FALSE(player_->settings().Set(key, value)); });
  }
};

TEST_F(AdaptationLimitsHookTest,
       TheDefaultsAllowAutomaticSelectionAndTheDisplayCap) {
  const auto limits = Limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_TRUE(limits->automatic);
  EXPECT_TRUE(limits->cap_to_display);
}

TEST_F(AdaptationLimitsHookTest, TheViewportCapIsReadAtTheTimeOfTheCall) {
  SetBoolean("abr.cap_to_viewport", false);
  ASSERT_TRUE(Limits().has_value());
  EXPECT_FALSE(Limits()->cap_to_display);
  SetBoolean("abr.cap_to_viewport", true);
  EXPECT_TRUE(Limits()->cap_to_display);
}

TEST_F(AdaptationLimitsHookTest, TheAdaptationSwitchIsReadAtTheTimeOfTheCall) {
  SetBoolean("abr.enabled", false);
  ASSERT_TRUE(Limits().has_value());
  EXPECT_FALSE(Limits()->automatic);
  SetBoolean("abr.enabled", true);
  EXPECT_TRUE(Limits()->automatic);
}

TEST_F(AdaptationLimitsHookTest, ThePortConditionsReachTheSource) {
  Do([this] {
    Fake()->SetOutputConditions(
        {.display_width = 640, .display_height = 360, .overload_height = 0});
  });
  const auto limits = Limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->output.display_width, 640);
  EXPECT_EQ(limits->output.display_height, 360);
}

}
}
