#include "umbra/pipeline/adaptive_source.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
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
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/fetch/backoff.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline {
namespace {

class EmptyTransport final : public penumbra::HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    static_cast<void>(request);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("not used");
  }

  absl::Status Stop() override { return absl::OkStatus(); }
};

class RoutedTransport final : public penumbra::HttpTransport {
 public:
  std::shared_ptr<penumbra::test::FakeHttpTransport> primary;
  std::shared_ptr<penumbra::test::FakeHttpTransport> alternative;
  std::shared_ptr<penumbra::test::FakeHttpTransport> steering;

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls.push_back(request.url);
    if (request.url.starts_with("https://steering.example/")) {
      return steering->Start(std::move(request), std::move(callbacks));
    }
    if (request.url.starts_with("https://primary.example/")) {
      return primary->Start(std::move(request), std::move(callbacks));
    }
    return alternative->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  std::vector<std::string> urls;
};

class RefreshTransport final : public penumbra::HttpTransport {
 public:
  std::shared_ptr<penumbra::test::FakeHttpTransport> manifest =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> init =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> media =
      std::make_shared<penumbra::test::FakeHttpTransport>();

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    if (request.request_class == penumbra::RequestClass::kManifest) {
      return manifest->Start(std::move(request), std::move(callbacks));
    }
    if (request.url.ends_with("init.mp4")) {
      return init->Start(std::move(request), std::move(callbacks));
    }
    return media->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }
};

class RecordingSink : public SampleSink {
 public:
  void OnOpened(SourceDescription value) override {
    description = std::move(value);
    opened = true;
    ++opened_count;
    if (on_open != nullptr) {
      on_open();
    }
  }
  void OnOpenFailed(base::ErrorDetail value) override {
    error = std::move(value);
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    changed_duration = duration;
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    sample_tickets.push_back(ticket);
    static_cast<void>(track_id);
    for (auto& sample : values) {
      samples.push_back(std::move(sample));
    }
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    ended_tickets.push_back(ticket);
    ended_tracks.push_back(track_id);
    ended = true;
    if (on_end != nullptr) {
      on_end();
    }
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
  }

  SourceDescription description;
  std::vector<penumbra::EncodedSample> samples;
  std::vector<penumbra::SeekTicket> sample_tickets;
  std::vector<uint32_t> ended_tracks;
  std::vector<penumbra::SeekTicket> ended_tickets;
  std::optional<base::ErrorDetail> error;
  std::optional<penumbra::MediaTime> changed_duration;
  bool opened = false;
  size_t opened_count = 0;
  std::function<void()> on_open;
  std::function<void()> on_end;
  bool ended = false;
};

class ClosingSink final : public RecordingSink {
 public:
  void OnOpened(SourceDescription value) override {
    RecordingSink::OnOpened(std::move(value));
    if (close_on_open) {
      close();
    }
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    RecordingSink::OnSamples(ticket, track_id, std::move(values));
    if (!close_on_open) {
      close();
    }
  }
  std::function<void()> close;
  bool close_on_open = false;
};

