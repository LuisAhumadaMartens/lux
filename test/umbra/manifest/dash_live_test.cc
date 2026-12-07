#include "umbra/manifest/dash_live.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_http_transport.h"
#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::manifest {
namespace {

using umbra::source::test::FakeHttpTransport;

const absl::Time kLocalNow = absl::UnixEpoch() + absl::Seconds(1'000'010);

std::string ReadFixture(std::string_view name) {
  std::ifstream input(std::string(LUX_MANIFEST_FIXTURE_DIR) + "/" +
                      std::string(name));
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

Presentation TimingPresentation(std::string scheme, std::string value) {
  Presentation presentation;
  presentation.protocol = Protocol::kDash;
  presentation.type = PresentationType::kDynamic;
  DashPresentationExtension extension;
  extension.utc_timings.push_back(
      {.scheme_id_uri = std::move(scheme), .value = std::move(value)});
  presentation.dash_extension = std::move(extension);
  return presentation;
}

void RunUntilIdle(base::TestTaskEnvironment& environment) {
  environment.RunUntilIdle();
}

std::optional<absl::Duration> ResolveHttpTiming(
    const std::string& scheme, const std::string& url,
    const std::function<void(const std::shared_ptr<FakeHttpTransport>&)>&
        respond,
    penumbra::HttpMethod expected_method) {
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      TimingPresentation(scheme, url), transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {},
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  EXPECT_EQ(transport->Requests().size(), 1);
  if (transport->Requests().empty()) {
    return std::nullopt;
  }
  EXPECT_EQ(transport->Requests()[0]->request.method, expected_method);
  respond(transport);
  RunUntilIdle(environment);
  return result;
}

TEST(DashUtcTimingTest, DirectUsesTheManifestValueAndTriesEntriesInOrder) {
  base::TestTaskEnvironment environment;
  Presentation presentation = TimingPresentation(
      "urn:mpeg:dash:utc:direct:2014", "1970-01-12T13:46:50Z");
  presentation.dash_extension->utc_timings.insert(
      presentation.dash_extension->utc_timings.begin(), {"unsupported", ""});
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      presentation, std::make_shared<FakeHttpTransport>(),
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {},
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::ZeroDuration());
}

TEST(DashUtcTimingTest, HttpXsdateReadsTheResponseBody) {
  const auto offset = ResolveHttpTiming(
      "urn:mpeg:dash:utc:http-xsdate:2014", "https://time.example/xsdate",
      [](const std::shared_ptr<FakeHttpTransport>& transport) {
        transport->Respond(0, 200, {});
        const std::string body = "1970-01-12T13:46:51Z";
        transport->Chunk(0,
                         std::vector<std::uint8_t>(body.begin(), body.end()));
        transport->Complete(0, 200, body.size());
      },
      penumbra::HttpMethod::kGet);
  ASSERT_TRUE(offset.has_value());
  EXPECT_EQ(*offset, absl::Seconds(1));
}

TEST(DashUtcTimingTest, HttpIsoReadsTheResponseBody) {
  const auto offset = ResolveHttpTiming(
      "urn:mpeg:dash:utc:http-iso:2014", "https://time.example/iso",
      [](const std::shared_ptr<FakeHttpTransport>& transport) {
        transport->Respond(0, 200, {});
        const std::string body = "1970-01-12T13:46:49Z";
        transport->Chunk(0,
                         std::vector<std::uint8_t>(body.begin(), body.end()));
        transport->Complete(0, 200, body.size());
      },
      penumbra::HttpMethod::kGet);
  ASSERT_TRUE(offset.has_value());
  EXPECT_EQ(*offset, absl::Seconds(-1));
}

TEST(DashUtcTimingTest, HttpHeadReadsTheDateHeader) {
  const auto offset = ResolveHttpTiming(
      "urn:mpeg:dash:utc:http-head:2014", "https://time.example/head",
      [](const std::shared_ptr<FakeHttpTransport>& transport) {
        transport->Respond(
            0, 200,
            {{.name = "Date", .value = "Mon, 12 Jan 1970 13:46:51 GMT"}});
        transport->Complete(0, 200, 0);
      },
      penumbra::HttpMethod::kHead);
  ASSERT_TRUE(offset.has_value());
  EXPECT_EQ(*offset, absl::Seconds(1));
}

TEST(DashUtcTimingTest, HttpNtpReadsTheTransmitTimestamp) {
  const auto offset = ResolveHttpTiming(
      "urn:mpeg:dash:utc:http-ntp:2014", "https://time.example/ntp",
      [](const std::shared_ptr<FakeHttpTransport>& transport) {
        std::vector<std::uint8_t> packet(48);
        const std::uint32_t ntp_seconds = 2'209'988'811;
        packet[40] = static_cast<std::uint8_t>(ntp_seconds >> 24);
        packet[41] = static_cast<std::uint8_t>(ntp_seconds >> 16);
        packet[42] = static_cast<std::uint8_t>(ntp_seconds >> 8);
        packet[43] = static_cast<std::uint8_t>(ntp_seconds);
        transport->Respond(0, 200, {});
        transport->Chunk(0, packet);
        transport->Complete(0, 200, packet.size());
      },
      penumbra::HttpMethod::kGet);
  ASSERT_TRUE(offset.has_value());
  EXPECT_EQ(*offset, absl::Seconds(1));
}

TEST(DashUtcTimingTest, FailedServerFallsThroughToTheNextTimingEntry) {
  base::TestTaskEnvironment environment;
  Presentation presentation = TimingPresentation(
      "urn:mpeg:dash:utc:http-xsdate:2014", "https://time.example/fail");
  presentation.dash_extension->utc_timings.push_back(
      {"urn:mpeg:dash:utc:direct:2014", "1970-01-12T13:46:51Z"});
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      presentation, transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {},
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  transport->Fail(0, absl::UnavailableError("timing server unavailable"));
  RunUntilIdle(environment);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::Seconds(1));
}

