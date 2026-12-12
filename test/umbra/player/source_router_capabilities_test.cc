#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_port.h"
#include "fake_stream_provider.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_resolver.h"

namespace umbra::player::internal {
namespace {

constexpr std::string_view kManifest = R"(<?xml version="1.0"?>
<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="static"
     mediaPresentationDuration="PT48S" minBufferTime="PT2S"
     profiles="urn:mpeg:dash:profile:isoff-live:2011">
  <BaseURL>https://cdn.example/</BaseURL>
  <Period>
    <AdaptationSet mimeType="video/mp4" segmentAlignment="true">
      <SegmentTemplate timescale="1" duration="4" startNumber="0"
                       media="$RepresentationID$/$Number$.m4s"/>
      <Representation id="p360" codecs="avc1.64001f" bandwidth="800000"
                      width="640" height="360" frameRate="30"/>
      <Representation id="p720" codecs="hvc1.1.6.L93.B0" bandwidth="2500000"
                      width="1280" height="720" frameRate="30"/>
      <Representation id="p1080" codecs="hvc1.1.6.L93.B0" bandwidth="5000000"
                      width="1920" height="1080" frameRate="30"/>
    </AdaptationSet>
  </Period>
</MPD>
)";

constexpr penumbra::SeekTicket kTicket = 3;

class PositionedSink final : public pipeline::SampleSink {
 public:
  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    return ticket == kTicket
               ? std::make_optional(penumbra::MediaTime::FromSeconds(-7))
               : std::nullopt;
  }

  void OnOpened(pipeline::SourceDescription value) override {
    description = std::move(value);
  }
  void OnOpenFailed(base::ErrorDetail value) override {
    error = std::move(value);
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    static_cast<void>(duration);
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(samples);
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
  }

  std::optional<pipeline::SourceDescription> description;
  std::optional<base::ErrorDetail> error;
};

class CountingProvider final : public penumbra::CapabilityProvider {
 public:
  explicit CountingProvider(bool refuse_hevc) : refuse_hevc_(refuse_hevc) {}

  [[nodiscard]] absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    ++queries;
    codecs.push_back(request.stream.codec_string);
    const bool supported =
        !refuse_hevc_ || !request.stream.codec_string.starts_with("hvc1");
    return penumbra::DecodingCapability{
        .supported = supported,
        .smooth = supported,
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

  mutable int queries = 0;
  mutable std::vector<std::string> codecs;

 private:
  bool refuse_hevc_;
};

class SourceRouterCapabilitiesTest : public ::testing::Test {
 protected:
  SourceRouterCapabilitiesTest()
      : runner_(environment_.CreateSequencedTaskRunner(
            base::TaskPriority::kControl)),
        redactor_(std::make_shared<const base::UrlRedactor>()),
        transport_(std::make_shared<pipeline::test::LadderTransport>(
            pipeline::test::ReadLadderSegmentFixture())),
        sink_(std::make_shared<PositionedSink>()) {}

  void Play(
      std::shared_ptr<const penumbra::CapabilityProvider> capabilities,
      const std::optional<settings::Snapshot>& load_settings = std::nullopt) {
    transport_ = std::make_shared<pipeline::test::LadderTransport>(
        pipeline::test::ReadLadderSegmentFixture());
    sink_ = std::make_shared<PositionedSink>();
    const std::string text(kManifest);
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(text.begin(), text.end()), true, true, 4096);
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_,
                                       {}, std::move(capabilities));
    routed_ = create("fake://example.test/manifest.mpd", nullptr,
                     TextTrackRoutingOptions{}, {}, false, {},
                     manifest::kDefaultDashMpdMaxBytes, load_settings);
    ASSERT_NE(routed_, nullptr);
    ASSERT_TRUE(runner_->PostTask([this] { routed_->Open(sink_); }));
    environment_.RunUntilIdle();
    for (int attempt = 0; attempt < 20 && !sink_->description.has_value();
         ++attempt) {
      provider_->StepAll();
      transport_->Pump();
      environment_.RunUntilIdle();
    }
    ASSERT_FALSE(sink_->error.has_value());
    ASSERT_TRUE(sink_->description.has_value());
    ASSERT_FALSE(sink_->description->streams.empty());
    const uint32_t track_id = sink_->description->streams.front().info.track_id;
    for (int step = 0; step < 6; ++step) {
      ASSERT_TRUE(runner_->PostTask([this, track_id] {
        routed_->RequestSamples(kTicket, track_id,
                                std::numeric_limits<std::size_t>::max());
      }));
      environment_.RunUntilIdle();
      transport_->Pump();
      environment_.RunUntilIdle();
      environment_.FastForwardBy(absl::Seconds(4));
    }
    ASSERT_TRUE(runner_->PostTask([this] { routed_->Close(); }));
    environment_.RunUntilIdle();
  }

  [[nodiscard]] std::vector<std::string> Renditions() const {
    return pipeline::test::LadderRenditions(transport_->Urls());
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  std::shared_ptr<pipeline::test::LadderTransport> transport_;
  std::shared_ptr<source::test::FakeStreamProvider> provider_;
  std::shared_ptr<PositionedSink> sink_;
  std::unique_ptr<pipeline::SampleSource> routed_;
};

TEST_F(SourceRouterCapabilitiesTest, WithoutAProviderTheLoadStillPlays) {
  Play(nullptr);
  EXPECT_FALSE(sink_->error.has_value());
  EXPECT_FALSE(Renditions().empty());
}

