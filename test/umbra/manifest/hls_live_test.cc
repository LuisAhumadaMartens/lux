#include "umbra/manifest/hls_live.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "test_util.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::manifest {
namespace {

using test_data::Delta;
using test_data::MakeAudioTrack;
using test_data::MakeExplicitIndex;
using test_data::MakePeriod;
using test_data::MakeVideoTrack;

class ManualHandle final : public penumbra::HttpRequestHandle {
 public:
  explicit ManualHandle(std::shared_ptr<bool> cancelled)
      : cancelled_(std::move(cancelled)) {}

  void Cancel() override { *cancelled_ = true; }
  absl::Status Pause() override { return absl::OkStatus(); }
  absl::Status Resume() override { return absl::OkStatus(); }

 private:
  std::shared_ptr<bool> cancelled_;
};

class ManualTransport final : public penumbra::HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    requests.push_back(std::move(request));
    callbacks_.push_back(std::move(callbacks));
    auto cancelled = std::make_shared<bool>(false);
    cancellations.push_back(cancelled);
    return std::unique_ptr<penumbra::HttpRequestHandle>(
        std::make_unique<ManualHandle>(std::move(cancelled)));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Complete(std::size_t request_index, std::string body,
                std::string final_url) {
    const auto& callbacks = callbacks_.at(request_index);
    penumbra::HttpResponseHead head;
    head.status = 200;
    head.final_url = final_url;
    static_cast<void>(callbacks->OnResponse(std::move(head)));
    std::vector<std::uint8_t> bytes(body.begin(), body.end());
    static_cast<void>(callbacks->OnChunk(
        {.data = penumbra::SharedBytes::Adopt(std::move(bytes)),
         .arrival_time = absl::ZeroDuration()}));
    penumbra::HttpMetrics metrics;
    metrics.status = 200;
    metrics.final_url = std::move(final_url);
    static_cast<void>(callbacks->OnComplete(std::move(metrics)));
  }

  std::vector<penumbra::HttpRequest> requests;
  std::vector<std::shared_ptr<bool>> cancellations;

 private:
  std::vector<std::shared_ptr<penumbra::HttpTransportCallbacks>> callbacks_;
};

class MaximumSequenceIndex final : public SegmentIndex {
 public:
  explicit MaximumSequenceIndex(Segment segment)
      : SegmentIndex(1, std::numeric_limits<std::int64_t>::max(), {}, {}),
        segment_(std::move(segment)) {}

  [[nodiscard]] Kind IndexKind() const override { return Kind::kExplicit; }
  [[nodiscard]] Segment At(std::size_t position) const override {
    static_cast<void>(position);
    return segment_;
  }
  [[nodiscard]] penumbra::MediaTime StartOf(
      std::size_t position) const override {
    static_cast<void>(position);
    return segment_.start;
  }
  [[nodiscard]] penumbra::MediaTime EndOf(std::size_t position) const override {
    static_cast<void>(position);
    return segment_.End();
  }
  [[nodiscard]] bool Equals(const SegmentIndex& other) const override {
    return this == &other;
  }
  [[nodiscard]] std::size_t ApproximateBytes() const override {
    return sizeof(*this) + segment_.uri.size();
  }

 private:
  Segment segment_;
};

std::string LivePlaylist(std::int64_t first_sequence,
                         std::string first_segment = "segment1.ts");

class SynchronousTransport final : public penumbra::HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    requests.push_back(std::move(request));
    const std::string body = LivePlaylist(0);
    penumbra::HttpResponseHead head;
    head.status = 200;
    head.final_url = requests.back().url;
    static_cast<void>(callbacks->OnResponse(std::move(head)));
    static_cast<void>(callbacks->OnChunk(
        {.data = penumbra::SharedBytes::Adopt(
             std::vector<std::uint8_t>(body.begin(), body.end())),
         .arrival_time = absl::ZeroDuration()}));
    penumbra::HttpMetrics metrics;
    metrics.status = 200;
    metrics.final_url = requests.back().url;
    static_cast<void>(callbacks->OnComplete(std::move(metrics)));
    auto cancelled = std::make_shared<bool>(false);
    cancellations.push_back(cancelled);
    return std::unique_ptr<penumbra::HttpRequestHandle>(
        std::make_unique<ManualHandle>(std::move(cancelled)));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  std::vector<penumbra::HttpRequest> requests;
  std::vector<std::shared_ptr<bool>> cancellations;
};