TEST(DashUtcTimingTest, MissingTimingUsesTheLocalClockOffset) {
  base::TestTaskEnvironment environment;
  Presentation presentation;
  presentation.protocol = Protocol::kDash;
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      presentation, std::make_shared<FakeHttpTransport>(),
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {},
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::ZeroDuration());
}

TEST(DashUtcTimingTest, UsesConfiguredHttpXsdateFallbackWhenTimingIsAbsent) {
  base::TestTaskEnvironment environment;
  Presentation presentation;
  presentation.protocol = Protocol::kDash;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      presentation, transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, "https://time.example/fallback",
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests().front()->request.url,
            "https://time.example/fallback");
  transport->Respond(0, 200, {});
  const std::string body = "1970-01-12T13:46:51Z";
  transport->Chunk(0, std::vector<std::uint8_t>(body.begin(), body.end()));
  transport->Complete(0, 200, body.size());
  RunUntilIdle(environment);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::Seconds(1));
}

Presentation LivePresentation() {
  Presentation presentation;
  presentation.protocol = Protocol::kDash;
  presentation.type = PresentationType::kDynamic;
  LiveInfo live;
  live.availability_start_time = kLocalNow - absl::Seconds(10);
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromMicroseconds(10'000'000);
  live.time_shift_depth = penumbra::TimeDelta::FromMicroseconds(6'000'000);
  live.suggested_presentation_delay =
      penumbra::TimeDelta::FromMicroseconds(2'000'000);
  live.target_segment_duration =
      penumbra::TimeDelta::FromMicroseconds(2'000'000);
  presentation.live = live;
  std::vector<Segment> segments{
      {.sequence_number = 1,
       .start = penumbra::MediaTime::Zero(),
       .duration = penumbra::TimeDelta::FromMicroseconds(2'000'000),
       .uri = "s1.m4s",
       .byte_range = std::nullopt,
       .init_index = std::nullopt,
       .key_index = std::nullopt,
       .discontinuity_sequence = 0,
       .gap = false,
       .bitrate_kbps = std::nullopt,
       .program_date_time = std::nullopt,
       .hls_parts = {}},
      {.sequence_number = 2,
       .start = penumbra::MediaTime::FromMicroseconds(2'000'000),
       .duration = penumbra::TimeDelta::FromMicroseconds(2'000'000),
       .uri = "s2.m4s",
       .byte_range = std::nullopt,
       .init_index = std::nullopt,
       .key_index = std::nullopt,
       .discontinuity_sequence = 0,
       .gap = false,
       .bitrate_kbps = std::nullopt,
       .program_date_time = std::nullopt,
       .hls_parts = {}},
      {.sequence_number = 3,
       .start = penumbra::MediaTime::FromMicroseconds(4'000'000),
       .duration = penumbra::TimeDelta::FromMicroseconds(2'000'000),
       .uri = "s3.m4s",
       .byte_range = std::nullopt,
       .init_index = std::nullopt,
       .key_index = std::nullopt,
       .discontinuity_sequence = 0,
       .gap = false,
       .bitrate_kbps = std::nullopt,
       .program_date_time = std::nullopt,
       .hls_parts = {}},
      {.sequence_number = 4,
       .start = penumbra::MediaTime::FromMicroseconds(6'000'000),
       .duration = penumbra::TimeDelta::FromMicroseconds(2'000'000),
       .uri = "s4.m4s",
       .byte_range = std::nullopt,
       .init_index = std::nullopt,
       .key_index = std::nullopt,
       .discontinuity_sequence = 0,
       .gap = false,
       .bitrate_kbps = std::nullopt,
       .program_date_time = std::nullopt,
       .hls_parts = {}},
      {.sequence_number = 5,
       .start = penumbra::MediaTime::FromMicroseconds(8'000'000),
       .duration = penumbra::TimeDelta::FromMicroseconds(2'000'000),
       .uri = "s5.m4s",
       .byte_range = std::nullopt,
       .init_index = std::nullopt,
       .key_index = std::nullopt,
       .discontinuity_sequence = 0,
       .gap = false,
       .bitrate_kbps = std::nullopt,
       .program_date_time = std::nullopt,
       .hls_parts = {}}};
  auto index = ExplicitSegmentIndex::Create({.segments = std::move(segments),
                                             .first_sequence_number = 1,
                                             .init_sections = {},
                                             .key_references = {}});
  auto track = std::make_shared<Track>();
  track->id = TrackId("track");
  track->bandwidth_bps = 1'000;
  track->format = VideoTrackFormat{};
  track->segments = SegmentIndexProvider::Resolved(*index);
  auto set = std::make_shared<SwitchingSet>();
  set->id = SwitchingSetId("set");
  set->type = penumbra::StreamType::kVideo;
  set->tracks.push_back(track);
  auto period = std::make_shared<Period>();
  period->id = PeriodId("period");
  period->start = penumbra::MediaTime::Zero();
  period->duration = penumbra::TimeDelta::Unknown();
  period->switching_sets.push_back(set);
  presentation.periods.push_back(period);
  return presentation;
}

TEST(DashAvailabilityTest, AppliesUtcOffsetAndBoundsTheTimeShiftWindow) {
  const auto window = DashAvailableWindow(
      LivePresentation(), kLocalNow - absl::Seconds(30), absl::Seconds(30));
  ASSERT_TRUE(window.ok());
  EXPECT_EQ(window->available_end,
            penumbra::MediaTime::FromMicroseconds(10'000'000));
  EXPECT_EQ(window->start, penumbra::MediaTime::FromMicroseconds(4'000'000));
}

