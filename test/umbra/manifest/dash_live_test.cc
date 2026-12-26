#include "umbra/manifest/dash_live.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <initializer_list>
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
#include "absl/strings/str_cat.h"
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

TEST(DashUtcTimingTest, TheCorrectedClockIsNeverAheadOfTheTimingServer) {
  struct Case {
    std::string scheme;
    penumbra::HttpMethod method;
  };
  const std::vector<Case> cases = {
      {"urn:mpeg:dash:utc:http-xsdate:2014", penumbra::HttpMethod::kGet},
      {"urn:mpeg:dash:utc:http-iso:2014", penumbra::HttpMethod::kGet},
      {"urn:mpeg:dash:utc:http-head:2014", penumbra::HttpMethod::kHead},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.scheme);
    base::TestTaskEnvironment environment;
    auto transport = std::make_shared<FakeHttpTransport>();
    absl::Time local = kLocalNow;
    std::optional<absl::Duration> result;
    ResolveDashUtcOffset(
        TimingPresentation(test_case.scheme, "https://time.example/now"),
        transport,
        environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
        [&local] { return local; }, {},
        [&result](absl::StatusOr<absl::Duration> offset) {
          if (offset.ok()) {
            result = *offset;
          }
        });
    RunUntilIdle(environment);
    ASSERT_EQ(transport->Requests().size(), 1U);

    local += absl::Seconds(3);
    if (test_case.method == penumbra::HttpMethod::kHead) {
      transport->Respond(
          0, 200, {{.name = "Date", .value = "Mon, 12 Jan 1970 13:46:52 GMT"}});
      RunUntilIdle(environment);
      local += absl::Seconds(5);
      transport->Complete(0, 200, 0);
    } else {
      transport->Respond(0, 200, {});
      RunUntilIdle(environment);
      local += absl::Seconds(5);
      const std::string body = "1970-01-12T13:46:52Z";
      transport->Chunk(0, std::vector<std::uint8_t>(body.begin(), body.end()));
      transport->Complete(0, 200, body.size());
    }
    RunUntilIdle(environment);

    ASSERT_TRUE(result.has_value());
    EXPECT_EQ(*result, absl::Seconds(-1));
  }
}

TEST(DashUtcTimingTest, TheSourceChoiceSelectsWhichEntriesAreTried) {
  struct Case {
    DashUtcSource source;
    std::optional<std::string> requested;
    penumbra::HttpMethod method;
  };
  const std::vector<Case> cases = {
      {DashUtcSource::kAuto, "https://time.example/manifest",
       penumbra::HttpMethod::kGet},
      {DashUtcSource::kManifest, "https://time.example/manifest",
       penumbra::HttpMethod::kGet},
      {DashUtcSource::kHttpDate, "https://cdn.example/live.mpd",
       penumbra::HttpMethod::kHead},
      {DashUtcSource::kDevice, std::nullopt, penumbra::HttpMethod::kGet},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(static_cast<int>(test_case.source));
    base::TestTaskEnvironment environment;
    auto transport = std::make_shared<FakeHttpTransport>();
    std::optional<absl::Duration> result;
    ResolveDashUtcOffset(
        TimingPresentation("urn:mpeg:dash:utc:http-xsdate:2014",
                           "https://time.example/manifest"),
        transport,
        environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
        [] { return kLocalNow; }, "https://time.example/fallback",
        test_case.source, "https://cdn.example/live.mpd",
        [&result](absl::StatusOr<absl::Duration> offset) {
          if (offset.ok()) {
            result = *offset;
          }
        });
    RunUntilIdle(environment);
    if (!test_case.requested.has_value()) {
      EXPECT_TRUE(transport->Requests().empty());
      ASSERT_TRUE(result.has_value());
      EXPECT_EQ(*result, absl::ZeroDuration());
      continue;
    }
    ASSERT_EQ(transport->Requests().size(), 1U);
    EXPECT_EQ(transport->Requests().front()->request.url, *test_case.requested);
    EXPECT_EQ(transport->Requests().front()->request.method, test_case.method);
    for (size_t index = 0; index < transport->Requests().size(); ++index) {
      transport->Fail(index, absl::UnavailableError("offline"));
      RunUntilIdle(environment);
    }
  }
}