std::shared_ptr<const Presentation> LivePresentation(bool resolved = false) {
  Presentation presentation;
  presentation.protocol = Protocol::kHls;
  presentation.type = PresentationType::kDynamic;
  presentation.duration = Delta(8);
  LiveInfo live;
  live.window_start = test_data::Seconds(0);
  live.window_end = test_data::Seconds(8);
  live.target_segment_duration = Delta(4);
  presentation.live = live;
  Track track = MakeVideoTrack("v1", 2'000'000, 720,
                               resolved ? MakeExplicitIndex(0, 2) : nullptr);
  if (!resolved) {
    IndexLocation location;
    location.uri = "https://cdn.example/live.m3u8";
    track.segments = SegmentIndexProvider::Deferred(std::move(location));
  }
  presentation.periods.push_back(
      MakePeriod("p0", 0, 8,
                 {test_data::MakeSet("video", penumbra::StreamType::kVideo,
                                     {std::move(track)})}));
  return std::make_shared<const Presentation>(std::move(presentation));
}

std::shared_ptr<const Presentation> LivePresentationWithAudio() {
  Presentation presentation = *LivePresentation();
  Period period = *presentation.periods[0];
  Track audio = MakeAudioTrack("a1", 128'000, nullptr);
  IndexLocation location;
  location.uri = "https://cdn.example/audio.m3u8";
  audio.segments = SegmentIndexProvider::Deferred(std::move(location));
  period.switching_sets.push_back(test_data::MakeSet(
      "audio", penumbra::StreamType::kAudio, {std::move(audio)}));
  presentation.periods[0] = Freeze(std::move(period));
  return std::make_shared<const Presentation>(std::move(presentation));
}

std::string LivePlaylist(std::int64_t first_sequence,
                         std::string first_segment) {
  return "#EXTM3U\n"
         "#EXT-X-TARGETDURATION:4\n"
         "#EXT-X-MEDIA-SEQUENCE:" +
         std::to_string(first_sequence) + "\n#EXTINF:4,\n" +
         std::move(first_segment) + "\n#EXTINF:4,\nsegment2.ts\n";
}

std::string SlidingPlaylist(std::int64_t first_sequence,
                            std::int64_t segment_count) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:" +
      std::to_string(first_sequence) + "\n";
  for (std::int64_t offset = 0; offset < segment_count; ++offset) {
    const std::int64_t sequence = first_sequence + offset;
    playlist.append("#EXTINF:4,\nsegment");
    playlist.append(std::to_string(sequence));
    playlist.append(".ts\n");
  }
  return playlist;
}

std::string DiscontinuousWindow(std::int64_t first_sequence,
                                std::int64_t segment_count,
                                std::int64_t period_length) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:" +
      std::to_string(first_sequence) + "\n#EXT-X-DISCONTINUITY-SEQUENCE:" +
      std::to_string(first_sequence / period_length) + "\n";
  for (std::int64_t offset = 0; offset < segment_count; ++offset) {
    const std::int64_t sequence = first_sequence + offset;
    const std::int64_t period = sequence / period_length;
    const bool starts_period = sequence % period_length == 0 && sequence > 0;
    if (starts_period && offset > 0) {
      playlist.append("#EXT-X-DISCONTINUITY\n");
    }
    if (starts_period || offset == 0) {
      playlist.append("#EXT-X-MAP:URI=\"init");
      playlist.append(std::to_string(period));
      playlist.append(".mp4\"\n");
    }
    playlist.append("#EXTINF:4,\nsegment");
    playlist.append(std::to_string(sequence));
    playlist.append(".m4s\n");
  }
  return playlist;
}

HlsMediaPlaylistTarget VideoTarget(
    const std::shared_ptr<const Presentation>& presentation) {
  const auto* const track = presentation->periods[0]->FindTrack(TrackId("v1"));
  const std::string uri = track->segments.Location().has_value()
                              ? track->segments.Location()->uri
                              : "https://cdn.example/live.m3u8";
  return {.track = TrackId("v1"), .uri = uri, .video = true};
}

HlsMediaPlaylistTarget AudioTarget(
    const std::shared_ptr<const Presentation>& presentation) {
  const auto* const track = presentation->periods[0]->FindTrack(TrackId("a1"));
  const std::string uri = track->segments.Location().has_value()
                              ? track->segments.Location()->uri
                              : "https://cdn.example/audio.m3u8";
  return {.track = TrackId("a1"), .uri = uri, .video = false};
}