TEST(DashAvailabilityTest, CorrectsADeviceClockThatIsThirtySecondsFast) {
  const auto window = DashAvailableWindow(
      LivePresentation(), kLocalNow + absl::Seconds(30), absl::Seconds(-30));
  ASSERT_TRUE(window.ok());
  EXPECT_EQ(window->available_end,
            penumbra::MediaTime::FromMicroseconds(10'000'000));
  EXPECT_EQ(window->start, penumbra::MediaTime::FromMicroseconds(4'000'000));
}

TEST(DashAvailabilityTest, StartUsesConfiguredDelayThenManifestDelay) {
  const Presentation presentation = LivePresentation();
  auto configured = DashLiveStartPosition(presentation, kLocalNow, {}, 1'000);
  ASSERT_TRUE(configured.ok());
  EXPECT_EQ(*configured, penumbra::MediaTime::FromMicroseconds(9'000'000));
  auto suggested = DashLiveStartPosition(presentation, kLocalNow);
  ASSERT_TRUE(suggested.ok());
  EXPECT_EQ(*suggested, penumbra::MediaTime::FromMicroseconds(8'000'000));
}

TEST(DashAvailabilityTest, AvailabilityTimeOffsetMakesSegmentsAvailableEarly) {
  Presentation presentation = LivePresentation();
  auto period = std::make_shared<Period>(*presentation.periods.front());
  auto set = std::make_shared<SwitchingSet>(*period->switching_sets.front());
  auto track = std::make_shared<Track>(*set->tracks.front());
  track->extension =
      DashTrackExtension{.quality_ranking = std::nullopt,
                         .mime_type = std::nullopt,
                         .start_with_sap = std::nullopt,
                         .text_codec = std::nullopt,
                         .availability_time_offset =
                             penumbra::TimeDelta::FromMicroseconds(2'000'000),
                         .availability_time_offset_infinite = false,
                         .dependency_ids = {},
                         .base_urls = {},
                         .supplemental_properties = {}};
  set->tracks.front() = track;
  period->switching_sets.front() = set;
  presentation.periods.front() = period;
  const auto window =
      DashAvailableWindow(presentation, kLocalNow - absl::Seconds(2));
  ASSERT_TRUE(window.ok());
  EXPECT_EQ(window->available_end,
            penumbra::MediaTime::FromMicroseconds(10'000'000));
}

TEST(DashAvailabilityTest, DynamicTemplateIsBoundedByPublishTimeAndOffset) {
  const auto parsed = ParseDashMpd(ReadFixture("dynamic-template.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const Track& track =
      *parsed->periods.front()->switching_sets.front()->tracks.front();
  ASSERT_NE(track.segments.Index(), nullptr);
  EXPECT_EQ(track.segments.Index()->size(), 6);
  const auto* extension = std::get_if<DashTrackExtension>(&track.extension);
  ASSERT_NE(extension, nullptr);
  ASSERT_TRUE(extension->availability_time_offset.has_value());
  EXPECT_EQ(extension->availability_time_offset->InMicroseconds(), 2'000'000);
  EXPECT_TRUE(parsed->periods.front()->duration.is_unknown());
}

TEST(DashAvailabilityTest, FuturePeriodTemplatesRespectPublishHorizon) {
  for (const std::string_view addressing :
       {"duration='2'/>",
        "><SegmentTimeline><S t='10' d='2' r='-1'/>"
        "</SegmentTimeline></SegmentTemplate>"}) {
    for (const auto& [publish, offset, expected] : std::vector<
             std::tuple<std::string_view, std::string_view, std::size_t>>{
             {"00:00:08", "0", 0},
             {"00:00:10", "0", 0},
             {"00:00:08", "3", 0},
             {"00:00:08", "4", 1},
             {"00:00:12", "0", 1}}) {
      const std::string xml =
          "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
          "publishTime='1970-01-01T" +
          std::string(publish) +
          "Z'><Period start='PT10S'><AdaptationSet id='v' mimeType='video/mp4'>"
          "<Representation id='r' bandwidth='100'><SegmentTemplate "
          "timescale='1' presentationTimeOffset='10' startNumber='7' "
          "media='s-$Number$-$Time$.m4s' availabilityTimeOffset='" +
          std::string(offset) + "' " + std::string(addressing) +
          "</Representation></AdaptationSet></Period></MPD>";
      SCOPED_TRACE(xml);
      auto parsed = ParseDashMpd(xml);
      ASSERT_TRUE(parsed.ok()) << parsed.status();
      const auto* index = parsed->periods.front()
                              ->switching_sets.front()
                              ->tracks.front()
                              ->segments.Index();
      ASSERT_NE(index, nullptr);
      ASSERT_EQ(index->size(), expected);
      if (expected != 0) {
        EXPECT_EQ(index->At(0).sequence_number, 7);
        EXPECT_EQ(index->At(0).start, penumbra::MediaTime::FromSeconds(10));
        EXPECT_EQ(index->At(0).uri, "s-7-10.m4s");
      } else {
        auto window = DashAvailableWindow(*parsed, absl::UnixEpoch(),
                                          absl::ZeroDuration());
        ASSERT_TRUE(window.ok()) << window.status();
        EXPECT_EQ(window->start, penumbra::MediaTime::FromSeconds(10));
        EXPECT_EQ(window->available_end, penumbra::MediaTime::FromSeconds(10));
        auto position = DashLiveStartPosition(*parsed, absl::UnixEpoch(),
                                              absl::ZeroDuration(), 0);
        ASSERT_TRUE(position.ok()) << position.status();
        EXPECT_EQ(parsed->FindPeriod(*position), parsed->periods.front().get());
      }
    }
  }
}

TEST(DashAvailabilityTest, KnownPeriodDurationAndPublishHorizonAreIndependent) {
  for (const std::string_view addressing :
       {"duration='2'/>",
        "><SegmentTimeline><S t='10' d='2' r='-1'/>"
        "</SegmentTimeline></SegmentTemplate>"}) {
    for (const auto& [publish, offset, expected] : std::vector<
             std::tuple<std::string_view, std::string_view, std::size_t>>{
             {"00:00:08", "0", 0},
             {"00:00:11", "0", 0},
             {"00:00:12", "0", 1},
             {"00:00:14", "0", 2},
             {"00:00:15.5", "0", 2},
             {"00:00:16", "0", 3},
             {"00:00:12", "20", 3}}) {
      const std::string xml =
          "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
          "publishTime='1970-01-01T" +
          std::string(publish) +
          "Z'><Period start='PT10S' duration='PT5.5S'>"
          "<AdaptationSet id='v' mimeType='video/mp4'>"
          "<Representation id='r' bandwidth='100'><SegmentTemplate "
          "timescale='1' presentationTimeOffset='10' startNumber='7' "
          "media='s-$Number$-$Time$.m4s' availabilityTimeOffset='" +
          std::string(offset) + "' " + std::string(addressing) +
          "</Representation></AdaptationSet></Period>"
          "<Period start='PT15.5S' duration='PT2S'>"
          "<AdaptationSet id='v2' mimeType='video/mp4'>"
          "<Representation id='r2' bandwidth='100'>"
          "<SegmentTemplate duration='2' media='next-$Number$.m4s'/>"
          "</Representation></AdaptationSet></Period></MPD>";
      SCOPED_TRACE(xml);
      auto parsed = ParseDashMpd(xml);
      ASSERT_TRUE(parsed.ok()) << parsed.status();
      const auto* index = parsed->periods.front()
                              ->switching_sets.front()
                              ->tracks.front()
                              ->segments.Index();
      ASSERT_NE(index, nullptr);
      EXPECT_EQ(index->size(), expected);
      EXPECT_EQ(parsed->periods.front()->duration.InMicroseconds(), 5'500'000);
      const auto* next_index = parsed->periods.back()
                                   ->switching_sets.front()
                                   ->tracks.front()
                                   ->segments.Index();
      ASSERT_NE(next_index, nullptr);
      EXPECT_EQ(next_index->size(), 0);
    }
  }
}

TEST(DashAvailabilityTest, KnownPeriodWithoutPublishTimeRetainsFinalSegment) {
  constexpr std::string_view xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z'>"
      "<Period duration='PT5.5S'><AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "duration='2' media='s-$Number$.m4s'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* index = parsed->periods.front()
                          ->switching_sets.front()
                          ->tracks.front()
                          ->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3);
}

TEST(DashAvailabilityTest, InfiniteAvailabilityOffsetKeepsUnboundedFallback) {
  constexpr std::string_view xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='1970-01-01T00:00:08Z'><Period start='PT10S'>"
      "<AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "duration='2' media='s-$Number$.m4s' availabilityTimeOffset='INF'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* index = parsed->periods.front()
                          ->switching_sets.front()
                          ->tracks.front()
                          ->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 1);
}

TEST(DashRefreshPlanTest, UsesMinimumUpdatePeriodAndLocation) {
  Presentation presentation = LivePresentation();
  presentation.live->minimum_update_period =
      penumbra::TimeDelta::FromMicroseconds(2'000'000);
  DashPresentationExtension extension;
  extension.locations.emplace_back("../next/live.mpd");
  presentation.dash_extension = extension;
  const DashRefreshPlan plan =
      PlanDashRefresh(presentation, "https://example.test/a/live.mpd");
  EXPECT_TRUE(plan.refresh);
  EXPECT_FALSE(plan.end_playback);
  EXPECT_EQ(plan.delay, absl::Seconds(2));
  EXPECT_EQ(plan.manifest_url, "https://example.test/next/live.mpd");
}

TEST(DashRefreshPlanTest, StaticTransitionEndsPlayback) {
  Presentation presentation = LivePresentation();
  presentation.type = PresentationType::kStatic;
  presentation.live.reset();
  const DashRefreshPlan plan =
      PlanDashRefresh(presentation, "https://example.test/live.mpd");
  EXPECT_FALSE(plan.refresh);
  EXPECT_TRUE(plan.end_playback);
}

TEST(DashMpdRefresherTest, RefreshesAtMinimumUpdatePeriodAndEndsOnStaticMpd) {
  auto initial = ParseDashMpd(ReadFixture("dynamic-template.mpd"));
  ASSERT_TRUE(initial.ok()) << initial.status();
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<DashMpdRefreshUpdate> update;
  std::optional<absl::Status> refresh_error;
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = "https://origin.test/root.mpd",
       .transport = transport,
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .cmcd = std::nullopt,
       .on_update = [&update, &refresh_error](
                        absl::StatusOr<DashMpdRefreshUpdate> result) {
         if (result.ok()) {
           update = std::move(*result);
         } else {
           refresh_error = result.status();
         }
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.RunUntilIdle();
  environment.FastForwardBy(absl::Seconds(2));
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests().front()->request.url,
            "https://edge.test/live.mpd");
  transport->Respond(0, 200, {});
  const std::string static_xml = ReadFixture("static-transition.mpd");
  transport->Chunk(
      0, std::vector<std::uint8_t>(static_xml.begin(), static_xml.end()));
  transport->Complete(0, 200, static_xml.size());
  environment.RunUntilIdle();
  ASSERT_TRUE(update.has_value())
      << (refresh_error.has_value() ? refresh_error->ToString() : "no update");
  EXPECT_TRUE(update->ended);
  EXPECT_EQ(update->presentation->type, PresentationType::kStatic);
  (*refresher)->Stop();
}

std::string SlidingTimelineMpd(std::string_view media, int start, int duration,
                               int repeats, int start_number) {
  return "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
         "publishTime='1970-01-01T00:01:00Z' minimumUpdatePeriod='PT1S'>"
         "<Period id='p'><AdaptationSet id='v' mimeType='video/mp4'>"
         "<Representation id='r' bandwidth='100' codecs='avc1.640028'>"
         "<SegmentTemplate timescale='1' media='" +
         std::string(media) + "' startNumber='" + std::to_string(start_number) +
         "'><SegmentTimeline><S t='" + std::to_string(start) + "' d='" +
         std::to_string(duration) + "' r='" + std::to_string(repeats) +
         "'/></SegmentTimeline></SegmentTemplate></Representation>"
         "</AdaptationSet></Period></MPD>";
}

TEST(DashTimeTemplateRefreshTest, PreservesOverlappingAndDisjointIdentities) {
  auto initial = ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1));
  ASSERT_TRUE(initial.ok()) << initial.status();
  auto snapshot = RefreshPresentation(nullptr, std::move(*initial));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  for (const int start : {2, 4, 12}) {
    auto parsed =
        ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", start, 2, 2, 1));
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    snapshot = RefreshPresentation(*snapshot, std::move(*parsed));
    ASSERT_TRUE(snapshot.ok()) << snapshot.status();
    const SegmentIndex* index =
        (*snapshot)->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
    ASSERT_NE(index, nullptr);
    EXPECT_EQ(index->FirstSequenceNumber(), start == 2   ? 2
                                            : start == 4 ? 3
                                                         : 6);
    EXPECT_EQ(index->At(0).uri, std::to_string(start) + ".m4s");
  }
}