std::shared_ptr<const manifest::Track> MakeVideoTrack(
    const std::string& extension = "m4s", int64_t segment_count = 3,
    std::string id = "video") {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  for (int64_t sequence = 0; sequence < segment_count; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = "https://cdn.example/segment" + std::to_string(sequence) +
                  "." + extension;
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track;
  track.id = manifest::TrackId(std::move(id));
  track.bandwidth_bps = 1'000'000;
  manifest::VideoTrackFormat format;
  format.width = 1280;
  format.height = 720;
  format.frame_rate = penumbra::Rational::Of(30, 1);
  track.format = format;
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeAudioTrack(std::string id) {
  manifest::Track track = *MakeVideoTrack("m4s", 1, std::move(id));
  track.format = manifest::AudioTrackFormat{
      .sample_rate = 48000,
      .channels = {.channel_count = 2, .object_based = false}};
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeTrackAt(const std::string& id,
                                                   penumbra::StreamType type,
                                                   int64_t start,
                                                   std::string uri) {
  manifest::Track track = type == penumbra::StreamType::kAudio
                              ? *MakeAudioTrack(id)
                              : *MakeVideoTrack("m4s", 1, id);
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::FromSeconds(start);
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = std::move(uri);
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeHlsTrack(std::string id,
                                                    std::string uri,
                                                    std::string pathway) {
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = std::move(uri);
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track = *MakeVideoTrack("ts", 1, std::move(id));
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::HlsTrackExtension extension;
  extension.pathway_id = std::move(pathway);
  extension.stable_variant_id = "stable-variant";
  track.extension = std::move(extension);
  return manifest::Freeze(std::move(track));
}

AdaptiveSourceConfig MakeConfig(base::TestTaskEnvironment& environment) {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kDash;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(MakeVideoTrack());
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));

  AdaptiveSourceConfig config;
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.manifest_url = "https://cdn.example/manifest.mpd";
  config.transport = std::make_shared<EmptyTransport>();
  config.runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  config.clock = &environment.clock();
  config.jitter = std::make_shared<fetch::SeededJitter>(1);
  return config;
}

AdaptiveSourceConfig MakeTwoPeriodVideoConfig(
    base::TestTaskEnvironment& environment) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(8);
  presentation.periods.clear();
  for (int64_t period_index = 0; period_index < 2; ++period_index) {
    manifest::Period period;
    period.id = manifest::PeriodId(std::to_string(period_index));
    period.start = penumbra::MediaTime::FromSeconds(period_index * 4);
    period.duration = penumbra::TimeDelta::FromSeconds(4);
    manifest::SwitchingSet video;
    video.id = manifest::SwitchingSetId("video");
    video.type = penumbra::StreamType::kVideo;
    video.tracks.push_back(MakeTrackAt(
        "video", penumbra::StreamType::kVideo, period_index * 4,
        "https://cdn.example/period" + std::to_string(period_index) + ".m4s"));
    period.switching_sets.push_back(manifest::Freeze(std::move(video)));
    presentation.periods.push_back(manifest::Freeze(std::move(period)));
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  return config;
}

AdaptiveSourceConfig MakeGappedDashConfig(
    base::TestTaskEnvironment& environment) {
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::Period second = *presentation.periods.back();
  second.start = penumbra::MediaTime::FromSeconds(8);
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() = MakeTrackAt("video", penumbra::StreamType::kVideo, 8,
                                     "https://cdn.example/period1.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

std::vector<uint8_t> ReadFixture(const std::string& name) {
  std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/" + name,
                      std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

TEST(AdaptiveSourceTest, HlsLiveSourceExposesFetchedSamplesAndSeekableRange) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(4);
  presentation.live = live;
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(MakeVideoTrack("ts", 1));
  set.tracks.push_back(MakeVideoTrack("ts", 1, "video-high"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;

  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] {
    source->Open(sink);
    EXPECT_TRUE(source
                    ->SelectRendition(fetch::StreamKind::kVideo,
                                      manifest::TrackId("video-high"))
                    .ok());
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 1U);
  EXPECT_EQ(sink->description.streams.front().info.type(),
            penumbra::StreamType::kVideo);
  EXPECT_EQ(sink->description.duration, penumbra::MediaTime::Infinite());
  ASSERT_TRUE(sink->description.seekable_range.has_value());
  EXPECT_EQ(sink->description.seekable_range->start,
            penumbra::MediaTime::Zero());
  EXPECT_EQ(sink->description.seekable_range->end,
            penumbra::MediaTime::FromSeconds(4));
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->samples.front().track_id, 1U);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, DemuxesAndDeliversFetchedDashSegment) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 1U);
  EXPECT_EQ(sink->description.streams.front().info.type(),
            penumbra::StreamType::kVideo);
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->samples.front().track_id, 1U);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, CloseDuringDemuxCallbacksIsSafe) {
  for (const bool close_on_open : {true, false}) {
    SCOPED_TRACE(close_on_open);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    penumbra::test::HttpScript script;
    penumbra::HttpChunk chunk;
    chunk.data =
        penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
    ASSERT_FALSE(chunk.data.empty());
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<ClosingSink>();
    sink->close_on_open = close_on_open;
    sink->close = [&source] { source->Close(); };
    runner->PostTask([&] {
      source->Open(sink);
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->opened);
    EXPECT_EQ(sink->samples.empty(), close_on_open);
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
  }
}

TEST(AdaptiveSourceTest, RejectedAudioClosesSourceDuringDemux) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  period.switching_sets = {manifest::Freeze(std::move(audio))};
  presentation.periods = {manifest::Freeze(std::move(period))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("audio_priming.m4a"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto control = std::make_shared<penumbra::test::RunnerAdapter>(runner);
  penumbra::test::FakePort port(control);
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  std::unique_ptr<PlaybackStateMachine> machine;
  runner->PostTask([&] {
    machine = std::make_unique<PlaybackStateMachine>(
        port, control, PlaybackStateMachine::Config{});
    machine->Load(
        [&]() -> std::unique_ptr<SampleSource> { return std::move(*created); });
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(machine->GetError().has_value());
  EXPECT_EQ(port.LatestPlayer(), nullptr);
  runner->PostTask([&] { machine.reset(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, ResolvesDashSegmentBaseWithoutCustomResolver) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period id='p' duration='PT2S'>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='video' bandwidth='1000000'>"
      "<SegmentBase indexRange='1213-1276' indexRangeExact='true'>"
      "<Initialization range='0-1212'/></SegmentBase>"
      "</Representation></AdaptationSet></Period></MPD>";
  auto presentation = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));

  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_GE(fixture.size(), 1277U);
  penumbra::test::HttpScript script;
  script.status = 206;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(std::vector<uint8_t>(
           fixture.begin() + 1213, fixture.begin() + 1277)),
       .arrival_time = absl::Milliseconds(2)});
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  auto requests = transport->Requests();
  ASSERT_EQ(requests.size(), 1U);
  ASSERT_TRUE(requests[0].range.has_value());
  EXPECT_EQ(requests[0].range->offset, 1213U);
  EXPECT_EQ(requests[0].range->length, 64U);
  transport->Pump();
  environment.RunUntilIdle();
  requests = transport->Requests();
  const auto init = std::ranges::find_if(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kInit;
  });
  ASSERT_NE(init, requests.end());
  ASSERT_TRUE(init->range.has_value());
  EXPECT_EQ(init->range->offset, 0U);
  EXPECT_EQ(init->range->length, 1213U);
  const auto media = std::ranges::find_if(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kMedia;
  });
  ASSERT_NE(media, requests.end());
  ASSERT_TRUE(media->range.has_value());
  EXPECT_EQ(media->range->offset, 1341U);
  EXPECT_EQ(media->range->length, 13217U);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AppliesCmcdOptionsToSegmentRequests) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.cmcd = CmcdOptions{.enabled = true, .query = true};
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();

  const auto requests = transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  const auto session = requests[0].url.find("sid%3D%22");
  ASSERT_NE(session, std::string::npos);
  const auto id = requests[0].url.substr(session + 9, 32);
  EXPECT_EQ(id.size(), 32U);
  EXPECT_EQ(id.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_NE(requests[0].url.find("br%3D1000%2Cot%3Dv%2Csf%3Dd"),
            std::string::npos);
  EXPECT_NE(requests[1].url.find("sid%3D%22" + id + "%22"), std::string::npos);
  EXPECT_TRUE(requests[0].headers.empty());
}

TEST(AdaptiveSourceTest, SnapshotStillConfiguresCmcdForDirectCallers) {
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kNetworkCmcdEnabled, true)
                  .ok());
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator, settings::kNetworkCmcdMode,
                       settings::NetworkCmcdMode::kQuery)
                  .ok());
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.settings = store.TakeSnapshot();
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto requests = transport->Requests();
  ASSERT_FALSE(requests.empty());
  EXPECT_NE(requests.front().url.find("CMCD="), std::string::npos);
}

TEST(AdaptiveSourceTest, CmcdOptionsDoNotOverrideRecoveryConfiguration) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.cmcd = CmcdOptions{.enabled = true, .query = false};
  config.recovery.backoff.max_attempts = -1;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  EXPECT_TRUE(transport->Requests().empty());
}