TEST(HlsMediaPlaylistRefresherTest, ParsesRedirectedPlaylistAndSchedulesNext) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);
  EXPECT_EQ(transport->requests[0].url, "https://cdn.example/live.m3u8");

  transport->Complete(0, LivePlaylist(1), "https://edge.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  ASSERT_TRUE(updates[0].status.ok()) << updates[0].status;
  EXPECT_TRUE(updates[0].initial);
  const auto* const track =
      updates[0].presentation->periods[0]->FindTrack(TrackId("v1"));
  ASSERT_NE(track, nullptr);
  ASSERT_TRUE(track->segments.is_resolved());
  EXPECT_EQ(track->segments.Index()->FirstSequenceNumber(), 1);
  ASSERT_TRUE(track->segments.Location().has_value());
  EXPECT_EQ(track->segments.Location()->uri, "https://edge.example/live.m3u8");
  EXPECT_EQ(track->segments.Index()->At(0).uri,
            "https://edge.example/segment1.ts");
  EXPECT_EQ(environment.NextPendingTaskDelay(), absl::Seconds(4));

  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, RejectsChangedOverlappingSegmentUri) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation(true);
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto target = VideoTarget(presentation);
  target.uri = "https://cdn.example/live.m3u8";
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {target},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();

  transport->Complete(0, LivePlaylist(1, "changed.ts"),
                      "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  EXPECT_EQ(updates[0].status.code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(updates[0]
                  .presentation->periods[0]
                  ->FindTrack(TrackId("v1"))
                  ->segments.Index()
                  ->Equals(*presentation->periods[0]
                                ->FindTrack(TrackId("v1"))
                                ->segments.Index()));
  environment.FastForwardBy(absl::Minutes(1));
  EXPECT_EQ(transport->requests.size(), 1U);
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, HandlesMaximumLastSequenceWithoutOverflow) {
  base::TestTaskEnvironment environment;
  Presentation presentation = *LivePresentation(true);
  Period period = *presentation.periods[0];
  SwitchingSet switching_set = *period.switching_sets[0];
  Track track = *switching_set.tracks[0];
  Segment segment;
  segment.sequence_number = std::numeric_limits<std::int64_t>::max();
  segment.start = test_data::Seconds(0);
  segment.duration = Delta(4);
  segment.uri = "https://cdn.example/old.ts";
  segment.program_date_time = absl::FromUnixSeconds(1'704'067'200);
  track.segments = SegmentIndexProvider::Resolved(
      std::make_shared<const MaximumSequenceIndex>(std::move(segment)));
  switching_set.tracks[0] = Freeze(std::move(track));
  period.switching_sets[0] = Freeze(std::move(switching_set));
  presentation.periods[0] = Freeze(std::move(period));
  auto previous = std::make_shared<const Presentation>(std::move(presentation));

  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = previous,
       .targets = {VideoTarget(previous)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);

  transport->Complete(
      0,
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00Z\n"
      "#EXTINF:4,\nnew.ts\n",
      "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  EXPECT_EQ(updates[0].status.code(), absl::StatusCode::kInvalidArgument);
  (*refresher)->Stop();
}

TEST(HlsMediaPlaylistRefresherTest,
     ReportsTheCommonWindowForSelectedRenditions) {
  base::TestTaskEnvironment environment;
  Presentation presentation = *LivePresentationWithAudio();
  Period period = *presentation.periods[0];
  SwitchingSet video_set = *period.switching_sets[0];
  Track video = *video_set.tracks[0];
  ExplicitSegmentIndexParameters video_parameters;
  video_parameters.first_sequence_number = 0;
  for (std::int64_t sequence = 0; sequence < 2; ++sequence) {
    Segment segment;
    segment.sequence_number = sequence;
    segment.start = test_data::Seconds(sequence * 4);
    segment.duration = Delta(4);
    segment.uri =
        "https://cdn.example/segment" + std::to_string(sequence + 1) + ".ts";
    video_parameters.segments.push_back(std::move(segment));
  }
  auto video_index = ExplicitSegmentIndex::Create(std::move(video_parameters));
  ASSERT_TRUE(video_index.ok()) << video_index.status();
  video.segments = SegmentIndexProvider::Resolved(*video_index);
  video_set.tracks[0] = Freeze(std::move(video));
  period.switching_sets[0] = Freeze(std::move(video_set));

  SwitchingSet audio_set = *period.switching_sets[1];
  Track audio = *audio_set.tracks[0];
  audio.segments = SegmentIndexProvider::Resolved(MakeExplicitIndex(1, 2));
  audio_set.tracks[0] = Freeze(std::move(audio));
  period.switching_sets[1] = Freeze(std::move(audio_set));
  presentation.periods[0] = Freeze(std::move(period));
  auto previous = std::make_shared<const Presentation>(std::move(presentation));

  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = previous,
       .targets = {VideoTarget(previous), AudioTarget(previous)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);

  transport->Complete(0, LivePlaylist(0), "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  ASSERT_TRUE(updates[0].status.ok()) << updates[0].status;
  ASSERT_TRUE(updates[0].presentation->live.has_value());
  EXPECT_EQ(updates[0].presentation->live->window_start, test_data::Seconds(4));
  EXPECT_EQ(updates[0].presentation->live->window_end, test_data::Seconds(8));
  (*refresher)->Stop();
}

TEST(HlsMediaPlaylistRefresherTest, FetchesEachSelectedRenditionPlaylist) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentationWithAudio();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation), AudioTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);
  EXPECT_EQ(transport->requests[0].url, "https://cdn.example/live.m3u8");

  transport->Complete(0, LivePlaylist(0), "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  ASSERT_TRUE(updates[0].status.ok()) << updates[0].status;
  ASSERT_EQ(transport->requests.size(), 2U);
  EXPECT_EQ(transport->requests[1].url, "https://cdn.example/audio.m3u8");
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, AlignsTwoHundredSlidingRefreshes) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();

  for (std::int64_t first_sequence = 0; first_sequence <= 200;
       ++first_sequence) {
    ASSERT_EQ(transport->requests.size(),
              static_cast<std::size_t>(first_sequence + 1));
    transport->Complete(static_cast<std::size_t>(first_sequence),
                        SlidingPlaylist(first_sequence, 3),
                        "https://cdn.example/live.m3u8");
    environment.RunUntilIdle();
    ASSERT_EQ(updates.size(), static_cast<std::size_t>(first_sequence + 1));
    ASSERT_TRUE(updates.back().status.ok()) << updates.back().status;
    const auto* const track =
        updates.back().presentation->periods[0]->FindTrack(TrackId("v1"));
    ASSERT_NE(track, nullptr);
    const SegmentIndex* index = track->segments.Index();
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(index->FirstSequenceNumber(), first_sequence);
    EXPECT_EQ(index->Start(), test_data::Seconds(first_sequence * 4));
    EXPECT_EQ(index->At(0).uri, "https://cdn.example/segment" +
                                    std::to_string(first_sequence) + ".ts");
    if (first_sequence > 0) {
      EXPECT_EQ(index->At(0).start, updates[updates.size() - 2]
                                        .presentation->periods[0]
                                        ->FindTrack(TrackId("v1"))
                                        ->segments.Index()
                                        ->At(1)
                                        .start);
    }
    if (first_sequence < 200) {
      environment.FastForwardBy(absl::Seconds(4));
      environment.RunUntilIdle();
    }
  }
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

struct RefresherRun {
  base::TestTaskEnvironment environment;
  std::shared_ptr<ManualTransport> transport =
      std::make_shared<ManualTransport>();
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  std::shared_ptr<const Presentation> presentation = LivePresentation();
  absl::StatusOr<std::unique_ptr<HlsMediaPlaylistRefresher>> refresher =
      absl::InternalError("not started");

  void Start() {
    auto runner =
        environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
    refresher = HlsMediaPlaylistRefresher::Create(
        {.presentation = presentation,
         .targets = {VideoTarget(presentation)},
         .transport = transport,
         .runner = runner,
         .cmcd = std::nullopt,
         .clock = &environment.clock(),
         .on_update = [this](HlsMediaPlaylistRefreshUpdate update) {
           updates.push_back(std::move(update));
         }});
    ASSERT_TRUE(refresher.ok()) << refresher.status();
    runner->PostTask([this] { (*refresher)->Start(); });
    environment.RunUntilIdle();
  }

  void Respond(std::size_t request, const std::string& body) {
    transport->Complete(request, body, "https://cdn.example/live.m3u8");
    environment.RunUntilIdle();
  }

  const SegmentIndex* LatestIndex() const {
    const auto* const track =
        updates.back().presentation->periods[0]->FindTrack(TrackId("v1"));
    return track == nullptr ? nullptr : track->segments.Index();
  }

  void Stop() {
    (*refresher)->Stop();
    environment.RunUntilIdle();
  }
};

TEST(HlsMediaPlaylistRefresherTest, AcceptsAPlaylistWithDiscontinuities) {
  RefresherRun run;
  run.Start();

  run.Respond(0, DiscontinuousWindow(0, 4, 2));

  ASSERT_EQ(run.updates.size(), 1U);
  ASSERT_TRUE(run.updates[0].status.ok()) << run.updates[0].status;
  const SegmentIndex* const index = run.LatestIndex();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 4U);
  EXPECT_EQ(index->At(0).discontinuity_sequence, 0);
  EXPECT_EQ(index->At(1).discontinuity_sequence, 0);
  EXPECT_EQ(index->At(2).discontinuity_sequence, 1);
  EXPECT_EQ(index->At(3).discontinuity_sequence, 1);
  ASSERT_EQ(index->InitSections().size(), 2U);
  EXPECT_EQ(index->InitSections()[0].uri, "https://cdn.example/init0.mp4");
  EXPECT_EQ(index->InitSections()[1].uri, "https://cdn.example/init1.mp4");
  EXPECT_NE(index->At(1).init_index, index->At(2).init_index);
  EXPECT_EQ(index->At(3).End(), test_data::Seconds(16));
  run.Stop();
}