TEST(DashTimeTemplateRefreshTest, RejectsChangedOverlapAndBackwardWindow) {
  auto initial = ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", 2, 2, 2, 1));
  ASSERT_TRUE(initial.ok()) << initial.status();
  auto snapshot = RefreshPresentation(nullptr, std::move(*initial));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  for (const auto& xml : {SlidingTimelineMpd("$Time$.m4s", 4, 3, 1, 1),
                          SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1),
                          SlidingTimelineMpd("$Time$.m4s", 3, 2, 1, 1)}) {
    auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    EXPECT_FALSE(RefreshPresentation(*snapshot, std::move(*parsed)).ok());
  }
}

TEST(DashTimeTemplateRefreshTest, DoesNotRenumberNumberAddressedTemplates) {
  auto initial =
      ParseDashMpd(SlidingTimelineMpd("$Number$-$Time$.m4s", 0, 2, 2, 1));
  ASSERT_TRUE(initial.ok()) << initial.status();
  auto snapshot = RefreshPresentation(nullptr, std::move(*initial));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  auto parsed =
      ParseDashMpd(SlidingTimelineMpd("$Number$-$Time$.m4s", 2, 2, 2, 1));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_FALSE(RefreshPresentation(*snapshot, std::move(*parsed)).ok());
}