TEST(AdaptiveSourceTest, AudioSelectionLeavesTheVideoRenditionSelected) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet english;
  english.id = manifest::SwitchingSetId("audio-en");
  english.type = penumbra::StreamType::kAudio;
  english.language = "en";
  english.label = "English";
  english.roles = {manifest::Role::kMain};
  english.tracks.push_back(MakeAudioTrack("audio-en"));
  manifest::SwitchingSet spanish;
  spanish.id = manifest::SwitchingSetId("audio-es");
  spanish.type = penumbra::StreamType::kAudio;
  spanish.language = "es";
  spanish.label = "Spanish";
  spanish.roles = {manifest::Role::kAlternate};
  spanish.tracks.push_back(MakeAudioTrack("audio-es"));
  period.switching_sets.push_back(manifest::Freeze(std::move(english)));
  period.switching_sets.push_back(manifest::Freeze(std::move(spanish)));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), "audio-en");
  ASSERT_EQ(source->SelectedVideoTrackId(), "video");
  runner->PostTask(
      [&source] { EXPECT_TRUE(source->SelectAudioTrack("audio-es")); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es");
  EXPECT_EQ(source->SelectedVideoTrackId(), "video");
}

TEST(AdaptiveSourceTest, DashSeekSelectsPeriodTracksAndPreservesAudioRole) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::Period first;
  first.id = manifest::PeriodId("first");
  first.start = penumbra::MediaTime::Zero();
  first.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet first_video;
  first_video.id = manifest::SwitchingSetId("video");
  first_video.type = penumbra::StreamType::kVideo;
  first_video.tracks.push_back(
      MakeTrackAt("video-first", penumbra::StreamType::kVideo, 0,
                  "https://cdn.example/first-video.m4s"));
  manifest::SwitchingSet first_english;
  first_english.id = manifest::SwitchingSetId("english");
  first_english.type = penumbra::StreamType::kAudio;
  first_english.language = "en";
  first_english.roles = {manifest::Role::kMain};
  first_english.tracks.push_back(
      MakeTrackAt("audio-en-first", penumbra::StreamType::kAudio, 0,
                  "https://cdn.example/first-english.m4s"));
  manifest::SwitchingSet first_spanish;
  first_spanish.id = manifest::SwitchingSetId("spanish");
  first_spanish.type = penumbra::StreamType::kAudio;
  first_spanish.language = "es";
  first_spanish.roles = {manifest::Role::kAlternate};
  first_spanish.tracks.push_back(
      MakeTrackAt("audio-es-first", penumbra::StreamType::kAudio, 0,
                  "https://cdn.example/first-spanish.m4s"));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_video)));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_english)));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_spanish)));

  manifest::Period second;
  second.id = manifest::PeriodId("second");
  second.start = penumbra::MediaTime::FromSeconds(4);
  second.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet second_video;
  second_video.id = manifest::SwitchingSetId("video");
  second_video.type = penumbra::StreamType::kVideo;
  second_video.tracks.push_back(
      MakeTrackAt("video-second", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/second-video.m4s"));
  manifest::SwitchingSet second_english;
  second_english.id = manifest::SwitchingSetId("english");
  second_english.type = penumbra::StreamType::kAudio;
  second_english.language = "en";
  second_english.roles = {manifest::Role::kMain};
  second_english.tracks.push_back(
      MakeTrackAt("audio-en-second", penumbra::StreamType::kAudio, 4,
                  "https://cdn.example/second-english.m4s"));
  manifest::SwitchingSet second_spanish;
  second_spanish.id = manifest::SwitchingSetId("spanish");
  second_spanish.type = penumbra::StreamType::kAudio;
  second_spanish.language = "es";
  second_spanish.roles = {manifest::Role::kAlternate};
  second_spanish.tracks.push_back(
      MakeTrackAt("audio-es-second", penumbra::StreamType::kAudio, 4,
                  "https://cdn.example/second-spanish.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_video)));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_english)));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_spanish)));
  manifest::Period third;
  third.id = manifest::PeriodId("third");
  third.start = penumbra::MediaTime::FromSeconds(8);
  third.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet third_video;
  third_video.id = manifest::SwitchingSetId("video");
  third_video.type = penumbra::StreamType::kVideo;
  third_video.tracks.push_back(
      MakeTrackAt("video-third", penumbra::StreamType::kVideo, 8,
                  "https://cdn.example/third-video.m4s"));
  third.switching_sets.push_back(manifest::Freeze(std::move(third_video)));
  presentation.periods = {manifest::Freeze(std::move(first)),
                          manifest::Freeze(std::move(second)),
                          manifest::Freeze(std::move(third))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_audio_track = manifest::TrackId("audio-es-first");
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.request_start = absl::Seconds(10);
  script.response_start = absl::Seconds(11);
  script.completion = absl::Seconds(12);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;

  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedVideoTrackId(), "video-first");
  ASSERT_EQ(source->SelectedAudioTrackId(), "audio-es-first");

  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-second");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-second");

  runner->PostTask(
      [&source] { source->Seek(2, penumbra::MediaTime::FromSeconds(8)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-third");
  EXPECT_TRUE(source->SelectedAudioTrackId().empty());
  runner->PostTask(
      [&source] { source->Seek(3, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-second");

  runner->PostTask([&source] { source->Seek(4, penumbra::MediaTime::Zero()); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-first");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-first");
  source->Close();
}

TEST(AdaptiveSourceTest, DashSeekRefreshesSameIdTrackFromTargetPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(8);
  manifest::Period first;
  first.id = manifest::PeriodId("first");
  first.start = penumbra::MediaTime::Zero();
  first.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet first_video;
  first_video.id = manifest::SwitchingSetId("video");
  first_video.type = penumbra::StreamType::kVideo;
  first_video.tracks.push_back(MakeTrackAt(
      "dash/same-adaptation/representation", penumbra::StreamType::kVideo, 0,
      "https://cdn.example/first-period.m4s"));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_video)));

  manifest::Period second;
  second.id = manifest::PeriodId("second");
  second.start = penumbra::MediaTime::FromSeconds(4);
  second.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet second_video;
  second_video.id = manifest::SwitchingSetId("video");
  second_video.type = penumbra::StreamType::kVideo;
  second_video.tracks.push_back(MakeTrackAt(
      "dash/same-adaptation/representation", penumbra::StreamType::kVideo, 4,
      "https://cdn.example/second-period.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_video)));
  presentation.periods = {manifest::Freeze(std::move(first)),
                          manifest::Freeze(std::move(second))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.request_start = absl::Seconds(10);
  script.response_start = absl::Seconds(11);
  script.completion = absl::Seconds(12);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;

  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedVideoTrackId(),
            "dash/same-adaptation/representation");
  ASSERT_TRUE(std::ranges::any_of(transport->Requests(), [](const auto& req) {
    return req.url == "https://cdn.example/first-period.m4s";
  }));
  const size_t initial_request_count = transport->Requests().size();

  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> requests = transport->Requests();
  ASSERT_GT(requests.size(), initial_request_count);
  EXPECT_TRUE(std::ranges::any_of(
      requests.begin() + static_cast<std::ptrdiff_t>(initial_request_count),
      requests.end(), [](const auto& req) {
        return req.url == "https://cdn.example/second-period.m4s";
      }));
  EXPECT_FALSE(std::ranges::any_of(
      requests.begin() + static_cast<std::ptrdiff_t>(initial_request_count),
      requests.end(), [](const auto& req) {
        return req.url == "https://cdn.example/first-period.m4s";
      }));
  source->Close();
}

void RequestNestedCachedSeeks(AdaptiveSource& source, int reentrant_mode) {
  if (reentrant_mode == 5) {
    source.Close();
    return;
  }
  source.Seek(6, penumbra::MediaTime::Zero());
  EXPECT_EQ(source.SelectedVideoTrackId(), "second");
  source.RequestSamples(6, 1, std::numeric_limits<size_t>::max());
  if (reentrant_mode == 4) {
    source.Close();
    return;
  }
  if (reentrant_mode == 2) {
    source.Seek(7, penumbra::MediaTime::FromSeconds(4));
    source.Seek(8, penumbra::MediaTime::Zero());
    source.RequestSamples(8, 1, std::numeric_limits<size_t>::max());
  }
}

void ReplaceVideoIndex(manifest::Presentation& presentation,
                       size_t period_index,
                       manifest::ExplicitSegmentIndexParameters parameters) {
  manifest::Period period = *presentation.periods.at(period_index);
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  set.tracks.front() = manifest::Freeze(std::move(track));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.at(period_index) = manifest::Freeze(std::move(period));
}

std::shared_ptr<const manifest::Presentation> ExtendedSecondPeriod(
    const manifest::Presentation& model,
    const std::string& last_uri = "https://media.example/retained-update.m4s") {
  manifest::Presentation refreshed = model;
  refreshed.type = manifest::PresentationType::kStatic;
  refreshed.duration = penumbra::TimeDelta::FromSeconds(12);
  refreshed.live.reset();
  manifest::Period second = *refreshed.periods.back();
  second.duration = penumbra::TimeDelta::FromSeconds(8);
  refreshed.periods.back() = manifest::Freeze(std::move(second));
  const auto* index = refreshed.periods.back()
                          ->switching_sets.front()
                          ->tracks.front()
                          ->segments.Index();
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.init_sections = index->InitSections();
  parameters.segments.push_back(index->At(0));
  manifest::Segment segment = index->At(0);
  segment.sequence_number = 1;
  segment.start = penumbra::MediaTime::FromSeconds(8);
  segment.uri = last_uri;
  parameters.segments.push_back(std::move(segment));
  ReplaceVideoIndex(refreshed, 1, std::move(parameters));
  return std::make_shared<const manifest::Presentation>(std::move(refreshed));
}

void VerifySupersededPresentationUpdate(
    AdaptiveSource& source, const std::shared_ptr<RecordingSink>& sink,
    const std::shared_ptr<RoutedTransport>& transport,
    base::TestTaskEnvironment& environment,
    const std::shared_ptr<base::SequencedTaskRunner>& runner,
    const manifest::Presentation& model, penumbra::MediaTime first_pts,
    bool queue_newer) {
  const bool live = model.type == manifest::PresentationType::kDynamic;
  auto refreshed = ExtendedSecondPeriod(model);
  manifest::Presentation empty = model;
  ReplaceVideoIndex(empty, 0, {});
  if (!live) {
    runner->PostTask([&] {
      EXPECT_TRUE(source
                      .UpdatePresentation(
                          std::make_shared<const manifest::Presentation>(empty))
                      .ok());
      source.Seek(10, penumbra::MediaTime::Zero());
    });
    environment.RunUntilIdle();
  } else {
    manifest::Presentation ended = *refreshed;
    ReplaceVideoIndex(ended, 0, {});
    refreshed =
        std::make_shared<const manifest::Presentation>(std::move(ended));
  }
  const auto newest = ExtendedSecondPeriod(
      *refreshed, "https://media.example/newest-update.m4s");
  bool invoked = false;
  bool inside_update = false;
  const auto callback = [&] {
    if (invoked) {
      return;
    }
    invoked = true;
    EXPECT_TRUE(inside_update);
    source.Seek(11, penumbra::MediaTime::FromSeconds(4));
    source.RequestSamples(11, 1, std::numeric_limits<size_t>::max());
    if (queue_newer) {
      EXPECT_TRUE(source.UpdatePresentation(newest).ok());
    }
  };
  if (live) {
    sink->on_end = callback;
  } else {
    sink->on_open = callback;
  }
  sink->samples.clear();
  sink->sample_tickets.clear();
  runner->PostTask([&] {
    inside_update = true;
    EXPECT_TRUE(source.UpdatePresentation(refreshed).ok());
    inside_update = false;
  });
  environment.RunUntilIdle();
  EXPECT_TRUE(invoked);
  EXPECT_EQ(source.SelectedVideoTrackId(), "second");
  for (int i = 0; i < 5; ++i) {
    transport->primary->Pump();
    transport->alternative->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_FALSE(sink->samples.empty());
  EXPECT_TRUE(std::ranges::all_of(
      sink->sample_tickets,
      [](penumbra::SeekTicket ticket) { return ticket == 11; }));
  const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                         penumbra::Rounding::kNearest);
  ASSERT_TRUE(pts.has_value());
  EXPECT_EQ(*pts, first_pts + penumbra::TimeDelta::FromSeconds(4));
  const std::string expected_uri =
      queue_newer ? "https://media.example/newest-update.m4s"
                  : "https://media.example/retained-update.m4s";
  EXPECT_TRUE(std::ranges::any_of(
      transport->urls,
      [&expected_uri](const auto& uri) { return uri == expected_uri; }));
  EXPECT_EQ(transport->primary->Requests().size(), 1U);
  runner->PostTask([&] {
    EXPECT_TRUE(
        source.UpdatePresentation(queue_newer ? newest : refreshed).ok());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  sink->on_open = nullptr;
  sink->on_end = nullptr;
}

void VerifyReentrantPresentationUpdate(
    AdaptiveSource& source, const std::shared_ptr<RecordingSink>& sink,
    base::TestTaskEnvironment& environment,
    const std::shared_ptr<base::SequencedTaskRunner>& runner,
    const manifest::Presentation& model) {
  const auto refreshed = ExtendedSecondPeriod(model);
  bool invoked = false;
  sink->on_open = [&] {
    if (!invoked) {
      invoked = true;
      EXPECT_TRUE(source.UpdatePresentation(refreshed).ok());
    }
  };
  runner->PostTask(
      [&] { source.Seek(5, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  ASSERT_TRUE(invoked);
  runner->PostTask(
      [&] { EXPECT_TRUE(source.UpdatePresentation(refreshed).ok()); });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  sink->on_open = nullptr;
}

void RunDashCachedInitialisationSeek(int reentrant_mode) {
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;

  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  for (size_t i = 0; i < presentation.periods.size(); ++i) {
    manifest::Period period = *presentation.periods[i];
    manifest::SwitchingSet set = *period.switching_sets.front();
    manifest::Track track = *set.tracks.front();
    track.id = manifest::TrackId(i == 0 ? "first" : "second");
    track.timeline = {.media_origin = penumbra::MediaTime::Zero(),
                      .presentation_origin = penumbra::MediaTime::FromSeconds(
                          static_cast<int64_t>(i) * 4)};
    manifest::ExplicitSegmentIndexParameters parameters;
    parameters.init_sections.push_back(
        {.uri = "https://primary.example/init.mp4",
         .byte_range = std::nullopt,
         .key_index = std::nullopt});
    manifest::Segment segment;
    segment.start = period.start;
    segment.duration = period.duration;
    segment.init_index = 0;
    segment.uri = i == 0 ? "https://media.example/first.m4s"
                         : "https://media.example/second.m4s";
    parameters.segments.push_back(std::move(segment));
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    track.segments = manifest::SegmentIndexProvider::Resolved(*index);
    set.tracks.front() = manifest::Freeze(std::move(track));
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    presentation.periods[i] = manifest::Freeze(std::move(period));
  }
  if (reentrant_mode >= 7) {
    presentation.type = manifest::PresentationType::kDynamic;
    presentation.duration = penumbra::TimeDelta::Unknown();
    manifest::LiveInfo live;
    live.availability_start_time = absl::UnixEpoch();
    live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(4);
    live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
    presentation.live = live;
    config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto model = config.presentation;
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript init_script;
  penumbra::HttpChunk init_chunk;
  init_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(fixture.begin(), media_begin));
  init_script.chunks.push_back(std::move(init_chunk));
  ASSERT_TRUE(transport->primary->SetScript(std::move(init_script)).ok());
  penumbra::test::HttpScript media_script;
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(media_begin, fixture.end()));
  media_script.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(media_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->primary->Pump();
    transport->alternative->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->opened_count, 1U);
  ASSERT_EQ(transport->primary->Requests().size(), 1U);
  runner->PostTask([&] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->samples.empty());
  const auto first_pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                               penumbra::Rounding::kNearest);
  ASSERT_TRUE(first_pts.has_value());

  for (const auto& [ticket, seconds] :
       std::array<std::pair<penumbra::SeekTicket, int64_t>, 3>{
           {{2, 4}, {3, 0}, {4, 0}}}) {
    SCOPED_TRACE(ticket);
    sink->samples.clear();
    const size_t previous_opens = sink->opened_count;
    runner->PostTask([&] {
      source->Seek(ticket, penumbra::MediaTime::FromSeconds(seconds));
      EXPECT_EQ(sink->opened_count, previous_opens + 1);
      ASSERT_EQ(sink->description.video_tracks.size(), 1U);
      EXPECT_EQ(sink->description.video_tracks.front().id,
                seconds == 0 ? "first" : "second");
      EXPECT_TRUE(sink->description.video_tracks.front().selected);
      source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    for (int i = 0; i < 3; ++i) {
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(sink->samples.empty());
    const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(*pts, *first_pts + penumbra::TimeDelta::FromSeconds(seconds));
    EXPECT_EQ(transport->primary->Requests().size(), 1U);
  }
  if (reentrant_mode == -1) {
    VerifyReentrantPresentationUpdate(*source, sink, environment, runner,
                                      *model);
    source->Close();
    return;
  }
  if (reentrant_mode >= 6) {
    VerifySupersededPresentationUpdate(*source, sink, transport, environment,
                                       runner, *model, *first_pts,
                                       reentrant_mode == 8);
    source->Close();
    return;
  }
  if (reentrant_mode != 0) {
    bool invoked = false;
    sink->samples.clear();
    sink->sample_tickets.clear();
    const std::array<penumbra::SeekTicket, 6> final_tickets = {0, 6, 8,
                                                               7, 7, 7};
    const penumbra::SeekTicket final_ticket =
        final_tickets.at(static_cast<size_t>(reentrant_mode));
    sink->on_open = [&] {
      if (invoked) {
        return;
      }
      invoked = true;
      RequestNestedCachedSeeks(*source, reentrant_mode);
    };
    runner->PostTask([&] {
      source->Seek(5, penumbra::MediaTime::FromSeconds(4));
      if (reentrant_mode == 3) {
        source->Seek(7, penumbra::MediaTime::FromSeconds(4));
        source->RequestSamples(7, 1, std::numeric_limits<size_t>::max());
      }
    });
    environment.RunUntilIdle();
    EXPECT_TRUE(invoked);
    if (reentrant_mode >= 4) {
      const size_t requests_after_close = transport->urls.size();
      EXPECT_TRUE(source->SelectedVideoTrackId().empty());
      source->Seek(9, penumbra::MediaTime::Zero());
      source->RequestSamples(9, 1, std::numeric_limits<size_t>::max());
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kVideo));
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
      EXPECT_TRUE(source->SelectedVideoTrackId().empty());
      EXPECT_EQ(transport->urls.size(), requests_after_close);
      EXPECT_EQ(transport->primary->Requests().size(), 1U);
      EXPECT_TRUE(sink->samples.empty());
      EXPECT_FALSE(sink->error.has_value());
      return;
    }
    const std::string expected_track = reentrant_mode == 3 ? "second" : "first";
    EXPECT_EQ(source->SelectedVideoTrackId(), expected_track);
    ASSERT_EQ(sink->description.video_tracks.size(), 1U);
    EXPECT_EQ(sink->description.video_tracks.front().id, expected_track);
    for (int i = 0; i < 3; ++i) {
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(sink->samples.empty());
    ASSERT_FALSE(sink->sample_tickets.empty());
    EXPECT_TRUE(std::ranges::all_of(sink->sample_tickets,
                                    [final_ticket](penumbra::SeekTicket value) {
                                      return value == final_ticket;
                                    }));
    const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(*pts, *first_pts + penumbra::TimeDelta::FromSeconds(
                                     reentrant_mode == 3 ? 4 : 0));
    EXPECT_EQ(transport->primary->Requests().size(), 1U);
  }
  source->Close();
}

TEST(AdaptiveSourceTest, DashCachedInitialisationSurvivesSeekRoundTrip) {
  RunDashCachedInitialisationSeek(0);
}

TEST(AdaptiveSourceTest, CachedInitReentrantSeekPreservesDestination) {
  RunDashCachedInitialisationSeek(1);
}

TEST(AdaptiveSourceTest, CachedInitReentrantSeeksKeepLatestTicketAndGrant) {
  RunDashCachedInitialisationSeek(2);
}

TEST(AdaptiveSourceTest, LaterSeekSupersedesDeferredCachedInitSeek) {
  RunDashCachedInitialisationSeek(3);
}

TEST(AdaptiveSourceTest, CloseCancelsDeferredCachedInitSeek) {
  RunDashCachedInitialisationSeek(4);
}

TEST(AdaptiveSourceTest, CloseDuringCachedInitDoesNotResumeSelection) {
  RunDashCachedInitialisationSeek(5);
}

TEST(AdaptiveSourceTest, CachedInitSeekSupersedesAndRetriesPresentationUpdate) {
  RunDashCachedInitialisationSeek(6);
}

TEST(AdaptiveSourceTest, LiveUpdateSupersededBySynchronousSeekIsRetained) {
  RunDashCachedInitialisationSeek(7);
}

TEST(AdaptiveSourceTest, SupersededLiveUpdateKeepsNewestPendingSnapshot) {
  RunDashCachedInitialisationSeek(8);
}

TEST(AdaptiveSourceTest, CachedInitSeekRetainsReentrantPresentationUpdate) {
  RunDashCachedInitialisationSeek(-1);
}

void ScriptRefreshMedia(RefreshTransport& transport) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;
  penumbra::test::HttpScript init_script;
  init_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(fixture.begin(), media_begin)),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport.init->SetScript(std::move(init_script)).ok());
  penumbra::test::HttpScript media_script;
  media_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(media_begin, fixture.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport.media->SetScript(std::move(media_script)).ok());
}

TEST(AdaptiveSourceTest, RedirectedRefreshKeepsPendingSeekOnCommittedBaseUrl) {
  const std::string initial_xml = R"(
    <MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"
         availabilityStartTime="1970-01-01T00:00:00Z"
         minimumUpdatePeriod="PT1S" suggestedPresentationDelay="PT4S">
      <Period id="first" start="PT0S" duration="PT4S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="first-video" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="first-$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
      <Period id="second" start="PT4S" duration="PT4S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="second-video" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="second-$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
  std::string refreshed_xml = initial_xml;
  const auto type = refreshed_xml.find(R"(type="dynamic")");
  refreshed_xml.replace(type, std::string(R"(type="dynamic")").size(),
                        R"(type="static" mediaPresentationDuration="PT12S")");
  const auto second_duration = refreshed_xml.find(
      R"(<Period id="second" start="PT4S" duration="PT4S">)");
  refreshed_xml.replace(
      second_duration,
      std::string(R"(<Period id="second" start="PT4S" duration="PT4S">)")
          .size(),
      R"(<Period id="second" start="PT4S" duration="PT8S">)");
  auto parsed = manifest::ParseDashMpd(initial_xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.manifest_url = "https://origin.example/old/manifest.mpd";
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  penumbra::test::HttpScript refresh_script;
  refresh_script.final_url = "https://redirect.example/new/manifest.mpd";
  refresh_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(refreshed_xml.begin(), refreshed_xml.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport->manifest->SetScript(std::move(refresh_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->error.has_value())
      << "init requests: " << transport->init->Requests().size()
      << ", media requests: " << transport->media->Requests().size()
      << ", manifest requests: " << transport->manifest->Requests().size();
  ASSERT_TRUE(sink->opened);
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->manifest->Requests().size(), 1U);
  bool refreshed = false;
  sink->on_open = [&] {
    if (refreshed) {
      return;
    }
    refreshed = true;
    source->Seek(3, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(3, 1, std::numeric_limits<size_t>::max());
    transport->manifest->Pump();
  };
  runner->PostTask([&] { source->Seek(2, penumbra::MediaTime::Zero()); });
  environment.RunUntilIdle();
  EXPECT_TRUE(refreshed);
  const auto requests = transport->media->Requests();
  EXPECT_TRUE(std::ranges::any_of(requests, [](const auto& request) {
    return request.url == "https://origin.example/old/second-1.m4s";
  }));
  EXPECT_FALSE(std::ranges::any_of(requests, [](const auto& request) {
    return request.url == "https://redirect.example/new/second-1.m4s";
  }));
  for (int i = 0; i < 5; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  const auto final_requests = transport->media->Requests();
  EXPECT_TRUE(std::ranges::any_of(final_requests, [](const auto& request) {
    return request.url == "https://redirect.example/new/second-2.m4s";
  }));
  EXPECT_FALSE(std::ranges::any_of(final_requests, [](const auto& request) {
    return request.url == "https://origin.example/old/second-2.m4s";
  }));
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->changed_duration, penumbra::MediaTime::FromSeconds(12));
  const auto previous_requests = transport->media->Requests().size();
  runner->PostTask([&] {
    source->Seek(4, penumbra::MediaTime::Zero());
    source->RequestSamples(4, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_GT(transport->media->Requests().size(), previous_requests);
  EXPECT_EQ(transport->media->Requests().back().url,
            "https://redirect.example/new/first-1.m4s");
  transport->init->Pump();
  transport->media->Pump();
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_EQ(source->SelectedVideoTrackId(), "dash/v/first-video");
  EXPECT_EQ(sink->sample_tickets.back(), 4U);
  source->Close();
}

TEST(AdaptiveSourceTest, DashFastSeekUsesTheDestinationPeriodIndex) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();

  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = source->ResolveSeek(
        penumbra::MediaTime::FromSeconds(5), SeekMode::kFast, snap);
    EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(5));
    EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(4));
  }
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = source->ResolveSeek(
        penumbra::MediaTime::FromSeconds(1), SeekMode::kFast, snap);
    EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(1));
    EXPECT_EQ(point.decode_time, penumbra::MediaTime::Zero());
  }
  source->Close();
}

TEST(AdaptiveSourceTest, DashInitialDescriptionListsOnlyActivePeriodTracks) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() =
      MakeTrackAt("second-video", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/second.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_position = penumbra::MediaTime::FromSeconds(4);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.video_tracks.size(), 1U);
  EXPECT_EQ(sink->description.video_tracks.front().id, "second-video");
  EXPECT_TRUE(sink->description.video_tracks.front().selected);
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshKeepsTheSelectedTracksOwningPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  const auto transport =
      std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
          config.transport);
  manifest::Presentation refreshed = *config.presentation;
  refreshed.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::Period second = *refreshed.periods.back();
  second.duration = penumbra::TimeDelta::FromSeconds(8);
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() =
      MakeTrackAt("video", penumbra::StreamType::kVideo, 8,
                  "https://cdn.example/refreshed-second.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  refreshed.periods.back() = manifest::Freeze(std::move(second));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();

  runner->PostTask([&source, &refreshed] {
    EXPECT_TRUE(
        source
            ->UpdatePresentation(
                std::make_shared<const manifest::Presentation>(refreshed))
            .ok());
  });
  environment.RunUntilIdle();
  EXPECT_TRUE(std::ranges::any_of(transport->Requests(), [](const auto& req) {
    return req.url == "https://cdn.example/refreshed-second.m4s";
  }));
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshDoesNotReplaceAMissingSelectedPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation refreshed = *config.presentation;
  refreshed.periods.pop_back();
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  runner->PostTask([&source, &refreshed] {
    EXPECT_EQ(source
                  ->UpdatePresentation(
                      std::make_shared<const manifest::Presentation>(refreshed))
                  .code(),
              absl::StatusCode::kNotFound);
  });
  environment.RunUntilIdle();
  source->Close();
}

TEST(AdaptiveSourceTest, HlsRenditionSelectionStillSearchesAcrossPeriods) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeTrackAt("audio-second",
                                     penumbra::StreamType::kAudio, 4,
                                     "https://cdn.example/audio-second.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] {
    source->Open(sink);
    EXPECT_TRUE(source->SelectAudioTrack("audio-second"));
  });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-second");
  source->Close();
}

TEST(AdaptiveSourceTest, DashSeekWithoutAPeriodClearsSelectionAndRecovery) {
  for (const int64_t seconds : {-1, 5, 13}) {
    SCOPED_TRACE(seconds);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeGappedDashConfig(environment);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(source->SelectedVideoTrackId(), "video");
    const size_t request_count = transport->Requests().size();
    const penumbra::MediaTime position =
        penumbra::MediaTime::FromSeconds(seconds);
    for (const FastSeekSnap snap :
         {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
      EXPECT_EQ(
          source->ResolveSeek(position, SeekMode::kFast, snap).decode_time,
          position);
    }
    runner->PostTask([&source, position] { source->Seek(2, position); });
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    runner->PostTask([&source] {
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kVideo));
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kAudio));
      EXPECT_FALSE(source->SelectVideoTrack("video"));
      source->RequestSamples(2, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_EQ(transport->Requests().size(), request_count);
    EXPECT_TRUE(sink->samples.empty());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, InitialDashPositionWithoutAPeriodFailsBeforeFetching) {
  for (const int64_t seconds : {-1, 5, 13}) {
    SCOPED_TRACE(seconds);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeGappedDashConfig(environment);
    config.initial_position = penumbra::MediaTime::FromSeconds(seconds);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_FALSE(sink->opened);
    EXPECT_TRUE(transport->Requests().empty());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashPeriodsWithOneStreamDoNotKeepTheMissingStream) {
  for (const penumbra::StreamType target_type :
       {penumbra::StreamType::kVideo, penumbra::StreamType::kAudio}) {
    SCOPED_TRACE(static_cast<int>(target_type));
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    manifest::Period first = *presentation.periods.front();
    manifest::SwitchingSet audio;
    audio.id = manifest::SwitchingSetId("audio");
    audio.type = penumbra::StreamType::kAudio;
    audio.tracks.push_back(MakeTrackAt("audio-first",
                                       penumbra::StreamType::kAudio, 0,
                                       "https://cdn.example/audio-first.m4s"));
    first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
    presentation.periods.front() = manifest::Freeze(std::move(first));
    manifest::Period second = *presentation.periods.back();
    manifest::SwitchingSet target;
    target.id = manifest::SwitchingSetId("target");
    target.type = target_type;
    target.tracks.push_back(MakeTrackAt("target", target_type, 4,
                                        "https://cdn.example/target.m4s"));
    second.switching_sets = {manifest::Freeze(std::move(target))};
    presentation.periods.back() = manifest::Freeze(std::move(second));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.initial_position = penumbra::MediaTime::FromSeconds(4);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(),
              target_type == penumbra::StreamType::kVideo ? "target" : "");
    EXPECT_EQ(source->SelectedAudioTrackId(),
              target_type == penumbra::StreamType::kAudio ? "target" : "");
    size_t request_count = transport->Requests().size();
    runner->PostTask(
        [&source] { source->Seek(2, penumbra::MediaTime::Zero()); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(), "video");
    EXPECT_EQ(source->SelectedAudioTrackId(), "audio-first");
    const auto backward_requests = transport->Requests();
    ASSERT_GT(backward_requests.size(), request_count);
    EXPECT_TRUE(std::ranges::any_of(
        backward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        backward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/audio-first.m4s";
        }));
    EXPECT_FALSE(std::ranges::any_of(
        backward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        backward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/target.m4s";
        }));
    request_count = backward_requests.size();
    runner->PostTask(
        [&source] { source->Seek(3, penumbra::MediaTime::FromSeconds(4)); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(),
              target_type == penumbra::StreamType::kVideo ? "target" : "");
    EXPECT_EQ(source->SelectedAudioTrackId(),
              target_type == penumbra::StreamType::kAudio ? "target" : "");
    const auto forward_requests = transport->Requests();
    ASSERT_GT(forward_requests.size(), request_count);
    EXPECT_TRUE(std::ranges::any_of(
        forward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        forward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/target.m4s";
        }));
    EXPECT_FALSE(std::ranges::any_of(
        forward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        forward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/audio-first.m4s" ||
                 req.url == "https://cdn.example/period0.m4s";
        }));
    runner->PostTask([&source, target_type] {
      EXPECT_FALSE(
          source->OnPlaylistFailover(target_type == penumbra::StreamType::kVideo
                                         ? fetch::StreamKind::kAudio
                                         : fetch::StreamKind::kVideo));
    });
    environment.RunUntilIdle();
    EXPECT_FALSE(sink->error.has_value());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashPeriodWithoutAudioOrVideoReportsAnError) {
  for (const bool initial : {false, true}) {
    SCOPED_TRACE(initial);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    manifest::Period second = *presentation.periods.back();
    manifest::SwitchingSet text;
    text.id = manifest::SwitchingSetId("text");
    text.type = penumbra::StreamType::kText;
    manifest::Track track = *MakeTrackAt("text", penumbra::StreamType::kVideo,
                                         4, "https://cdn.example/text.m4s");
    track.format = manifest::TextTrackFormat{};
    text.tracks.push_back(manifest::Freeze(std::move(track)));
    second.switching_sets = {manifest::Freeze(std::move(text))};
    presentation.periods.back() = manifest::Freeze(std::move(second));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    if (initial) {
      config.initial_position = penumbra::MediaTime::FromSeconds(4);
    }
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    const size_t request_count = transport->Requests().size();
    if (!initial) {
      runner->PostTask(
          [&source] { source->Seek(2, penumbra::MediaTime::FromSeconds(4)); });
      environment.RunUntilIdle();
    } else {
      EXPECT_EQ(request_count, 0U);
    }
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    EXPECT_EQ(transport->Requests().size(), request_count);
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashMissingStreamAndEndCompleteSampleRequests) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 2U);
  runner->PostTask([&] {
    source->Seek(2, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(2, 2, 1);
  });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->ended_tracks, std::vector<uint32_t>{2});
  const size_t count = transport->Requests().size();
  runner->PostTask([&] {
    source->Seek(3, penumbra::MediaTime::FromSeconds(8));
    source->RequestSamples(3, 1, 1);
    source->RequestSamples(3, 2, 1);
  });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->ended_tracks, (std::vector<uint32_t>{2, 1, 2}));
  EXPECT_EQ(transport->Requests().size(), count);
  source->Close();
}

TEST(AdaptiveSourceTest, ReentrantSeekCompletesGrantForMissingStream) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  bool invoked = false;
  sink->on_open = [&] {
    if (invoked) {
      return;
    }
    invoked = true;
    source->Seek(2, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(2, 2, 1);
  };
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(invoked);
  EXPECT_TRUE(source->SelectedAudioTrackId().empty());
  EXPECT_EQ(sink->ended_tracks, std::vector<uint32_t>{2});
  EXPECT_EQ(sink->ended_tickets, std::vector<penumbra::SeekTicket>{2});
  EXPECT_FALSE(sink->error.has_value());
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshValidatesAudioBeforeChangingVideo) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(presentation);
  const auto original = config.presentation;
  manifest::Period changed = *presentation.periods.front();
  manifest::SwitchingSet changed_video = *changed.switching_sets.front();
  changed_video.tracks.front() =
      MakeTrackAt("video", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/rejected-update.m4s");
  changed.switching_sets = {manifest::Freeze(std::move(changed_video))};
  presentation.periods.front() = manifest::Freeze(std::move(changed));
  const auto transport =
      std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
          config.transport);
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  const size_t request_count = transport->Requests().size();
  runner->PostTask([&] {
    EXPECT_EQ(
        source
            ->UpdatePresentation(
                std::make_shared<const manifest::Presentation>(presentation))
            .code(),
        absl::StatusCode::kNotFound);
    EXPECT_TRUE(source->UpdatePresentation(original).ok());
  });
  environment.RunUntilIdle();
  EXPECT_EQ(transport->Requests().size(), request_count);
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio");
  EXPECT_EQ(source->SelectedVideoTrackId(), "video");
  source->Close();
}

TEST(AdaptiveSourceTest, Primary503ContinuesOnAlternativeBaseUrl) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Track track = *MakeVideoTrack("ts", 1);
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "segment0.ts";
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::DashTrackExtension extension;
  extension.base_urls = {"https://primary.example/",
                         "https://alternative.example/"};
  track.extension = std::move(extension);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/segment0.ts",
                                 "https://alternative.example/segment0.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, Primary503ContinuesOnRedundantHlsVariant) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(
      MakeHlsTrack("primary", "https://primary.example/segment.ts", "primary"));
  set.tracks.push_back(MakeHlsTrack(
      "alternative", "https://alternative.example/segment.ts", "alternative"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/segment.ts",
                                 "https://alternative.example/segment.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, MissingHlsRepresentationUsesAnotherRendition) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::Track first =
      *MakeHlsTrack("missing", "https://primary.example/missing.ts", "primary");
  manifest::Track alternative = *MakeHlsTrack(
      "available", "https://alternative.example/segment.ts", "alternative");
  first.bandwidth_bps = 1'000'000;
  alternative.bandwidth_bps = 500'000;
  std::get<manifest::HlsTrackExtension>(alternative.extension)
      .stable_variant_id.reset();
  std::get<manifest::HlsTrackExtension>(first.extension)
      .stable_variant_id.reset();
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(first)));
  set.tracks.push_back(manifest::Freeze(std::move(alternative)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript missing;
  missing.status = 404;
  ASSERT_TRUE(transport->primary->SetScript(std::move(missing)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/missing.ts",
                                 "https://alternative.example/segment.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, SteeringCloneRedirectsRedundantSegments) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::HlsPresentationExtension hls;
  hls.content_steering = manifest::HlsContentSteering{
      .server_uri = "https://steering.example/steer", .pathway_id = "primary"};
  presentation.hls = std::move(hls);
  manifest::ExplicitSegmentIndexParameters index_parameters;
  for (std::int64_t sequence = 0; sequence < 2; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri =
        "https://primary.example/segment" + std::to_string(sequence) + ".ts";
    index_parameters.segments.push_back(std::move(segment));
  }
  auto index =
      manifest::ExplicitSegmentIndex::Create(std::move(index_parameters));
  ASSERT_TRUE(index.ok());
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  manifest::Track track =
      *MakeHlsTrack("video", "https://primary.example/segment0.ts", "primary");
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;
  config.buffer.forward_goal_ms = 4000;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->steering = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(fixture);
  media_chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->primary->SetScript(successful).ok());
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  const std::string json =
      R"({"VERSION":1,"TTL":30,"PATHWAY-PRIORITY":["clone","primary"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"clone","URI-REPLACEMENT":{"HOST":"alternative.example"}}]})";
  penumbra::test::HttpScript steering_response;
  penumbra::HttpChunk steering_chunk;
  steering_chunk.data = penumbra::SharedBytes::Copy(
      std::span(reinterpret_cast<const uint8_t*>(json.data()), json.size()));
  steering_response.chunks.push_back(std::move(steering_chunk));
  ASSERT_TRUE(
      transport->steering->SetScript(std::move(steering_response)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->steering->Pump();
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls,
            (std::vector<std::string>{
                "https://steering.example/steer?_HLS_pathway=primary",
                "https://primary.example/segment0.ts",
                "https://alternative.example/segment1.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AccurateSeekKeepsRequestedPosition) {
  base::TestTaskEnvironment environment;
  auto source = AdaptiveSource::Create(MakeConfig(environment));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromMilliseconds(5500),
                             SeekMode::kAccurate, FastSeekSnap::kPrevious);
  EXPECT_EQ(point.presentation_time,
            penumbra::MediaTime::FromMilliseconds(5500));
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromMilliseconds(5500));
}

TEST(AdaptiveSourceTest, FastSeekChoosesContainingSegmentBoundary) {
  base::TestTaskEnvironment environment;
  auto source = AdaptiveSource::Create(MakeConfig(environment));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromMilliseconds(5500),
                             SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_EQ(point.presentation_time,
            penumbra::MediaTime::FromMilliseconds(5500));
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(4));
}

TEST(AdaptiveSourceTest, FastSeekNearestChoosesNearestSegmentBoundary) {
  base::TestTaskEnvironment environment;
  auto source = AdaptiveSource::Create(MakeConfig(environment));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromMilliseconds(6500),
                             SeekMode::kFast, FastSeekSnap::kNearest);
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(8));
}

TEST(AdaptiveSourceTest, LiveDurationIsReportedAsInfinite) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto presentation =
      std::make_shared<manifest::Presentation>(*config.presentation);
  presentation->type = manifest::PresentationType::kDynamic;
  presentation->duration = penumbra::TimeDelta::Unknown();
  presentation->live = manifest::LiveInfo{};
  config.presentation = std::move(presentation);
  auto source = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromSeconds(1),
                             SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::Zero());
}

TEST(AdaptiveSourceTest, DashUtcTimingCompletesBeforeAnySegmentRequest) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto presentation =
      std::make_shared<manifest::Presentation>(*config.presentation);
  presentation->type = manifest::PresentationType::kDynamic;
  presentation->duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.availability_start_time = absl::UnixEpoch();
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(12);
  live.time_shift_depth = penumbra::TimeDelta::FromSeconds(10);
  live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(2);
  live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
  presentation->live = live;
  manifest::DashPresentationExtension dash;
  dash.utc_timings.push_back(
      {"urn:mpeg:dash:utc:http-xsdate:2014", "https://time.example/utc"});
  presentation->dash_extension = dash;
  config.presentation = presentation;
  config.wall_clock = [] { return absl::UnixEpoch() - absl::Seconds(20); };
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  const std::string time_body = "1970-01-01T00:00:10Z";
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<std::uint8_t>(time_body.begin(), time_body.end())),
       .arrival_time = absl::Milliseconds(1)});
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> before_sync = transport->Requests();
  ASSERT_EQ(before_sync.size(), 1U);
  EXPECT_EQ(before_sync.front().request_class,
            penumbra::RequestClass::kManifest);
  EXPECT_EQ(before_sync.front().url, "https://time.example/utc");
  transport->Pump();
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> after_sync = transport->Requests();
  ASSERT_GT(after_sync.size(), 1U);
  EXPECT_TRUE(std::any_of(after_sync.begin() + 1, after_sync.end(),
                          [](const penumbra::HttpRequest& request) {
                            return request.url ==
                                   "https://cdn.example/segment2.m4s";
                          }));
  EXPECT_TRUE(std::all_of(after_sync.begin() + 1, after_sync.end(),
                          [](const penumbra::HttpRequest& request) {
                            return request.request_class ==
                                   penumbra::RequestClass::kMedia;
                          }));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, DynamicToStaticUpdateReportsTheFinalDuration) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto dynamic = std::make_shared<manifest::Presentation>(*config.presentation);
  dynamic->type = manifest::PresentationType::kDynamic;
  dynamic->duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.availability_start_time = absl::UnixEpoch();
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(12);
  live.time_shift_depth = penumbra::TimeDelta::FromSeconds(10);
  live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(2);
  live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
  dynamic->live = live;
  config.presentation = dynamic;
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  const std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  auto ended = std::make_shared<manifest::Presentation>(*dynamic);
  ended->type = manifest::PresentationType::kStatic;
  ended->duration = penumbra::TimeDelta::FromSeconds(12);
  ended->live.reset();
  runner->PostTask([&source, ended] {
    EXPECT_TRUE(source->UpdatePresentation(ended).ok());
  });
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->changed_duration.has_value());
  EXPECT_EQ(*sink->changed_duration, penumbra::MediaTime::FromSeconds(12));
  source->Close();
}

}
}