TEST(HlsMediaPlaylistRefresherTest,
     KeepsDiscontinuitySequencesAcrossTwoHundredSlidingRefreshes) {
  constexpr std::int64_t kPeriodLength = 3;
  constexpr std::int64_t kWindow = 7;
  RefresherRun run;
  run.Start();

  for (std::int64_t first = 0; first <= 200; ++first) {
    ASSERT_EQ(run.transport->requests.size(),
              static_cast<std::size_t>(first + 1));
    run.Respond(static_cast<std::size_t>(first),
                DiscontinuousWindow(first, kWindow, kPeriodLength));
    ASSERT_EQ(run.updates.size(), static_cast<std::size_t>(first + 1));
    ASSERT_TRUE(run.updates.back().status.ok()) << run.updates.back().status;
    const SegmentIndex* const index = run.LatestIndex();
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(index->size(), static_cast<std::size_t>(kWindow));
    for (std::size_t position = 0; position < index->size(); ++position) {
      const Segment segment = index->At(position);
      const std::int64_t sequence = first + static_cast<std::int64_t>(position);
      ASSERT_EQ(segment.sequence_number, sequence);
      EXPECT_EQ(segment.discontinuity_sequence, sequence / kPeriodLength);
      EXPECT_EQ(segment.start, test_data::Seconds(sequence * 4));
    }
    if (first < 200) {
      run.environment.FastForwardBy(absl::Seconds(4));
      run.environment.RunUntilIdle();
    }
  }
  run.Stop();
}