TEST(DashTimeTemplateRefreshTest, RefresherPublishesSlidingWindow) {
  auto initial = ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1));
  ASSERT_TRUE(initial.ok()) << initial.status();
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<DashMpdRefreshUpdate> update;
  std::optional<absl::Status> error;
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = "https://example.test/live.mpd",
       .transport = transport,
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .cmcd = std::nullopt,
       .on_update = [&update,
                     &error](absl::StatusOr<DashMpdRefreshUpdate> result) {
         if (result.ok()) {
           update = std::move(*result);
         } else {
           error = result.status();
         }
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 1U);
  const std::string xml = SlidingTimelineMpd("$Time$.m4s", 2, 2, 2, 1);
  transport->Respond(0, 200, {});
  transport->Chunk(0, std::vector<std::uint8_t>(xml.begin(), xml.end()));
  transport->Complete(0, 200, xml.size());
  environment.RunUntilIdle();
  ASSERT_TRUE(update.has_value())
      << (error.has_value() ? error->ToString() : "no update");
  const SegmentIndex* index = update->presentation->periods[0]
                                  ->switching_sets[0]
                                  ->tracks[0]
                                  ->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->FirstSequenceNumber(), 2);
  EXPECT_EQ(index->At(0).uri, "2.m4s");
  (*refresher)->Stop();
}

TEST(DashMpdRefresherTest, QueryRedirectsDoNotPolluteRepeatedRefreshes) {
  const std::string xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
  auto initial = ParseDashMpd(xml);
  ASSERT_TRUE(initial.ok()) << initial.status();
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<DashMpdRefreshUpdate> update;
  std::optional<absl::Status> error;
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = "https://origin.test/live.mpd?token=1",
       .transport = transport,
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .cmcd =
           DashRefreshCmcd{
               .query = true, .session_id = "same", .content_id = {}},
       .on_update = [&](absl::StatusOr<DashMpdRefreshUpdate> result) {
         if (result.ok()) {
           update = std::move(*result);
         } else {
           error = result.status();
         }
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 1U);
  const std::string query = "CMCD=ot%3Dm%2Csf%3Dd%2Csid%3D%22same%22%2Cst%3Dl";
  EXPECT_EQ(transport->Requests()[0]->request.url,
            "https://origin.test/live.mpd?token=1&" + query);
  penumbra::HttpResponseHead head;
  head.status = 200;
  head.final_url = "https://edge.test/new/live.mpd?server=2&" + query + "&x=3";
  ASSERT_TRUE(
      transport->Requests()[0]->callbacks->OnResponse(std::move(head)).ok());
  transport->Chunk(0, std::vector<std::uint8_t>(xml.begin(), xml.end()));
  transport->Complete(0, 200, xml.size());
  environment.RunUntilIdle();
  ASSERT_TRUE(update.has_value())
      << (error.has_value() ? error->ToString() : "no update");
  EXPECT_EQ(update->manifest_url,
            "https://edge.test/new/live.mpd?server=2&x=3");
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 2U);
  EXPECT_EQ(transport->Requests()[1]->request.url,
            "https://edge.test/new/live.mpd?server=2&x=3&" + query);
  (*refresher)->Stop();
}