TEST(DashUtcTimingTest, TheManifestChoiceSkipsTheConfiguredFallback) {
  base::TestTaskEnvironment environment;
  Presentation presentation;
  presentation.protocol = Protocol::kDash;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      presentation, transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, "https://time.example/fallback",
      DashUtcSource::kManifest, "https://cdn.example/live.mpd",
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  EXPECT_TRUE(transport->Requests().empty());
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::ZeroDuration());
}

std::vector<std::string> RequestedTimingUrls(const Presentation& presentation,
                                             const std::string& manifest_url) {
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  ResolveDashUtcOffset(
      presentation, transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {}, DashUtcSource::kAuto, manifest_url,
      [](const absl::StatusOr<absl::Duration>&) {});
  RunUntilIdle(environment);
  std::vector<std::string> urls;
  for (std::size_t index = 0; index < transport->Requests().size(); ++index) {
    urls.push_back(transport->Requests()[index]->request.url);
    transport->Fail(index, absl::UnavailableError("offline"));
    RunUntilIdle(environment);
  }
  return urls;
}

TEST(DashUtcTimingTest, RelativeUrlsResolveAgainstTheManifestUrl) {
  struct Case {
    std::string value;
    std::string requested;
  };
  const std::vector<Case> cases = {
      {"time", "https://cdn.example/live/a/time"},
      {"/time", "https://cdn.example/time"},
      {"../time?iso", "https://cdn.example/live/time?iso"},
      {"?iso", "https://cdn.example/live/a/stream.mpd?iso"},
      {"//time.example/utc", "https://time.example/utc"},
      {"/time?from=https://other.example",
       "https://cdn.example/time?from=https://other.example"},
      {"http://time.example/a/../utc", "http://time.example/a/../utc"},
  };
  for (const char* scheme :
       {"urn:mpeg:dash:utc:http-xsdate:2014", "urn:mpeg:dash:utc:http-iso:2014",
        "urn:mpeg:dash:utc:http-ntp:2014",
        "urn:mpeg:dash:utc:http-head:2014"}) {
    for (const Case& test_case : cases) {
      SCOPED_TRACE(std::string(scheme) + " " + test_case.value);
      EXPECT_EQ(
          RequestedTimingUrls(TimingPresentation(scheme, test_case.value),
                              "https://cdn.example/live/a/stream.mpd?token=1"),
          std::vector<std::string>{test_case.requested});
    }
  }
}

TEST(DashUtcTimingTest, RelativeUrlsResolveAgainstTheMpdBaseUrl) {
  struct Case {
    std::string base_url;
    std::string requested;
  };
  const std::vector<Case> cases = {
      {"https://media.example/dash/", "https://media.example/dash/time"},
      {"clock/", "https://cdn.example/live/clock/time"},
      {"/clock/", "https://cdn.example/clock/time"},
  };
  for (const char* type : {"static", "dynamic"}) {
    for (const Case& test_case : cases) {
      SCOPED_TRACE(std::string(type) + " " + test_case.base_url);
      const std::string mpd =
          std::string("<MPD xmlns='urn:mpeg:dash:schema:mpd:2011' type='") +
          type +
          "' availabilityStartTime='1970-01-01T00:00:00Z' "
          "mediaPresentationDuration='PT8S' minBufferTime='PT2S' "
          "minimumUpdatePeriod='PT2S'><BaseURL>" +
          test_case.base_url +
          "</BaseURL><Period start='PT0S' duration='PT8S'>"
          "<AdaptationSet contentType='video' mimeType='video/mp4'>"
          "<SegmentTemplate duration='2' media='$Number$.m4s'/>"
          "<Representation id='v' bandwidth='1' codecs='avc1.64001e'/>"
          "</AdaptationSet></Period><UTCTiming "
          "schemeIdUri='urn:mpeg:dash:utc:http-iso:2014' value='time'/></MPD>";
      const auto presentation =
          ParseDashMpd(mpd, "https://cdn.example/live/stream.mpd");
      ASSERT_TRUE(presentation.ok()) << presentation.status();
      EXPECT_EQ(RequestedTimingUrls(*presentation,
                                    "https://cdn.example/live/stream.mpd"),
                std::vector<std::string>{test_case.requested});
    }
  }
}