TEST(HlsMediaPlaylistRefresherTest,
     RejectsARefreshThatMovesASegmentToAnotherDiscontinuity) {
  RefresherRun run;
  run.Start();
  run.Respond(0, DiscontinuousWindow(0, 4, 2));
  ASSERT_EQ(run.updates.size(), 1U);
  ASSERT_TRUE(run.updates[0].status.ok()) << run.updates[0].status;

  run.environment.FastForwardBy(absl::Seconds(4));
  run.environment.RunUntilIdle();
  ASSERT_EQ(run.transport->requests.size(), 2U);
  run.Respond(1, DiscontinuousWindow(0, 4, 3));

  ASSERT_EQ(run.updates.size(), 2U);
  EXPECT_EQ(run.updates[1].status.code(), absl::StatusCode::kInvalidArgument);
  run.environment.FastForwardBy(absl::Minutes(1));
  EXPECT_EQ(run.transport->requests.size(), 2U);
  run.Stop();
}

TEST(HlsMediaPlaylistRefresherTest,
     SynchronousTransportCallbacksAreDeferredUntilStartReturns) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentationWithAudio();
  auto transport = std::make_shared<SynchronousTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation), AudioTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher, &updates] {
    (*refresher)->Start();
    EXPECT_TRUE(updates.empty());
  });
  environment.RunUntilIdle();

  ASSERT_EQ(transport->requests.size(), 2U);
  ASSERT_EQ(updates.size(), 2U);
  EXPECT_TRUE(updates[0].status.ok()) << updates[0].status;
  EXPECT_TRUE(updates[1].status.ok()) << updates[1].status;
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, HonorsDisabledStalePlaylistFailover) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .stale_playlist_failover = false,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  for (int refresh = 0; refresh < 3; ++refresh) {
    if (refresh > 0) {
      environment.FastForwardBy(absl::Seconds(4));
      environment.RunUntilIdle();
    }
    ASSERT_EQ(transport->requests.size(),
              static_cast<std::size_t>(refresh + 1));
    transport->Complete(refresh, SlidingPlaylist(0, 2),
                        "https://cdn.example/live.m3u8");
    environment.RunUntilIdle();
  }
  ASSERT_EQ(updates.size(), 3U);
  EXPECT_TRUE(updates[0].stale_targets.empty());
  EXPECT_TRUE(updates[1].stale_targets.empty());
  EXPECT_TRUE(updates[2].stale_targets.empty());
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, EndListStopsFurtherRequests) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();

  transport->Complete(0, LivePlaylist(0) + "#EXT-X-ENDLIST\n",
                      "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();
  environment.FastForwardBy(absl::Minutes(1));

  ASSERT_EQ(updates.size(), 1U);
  EXPECT_TRUE(updates[0].status.ok());
  EXPECT_EQ(updates[0].presentation->type, PresentationType::kStatic);
  EXPECT_EQ(transport->requests.size(), 1U);
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, EndListClosesTheOpenEndedMasterPeriod) {
  base::TestTaskEnvironment environment;
  Presentation master = *LivePresentation();
  master.duration = penumbra::TimeDelta::Unknown();
  Period open_period = *master.periods[0];
  open_period.duration = penumbra::TimeDelta::Unknown();
  master.periods[0] = Freeze(std::move(open_period));
  auto presentation = std::make_shared<const Presentation>(std::move(master));
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();

  transport->Complete(0, LivePlaylist(0) + "#EXT-X-ENDLIST\n",
                      "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();

  ASSERT_EQ(updates.size(), 1U);
  ASSERT_TRUE(updates[0].status.ok()) << updates[0].status;
  const Presentation& refreshed = *updates[0].presentation;
  EXPECT_EQ(refreshed.type, PresentationType::kStatic);
  EXPECT_EQ(refreshed.duration, Delta(8));
  EXPECT_EQ(refreshed.periods[0]->duration, Delta(8));
  EXPECT_FALSE(refreshed.live.has_value());
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, StopCancelsInFlightPlaylistRequest) {
  base::TestTaskEnvironment environment;
  auto presentation = LivePresentation();
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);

  (*refresher)->Stop();
  environment.RunUntilIdle();
  EXPECT_TRUE(*transport->cancellations[0]);
  transport->Complete(0, LivePlaylist(0), "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();
  EXPECT_TRUE(updates.empty());
}

std::string DatedPlaylist(std::int64_t first_sequence,
                          std::int64_t segment_count,
                          const std::string& date_time) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:" +
      std::to_string(first_sequence) +
      "\n#EXT-X-PROGRAM-DATE-TIME:" + date_time + "\n";
  for (std::int64_t offset = 0; offset < segment_count; ++offset) {
    playlist.append("#EXTINF:4,\nsegment");
    playlist.append(std::to_string(first_sequence + offset));
    playlist.append(".ts\n");
  }
  return playlist;
}