TEST(DashMpdRefresherTest, RefreshRequestsCarryContentId) {
  for (const bool query : {false, true}) {
    SCOPED_TRACE(query);
    const std::string xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
    auto initial = ParseDashMpd(xml);
    ASSERT_TRUE(initial.ok()) << initial.status();
    base::TestTaskEnvironment environment;
    auto transport = std::make_shared<FakeHttpTransport>();
    auto refresher = DashMpdRefresher::Create(
        {.presentation =
             std::make_shared<const Presentation>(std::move(*initial)),
         .manifest_url = "https://origin.test/live.mpd",
         .transport = transport,
         .runner = environment.CreateSequencedTaskRunner(
             base::TaskPriority::kControl),
         .cmcd = DashRefreshCmcd{.query = query,
                                 .session_id = "same",
                                 .content_id = "episode-1"},
         .on_update = [](const absl::StatusOr<DashMpdRefreshUpdate>&) {}});
    ASSERT_TRUE(refresher.ok()) << refresher.status();
    (*refresher)->Start();
    environment.FastForwardBy(absl::Seconds(1));
    ASSERT_EQ(transport->Requests().size(), 1U);
    const penumbra::HttpRequest& request = transport->Requests()[0]->request;
    if (query) {
      EXPECT_EQ(request.url,
                "https://origin.test/live.mpd?"
                "CMCD=cid%3D%22episode-1%22%2Cot%3Dm%2Csf%3Dd%2C"
                "sid%3D%22same%22%2Cst%3Dl");
    } else {
      ASSERT_EQ(request.headers.size(), 2U);
      EXPECT_EQ(request.headers[1].value,
                "cid=\"episode-1\",sf=d,sid=\"same\",st=l");
    }
    (*refresher)->Stop();
  }
}

TEST(DashMpdRefresherTest, PreservesRelativeBaseUrlIdentityAcrossRedirect) {
  constexpr std::string_view origin_url = "https://origin.test/path/live.mpd";
  constexpr std::string_view final_url = "https://edge.test/new/live.mpd";
  std::string initial_xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
  initial_xml.insert(initial_xml.find('>') + 1, "<BaseURL>assets/</BaseURL>");
  auto initial = ParseDashMpd(initial_xml, origin_url);
  ASSERT_TRUE(initial.ok()) << initial.status();
  const SegmentIndex* initial_index =
      initial->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(initial_index, nullptr);
  EXPECT_EQ(initial_index->At(0).uri, "assets/0.m4s");
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<DashMpdRefreshUpdate> update;
  std::optional<absl::Status> error;
  std::string xml = SlidingTimelineMpd("$Time$.m4s", 2, 2, 2, 1);
  xml.insert(xml.find('>') + 1, "<BaseURL>assets/</BaseURL>");
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = std::string(origin_url),
       .transport = transport,
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .cmcd = std::nullopt,
       .on_update = [&](absl::StatusOr<DashMpdRefreshUpdate> result) {
         if (result.ok()) {
           update = std::move(*result);
         } else {
           error = result.status();
         }
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0]->request.url, origin_url);

  penumbra::HttpResponseHead head;
  head.status = 200;
  head.final_url = std::string(final_url);
  ASSERT_TRUE(
      transport->Requests()[0]->callbacks->OnResponse(std::move(head)).ok());
  transport->Chunk(0, std::vector<std::uint8_t>(xml.begin(), xml.end()));
  transport->Complete(0, 200, xml.size());
  environment.RunUntilIdle();

  ASSERT_TRUE(update.has_value())
      << (error.has_value() ? error->ToString() : "no update");
  EXPECT_EQ(update->manifest_url, final_url);
  const Track& track =
      *update->presentation->periods[0]->switching_sets[0]->tracks[0];
  const auto* extension = std::get_if<DashTrackExtension>(&track.extension);
  ASSERT_NE(extension, nullptr);
  ASSERT_EQ(extension->base_urls.size(), 1U);
  EXPECT_EQ(extension->base_urls[0], "assets/");
  ASSERT_NE(track.segments.Index(), nullptr);
  EXPECT_EQ(track.segments.Index()->At(0).uri, "assets/2.m4s");
  EXPECT_EQ(track.segments.Index()->FirstSequenceNumber(), 2);
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 2U);
  EXPECT_EQ(transport->Requests()[1]->request.url, final_url);
  (*refresher)->Stop();
}

TEST(DashMpdRefresherTest, RejectsExistingCmcdAndInvalidSession) {
  for (int scenario = 0; scenario < 3; ++scenario) {
    const bool duplicate = scenario == 2;
    auto initial = ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1));
    ASSERT_TRUE(initial.ok()) << initial.status();
    base::TestTaskEnvironment environment;
    auto transport = std::make_shared<FakeHttpTransport>();
    std::optional<absl::Status> error;
    int notifications = 0;
    auto refresher = DashMpdRefresher::Create(
        {.presentation =
             std::make_shared<const Presentation>(std::move(*initial)),
         .manifest_url = duplicate ? "https://e.test/live?%43MCD=other"
                                   : "https://e.test/live",
         .transport = transport,
         .runner = environment.CreateSequencedTaskRunner(
             base::TaskPriority::kControl),
         .cmcd = DashRefreshCmcd{.query = scenario != 1,
                                 .session_id =
                                     duplicate ? "id" : std::string(65, 'x'),
                                 .content_id = {}},
         .on_update = [&](const absl::StatusOr<DashMpdRefreshUpdate>& result) {
           ++notifications;
           if (!result.ok()) {
             error = result.status();
           }
         }});
    ASSERT_TRUE(refresher.ok()) << refresher.status();
    (*refresher)->Start();
    environment.FastForwardBy(absl::Seconds(1));
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->code(), absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(IsDashRefreshCmcdError(*error));
    EXPECT_EQ(notifications, 1);
    environment.FastForwardBy(absl::Seconds(10));
    EXPECT_EQ(notifications, 1);
    EXPECT_TRUE(transport->Requests().empty());
    (*refresher)->Stop();
  }
}