TEST(DashUtcTimingTest, AUrlListIsTriedInOrder) {
  EXPECT_EQ(
      RequestedTimingUrls(
          TimingPresentation("urn:mpeg:dash:utc:http-iso:2014",
                             " https://one.example/utc\n\t/two  three\r\n"),
          "https://cdn.example/live/stream.mpd"),
      (std::vector<std::string>{"https://one.example/utc",
                                "https://cdn.example/two",
                                "https://cdn.example/live/three"}));
}

TEST(DashUtcTimingTest, ALongUrlListIsCutShort) {
  std::string value;
  for (int index = 0; index < 1000; ++index) {
    value += "time ";
  }
  EXPECT_EQ(RequestedTimingUrls(
                TimingPresentation("urn:mpeg:dash:utc:http-iso:2014", value),
                "https://cdn.example/live/stream.mpd")
                .size(),
            16U);
}

TEST(DashUtcTimingTest, AnUnusableManifestUrlLeavesTheValueUnchanged) {
  for (const char* manifest_url : {"", "streams/live.mpd"}) {
    SCOPED_TRACE(manifest_url);
    EXPECT_EQ(RequestedTimingUrls(
                  TimingPresentation("urn:mpeg:dash:utc:http-iso:2014", "time"),
                  manifest_url),
              std::vector<std::string>{"time"});
  }
}

TEST(DashUtcTimingTest, TheHttpDateChoiceReadsTheDateOfTheManifestUrl) {
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  std::optional<absl::Duration> result;
  ResolveDashUtcOffset(
      TimingPresentation("urn:mpeg:dash:utc:direct:2014",
                         "1970-01-12T13:46:59Z"),
      transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {}, DashUtcSource::kHttpDate,
      "https://cdn.example/live.mpd",
      [&result](absl::StatusOr<absl::Duration> offset) {
        if (offset.ok()) {
          result = *offset;
        }
      });
  RunUntilIdle(environment);
  ASSERT_EQ(transport->Requests().size(), 1U);
  transport->Respond(
      0, 200, {{.name = "Date", .value = "Mon, 12 Jan 1970 13:46:51 GMT"}});
  transport->Complete(0, 200, 0);
  RunUntilIdle(environment);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(*result, absl::Seconds(1));
}

TEST(DashUtcTimingTest, RequestsCarryTheConfiguredConnectTimeout) {
  base::TestTaskEnvironment environment;
  auto transport = std::make_shared<FakeHttpTransport>();
  ResolveDashUtcOffset(
      TimingPresentation("urn:mpeg:dash:utc:http-xsdate:2014",
                         "https://time.example/xsdate"),
      transport,
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {}, DashUtcSource::kAuto, {},
      [](const absl::StatusOr<absl::Duration>&) {}, absl::Milliseconds(2500));
  RunUntilIdle(environment);
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0]->request.connect_timeout,
            absl::Milliseconds(2500));
  transport->Fail(0, absl::UnavailableError("offline"));
  RunUntilIdle(environment);
}

TEST(DashUtcTimingTest, ANonPositiveConnectTimeoutIsRejected) {
  base::TestTaskEnvironment environment;
  std::optional<absl::Status> result;
  ResolveDashUtcOffset(
      TimingPresentation("urn:mpeg:dash:utc:http-xsdate:2014",
                         "https://time.example/xsdate"),
      std::make_shared<FakeHttpTransport>(),
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
      [] { return kLocalNow; }, {}, DashUtcSource::kAuto, {},
      [&result](const absl::StatusOr<absl::Duration>& offset) {
        result = offset.status();
      },
      absl::ZeroDuration());
  RunUntilIdle(environment);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->code(), absl::StatusCode::kInvalidArgument);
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
                                             .key_references = {},
                                             .open_segment = std::nullopt});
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
  EXPECT_EQ(window->clock, penumbra::MediaTime::FromMicroseconds(10'000'000));
  EXPECT_FALSE(window->available_early);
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

DashTrackExtension ResyncExtension(
    std::initializer_list<std::pair<int32_t, int64_t>> points) {
  DashTrackExtension extension;
  for (const auto& [sap_type, interval_ms] : points) {
    extension.resyncs.push_back(DashResync{
        .sap_type = sap_type,
        .interval = penumbra::TimeDelta::FromMilliseconds(interval_ms),
        .marker = false});
  }
  return extension;
}