struct RenditionRefreshHarness {
  RenditionRefreshHarness() {
    presentation = LivePresentationWithAudio();
    transport = std::make_shared<ManualTransport>();
    runner =
        environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  }

  void Create(bool include_credentials = false,
              std::optional<HlsRefreshCmcd> cmcd = std::nullopt) {
    auto created = HlsMediaPlaylistRefresher::Create(
        {.presentation = presentation,
         .targets = {VideoTarget(presentation), AudioTarget(presentation)},
         .transport = transport,
         .runner = runner,
         .max_playlist_bytes = std::size_t{1} << 20,
         .strict = false,
         .stale_playlist_failover = true,
         .include_credentials = include_credentials,
         .cmcd = std::move(cmcd),
         .clock = &environment.clock(),
         .on_update = [this](HlsMediaPlaylistRefreshUpdate update) {
           updates.push_back(std::move(update));
         }});
    ASSERT_TRUE(created.ok()) << created.status();
    refresher = *std::move(created);
    runner->PostTask([this] { refresher->Start(); });
    environment.RunUntilIdle();
  }

  void Respond(std::size_t index, const std::string& body) {
    transport->Complete(index, body, transport->requests.at(index).url);
    environment.RunUntilIdle();
  }

  void Finish() {
    refresher->Stop();
    environment.RunUntilIdle();
  }

  const Track* Find(std::size_t update, const char* id) const {
    return updates.at(update).presentation->periods[0]->FindTrack(TrackId(id));
  }

  base::TestTaskEnvironment environment;
  std::shared_ptr<const Presentation> presentation;
  std::shared_ptr<ManualTransport> transport;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::unique_ptr<HlsMediaPlaylistRefresher> refresher;
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
};