TEST(DashMpdRefresherTest, AmbiguousRedirectCmcdFailureStopsRefresh) {
  const std::string xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
  auto initial = ParseDashMpd(xml);
  ASSERT_TRUE(initial.ok()) << initial.status();
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  int notifications = 0;
  std::optional<absl::Status> error;
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = "https://origin.test/live.mpd",
       .transport = transport,
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .cmcd =
           DashRefreshCmcd{
               .query = true, .session_id = "same", .content_id = {}},
       .on_update = [&](const absl::StatusOr<DashMpdRefreshUpdate>& result) {
         ++notifications;
         if (!result.ok()) {
           error = result.status();
         }
       }});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 1U);
  penumbra::HttpResponseHead head;
  head.status = 200;
  head.final_url = "https://edge.test/live.mpd?CMCD=changed&token=1";
  ASSERT_TRUE(
      transport->Requests()[0]->callbacks->OnResponse(std::move(head)).ok());
  transport->Chunk(0, std::vector<std::uint8_t>(xml.begin(), xml.end()));
  transport->Complete(0, 200, xml.size());
  environment.RunUntilIdle();
  ASSERT_TRUE(error.has_value());
  EXPECT_TRUE(IsDashRefreshCmcdError(*error));
  EXPECT_EQ(notifications, 1);
  transport->Fail(0, absl::UnavailableError("late failure"));
  environment.FastForwardBy(absl::Seconds(10));
  EXPECT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(notifications, 1);
}

const Track& FirstTrack(const Presentation& presentation) {
  return *presentation.periods.front()->switching_sets.front()->tracks.front();
}

TEST(DashOpenSeriesTest, ParserMarksEpochPublishedDurationTemplatesAsOpen) {
  const auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  for (const auto& set : parsed->periods.front()->switching_sets) {
    const auto* index = dynamic_cast<const TemplateSegmentIndex*>(
        set->tracks.front()->segments.Index());
    ASSERT_NE(index, nullptr);
    ASSERT_TRUE(index->OpenSeries().has_value());
    EXPECT_EQ(index->OpenSeries()->duration_ticks, 2);
    EXPECT_EQ(index->OpenSeries()->first_sequence_number, 0);
    EXPECT_FALSE(index->OpenSeries()->max_count.has_value());
  }
}

TEST(DashOpenSeriesTest, ClosedPeriodsAndTimelinesAreNeverOpen) {
  for (const std::string_view body :
       {"<Period id='p' duration='PT20S'><AdaptationSet id='v' "
        "mimeType='video/mp4'><Representation id='r' bandwidth='1'>"
        "<SegmentTemplate media='$Number$.m4s' duration='2'/>"
        "</Representation></AdaptationSet></Period>",
        "<Period id='p'><AdaptationSet id='v' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='1'><SegmentTemplate "
        "media='$Time$.m4s'><SegmentTimeline><S t='0' d='2' r='3'/>"
        "</SegmentTimeline></SegmentTemplate></Representation>"
        "</AdaptationSet></Period>"}) {
    const std::string xml =
        "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
        "publishTime='1970-01-01T00:00:10Z'>" +
        std::string(body) + "</MPD>";
    SCOPED_TRACE(xml);
    const auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    const auto* index = dynamic_cast<const TemplateSegmentIndex*>(
        FirstTrack(*parsed).segments.Index());
    ASSERT_NE(index, nullptr);
    EXPECT_FALSE(index->OpenSeries().has_value());
  }
}

TEST(DashOpenSeriesTest, EpochPublishedManifestHasNoUsableRawWindow) {
  const auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_LE(FirstTrack(*parsed).segments.Index()->size(), 1U);
}