TEST_F(SourceRouterCapabilitiesTest, TheRouterGivesTheSourceThePortProvider) {
  auto capabilities = std::make_shared<CountingProvider>(false);
  Play(capabilities);
  EXPECT_FALSE(sink_->error.has_value());
  EXPECT_EQ(capabilities->queries, 3);
  std::ranges::sort(capabilities->codecs);
  EXPECT_EQ(capabilities->codecs,
            (std::vector<std::string>{"avc1.64001f", "hvc1.1.6.L93.B0",
                                      "hvc1.1.6.L93.B0"}));
}

TEST_F(SourceRouterCapabilitiesTest, ARefusedCodecKeepsTheLoadOnTheOthers) {
  auto capabilities = std::make_shared<CountingProvider>(true);
  Play(capabilities);
  EXPECT_FALSE(sink_->error.has_value());
  EXPECT_EQ(capabilities->queries, 3);
  const std::vector<std::string> renditions = Renditions();
  ASSERT_FALSE(renditions.empty());
  EXPECT_EQ(std::ranges::count(renditions, "p360"),
            static_cast<std::ptrdiff_t>(renditions.size()));
}

TEST_F(SourceRouterCapabilitiesTest,
       ANewEstimatorStartsFromTheDefaultBandwidth) {
  Play(nullptr);
  ASSERT_FALSE(Renditions().empty());
  EXPECT_EQ(Renditions().front(), "p360");
}

TEST_F(SourceRouterCapabilitiesTest, TheSettingMovesTheFirstRenditionOfALoad) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kAbrDefaultBandwidthBps,
                       std::int64_t{4'000'000})
                  .ok());
  Play(nullptr, store.TakeSnapshot());
  ASSERT_FALSE(Renditions().empty());
  EXPECT_EQ(Renditions().front(), "p720");
}

class AdaptiveStartupPlayerTest : public ::testing::Test {
 protected:
  void TearDown() override {
    RunOnControl([this] {
      fresh_player_.reset();
      player_.reset();
    });
  }

  void RunOnControl(std::function<void()> task) {
    ASSERT_TRUE(runner_->PostTask(std::move(task)));
    environment_.RunUntilIdle();
  }

  void Create(std::unique_ptr<Player>& player,
              penumbra::test::FakePort*& port) {
    auto fake = std::make_unique<penumbra::test::FakePort>(nullptr);
    const std::vector<uint8_t> manifest(kManifest.begin(), kManifest.end());
    penumbra::test::ByteStreamScript manifest_script;
    manifest_script.info.content_type = "application/dash+xml";
    manifest_script.info.size = manifest.size();
    manifest_script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(manifest),
         .arrival_time = absl::ZeroDuration()});
    fake->ByteStreams().SetScript(std::move(manifest_script));

    const auto segment = pipeline::test::ReadLadderSegmentFixture();
    ASSERT_FALSE(segment.empty());
    penumbra::test::HttpScript segment_script;
    segment_script.request_start = absl::ZeroDuration();
    segment_script.response_start = absl::Milliseconds(1);
    segment_script.completion = absl::Milliseconds(2);
    segment_script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(segment),
         .arrival_time = segment_script.completion});
    ASSERT_TRUE(fake->Http().SetScript(std::move(segment_script)).ok());
    fake->Http().SetSerialTimeline(true);

    PlayerOptions options;
    options.post_task = [runner = runner_](std::function<void()> task,
                                           std::chrono::microseconds delay) {
      static_cast<void>(runner->PostDelayedTask(
          std::move(task), absl::Microseconds(delay.count())));
    };
    options.runs_on_sequence = [runner = runner_] {
      return runner->RunsTasksInCurrentSequence();
    };
    auto* const fake_port = fake.get();
    RunOnControl([&] {
      player =
          PlayerAccess::CreateWithPort(std::move(options), std::move(fake));
    });
    ASSERT_NE(player, nullptr);
    port = fake_port;
  }

  void ExpectFirstSegment(penumbra::test::FakePort& port,
                          std::function<void()> load,
                          std::string_view expected_url) {
    const auto previous_requests = port.Http().Requests().size();
    RunOnControl(std::move(load));
    while (port.ByteStreams().Pump() != 0) {
      environment_.RunUntilIdle();
    }
    const auto requests = port.Http().Requests();
    ASSERT_GT(requests.size(), previous_requests);
    EXPECT_EQ(requests[previous_requests].url, expected_url);
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_ =
      environment_.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::unique_ptr<Player> player_;
  std::unique_ptr<Player> fresh_player_;
};

TEST_F(AdaptiveStartupPlayerTest, ReloadKeepsOnlyItsOwnLinkEstimate) {
  penumbra::test::FakePort* port = nullptr;
  Create(player_, port);
  ASSERT_NE(port, nullptr);
  ASSERT_NO_FATAL_FAILURE(ExpectFirstSegment(
      *port, [this] { player_->set_src("fake://example.test/manifest.mpd"); },
      "https://cdn.example/p360/0.m4s"));
  ASSERT_GT(port->Http().Pump(), 0U);
  environment_.RunUntilIdle();

  ASSERT_NO_FATAL_FAILURE(ExpectFirstSegment(
      *port, [this] { player_->Load(); }, "https://cdn.example/p1080/0.m4s"));

  penumbra::test::FakePort* fresh_port = nullptr;
  Create(fresh_player_, fresh_port);
  ASSERT_NE(fresh_port, nullptr);
  ExpectFirstSegment(
      *fresh_port,
      [this] { fresh_player_->set_src("fake://example.test/manifest.mpd"); },
      "https://cdn.example/p360/0.m4s");
}

}
}