TEST(DashResyncPointTest, FindsTheLatestPointAtOrBeforeThePosition) {
  const DashTrackExtension extension = ResyncExtension({{1, 500}});
  const penumbra::MediaTime start = penumbra::MediaTime::FromSeconds(8);
  EXPECT_EQ(DashResyncPoint(extension, start,
                            penumbra::MediaTime::FromMilliseconds(9'250)),
            penumbra::MediaTime::FromMilliseconds(9'000));
  EXPECT_EQ(DashResyncPoint(extension, start,
                            penumbra::MediaTime::FromMilliseconds(9'500)),
            penumbra::MediaTime::FromMilliseconds(9'500));
}

TEST(DashResyncPointTest, HasNoPointBeforeTheFirstInterval) {
  const DashTrackExtension extension = ResyncExtension({{1, 500}});
  const penumbra::MediaTime start = penumbra::MediaTime::FromSeconds(8);
  EXPECT_FALSE(DashResyncPoint(extension, start, start).has_value());
  EXPECT_FALSE(DashResyncPoint(extension, start,
                               penumbra::MediaTime::FromMilliseconds(8'499))
                   .has_value());
  EXPECT_FALSE(DashResyncPoint(extension, start,
                               penumbra::MediaTime::FromMilliseconds(7'000))
                   .has_value());
}

TEST(DashResyncPointTest, TakesTheLatestPointOfSeveralResyncElements) {
  const DashTrackExtension extension = ResyncExtension({{1, 2'000}, {2, 500}});
  const penumbra::MediaTime start = penumbra::MediaTime::Zero();
  EXPECT_EQ(DashResyncPoint(extension, start,
                            penumbra::MediaTime::FromMilliseconds(3'900)),
            penumbra::MediaTime::FromMilliseconds(3'500));
  EXPECT_EQ(DashResyncPoint(extension, start,
                            penumbra::MediaTime::FromMilliseconds(4'100)),
            penumbra::MediaTime::FromMilliseconds(4'000));
}

TEST(DashResyncPointTest, IgnoresPointsThatAreNotClosedRandomAccessPoints) {
  const penumbra::MediaTime start = penumbra::MediaTime::Zero();
  const penumbra::MediaTime position = penumbra::MediaTime::FromSeconds(3);
  EXPECT_FALSE(DashResyncPoint(ResyncExtension({{0, 500}}), start, position)
                   .has_value());
  EXPECT_FALSE(DashResyncPoint(ResyncExtension({{3, 500}}), start, position)
                   .has_value());
  EXPECT_FALSE(
      DashResyncPoint(ResyncExtension({{1, 0}}), start, position).has_value());
  EXPECT_FALSE(
      DashResyncPoint(DashTrackExtension{}, start, position).has_value());
}

TEST(DashResyncPointTest, IgnoresAnUnknownSegmentStartOrPosition) {
  const DashTrackExtension extension = ResyncExtension({{1, 500}});
  EXPECT_FALSE(DashResyncPoint(extension, penumbra::MediaTime::Unknown(),
                               penumbra::MediaTime::FromSeconds(3))
                   .has_value());
  EXPECT_FALSE(DashResyncPoint(extension, penumbra::MediaTime::Zero(),
                               penumbra::MediaTime::Infinite())
                   .has_value());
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
                         .base_url_ids = {},
                         .supplemental_properties = {},
                         .resyncs = {}};
  set->tracks.front() = track;
  period->switching_sets.front() = set;
  presentation.periods.front() = period;
  const auto window =
      DashAvailableWindow(presentation, kLocalNow - absl::Seconds(2));
  ASSERT_TRUE(window.ok());
  EXPECT_EQ(window->available_end,
            penumbra::MediaTime::FromMicroseconds(10'000'000));
  EXPECT_EQ(window->clock, penumbra::MediaTime::FromMicroseconds(8'000'000));
  EXPECT_TRUE(window->available_early);

  auto unbounded = std::make_shared<Track>(*track);
  auto& extension = std::get<DashTrackExtension>(unbounded->extension);
  extension.availability_time_offset.reset();
  extension.availability_time_offset_infinite = true;
  set->tracks.front() = unbounded;
  const auto open =
      DashAvailableWindow(presentation, kLocalNow - absl::Seconds(2));
  ASSERT_TRUE(open.ok());
  EXPECT_EQ(open->clock, penumbra::MediaTime::FromMicroseconds(8'000'000));
  EXPECT_TRUE(open->available_early);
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

std::string TwoLivePeriodsMpd(std::string_view first_addressing,
                              std::string_view second_addressing) {
  std::string xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='1970-01-01T00:02:06Z' timeShiftBufferDepth='PT60S'>";
  for (const auto& [start, id, addressing] :
       {std::tuple<std::string_view, std::string_view, std::string_view>{
            "60", "p1", first_addressing},
        {"120", "p2", second_addressing}}) {
    xml +=
        "<Period id='" + std::string(id) + "' start='PT" + std::string(start) +
        "S'><AdaptationSet id='v' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentTemplate "
        "timescale='1' presentationTimeOffset='" +
        std::string(start) + "' media='" + std::string(id) + "-$Number$.m4s' " +
        std::string(addressing) + "</Representation></AdaptationSet></Period>";
  }
  return xml + "</MPD>";
}

TEST(DashAvailabilityTest, LiveEdgeFollowsTheNewestPeriodThatHasMedia) {
  const auto parsed =
      ParseDashMpd(TwoLivePeriodsMpd("duration='2'/>", "duration='2'/>"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto presentation = std::make_shared<const Presentation>(*parsed);
  for (const auto& [now_ms, edge] :
       std::vector<std::pair<std::int64_t, std::int64_t>>{{120'000, 120},
                                                          {121'999, 120},
                                                          {122'000, 122},
                                                          {130'500, 130},
                                                          {179'000, 178}}) {
    SCOPED_TRACE(now_ms);
    const absl::Time now = absl::FromUnixMillis(now_ms);
    const auto extended =
        ExtendDashLiveIndexes(presentation, now, absl::ZeroDuration());
    ASSERT_TRUE(extended.ok()) << extended.status();
    const auto window =
        DashAvailableWindow(**extended, now, absl::ZeroDuration());
    ASSERT_TRUE(window.ok()) << window.status();
    EXPECT_EQ(window->available_end, penumbra::MediaTime::FromSeconds(edge));
    EXPECT_EQ(window->end, penumbra::MediaTime::FromSeconds(edge));
    EXPECT_EQ(window->start, penumbra::MediaTime::FromSeconds(edge - 60));
    const auto position =
        DashLiveStartPosition(**extended, now, absl::ZeroDuration(), 6'000);
    ASSERT_TRUE(position.ok()) << position.status();
    EXPECT_EQ(*position, penumbra::MediaTime::FromSeconds(edge - 6));
  }
}

TEST(DashAvailabilityTest,
     ListedPeriodWithoutAvailableMediaDoesNotMoveTheEdge) {
  const auto parsed = ParseDashMpd(
      TwoLivePeriodsMpd("><SegmentTimeline><S t='60' d='2' r='29'/>"
                        "</SegmentTimeline></SegmentTemplate>",
                        "><SegmentTimeline><S t='120' d='2' r='2'/>"
                        "</SegmentTimeline></SegmentTemplate>"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto window = DashAvailableWindow(*parsed, absl::FromUnixSeconds(121),
                                          absl::ZeroDuration());
  ASSERT_TRUE(window.ok()) << window.status();
  EXPECT_EQ(window->available_end, penumbra::MediaTime::FromSeconds(120));
  EXPECT_EQ(window->start, penumbra::MediaTime::FromSeconds(60));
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

std::string RangeOnlyListMpd(std::string_view base_url, int start,
                             std::string_view ranges) {
  return absl::StrCat(
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "minimumUpdatePeriod='PT2S'><BaseURL>",
      base_url,
      "</BaseURL><Period id='p' start='PT0S'>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<SegmentList timescale='1' startNumber='",
      1 + (start / 2), "'><Initialization range='0-9'/><SegmentTimeline><S t='",
      start, "' d='2' r='1'/></SegmentTimeline>", ranges,
      "</SegmentList><Representation id='r' bandwidth='100'/>"
      "</AdaptationSet></Period></MPD>");
}

TEST(DashTimeTemplateRefreshTest, ARangeOnlyListKeepsIdentityWhenItsBaseMoves) {
  auto initial =
      ParseDashMpd(RangeOnlyListMpd("https://cdn.example/a/video.mp4", 0,
                                    "<SegmentURL mediaRange='10-19'/>"
                                    "<SegmentURL mediaRange='20-29'/>"),
                   "https://origin.example/live.mpd");
  ASSERT_TRUE(initial.ok()) << initial.status();
  auto snapshot = RefreshPresentation(nullptr, std::move(*initial));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  auto moved =
      ParseDashMpd(RangeOnlyListMpd("https://edge.example/b/video.mp4", 2,
                                    "<SegmentURL mediaRange='20-29'/>"
                                    "<SegmentURL mediaRange='30-39'/>"),
                   "https://origin.example/live.mpd");
  ASSERT_TRUE(moved.ok()) << moved.status();
  snapshot = RefreshPresentation(*snapshot, std::move(*moved));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  const auto& track = *(*snapshot)->periods[0]->switching_sets[0]->tracks[0];
  const SegmentIndex* index = track.segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_FALSE(index->empty());
  for (std::size_t position = 0; position < index->size(); ++position) {
    EXPECT_EQ(index->At(position).uri, kBaseUrlReference);
  }
  const auto* dash = std::get_if<DashTrackExtension>(&track.extension);
  ASSERT_NE(dash, nullptr);
  EXPECT_EQ(dash->base_urls,
            (std::vector<std::string>{"https://edge.example/b/video.mp4"}));
}

TEST(DashTimeTemplateRefreshTest, AnEndingStreamKeepsIdentityUnderABaseUrl) {
  std::string live_xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
  live_xml.insert(live_xml.find('>') + 1,
                  "<BaseURL>https://cdn.example/a/</BaseURL>");
  std::string ended_xml = SlidingTimelineMpd("$Time$.m4s", 2, 2, 2, 1);
  ended_xml.insert(ended_xml.find('>') + 1,
                   "<BaseURL>https://cdn.example/b/</BaseURL>");
  const std::string dynamic = "type='dynamic'";
  ended_xml.replace(ended_xml.find(dynamic), dynamic.size(),
                    "type='static' mediaPresentationDuration='PT8S'");
  auto initial = ParseDashMpd(live_xml, "https://origin.example/live.mpd");
  ASSERT_TRUE(initial.ok()) << initial.status();
  auto snapshot = RefreshPresentation(nullptr, std::move(*initial));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  auto ended = ParseDashMpd(ended_xml, "https://origin.example/live.mpd");
  ASSERT_TRUE(ended.ok()) << ended.status();
  snapshot = RefreshPresentation(*snapshot, std::move(*ended));
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  const SegmentIndex* index =
      (*snapshot)->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->FirstSequenceNumber(), 2);
  EXPECT_EQ(index->At(0).uri, "2.m4s");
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

TEST(DashTimeTemplateRefreshTest, RefresherAppliesTheLowLatencySetting) {
  std::string xml = SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1);
  const std::string marker = "timescale='1'";
  xml.replace(xml.find(marker), marker.size(),
              "timescale='1' availabilityTimeOffset='1'");
  for (const bool low_latency : {true, false}) {
    SCOPED_TRACE(low_latency);
    auto initial =
        ParseDashMpd(xml, {},
                     DashParseOptions{.max_bytes = kDefaultDashMpdMaxBytes,
                                      .low_latency = low_latency});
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
         .runner = environment.CreateSequencedTaskRunner(
             base::TaskPriority::kControl),
         .low_latency = low_latency,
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
    transport->Respond(0, 200, {});
    transport->Chunk(0, std::vector<std::uint8_t>(xml.begin(), xml.end()));
    transport->Complete(0, 200, xml.size());
    environment.RunUntilIdle();
    ASSERT_TRUE(update.has_value())
        << (error.has_value() ? error->ToString() : "no update");
    const auto* extension =
        std::get_if<DashTrackExtension>(&update->presentation->periods[0]
                                             ->switching_sets[0]
                                             ->tracks[0]
                                             ->extension);
    ASSERT_NE(extension, nullptr);
    EXPECT_EQ(extension->availability_time_offset.has_value(), low_latency);
    (*refresher)->Stop();
  }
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

TEST(DashMpdRefresherTest, RefreshRequestsCarryTheConfiguredConnectTimeout) {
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
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .max_mpd_bytes = kDefaultDashMpdMaxBytes,
       .connect_timeout = absl::Milliseconds(2500),
       .cmcd = std::nullopt,
       .on_update = [](const absl::StatusOr<DashMpdRefreshUpdate>&) {}});
  ASSERT_TRUE(refresher.ok()) << refresher.status();
  (*refresher)->Start();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0]->request.connect_timeout,
            absl::Milliseconds(2500));
  (*refresher)->Stop();
}

TEST(DashMpdRefresherTest, RejectsANonPositiveConnectTimeout) {
  auto initial = ParseDashMpd(SlidingTimelineMpd("$Time$.m4s", 0, 2, 2, 1));
  ASSERT_TRUE(initial.ok()) << initial.status();
  base::TestTaskEnvironment environment;
  auto refresher = DashMpdRefresher::Create(
      {.presentation =
           std::make_shared<const Presentation>(std::move(*initial)),
       .manifest_url = "https://origin.test/live.mpd",
       .transport = std::make_shared<FakeHttpTransport>(),
       .runner =
           environment.CreateSequencedTaskRunner(base::TaskPriority::kControl),
       .max_mpd_bytes = kDefaultDashMpdMaxBytes,
       .connect_timeout = absl::ZeroDuration(),
       .cmcd = std::nullopt,
       .on_update = [](const absl::StatusOr<DashMpdRefreshUpdate>&) {}});
  EXPECT_EQ(refresher.status().code(), absl::StatusCode::kInvalidArgument);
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
  EXPECT_EQ(initial_index->At(0).uri, "0.m4s");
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
  EXPECT_EQ(extension->base_urls[0], "https://edge.test/new/assets/");
  EXPECT_EQ(extension->base_url_ids, (std::vector<std::string>{"assets/"}));
  ASSERT_NE(track.segments.Index(), nullptr);
  EXPECT_EQ(track.segments.Index()->At(0).uri, "2.m4s");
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

TEST(DashOpenSeriesTest,
     EpochAnchoredManifestPublishedNowKeepsTheNewestSegments) {
  std::string xml = ReadFixture("livesim2-testpic-2s.mpd");
  const std::string marker = R"(publishTime="1970-01-01T00:00:00Z")";
  const std::size_t at = xml.find(marker);
  ASSERT_NE(at, std::string::npos);
  xml.replace(at, marker.size(), R"(publishTime="2026-12-14T02:04:20Z")");
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  for (const auto& set : parsed->periods.front()->switching_sets) {
    const auto* index = dynamic_cast<const TemplateSegmentIndex*>(
        set->tracks.front()->segments.Index());
    ASSERT_NE(index, nullptr);
    ASSERT_TRUE(index->OpenSeries().has_value());
    EXPECT_EQ(index->OpenSeries()->first_sequence_number, 0);
    ASSERT_EQ(index->size(), static_cast<std::size_t>(kMaxSegmentsPerIndex));
    EXPECT_EQ(index->FirstSequenceNumber(), 888'606'930);
    EXPECT_EQ(index->Start(), penumbra::MediaTime::FromSeconds(1'777'213'860));
    EXPECT_EQ(index->End(), penumbra::MediaTime::FromSeconds(1'797'213'860));
    EXPECT_TRUE(index->At(0).uri.ends_with("/888606930.m4s"));
    EXPECT_TRUE(index->At(index->size() - 1).uri.ends_with("/898606929.m4s"));
  }
  const auto raw = std::make_shared<const Presentation>(*parsed);
  const absl::Time now = absl::UnixEpoch() + absl::Seconds(1'797'213'861);
  const auto extended = ExtendDashLiveIndexes(raw, now);
  ASSERT_TRUE(extended.ok()) << extended.status();
  for (const auto& set : (*extended)->periods.front()->switching_sets) {
    const SegmentIndex& index = *set->tracks.front()->segments.Index();
    ASSERT_EQ(index.size(), 30U);
    EXPECT_EQ(index.FirstSequenceNumber(), 898'606'900);
    EXPECT_EQ(index.End(), penumbra::MediaTime::FromSeconds(1'797'213'860));
    EXPECT_TRUE(index.At(0).uri.ends_with("/898606900.m4s"));
  }
}

std::string OpenTemplateMpd(std::string_view offset,
                            std::string_view period_attributes = "") {
  return "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
         "publishTime='1970-01-01T00:00:08Z'><Period id='p' " +
         std::string(period_attributes) +
         "><AdaptationSet id='v' mimeType='video/mp4'><Representation id='r' "
         "bandwidth='1'><SegmentTemplate media='$Number$.m4s' duration='2' " +
         std::string(offset) +
         "/></Representation></AdaptationSet></Period></MPD>";
}

std::optional<absl::Duration> EarlyAvailabilityAt(
    const std::string& xml, absl::Duration now,
    absl::Duration utc_offset = absl::ZeroDuration()) {
  const auto parsed = ParseDashMpd(xml);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return std::nullopt;
  }
  return NextDashEarlyAvailability(*parsed, absl::UnixEpoch() + now,
                                   utc_offset);
}

TEST(DashEarlyAvailabilityTest, CountsDownToTheNextEarlySegment) {
  const std::string xml = OpenTemplateMpd("availabilityTimeOffset='1.8'");
  EXPECT_EQ(EarlyAvailabilityAt(xml, absl::Seconds(10)),
            absl::Milliseconds(200));
  EXPECT_EQ(EarlyAvailabilityAt(xml, absl::Milliseconds(10'200)),
            absl::Seconds(2));
  EXPECT_EQ(EarlyAvailabilityAt(xml, absl::Milliseconds(10'199)),
            absl::Milliseconds(1));
  EXPECT_EQ(
      EarlyAvailabilityAt(xml, absl::Seconds(9), absl::Milliseconds(1'100)),
      absl::Milliseconds(100));
}

TEST(DashEarlyAvailabilityTest, MeasuresALaterPeriodFromItsStart) {
  const std::string xml =
      OpenTemplateMpd("availabilityTimeOffset='1.5'", "start='PT10S'");
  EXPECT_EQ(EarlyAvailabilityAt(xml, absl::Seconds(5)),
            absl::Milliseconds(5'500));
  EXPECT_EQ(EarlyAvailabilityAt(xml, absl::Seconds(11)),
            absl::Milliseconds(1'500));
}

TEST(DashEarlyAvailabilityTest, IgnoresTracksThatGainNothingEarly) {
  EXPECT_EQ(EarlyAvailabilityAt(OpenTemplateMpd(""), absl::Seconds(10)),
            std::nullopt);
  EXPECT_EQ(EarlyAvailabilityAt(OpenTemplateMpd("availabilityTimeOffset='0'"),
                                absl::Seconds(10)),
            std::nullopt);
  EXPECT_EQ(EarlyAvailabilityAt(OpenTemplateMpd("availabilityTimeOffset='1.5'",
                                                "duration='PT4S'"),
                                absl::Seconds(10)),
            std::nullopt);
}

TEST(DashOpenSeriesTest, StaticTemplateOverTheSegmentLimitIsStillRejected) {
  const auto parsed = ParseDashMpd(
      "<MPD type='static' mediaPresentationDuration='PT10000000S'><Period>"
      "<AdaptationSet id='v' mimeType='video/mp4'><Representation id='r' "
      "bandwidth='1'><SegmentTemplate media='$Number$.m4s' duration='1' "
      "timescale='2'/></Representation></AdaptationSet></Period></MPD>");
  EXPECT_FALSE(parsed.ok());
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

TEST(DashOpenSeriesTest, RegularLatencyWaitsForTheCompleteSegment) {
  std::string xml = ReadFixture("livesim2-testpic-2s.mpd");
  const std::string marker = R"(duration="2" startNumber="0")";
  for (std::size_t at = xml.find(marker); at != std::string::npos;
       at = xml.find(marker, at)) {
    xml.replace(at, marker.size(),
                R"(duration="2" startNumber="0" availabilityTimeOffset="1.5")");
    at += marker.size();
  }
  const auto parsed =
      ParseDashMpd(xml, {},
                   DashParseOptions{.max_bytes = kDefaultDashMpdMaxBytes,
                                    .low_latency = false});
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto extended = ExtendDashLiveIndexes(
      std::make_shared<const Presentation>(*parsed),
      absl::UnixEpoch() + absl::Seconds(1'000) + absl::Milliseconds(500));
  ASSERT_TRUE(extended.ok()) << extended.status();
  EXPECT_EQ(FirstTrack(**extended).segments.Index()->End(),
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