TEST(DashOpenSeriesTest, ExtensionFollowsTheCorrectedClockAndTimeShiftDepth) {
  const auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const absl::Time now = absl::UnixEpoch() + absl::Seconds(1'700'000'001);
  const auto extended = ExtendDashLiveIndexes(raw, now);
  ASSERT_TRUE(extended.ok()) << extended.status();
  ASSERT_NE(*extended, raw);
  for (const auto& set : (*extended)->periods.front()->switching_sets) {
    const SegmentIndex& index = *set->tracks.front()->segments.Index();
    ASSERT_EQ(index.size(), 30U);
    EXPECT_EQ(index.End(), penumbra::MediaTime::FromSeconds(1'700'000'000));
    EXPECT_EQ(index.Start(), penumbra::MediaTime::FromSeconds(1'699'999'940));
    EXPECT_EQ(index.FirstSequenceNumber(), 849'999'970);
    EXPECT_TRUE(index.At(0).uri.ends_with("/849999970.m4s"));
  }
}

TEST(DashOpenSeriesTest,
     UtcOffsetShiftsAvailabilityWithoutExposingFutureSegments) {
  const auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const absl::Time true_now = absl::UnixEpoch() + absl::Seconds(1'700'000'005);
  for (const int skew : {-30, 0, 30}) {
    SCOPED_TRACE(skew);
    const absl::Time device_now = true_now + absl::Seconds(skew);
    const auto extended =
        ExtendDashLiveIndexes(raw, device_now, absl::Seconds(-skew));
    ASSERT_TRUE(extended.ok()) << extended.status();
    for (const auto& set : (*extended)->periods.front()->switching_sets) {
      const SegmentIndex& index = *set->tracks.front()->segments.Index();
      EXPECT_EQ(index.End(), penumbra::MediaTime::FromSeconds(1'700'000'004));
    }
    const auto window =
        DashAvailableWindow(**extended, device_now, absl::Seconds(-skew));
    ASSERT_TRUE(window.ok()) << window.status();
    EXPECT_EQ(window->available_end,
              penumbra::MediaTime::FromSeconds(1'700'000'004));
  }
}

TEST(DashOpenSeriesTest, AvailabilityTimeOffsetExposesTheNextSegmentEarly) {
  std::string xml = ReadFixture("livesim2-testpic-2s.mpd");
  const std::string marker = R"(duration="2" startNumber="0")";
  for (std::size_t at = xml.find(marker); at != std::string::npos;
       at = xml.find(marker, at)) {
    xml.replace(at, marker.size(),
                R"(duration="2" startNumber="0" availabilityTimeOffset="1.5")");
    at += marker.size();
  }
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const auto extended = ExtendDashLiveIndexes(
      raw, absl::UnixEpoch() + absl::Seconds(1'000) + absl::Milliseconds(500));
  ASSERT_TRUE(extended.ok()) << extended.status();
  EXPECT_EQ(FirstTrack(**extended).segments.Index()->End(),
            penumbra::MediaTime::FromSeconds(1'002));
  const auto before = ExtendDashLiveIndexes(
      raw, absl::UnixEpoch() + absl::Seconds(1'000) + absl::Milliseconds(499));
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_EQ(FirstTrack(**before).segments.Index()->End(),
            penumbra::MediaTime::FromSeconds(1'000));
}

TEST(DashOpenSeriesTest, EndNumberBoundsTheExtendedSeries) {
  std::string xml = ReadFixture("livesim2-testpic-2s.mpd");
  const std::string marker = R"(startNumber="0")";
  for (std::size_t at = xml.find(marker); at != std::string::npos;
       at = xml.find(marker, at)) {
    xml.replace(at, marker.size(), R"(startNumber="0" endNumber="9")");
    at += marker.size();
  }
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto extended =
      ExtendDashLiveIndexes(std::make_shared<const Presentation>(*parsed),
                            absl::UnixEpoch() + absl::Seconds(100'000));
  ASSERT_TRUE(extended.ok()) << extended.status();
  const SegmentIndex& index = *FirstTrack(**extended).segments.Index();
  EXPECT_EQ(index.LastSequenceNumber(), 9);
  EXPECT_EQ(index.size(), 10U);
}

TEST(DashOpenSeriesTest, ExtensionNeverDropsSegmentsThePublisherAdvertised) {
  const auto parsed = ParseDashMpd(ReadFixture("dynamic-template.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const std::size_t advertised = FirstTrack(*raw).segments.Index()->size();
  ASSERT_GT(advertised, 0U);
  const auto extended = ExtendDashLiveIndexes(raw, absl::UnixEpoch());
  ASSERT_TRUE(extended.ok()) << extended.status();
  EXPECT_GE(FirstTrack(**extended).segments.Index()->size(), advertised);
  EXPECT_EQ(FirstTrack(**extended).segments.Index()->End(),
            FirstTrack(*raw).segments.Index()->End());
}

TEST(DashOpenSeriesTest, FuturePeriodsStayEmptyUntilTheyStart) {
  const std::string xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='1970-01-01T00:00:00Z' timeShiftBufferDepth='PT30S'>"
      "<Period id='p' start='PT100S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='1'>"
      "<SegmentTemplate media='$Number$.m4s' duration='2'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const auto before =
      ExtendDashLiveIndexes(raw, absl::UnixEpoch() + absl::Seconds(99));
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_TRUE(FirstTrack(**before).segments.Index()->empty());
  const auto after =
      ExtendDashLiveIndexes(raw, absl::UnixEpoch() + absl::Seconds(105));
  ASSERT_TRUE(after.ok()) << after.status();
  const SegmentIndex& index = *FirstTrack(**after).segments.Index();
  ASSERT_EQ(index.size(), 2U);
  EXPECT_EQ(index.Start(), penumbra::MediaTime::FromSeconds(100));
  EXPECT_EQ(index.End(), penumbra::MediaTime::FromSeconds(104));
}

TEST(DashOpenSeriesTest, StaticAndNonDashPresentationsAreReturnedUnchanged) {
  auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  auto static_copy = std::make_shared<Presentation>(*parsed);
  static_copy->type = PresentationType::kStatic;
  const std::shared_ptr<const Presentation> unchanged = static_copy;
  const auto result = ExtendDashLiveIndexes(unchanged, kLocalNow);
  ASSERT_TRUE(result.ok());
  EXPECT_EQ(*result, unchanged);
  const auto null_result = ExtendDashLiveIndexes(nullptr, kLocalNow);
  ASSERT_TRUE(null_result.ok());
  EXPECT_EQ(*null_result, nullptr);
}

TEST(DashOpenSeriesTest, EqualWindowsKeepTheSamePresentationObject) {
  const auto parsed = ParseDashMpd(ReadFixture("livesim2-testpic-2s.mpd"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto first = ExtendDashLiveIndexes(
      std::make_shared<const Presentation>(*parsed), kLocalNow);
  ASSERT_TRUE(first.ok()) << first.status();
  const auto second = ExtendDashLiveIndexes(*first, kLocalNow);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(*second, *first);
}

}
}