TEST(HlsMediaPlaylistRefresherTest,
     SequentialRenditionRefreshesToleratesNonOverlappingStaleSnapshots) {
  RenditionRefreshHarness harness;
  harness.Create();
  ASSERT_EQ(harness.transport->requests.size(), 1U);
  harness.Respond(0, SlidingPlaylist(0, 3));
  ASSERT_EQ(harness.transport->requests.size(), 2U);
  harness.Respond(1, SlidingPlaylist(0, 3));
  ASSERT_EQ(harness.updates.size(), 2U);
  ASSERT_TRUE(harness.updates[1].status.ok()) << harness.updates[1].status;
  ASSERT_TRUE(harness.updates[1].presentation->live.has_value());
  EXPECT_EQ(harness.updates[1].presentation->live->window_start,
            test_data::Seconds(0));
  EXPECT_EQ(harness.updates[1].presentation->live->window_end,
            test_data::Seconds(12));

  harness.environment.FastForwardBy(absl::Seconds(4));
  ASSERT_EQ(harness.transport->requests.size(), 3U);
  EXPECT_EQ(harness.transport->requests[2].url,
            "https://cdn.example/live.m3u8");
  harness.Respond(2, SlidingPlaylist(3, 3));
  ASSERT_EQ(harness.updates.size(), 3U);
  ASSERT_TRUE(harness.updates[2].status.ok()) << harness.updates[2].status;
  EXPECT_EQ(harness.Find(2, "v1")->segments.Index()->FirstSequenceNumber(), 3);
  EXPECT_EQ(harness.Find(2, "a1")->segments.Index()->FirstSequenceNumber(), 0);
  EXPECT_EQ(harness.updates[2].presentation->live->window_start,
            test_data::Seconds(0));
  EXPECT_EQ(harness.updates[2].presentation->live->window_end,
            test_data::Seconds(12));

  ASSERT_EQ(harness.transport->requests.size(), 4U);
  EXPECT_EQ(harness.transport->requests[3].url,
            "https://cdn.example/audio.m3u8");
  harness.Respond(3, SlidingPlaylist(3, 3));
  ASSERT_EQ(harness.updates.size(), 4U);
  ASSERT_TRUE(harness.updates[3].status.ok()) << harness.updates[3].status;
  EXPECT_EQ(harness.updates[3].presentation->live->window_start,
            test_data::Seconds(12));
  EXPECT_EQ(harness.updates[3].presentation->live->window_end,
            test_data::Seconds(24));
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest,
     PersistentlyDisjointRenditionWindowsAreRejectedAfterBothRefresh) {
  RenditionRefreshHarness harness;
  harness.Create();
  harness.Respond(0, SlidingPlaylist(0, 3));
  harness.Respond(1, SlidingPlaylist(0, 3));
  harness.environment.FastForwardBy(absl::Seconds(4));
  harness.Respond(2, SlidingPlaylist(3, 3));
  ASSERT_EQ(harness.updates.size(), 3U);
  ASSERT_TRUE(harness.updates[2].status.ok()) << harness.updates[2].status;

  ASSERT_EQ(harness.transport->requests.size(), 4U);
  harness.Respond(3, SlidingPlaylist(9, 3));
  ASSERT_EQ(harness.updates.size(), 4U);
  ASSERT_FALSE(harness.updates[3].status.ok());
  const auto detail = base::GetErrorDetail(harness.updates[3].status);
  ASSERT_TRUE(detail.ok() && detail->has_value());
  EXPECT_EQ(detail->value().code, base::ErrorCode::kManifestInvalid);
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, AlignsRenditionsByProgramDateTimeAnchors) {
  RenditionRefreshHarness harness;
  harness.Create();
  harness.Respond(0, DatedPlaylist(0, 3, "2026-01-01T00:00:00Z"));
  harness.Respond(1, DatedPlaylist(0, 3, "2026-01-01T00:00:04Z"));
  ASSERT_EQ(harness.updates.size(), 2U);
  ASSERT_TRUE(harness.updates[1].status.ok()) << harness.updates[1].status;
  const SegmentIndex* video = harness.Find(1, "v1")->segments.Index();
  const SegmentIndex* audio = harness.Find(1, "a1")->segments.Index();
  ASSERT_NE(video, nullptr);
  ASSERT_NE(audio, nullptr);
  EXPECT_EQ(video->Start(), test_data::Seconds(0));
  EXPECT_EQ(audio->Start(), test_data::Seconds(4));
  EXPECT_EQ(harness.updates[1].presentation->live->window_start,
            test_data::Seconds(4));
  EXPECT_EQ(harness.updates[1].presentation->live->window_end,
            test_data::Seconds(12));
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, AlignsEarlierRenditionBeforeFirstOne) {
  RenditionRefreshHarness harness;
  harness.Create();
  harness.Respond(0, DatedPlaylist(0, 3, "2026-01-01T00:00:08Z"));
  harness.Respond(1, DatedPlaylist(0, 3, "2026-01-01T00:00:00Z"));
  ASSERT_EQ(harness.updates.size(), 2U);
  ASSERT_TRUE(harness.updates[1].status.ok()) << harness.updates[1].status;
  EXPECT_EQ(harness.Find(1, "v1")->segments.Index()->Start(),
            test_data::Seconds(0));
  EXPECT_EQ(harness.Find(1, "a1")->segments.Index()->Start(),
            test_data::Seconds(-8));
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, UsesImportedMultivariantVariables) {
  Presentation base = *LivePresentation();
  base.hls = HlsPresentationExtension();
  base.hls->variables.emplace("host", "edge.example");
  auto presentation = std::make_shared<const Presentation>(std::move(base));
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<ManualTransport>();
  auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  std::vector<HlsMediaPlaylistRefreshUpdate> updates;
  auto refresher = HlsMediaPlaylistRefresher::Create(
      {.presentation = presentation,
       .targets = {VideoTarget(presentation)},
       .transport = transport,
       .runner = runner,
       .cmcd = std::nullopt,
       .clock = &environment.clock(),
       .on_update = [&updates](HlsMediaPlaylistRefreshUpdate update) {
         updates.push_back(std::move(update));
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  runner->PostTask([&refresher] { (*refresher)->Start(); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->requests.size(), 1U);
  transport->Complete(0,
                      "#EXTM3U\n#EXT-X-DEFINE:IMPORT=\"host\"\n"
                      "#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
                      "#EXTINF:4,\nhttps://{$host}/segment0.ts\n"
                      "#EXTINF:4,\nhttps://{$host}/segment1.ts\n",
                      "https://cdn.example/live.m3u8");
  environment.RunUntilIdle();
  ASSERT_EQ(updates.size(), 1U);
  ASSERT_TRUE(updates[0].status.ok()) << updates[0].status;
  const auto* const track =
      updates[0].presentation->periods[0]->FindTrack(TrackId("v1"));
  ASSERT_NE(track, nullptr);
  ASSERT_TRUE(track->segments.is_resolved());
  EXPECT_EQ(track->segments.Index()->At(0).uri,
            "https://edge.example/segment0.ts");
  ASSERT_TRUE(updates[0].presentation->hls.has_value());
  EXPECT_EQ(updates[0].presentation->hls->variables.at("host"), "edge.example");
  (*refresher)->Stop();
  environment.RunUntilIdle();
}

TEST(HlsMediaPlaylistRefresherTest, UnknownImportedVariableFailsTheRefresh) {
  RenditionRefreshHarness harness;
  harness.Create();
  harness.Respond(0,
                  "#EXTM3U\n#EXT-X-DEFINE:IMPORT=\"host\"\n"
                  "#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
                  "#EXTINF:4,\nhttps://{$host}/segment0.ts\n");
  ASSERT_EQ(harness.updates.size(), 1U);
  EXPECT_FALSE(harness.updates[0].status.ok());
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, PropagatesCredentialsToPlaylistRequests) {
  RenditionRefreshHarness harness;
  harness.Create(true);
  harness.Respond(0, SlidingPlaylist(0, 3));
  harness.Respond(1, SlidingPlaylist(0, 3));
  harness.environment.FastForwardBy(absl::Seconds(4));
  ASSERT_GE(harness.transport->requests.size(), 3U);
  for (const penumbra::HttpRequest& request : harness.transport->requests) {
    EXPECT_TRUE(request.include_credentials) << request.url;
  }
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, AddsCmcdHeadersToPlaylistRequests) {
  RenditionRefreshHarness harness;
  harness.Create(false, HlsRefreshCmcd{.query = false,
                                       .session_id = "session-1",
                                       .content_id = "episode-1"});
  ASSERT_EQ(harness.transport->requests.size(), 1U);
  const penumbra::HttpRequest& request = harness.transport->requests[0];
  EXPECT_EQ(request.url.find("CMCD="), std::string::npos);
  bool found = false;
  for (const penumbra::HttpHeader& header : request.headers) {
    if (header.name == "CMCD-Session") {
      found = true;
      EXPECT_NE(header.value.find(",st=l"), std::string::npos);
    }
  }
  EXPECT_TRUE(found);
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, CmcdQueryIsRemovedFromTheResolvedUrl) {
  RenditionRefreshHarness harness;
  harness.Create(false, HlsRefreshCmcd{.query = true,
                                       .session_id = "session-1",
                                       .content_id = "episode-1"});
  ASSERT_EQ(harness.transport->requests.size(), 1U);
  const std::string wire = harness.transport->requests[0].url;
  EXPECT_NE(wire.find("CMCD="), std::string::npos);
  harness.transport->Complete(0, SlidingPlaylist(0, 3), wire);
  harness.environment.RunUntilIdle();
  ASSERT_EQ(harness.updates.size(), 1U);
  ASSERT_TRUE(harness.updates[0].status.ok()) << harness.updates[0].status;
  EXPECT_EQ(harness.updates[0].playlist_uri, "https://cdn.example/live.m3u8");
  harness.Finish();
}

TEST(HlsMediaPlaylistRefresherTest, OmitsCredentialsByDefault) {
  RenditionRefreshHarness harness;
  harness.Create();
  ASSERT_EQ(harness.transport->requests.size(), 1U);
  EXPECT_FALSE(harness.transport->requests[0].include_credentials);
  harness.Finish();
}

}
}
