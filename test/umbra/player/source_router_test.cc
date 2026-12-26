#include "umbra/player/source_router.h"

#include <algorithm>
#include <array>
#include <cmath>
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
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "fake_http_transport.h"
#include "fake_stream_provider.h"
#include "gtest/gtest.h"
#include "mkv_builder.h"
#include "mp4_builder.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "ts_builder.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/events.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/source/http_byte_stream_provider.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_error.h"
#include "umbra/source/source_resolver.h"

namespace umbra::player::internal {
namespace {

class RecordingSink final : public pipeline::SampleSink {
 public:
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
    ++error_count;
  }

  std::optional<pipeline::SourceDescription> description;
  std::optional<base::ErrorDetail> error;
  int error_count = 0;
};

class SourceRouterTest : public ::testing::Test {
 protected:
  static TextTrackRoutingOptions DefaultTextOptions() {
    TextTrackRoutingOptions options;
    options.cue_memory_budget_bytes = size_t{1024} * 1024;
    return options;
  }

  SourceRouterTest()
      : runner_(environment_.CreateSequencedTaskRunner(
            base::TaskPriority::kControl)),
        redactor_(std::make_shared<const base::UrlRedactor>()) {}

  void VerifyAdaptiveRoute(const std::string& manifest,
                           const std::string& url) {
    const std::string path =
        std::string(LUX_ROUTER_FIXTURE_DIR) + "/" + manifest;
    std::ifstream file(path, std::ios::binary);
    std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(file),
                               std::istreambuf_iterator<char>()};
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::move(bytes), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create = CreateSourceResolver(
        resolver, runner_,
        std::static_pointer_cast<penumbra::HttpTransport>(transport_),
        redactor_);
    const std::unique_ptr<pipeline::SampleSource> routed =
        create(url, nullptr, DefaultTextOptions(), {}, false, {},
               manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    environment_.RunUntilIdle();
    for (size_t i = 0; i < 20 && transport_->Requests().empty(); ++i) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_FALSE(transport_->Requests().empty());
  }

  void VerifyHlsAudioSelection(const std::string& playlist,
                               const std::vector<std::string>& languages,
                               bool descriptions,
                               const std::string& expected_id,
                               bool invalid_group) {
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(playlist.begin(), playlist.end()), true, true,
        4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create("fake://example.test/master.m3u8", nullptr,
                         DefaultTextOptions(), languages, descriptions, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    std::string selected_id;
    for (size_t attempt = 0;
         attempt < 20 && selected_id.empty() && !sink->error.has_value();
         ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
      ASSERT_TRUE(runner_->PostTask(
          [&] { selected_id = routed->SelectedAudioTrackId(); }));
      environment_.RunUntilIdle();
    }
    if (invalid_group) {
      ASSERT_TRUE(sink->error.has_value());
      EXPECT_EQ(sink->error->context["status"], "INVALID_ARGUMENT");
      EXPECT_TRUE(transport_->Requests().empty());
    } else if (sink->error.has_value()) {
      EXPECT_NE(sink->error->context["status"], "INVALID_ARGUMENT");
    }
    EXPECT_EQ(selected_id, expected_id);
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
  }

  struct ManifestLoad {
    std::unique_ptr<pipeline::SampleSource> source;
    std::shared_ptr<RecordingSink> sink;
  };

  ManifestLoad OpenManifest(
      const std::string& manifest, const std::string& url,
      const std::string& scheme, const pipeline::CmcdOptions& options,
      const std::optional<settings::Snapshot>& snapshot = std::nullopt) {
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(manifest.begin(), manifest.end()), true, true,
        4096);
    provider_->SetSchemes({scheme});
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    EXPECT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    ManifestLoad load;
    load.source = create(url, nullptr, DefaultTextOptions(), {}, false, options,
                         manifest::kDefaultDashMpdMaxBytes, snapshot);
    EXPECT_NE(load.source, nullptr);
    load.sink = std::make_shared<RecordingSink>();
    EXPECT_TRUE(runner_->PostTask([source = load.source.get(),
                                   sink = load.sink] { source->Open(sink); }));
    environment_.RunUntilIdle();
    for (size_t i = 0; i < 20 && transport_->Requests().empty() &&
                       !load.sink->error.has_value();
         ++i) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    return load;
  }

  void CloseManifest(ManifestLoad& load) {
    EXPECT_TRUE(
        runner_->PostTask([source = load.source.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }

  static std::string HlsMediaPlaylist() {
    return "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4,\nsegment.ts\n"
           "#EXT-X-ENDLIST\n";
  }

  static std::string LiveMpd() {
    return R"(<MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"
        availabilityStartTime="1970-01-01T00:00:00Z"
        minimumUpdatePeriod="PT1S" suggestedPresentationDelay="PT4S">
      <Period id="p" start="PT0S" duration="PT12S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
  }

  static std::string HeaderValue(const penumbra::ByteStreamRequest& request,
                                 const std::string& name) {
    for (const penumbra::HttpHeader& header : request.headers) {
      if (header.name == name) {
        return header.value;
      }
    }
    return {};
  }

  static std::string SessionIdInQuery(const std::string& url) {
    constexpr std::string_view kKey = "sid%3D%22";
    const size_t start = url.find(kKey);
    return start == std::string::npos ? std::string()
                                      : url.substr(start + kKey.size(), 32);
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  std::shared_ptr<source::test::FakeStreamProvider> provider_;
  std::shared_ptr<source::test::FakeHttpTransport> transport_;
};

TEST_F(SourceRouterTest, PlaysAMpegTsStreamFromANonSeekableLiveProvider) {
  std::ifstream file(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/h264_aac.ts",
                     std::ios::binary);
  const std::vector<uint8_t> clip{std::istreambuf_iterator<char>(file),
                                  std::istreambuf_iterator<char>()};
  ASSERT_FALSE(clip.empty());
  std::vector<uint8_t> live;
  for (int i = 0; i < 4; ++i) {
    live.insert(live.end(), clip.begin(), clip.end());
  }
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::move(live), false, false, 4096);
  provider_->SetSchemes({"udp"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  const std::unique_ptr<pipeline::SampleSource> routed =
      create("udp://@239.0.0.1:1234", nullptr, DefaultTextOptions(), {}, false,
             {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  for (size_t i = 0;
       i < 100 && !sink->description.has_value() && !sink->error.has_value();
       ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_TRUE(sink->description.has_value());
  EXPECT_GE(sink->description->streams.size(), 2U);
  ASSERT_EQ(provider_->Streams().size(), 1U);
  EXPECT_EQ(provider_->Streams().front()->request.offset, 0U);
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, AUrlThatCannotResolveKeepsTheResolversCode) {
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(8, 0), true, true, 4096);
  provider_->SetSchemes({"https"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  const std::vector<std::pair<std::string, base::ErrorCode>> cases = {
      {"foo://media.example/a.mp4", base::ErrorCode::kNetworkSchemeUnsupported},
      {"https://[bad", base::ErrorCode::kNetworkUrlInvalid},
      {"https://media.example/a.srt", base::ErrorCode::kSourceTypeUnsupported}};
  for (const auto& [url, code] : cases) {
    SCOPED_TRACE(url);
    auto routed = create(url, nullptr, DefaultTextOptions(), {}, false, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    const std::optional<base::ErrorDetail> rejection = routed->Rejection();
    ASSERT_TRUE(rejection.has_value());
    EXPECT_EQ(rejection->code, code);
    EXPECT_EQ(rejection->severity, base::ErrorSeverity::kFatal);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    environment_.RunUntilIdle();
    ASSERT_TRUE(sink->error.has_value());
    EXPECT_EQ(sink->error->code, code);
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
  }
  EXPECT_TRUE(provider_->Streams().empty());
}

TEST_F(SourceRouterTest, AnOpenFailureKeepsTheCodeTheFailureCarries) {
  const std::vector<base::ErrorCode> codes = {
      base::ErrorCode::kNetworkServerError,
      base::ErrorCode::kNetworkAccessDenied,
      base::ErrorCode::kSourceNotReadable};
  for (const base::ErrorCode code : codes) {
    SCOPED_TRACE(static_cast<int>(code));
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(8, 0), true, true, 4096);
    provider_->SetSchemes({"https"});
    provider_->FailOpenWith(source::MakeSourceError(
        code, absl::StatusCode::kInvalidArgument, "refused", {}, *redactor_));
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed =
        create("https://media.example/a.mp4", nullptr, DefaultTextOptions(), {},
               false, {}, manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    EXPECT_FALSE(routed->Rejection().has_value());
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    environment_.RunUntilIdle();
    provider_->StepAll();
    environment_.RunUntilIdle();
    ASSERT_TRUE(sink->error.has_value());
    EXPECT_EQ(sink->error->code, code);
    EXPECT_EQ(sink->error->severity, base::ErrorSeverity::kFatal);
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, UnrecognisedBytesAreAnUnsupportedSourceType) {
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(64, 0x7f), true, true, 4096);
  provider_->SetSchemes({"https"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed =
      create("https://media.example/audio.flac", nullptr, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  environment_.RunUntilIdle();
  for (size_t i = 0; i < 10 && !sink->error.has_value(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->code, base::ErrorCode::kSourceTypeUnsupported);
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, AnOpenThatTimesOutKeepsTheTimeoutCode) {
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(8, 0), true, true, 4096);
  provider_->SetSchemes({"https"});
  provider_->FailOpenWith(
      absl::DeadlineExceededError("no data arrived for 20000 ms"));
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed =
      create("https://media.example/index.m3u8", nullptr, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->code, base::ErrorCode::kNetworkTimeout);
  EXPECT_TRUE(sink->error->retryable);
  EXPECT_TRUE(transport_->Requests().empty());
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

std::string EveryField(const base::ErrorDetail& detail) {
  std::string text;
  for (const base::ErrorDetail* current = &detail; current != nullptr;
       current = current->cause.get()) {
    for (const auto& [key, value] : current->context) {
      text += key;
      text += "=";
      text += value;
      text += ";";
    }
  }
  return text;
}

TEST_F(SourceRouterTest, ASrtPassphraseNeverReachesTheProviderUrl) {
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(8, 0), false, false, 4096);
  provider_->SetSchemes({"srt"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed = create(
      "srt://media.test:9000?latency=250&passphrase=correct-horse-battery",
      nullptr, DefaultTextOptions(), {}, false, {},
      manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  environment_.RunUntilIdle();
  ASSERT_EQ(provider_->Streams().size(), 1U);
  const penumbra::ByteStreamRequest& request =
      provider_->Streams().front()->request;
  EXPECT_EQ(request.url, "srt://media.test:9000");
  ASSERT_TRUE(request.credential.has_value());
  EXPECT_EQ(request.credential->password, "correct-horse-battery");
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, ProtocolSettingsAndUrlOptionsReachTheProvider) {
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(8, 0), false, false, 4096);
  provider_->SetSchemes({"srt"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator, settings::kNetworkSrtMode,
                       settings::NetworkSrtMode::kListener)
                  .ok());
  ASSERT_TRUE(store
                  .Set(settings::Layer::kUser, settings::kNetworkSrtLatencyMs,
                       absl::Milliseconds(400))
                  .ok());
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed = create("srt://media.test:9000?latency=250", nullptr,
                       DefaultTextOptions(), {}, false, {},
                       manifest::kDefaultDashMpdMaxBytes, store.TakeSnapshot());
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  environment_.RunUntilIdle();
  ASSERT_EQ(provider_->Streams().size(), 1U);
  EXPECT_EQ(provider_->Streams().front()->request.options,
            (std::vector<penumbra::ProtocolOption>{
                {.key = "network.srt.latency_ms", .value = "250"},
                {.key = "network.srt.mode", .value = "listener"}}));
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, AFailedProtocolOpenNeverEchoesCredentials) {
  struct Case {
    std::string url;
    std::string scheme;
    std::string provider_message;
    std::vector<std::string> secrets;
  };
  const std::vector<Case> cases = {
      {"srt://media.test:9000?passphrase=correct-horse-battery&streamid=cam7",
       "srt",
       "handshake rejected for "
       "srt://media.test:9000?passphrase=correct-horse-battery",
       {"correct-horse-battery"}},
      {"rtmp://operator:hunter2@live.test/app/key?token=SECRETTOKEN",
       "rtmp",
       "connect failed for rtmp://operator:hunter2@live.test/app/key?"
       "token=SECRETTOKEN",
       {"hunter2", "SECRETTOKEN"}},
      {"rtsp://admin:s3cret-pw@cam.test:554/live",
       "rtsp",
       "describe failed, Authorization: Basic YWRtaW46czNjcmV0LXB3 "
       "password=s3cret-pw",
       {"s3cret-pw", "YWRtaW46czNjcmV0LXB3"}}};
  for (const Case& test : cases) {
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(8, 0), false, false, 4096);
    provider_->SetSchemes({test.scheme});
    provider_->FailOpenWith(absl::UnavailableError(test.provider_message));
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create(test.url, nullptr, DefaultTextOptions(), {}, false, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr) << test.url;
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    environment_.RunUntilIdle();
    provider_->StepAll();
    environment_.RunUntilIdle();
    ASSERT_TRUE(sink->error.has_value()) << test.url;
    const std::string everything = EveryField(*sink->error);
    for (const std::string& secret : test.secrets) {
      EXPECT_EQ(everything.find(secret), std::string::npos)
          << test.url << " leaked " << secret << " in " << everything;
    }
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, RoutesHlsManifestToAdaptiveFetching) {
  VerifyAdaptiveRoute("apple_low_latency_media.m3u8",
                      "fake://example.test/playlist.m3u8");
}

TEST_F(SourceRouterTest, ForwardsTimelineDateQueriesForDatedHls) {
  constexpr std::string_view playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.250Z\n"
      "#EXTINF:4,\nhttps://media.test/segment.ts\n#EXT-X-ENDLIST\n";
  const absl::Time start = absl::FromUnixMillis(1'704'067'200'250);
  std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/h264_aac.ts",
                      std::ios::binary);
  const std::vector<uint8_t> media{std::istreambuf_iterator<char>(input),
                                   std::istreambuf_iterator<char>()};
  ASSERT_FALSE(media.empty());

  for (const bool hls : {true, false}) {
    SCOPED_TRACE(hls);
    auto bytes =
        hls ? std::vector<uint8_t>(playlist.begin(), playlist.end()) : media;
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::move(bytes), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create(hls ? "fake://example.test/playlist.m3u8"
                             : "fake://example.test/video.ts",
                         nullptr, DefaultTextOptions(), {}, false, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    environment_.RunUntilIdle();
    for (size_t attempt = 0;
         attempt < 30 && !sink->description.has_value() &&
         !sink->error.has_value() && transport_->Requests().empty();
         ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    if (hls) {
      ASSERT_EQ(transport_->Requests().size(), 1U);
      EXPECT_EQ(transport_->Requests().front()->request.url,
                "https://media.test/segment.ts");
      transport_->Respond(0, 200, {});
      transport_->Chunk(0, media);
      transport_->Complete(0, 200, media.size());
      environment_.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_TRUE(runner_->PostTask([&] {
      EXPECT_EQ(routed->TimelineStartDate(),
                hls ? std::optional{start} : std::nullopt);
      EXPECT_EQ(
          routed->DateAt(penumbra::MediaTime::FromMilliseconds(1500)),
          hls ? std::optional{start + absl::Milliseconds(1500)} : std::nullopt);
      routed->Close();
    }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, ForwardsTrackRestartsToTheAdaptiveSource) {
  const auto read = [](const std::string& name) {
    std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/" + name,
                        std::ios::binary);
    return std::vector<uint8_t>{std::istreambuf_iterator<char>(input),
                                std::istreambuf_iterator<char>()};
  };
  const auto media_playlist = [](const std::string& rendition) {
    std::string playlist =
        "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
        "#EXT-X-PLAYLIST-TYPE:VOD\n";
    for (int index = 0; index < 4; ++index) {
      playlist += "#EXTINF:2,\nhttps://media.test/" + rendition + "_" +
                  std::to_string(index) + ".ts\n";
    }
    return playlist + "#EXT-X-ENDLIST\n";
  };
  std::map<std::string, std::vector<uint8_t>> bodies;
  for (const auto& [rendition, file] :
       std::vector<std::pair<std::string, std::string>>{
           {"low", "abr_ts_baseline_160x90"},
           {"high", "abr_ts_high_320x180"}}) {
    const std::string playlist = media_playlist(rendition);
    bodies["https://media.test/" + rendition + ".m3u8"] =
        std::vector<uint8_t>(playlist.begin(), playlist.end());
    for (int index = 0; index < 4; ++index) {
      bodies["https://media.test/" + rendition + "_" + std::to_string(index) +
             ".ts"] = read(file + "_" + std::to_string(index) + ".ts");
    }
  }
  const std::string master =
      "#EXTM3U\n#EXT-X-VERSION:3\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=200000,RESOLUTION=160x90,"
      "CODECS=\"avc1.42c00d\"\nhttps://media.test/low.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=400000,RESOLUTION=320x180,"
      "CODECS=\"avc1.64000d\"\nhttps://media.test/high.m3u8\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed =
      create("fake://example.test/master.m3u8", nullptr, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  size_t served = 0;
  const auto serve = [&] {
    for (int round = 0; round < 40; ++round) {
      provider_->StepAll();
      environment_.RunUntilIdle();
      while (served < transport_->Requests().size()) {
        const std::string url = transport_->Requests().at(served)->request.url;
        const auto body = bodies.find(url);
        ASSERT_NE(body, bodies.end()) << url;
        transport_->Respond(served, 200, {});
        transport_->Chunk(served, body->second);
        transport_->Complete(served, 200, body->second.size());
        ++served;
        environment_.RunUntilIdle();
      }
    }
  };
  serve();
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_TRUE(sink->description.has_value());
  const std::vector<player::VideoTrack>& tracks =
      sink->description->video_tracks;
  const auto high = std::ranges::find(tracks, 180, &player::VideoTrack::height);
  ASSERT_NE(high, tracks.end());
  const penumbra::SeekTicket ticket = 1;
  constexpr uint32_t kVideoTrack = 1;
  const pipeline::TrackRestart window{
      .earliest = penumbra::MediaTime::FromMilliseconds(2000),
      .latest = penumbra::MediaTime::FromMilliseconds(4000)};
  const size_t before = transport_->Requests().size();
  bool unseeked = true;
  bool selected = false;
  bool restarted = false;
  bool cleared = false;
  pipeline::VideoReplacement automatic =
      pipeline::VideoReplacement::kUnavailable;
  pipeline::VideoReplacement manual = pipeline::VideoReplacement::kAvailable;
  ASSERT_TRUE(runner_->PostTask([&] {
    unseeked = routed->RestartTrack(ticket, kVideoTrack, window);
    selected = routed->SelectVideoTrack(high->id);
    routed->Seek(ticket, penumbra::MediaTime::Zero());
    manual = routed->VideoReplacementBelow(1000);
    restarted = routed->RestartTrack(ticket, kVideoTrack, window);
  }));
  environment_.RunUntilIdle();
  EXPECT_FALSE(unseeked);
  EXPECT_TRUE(selected);
  EXPECT_TRUE(restarted);
  EXPECT_EQ(manual, pipeline::VideoReplacement::kUnavailable);
  ASSERT_TRUE(runner_->PostTask(
      [&] { routed->RequestSamples(ticket, kVideoTrack, 4); }));
  serve();
  std::vector<std::string> urls;
  for (size_t index = before; index < transport_->Requests().size(); ++index) {
    urls.push_back(transport_->Requests().at(index)->request.url);
  }
  EXPECT_NE(std::ranges::find(urls, "https://media.test/high_1.ts"),
            urls.end());
  EXPECT_EQ(std::ranges::find(urls, "https://media.test/low_1.ts"), urls.end());
  ASSERT_TRUE(runner_->PostTask([&] {
    cleared = routed->ClearVideoTrackSelection();
    automatic = routed->VideoReplacementBelow(1000);
  }));
  environment_.RunUntilIdle();
  EXPECT_TRUE(cleared);
  EXPECT_NE(automatic, pipeline::VideoReplacement::kUnavailable);
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, RoutesDashManifestToAdaptiveFetching) {
  VerifyAdaptiveRoute("list-and-sidx.mpd", "fake://example.test/manifest.mpd");
}

TEST_F(SourceRouterTest, DashManifestRespectsConfiguredSizeLimit) {
  struct Case {
    std::size_t limit;
    std::size_t size;
    bool known_size;
    bool accepted;
  };
  for (const Case test_case : {
           Case{.limit = 65536,
                .size = 65536,
                .known_size = true,
                .accepted = true},
           Case{.limit = 65536,
                .size = 65537,
                .known_size = true,
                .accepted = false},
           Case{.limit = 65536,
                .size = 65536,
                .known_size = false,
                .accepted = true},
           Case{.limit = 65536,
                .size = 65537,
                .known_size = false,
                .accepted = false},
           Case{.limit = std::size_t{17} * 1024 * 1024,
                .size = (std::size_t{16} * 1024 * 1024) + 1,
                .known_size = true,
                .accepted = true},
       }) {
    std::string mpd =
        "<MPD type=\"static\" mediaPresentationDuration=\"PT6S\">"
        "<Period id=\"p\" duration=\"PT6S\">"
        "<AdaptationSet id=\"v\" mimeType=\"video/mp4\">"
        "<Representation id=\"v\" bandwidth=\"1000000\">"
        "<SegmentTemplate duration=\"2\" media=\"$Number$.m4s\"/>"
        "</Representation></AdaptationSet></Period></MPD>";
    mpd.insert(mpd.find("</MPD>"), test_case.size - mpd.size(), ' ');
    if (test_case.accepted) {
      const auto parsed = manifest::ParseDashMpd(mpd, test_case.limit);
      ASSERT_TRUE(parsed.ok()) << parsed.status();
    }
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(mpd.begin(), mpd.end()), true,
        test_case.known_size, 1024 * 1024);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed =
        create("fake://example.test/manifest.mpd", nullptr,
               DefaultTextOptions(), {}, false, {}, test_case.limit, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    for (std::size_t i = 0;
         i < 100 && !sink->error.has_value() && transport_->Requests().empty();
         ++i) {
      environment_.RunUntilIdle();
      provider_->StepAll();
    }
    environment_.RunUntilIdle();
    EXPECT_EQ(sink->error.has_value(), !test_case.accepted);
    EXPECT_EQ(!transport_->Requests().empty(), test_case.accepted);
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, HlsInitialAudioRespectsVideoGroupAndPreferences) {
  struct Case {
    bool constrained;
    std::vector<std::string> languages;
    bool descriptions;
    std::string group;
    std::string name;
    std::string language;
    std::string characteristics;
    bool single_group;
  };
  const std::vector<Case> cases = {
      {true, {}, false, "aud", "Default", "en", "", false},
      {true, {"de"}, false, "aud", "Default", "en", "", false},
      {true, {"es", "fr"}, false, "aud", "French", "fr", "", false},
      {true, {"en"}, false, "aud", "English", "en", "", false},
      {true,
       {"es", "en"},
       true,
       "aud",
       "Description",
       "en",
       "public.accessibility.describes-video",
       false},
      {true,
       {},
       true,
       "aud",
       "Description",
       "en",
       "public.accessibility.describes-video",
       false},
      {false, {}, false, "other", "English", "en", "", false},
      {false, {"es"}, false, "other", "Spanish", "es", "", false},
      {true, {}, false, "aud", "Default", "en", "", true},
      {false, {}, false, "aud", "Default", "en", "", true},
  };
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.name +
                 (test_case.constrained ? " constrained" : " unconstrained"));
    const std::string other_renditions =
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"English\","
        "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
        "URI=\"https://media.test/other-en.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Spanish\","
        "LANGUAGE=\"es\",AUTOSELECT=YES,"
        "URI=\"https://media.test/other-es.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Default\","
        "LANGUAGE=\"en\",AUTOSELECT=YES,"
        "URI=\"https://media.test/other-default.m3u8\"\n";
    const std::string playlist =
        std::string("#EXTM3U\n#EXT-X-VERSION:7\n") +
        (test_case.single_group ? "" : other_renditions) +
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"French\","
        "LANGUAGE=\"fr\",AUTOSELECT=YES,"
        "URI=\"https://media.test/aud-fr.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
        "LANGUAGE=\"en\",AUTOSELECT=YES,"
        "URI=\"https://media.test/aud-en.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Default\","
        "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
        "URI=\"https://media.test/aud-default.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Description\","
        "LANGUAGE=\"en\",AUTOSELECT=YES,"
        "CHARACTERISTICS=\"public.accessibility.describes-video\","
        "URI=\"https://media.test/aud-desc.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
        "CODECS=\"avc1.64001f,mp4a.40.2\"" +
        std::string(test_case.constrained ? ",AUDIO=\"aud\"" : "") +
        "\nhttps://media.test/video/720p.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=3000000,"
        "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"other\"\n"
        "https://media.test/video/other.m3u8\n";
    const auto expected = manifest::HlsRenditionTrackId(
        {.type = manifest::RenditionType::kAudio,
         .group_id = test_case.group,
         .name = test_case.name,
         .language = test_case.language,
         .characteristics = test_case.characteristics});
    VerifyHlsAudioSelection(playlist, test_case.languages,
                            test_case.descriptions, expected.Value(), false);
  }
}

TEST_F(SourceRouterTest, HlsNamedAudioGroupWithoutUsableRenditionsFails) {
  for (const std::string& rendition : {
           std::string(),
           std::string("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"missing\","
                       "NAME=\"Invalid\",CHANNELS=\"0\","
                       "URI=\"https://media.test/invalid.m3u8\"\n"),
           std::string("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"missing\","
                       "NAME=\"Unresolved\","
                       "URI=\"https://media.test/{$missing}.m3u8\"\n"),
           std::string("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"missing\","
                       "NAME=\"Unresolved\","
                       "URI=\"https://media.test/{$missing}.m3u8\"\n"
                       "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"missing\","
                       "NAME=\"Unresolved\","
                       "URI=\"https://media.test/duplicate.m3u8\"\n"),
       }) {
    for (const bool unrelated_audio : {false, true}) {
      SCOPED_TRACE(rendition);
      SCOPED_TRACE(unrelated_audio);
      const std::string playlist =
          std::string("#EXTM3U\n#EXT-X-VERSION:7\n") + rendition +
          (unrelated_audio
               ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Other\","
                 "DEFAULT=YES,URI=\"https://media.test/other.m3u8\"\n"
               : "") +
          "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
          "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"missing\"\n"
          "https://media.test/video.m3u8\n";
      VerifyHlsAudioSelection(playlist, {}, false, "", true);
    }
  }
}

TEST_F(SourceRouterTest, HlsMuxedAudioGroupDoesNotSelectUnrelatedAudio) {
  for (const bool unrelated_audio : {false, true}) {
    SCOPED_TRACE(unrelated_audio);
    const std::string playlist =
        std::string("#EXTM3U\n#EXT-X-VERSION:7\n") +
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"muxed\",NAME=\"English\","
        "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n" +
        (unrelated_audio
             ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Spanish\","
               "LANGUAGE=\"es\",DEFAULT=YES,"
               "URI=\"https://media.test/other.m3u8\"\n"
             : "") +
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
        "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"muxed\"\n"
        "https://media.test/video.m3u8\n";
    const auto expected =
        manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                       .group_id = "muxed",
                                       .name = "English",
                                       .language = "en",
                                       .characteristics = ""});
    VerifyHlsAudioSelection(playlist, {"es"}, false, expected.Value(), false);
  }
}

TEST_F(SourceRouterTest, HlsDefaultRenditionWithoutUriKeepsTheMuxedAudio) {
  const std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Audio 2\","
      "LANGUAGE=\"eng\",AUTOSELECT=NO,DEFAULT=NO,"
      "URI=\"https://media.test/alternate.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Audio 1\","
      "LANGUAGE=\"eng\",AUTOSELECT=YES,DEFAULT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Spanish\","
      "LANGUAGE=\"es\",AUTOSELECT=YES,DEFAULT=NO,"
      "URI=\"https://media.test/spanish.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"aud\"\n"
      "https://media.test/video.m3u8\n";
  const auto spanish_id =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  const auto muxed_id =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Audio 1",
                                     .language = "eng",
                                     .characteristics = ""});
  VerifyHlsAudioSelection(playlist, {}, false, muxed_id.Value(), false);
  VerifyHlsAudioSelection(playlist, {"fr"}, false, muxed_id.Value(), false);
  VerifyHlsAudioSelection(playlist, {"eng"}, false, muxed_id.Value(), false);
  VerifyHlsAudioSelection(playlist, {"es"}, false, spanish_id.Value(), false);
}

TEST_F(SourceRouterTest, HlsMultipleEmbeddedRenditionsSelectOneAudioStream) {
  const std::string playlist =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Spanish\",LANGUAGE="
      "\"es\","
      "URI=\"https://media.test/es.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\",LANGUAGE="
      "\"en\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"French\",LANGUAGE="
      "\"fr\","
      "DEFAULT=YES,AUTOSELECT=YES\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"aud\"\n"
      "https://media.test/video.m3u8\n";
  const auto embedded = manifest::HlsEmbeddedAudioTrackId("aud");
  VerifyHlsAudioSelection(playlist, {"en"}, false, embedded.Value(), false);
  VerifyHlsAudioSelection(playlist, {"fr"}, false, embedded.Value(), false);
  const auto spanish =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  VerifyHlsAudioSelection(playlist, {"es"}, false, spanish.Value(), false);
}

TEST_F(SourceRouterTest, HlsUnconstrainedSharedSetKeepsFirstTrackMetadata) {
  const std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"Same\","
      "LANGUAGE=\"en\",DEFAULT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"Same\","
      "LANGUAGE=\"en\",URI=\"https://media.test/a-same.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"Auto\","
      "LANGUAGE=\"fr\",AUTOSELECT=YES,URI=\"https://media.test/a-auto.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"b\",NAME=\"Same\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
      "URI=\"https://media.test/b-same.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\"\n"
      "https://media.test/video.m3u8\n";
  const auto auto_id =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "a",
                                     .name = "Auto",
                                     .language = "fr",
                                     .characteristics = ""});
  const auto shared_id =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "a",
                                     .name = "Same",
                                     .language = "en",
                                     .characteristics = ""});
  VerifyHlsAudioSelection(playlist, {}, false, auto_id.Value(), false);
  VerifyHlsAudioSelection(playlist, {"en"}, false, shared_id.Value(), false);
}

TEST_F(SourceRouterTest, HlsUnconstrainedAudioUsesTheExternalTracksFlags) {
  const std::string playlist =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"English\",LANGUAGE=\"en\","
      "DEFAULT=YES,AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"b\",NAME=\"English\",LANGUAGE=\"en\","
      "URI=\"https://media.test/en.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"b\",NAME=\"French\",LANGUAGE=\"fr\","
      "AUTOSELECT=YES,URI=\"https://media.test/fr.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"avc1.64001f,mp4a.40.2\"\n"
      "https://media.test/video.m3u8\n";
  const auto french =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "b",
                                     .name = "French",
                                     .language = "fr",
                                     .characteristics = ""});
  VerifyHlsAudioSelection(playlist, {}, false, french.Value(), false);
}

TEST_F(SourceRouterTest, HlsAudioGroupTrackIdsSeparateNamesAndCharacteristics) {
  const std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud%2Fx\",NAME=\"Main\","
      "LANGUAGE=\"en\",DEFAULT=YES,URI=\"https://media.test/other.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud/x\",NAME=\"Main/extra\","
      "LANGUAGE=\"en\",AUTOSELECT=YES,URI=\"https://media.test/extra.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud/x\",NAME=\"Main\","
      "LANGUAGE=\"en\",AUTOSELECT=YES,URI=\"https://media.test/main.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud/x\",NAME=\"Main\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
      "CHARACTERISTICS=\"public.accessibility.describes-video\","
      "URI=\"https://media.test/description.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"aud/x\"\n"
      "https://media.test/video.m3u8\n";
  const auto expected = manifest::HlsRenditionTrackId(
      {.type = manifest::RenditionType::kAudio,
       .group_id = "aud/x",
       .name = "Main",
       .language = "en",
       .characteristics = "public.accessibility.describes-video"});
  VerifyHlsAudioSelection(playlist, {}, false, expected.Value(), false);
}

TEST_F(SourceRouterTest, HlsAudioMetadataIgnoresUnmaterializedRenditions) {
  const std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
      "LANGUAGE=\"en\",AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"French\","
      "LANGUAGE=\"fr\",AUTOSELECT=YES,URI=\"https://media.test/fr.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
      "URI=\"https://media.test/en.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"aud\"\n"
      "https://media.test/video.m3u8\n";
  const auto expected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "English",
                                     .language = "en",
                                     .characteristics = ""});
  VerifyHlsAudioSelection(playlist, {}, false, expected.Value(), false);
}

TEST_F(SourceRouterTest, HlsAmbiguousRenditionMetadataDoesNotGuess) {
  for (const bool other_candidate : {false, true}) {
    SCOPED_TRACE(other_candidate);
    const std::string playlist =
        std::string("#EXTM3U\n#EXT-X-VERSION:7\n") +
        (other_candidate
             ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"French\","
               "LANGUAGE=\"fr\",AUTOSELECT=YES,"
               "URI=\"https://media.test/french.m3u8\"\n"
             : "") +
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
        "LANGUAGE=\"en\",AUTOSELECT=YES,CHARACTERISTICS=\"public.example\","
        "URI=\"https://media.test/first.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
        "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,"
        "CHARACTERISTICS=\"public.example,\","
        "URI=\"https://media.test/second.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
        "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"aud\"\n"
        "https://media.test/video.m3u8\n";
    VerifyHlsAudioSelection(playlist, {}, false, "", true);
  }
}

TEST_F(SourceRouterTest, ResolvesDashRequestsAgainstRedirectedManifestUrl) {
  constexpr std::string_view origin_url =
      "https://origin.test/old/manifest.mpd";
  constexpr std::string_view final_url = "https://edge.test/new/manifest.mpd";
  for (const bool with_base_url : {false, true}) {
    SCOPED_TRACE(with_base_url);
    const std::string manifest =
        std::string("<MPD type='static' mediaPresentationDuration='PT2S'>") +
        (with_base_url ? "<BaseURL>assets/</BaseURL>" : "") +
        "<Period id='p'><AdaptationSet id='v' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='1000'>"
        "<SegmentTemplate initialization='init.mp4' media='$Number$.m4s' "
        "duration='2'/></Representation></AdaptationSet></Period></MPD>";
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto provider =
        source::HttpByteStreamProvider::Create({.transport = transport_,
                                                .runner = runner_,
                                                .redactor = redactor_,
                                                .credentials = nullptr,
                                                .observer = nullptr,
                                                .clock = nullptr},
                                               {});
    ASSERT_TRUE(provider.ok()) << provider.status();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(*provider).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create(std::string(origin_url), nullptr, DefaultTextOptions(),
                         {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    environment_.RunUntilIdle();
    ASSERT_EQ(transport_->Requests().size(), 1U);
    EXPECT_EQ(transport_->Requests()[0]->request.url, origin_url);
    penumbra::HttpResponseHead head;
    head.status = 200;
    head.final_url = std::string(final_url);
    head.headers = {
        {.name = "Content-Type", .value = "application/dash+xml"},
        {.name = "Content-Length", .value = std::to_string(manifest.size())}};
    ASSERT_TRUE(
        transport_->Requests()[0]->callbacks->OnResponse(std::move(head)).ok());
    transport_->Chunk(0,
                      std::vector<uint8_t>(manifest.begin(), manifest.end()));
    transport_->Complete(0, 200, manifest.size());
    environment_.RunUntilIdle();
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_EQ(transport_->Requests().size(), 3U);
    const std::string base_url = with_base_url ? "https://edge.test/new/assets/"
                                               : "https://edge.test/new/";
    EXPECT_EQ(transport_->Requests()[1]->request.url, base_url + "init.mp4");
    EXPECT_EQ(transport_->Requests()[2]->request.url, base_url + "1.m4s");
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, PrefersDescriptionInDefaultOrPreferredLanguage) {
  const std::string mpd =
      "<MPD type=\"static\" mediaPresentationDuration=\"PT6S\">"
      "<BaseURL>https://media.example.test/</BaseURL>"
      "<Period duration=\"PT6S\">"
      "<AdaptationSet id=\"main\" mimeType=\"audio/mp4\" lang=\"en-US\">"
      "<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"main\"/>"
      "<Representation id=\"main\" bandwidth=\"64000\">"
      "<SegmentTemplate duration=\"2\" media=\"main-$Number$.m4s\"/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet id=\"description\" mimeType=\"audio/mp4\" lang=\"EN-us\">"
      "<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"description\"/>"
      "<Representation id=\"description\" bandwidth=\"64000\">"
      "<SegmentTemplate duration=\"2\" media=\"description-$Number$.m4s\"/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet id=\"spanish\" mimeType=\"audio/mp4\" lang=\"es\">"
      "<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"description\"/>"
      "<Representation id=\"spanish\" bandwidth=\"64000\">"
      "<SegmentTemplate duration=\"2\" media=\"spanish-$Number$.m4s\"/>"
      "</Representation></AdaptationSet></Period></MPD>";
  struct SelectionCase {
    std::vector<std::string> preferences;
    bool prefer_descriptions;
    std::string expected;
  };
  const std::vector<SelectionCase> cases = {
      {{}, true, "description-"},     {{"fr"}, true, "description-"},
      {{"en"}, true, "description-"}, {{}, false, "main-"},
      {{"es"}, true, "spanish-"},
  };
  for (const auto& test_case : cases) {
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(mpd.begin(), mpd.end()), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create("fake://example.test/manifest.mpd", nullptr,
                         DefaultTextOptions(), test_case.preferences,
                         test_case.prefer_descriptions, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    for (size_t attempt = 0; attempt < 20 && transport_->Requests().empty();
         ++attempt) {
      environment_.RunUntilIdle();
      provider_->StepAll();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(transport_->Requests().empty());
    EXPECT_NE(
        transport_->Requests().front()->request.url.find(test_case.expected),
        std::string::npos);
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, PrefersADashAudioPurposeDescription) {
  const std::string mpd =
      "<MPD type=\"static\" mediaPresentationDuration=\"PT6S\">"
      "<BaseURL>https://media.example.test/</BaseURL>"
      "<Period duration=\"PT6S\">"
      "<AdaptationSet id=\"main\" mimeType=\"audio/mp4\" lang=\"en\">"
      "<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"main\"/>"
      "<Representation id=\"main\" bandwidth=\"64000\">"
      "<SegmentTemplate duration=\"2\" media=\"main-$Number$.m4s\"/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet id=\"description\" mimeType=\"audio/mp4\" lang=\"en\">"
      "<Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"alternate\"/>"
      "<Accessibility schemeIdUri=\"urn:tva:metadata:cs:AudioPurposeCS:2007\" "
      "value=\"1\"/>"
      "<Representation id=\"description\" bandwidth=\"64000\">"
      "<SegmentTemplate duration=\"2\" media=\"description-$Number$.m4s\"/>"
      "</Representation></AdaptationSet></Period></MPD>";
  for (const bool prefer_descriptions : {true, false}) {
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(mpd.begin(), mpd.end()), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create("fake://example.test/manifest.mpd", nullptr,
                         DefaultTextOptions(), {}, prefer_descriptions, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    for (size_t attempt = 0; attempt < 20 && transport_->Requests().empty();
         ++attempt) {
      environment_.RunUntilIdle();
      provider_->StepAll();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(transport_->Requests().empty());
    EXPECT_NE(transport_->Requests().front()->request.url.find(
                  prefer_descriptions ? "description-" : "main-"),
              std::string::npos)
        << prefer_descriptions;
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, AdaptiveRequestsUseCmcdOptionsFromRouting) {
  for (int scenario = 0; scenario != 6; ++scenario) {
    const int mode = scenario % 3;
    const bool live = scenario >= 3;
    const std::string manifest = std::string(
                                     "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
                                     "#EXTINF:4,\nsegment.ts\n") +
                                 (live ? "" : "#EXT-X-ENDLIST\n");
    pipeline::CmcdOptions options{
        .enabled = mode != 0, .query = mode == 2, .content_id = {}};
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(manifest.begin(), manifest.end()), true, true,
        4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_);
    auto routed = create("fake://example.test/playlist.m3u8", nullptr,
                         DefaultTextOptions(), {}, false, options,
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    options.enabled = mode == 0;
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    environment_.RunUntilIdle();
    for (size_t i = 0; i < 20 && transport_->Requests().empty(); ++i) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_FALSE(transport_->Requests().empty());
    const auto& request = transport_->Requests().front()->request;
    const bool has_header = std::ranges::any_of(
        request.headers, [](const penumbra::HttpHeader& header) {
          return header.name == "CMCD-Session";
        });
    EXPECT_EQ(has_header, mode == 1);
    EXPECT_EQ(request.url.find("CMCD=") != std::string::npos, mode == 2);
    if (mode == 1) {
      EXPECT_TRUE(std::ranges::any_of(
          request.headers, [live](const penumbra::HttpHeader& header) {
            return header.name == "CMCD-Session" &&
                   header.value.find(live ? ",st=l" : ",st=v") !=
                       std::string::npos;
          }));
    } else if (mode == 2) {
      EXPECT_NE(request.url.find(live ? "%2Cst%3Dl" : "%2Cst%3Dv"),
                std::string::npos);
    }
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }
}

TEST_F(SourceRouterTest, InitialHlsManifestCarriesCmcdHeaders) {
  auto load = OpenManifest(
      HlsMediaPlaylist(), "https://example.test/live/playlist.m3u8", "https",
      {.enabled = true, .query = false, .content_id = "episode-1"});
  ASSERT_FALSE(provider_->Streams().empty());
  const penumbra::ByteStreamRequest& request =
      provider_->Streams().front()->request;
  EXPECT_EQ(request.url, "https://example.test/live/playlist.m3u8");
  EXPECT_EQ(HeaderValue(request, "CMCD-Object"), "ot=m");
  EXPECT_EQ(HeaderValue(request, "CMCD-Request"), "su");
  const std::string session = HeaderValue(request, "CMCD-Session");
  EXPECT_EQ(session.find("cid=\"episode-1\",sf=h,sid=\""), 0U) << session;
  ASSERT_FALSE(transport_->Requests().empty());
  const auto& segment = transport_->Requests().front()->request;
  const auto sid = std::ranges::find_if(segment.headers,
                                        [](const penumbra::HttpHeader& header) {
                                          return header.name == "CMCD-Session";
                                        });
  ASSERT_NE(sid, segment.headers.end());
  EXPECT_NE(sid->value.find(session.substr(
                session.find("sid="), std::string("sid=\"\"").size() + 32)),
            std::string::npos)
      << sid->value;
  CloseManifest(load);
}

TEST_F(SourceRouterTest, TheDashLiveStartDelaySettingPlacesTheJoin) {
  for (const auto& [delay_ms, first_segment] :
       {std::pair<std::int64_t, std::string_view>{-1, "3.m4s"},
        std::pair<std::int64_t, std::string_view>{10000, "1.m4s"}}) {
    SCOPED_TRACE(delay_ms);
    settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
    ASSERT_TRUE(store
                    .Set(settings::Layer::kIntegrator,
                         settings::kDashLiveStartDelayMs, delay_ms)
                    .ok());
    auto load = OpenManifest(LiveMpd(), "https://example.test/live.mpd",
                             "https", {}, store.TakeSnapshot());
    std::vector<std::string> media;
    for (const auto& started : transport_->Requests()) {
      if (started->request.url.ends_with(".m4s")) {
        media.push_back(started->request.url);
      }
    }
    ASSERT_FALSE(media.empty());
    EXPECT_EQ(media.front(),
              absl::StrCat("https://example.test/", first_segment));
    CloseManifest(load);
  }
}

TEST_F(SourceRouterTest, TheDefaultDashUtcTimingUrlSettingSuppliesTheClock) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kDashLiveDefaultUtcTimingUrl,
                       std::string("https://time.example.test/now"))
                  .ok());
  auto load = OpenManifest(LiveMpd(), "https://example.test/live.mpd", "https",
                           {}, store.TakeSnapshot());
  ASSERT_FALSE(load.sink->error.has_value());
  ASSERT_EQ(transport_->Requests().size(), 1U);
  EXPECT_EQ(transport_->Requests().front()->request.url,
            "https://time.example.test/now");
  const std::string time = "1970-01-01T00:00:09Z";
  transport_->Respond(0, 200, {});
  transport_->Chunk(0, std::vector<uint8_t>(time.begin(), time.end()));
  transport_->Complete(0, 200, time.size());
  environment_.RunUntilIdle();

  ASSERT_FALSE(load.sink->error.has_value());
  const auto& requests = transport_->Requests();
  const auto first_media = std::ranges::find_if(
      requests,
      [](const auto& entry) { return entry->request.url.ends_with(".m4s"); });
  ASSERT_NE(first_media, requests.end());
  EXPECT_EQ((*first_media)->request.url, "https://example.test/2.m4s");
  CloseManifest(load);
}

TEST_F(SourceRouterTest,
       InitialDashManifestCarriesCmcdQueryAndSharesTheSession) {
  auto load = OpenManifest(
      LiveMpd(), "https://example.test/live/manifest.mpd?token=abc", "https",
      {.enabled = true, .query = true, .content_id = {}});
  ASSERT_FALSE(provider_->Streams().empty());
  const penumbra::ByteStreamRequest& request =
      provider_->Streams().front()->request;
  EXPECT_TRUE(request.headers.empty());
  EXPECT_EQ(request.url.find("https://example.test/live/manifest.mpd?token=abc&"
                             "CMCD=cid"),
            std::string::npos);
  EXPECT_EQ(request.url.find(
                "https://example.test/live/manifest.mpd?token=abc&CMCD=ot%3Dm%"
                "2Csf%3Dd%2Csid%3D%22"),
            0U)
      << request.url;
  EXPECT_NE(request.url.find("%2Csu"), std::string::npos);
  const std::string session = SessionIdInQuery(request.url);
  ASSERT_EQ(session.size(), 32U);
  EXPECT_FALSE(load.sink->error.has_value());
  ASSERT_FALSE(transport_->Requests().empty());
  for (const auto& started : transport_->Requests()) {
    EXPECT_EQ(SessionIdInQuery(started->request.url), session)
        << started->request.url;
  }
  CloseManifest(load);
}

TEST_F(SourceRouterTest,
       RedirectedDashManifestDropsTheInjectedCmcdBeforeRefresh) {
  provider_.reset();
  const std::string manifest = LiveMpd();
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(manifest.begin(), manifest.end()), true, true, 4096);
  provider_->SetSchemes({"https"});
  provider_->SetFinalUrlTransform([](std::string url) {
    const size_t at = url.find("example.test/");
    return url.replace(at, std::string("example.test/").size(),
                       "cdn.example.test/moved/");
  });
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  auto routed = create("https://example.test/manifest.mpd?token=abc", nullptr,
                       DefaultTextOptions(), {}, false,
                       {.enabled = true, .query = true, .content_id = {}},
                       manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  for (size_t i = 0; i < 20 && transport_->Requests().empty(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  environment_.FastForwardBy(absl::Seconds(1));
  EXPECT_FALSE(sink->error.has_value());
  const auto refresh =
      std::ranges::find_if(transport_->Requests(), [](const auto& started) {
        return started->request.request_class ==
               penumbra::RequestClass::kManifest;
      });
  ASSERT_NE(refresh, transport_->Requests().end());
  const std::string& url = (*refresh)->request.url;
  EXPECT_EQ(url.find("https://cdn.example.test/moved/manifest.mpd?token=abc&"
                     "CMCD=ot%3Dm%2Csf%3Dd%2Csid%3D%22"),
            0U)
      << url;
  EXPECT_EQ(url.find("CMCD="), url.rfind("CMCD="));
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest,
       InitialManifestOmitsCmcdWhenDisabledOrNotAnHttpManifest) {
  struct Case {
    std::string url;
    std::string scheme;
    bool enabled;
  };
  const std::vector<Case> cases = {
      {"https://example.test/playlist.m3u8", "https", false},
      {"https://example.test/playlist", "https", true},
      {"fake://example.test/playlist.m3u8", "fake", true},
      {"file:///tmp/playlist.m3u8", "file", true}};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.url);
    for (const bool query : {false, true}) {
      auto load = OpenManifest(
          HlsMediaPlaylist(), test.url, test.scheme,
          {.enabled = test.enabled, .query = query, .content_id = {}});
      ASSERT_FALSE(provider_->Streams().empty());
      const penumbra::ByteStreamRequest& request =
          provider_->Streams().front()->request;
      EXPECT_TRUE(request.headers.empty());
      EXPECT_EQ(request.url.find("CMCD"), std::string::npos) << request.url;
      CloseManifest(load);
    }
  }
}

TEST_F(SourceRouterTest, InvalidCmcdContentIdFailsTheInitialManifestRequest) {
  auto load = OpenManifest(
      HlsMediaPlaylist(), "https://example.test/playlist.m3u8", "https",
      {.enabled = true, .query = false, .content_id = std::string(65, 'x')});
  EXPECT_TRUE(provider_->Streams().empty());
  EXPECT_TRUE(load.sink->error.has_value());
}

TEST_F(SourceRouterTest, LoadsWrongExtensionTextUrlByPayloadSignature) {
  const std::string text = "1\n00:00:01,000 --> 00:00:02,000\nA subtitle\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(text.begin(), text.end()), true, true, 4096);
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto load = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
  auto track = std::make_shared<TextTrack>(TextTrackKind::kSubtitles, "English",
                                           "en", 4096);
  bool completed = false;
  bool loaded = false;
  ASSERT_TRUE(runner_->PostTask([&] {
    load("fake://example.test/subtitle.bin", 4096,
         [track, &completed, &loaded](absl::StatusOr<std::string> result) {
           completed = true;
           loaded = result.ok() &&
                    LoadTextTrackPayload(*track, *result, "windows-1252", true);
         });
  }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_TRUE(completed);
  ASSERT_TRUE(loaded);
  ASSERT_EQ(track->cues().size(), 1U);
  EXPECT_EQ(track->cues().front().runs.front().text, "A subtitle");
}

TEST_F(SourceRouterTest, LoadsSubRipTextUrlWithTheSrtExtension) {
  const std::string text = "1\n00:00:01,000 --> 00:00:02,000\nA subtitle\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(text.begin(), text.end()), true, true, 4096);
  provider_->SetSchemes({"https"});
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto load = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
  auto track = std::make_shared<TextTrack>(TextTrackKind::kSubtitles, "English",
                                           "en", 4096);
  bool loaded = false;
  ASSERT_TRUE(runner_->PostTask([&] {
    load("https://example.test/subs/en.srt", 4096,
         [track, &loaded](absl::StatusOr<std::string> result) {
           loaded = result.ok() &&
                    LoadTextTrackPayload(*track, *result, "windows-1252", true);
         });
  }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_TRUE(loaded);
  ASSERT_EQ(track->cues().size(), 1U);
  EXPECT_EQ(track->cues().front().runs.front().text, "A subtitle");
}

TEST_F(SourceRouterTest, DiscoversHlsSubtitleRenditionMetadata) {
  std::ifstream input(std::string(LUX_ROUTER_FIXTURE_DIR) +
                      "/apple_multivariant.m3u8");
  const std::string playlist{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  auto parsed = manifest::ParseHlsPlaylist(
      playlist, {.base_uri = "https://media.example.test/master.m3u8",
                 .query_parameters = {},
                 .imported_variables = {},
                 .strict = false,
                 .warning_sink = {}});
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto found = std::ranges::find_if(
      parsed->hls->renditions, [](const manifest::HlsRendition& rendition) {
        return rendition.type == manifest::RenditionType::kSubtitles;
      });
  ASSERT_NE(found, parsed->hls->renditions.end());
  const TextTrackMetadata metadata = MetadataForHlsTextRendition(*found);
  EXPECT_EQ(metadata.kind, TextTrackKind::kSubtitles);
  EXPECT_EQ(metadata.language, "en");
  EXPECT_EQ(metadata.label, "English");
}

TEST_F(SourceRouterTest, DiscoversDashTextAdaptationSetMetadata) {
  constexpr std::string_view mpd =
      "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" "
      "mediaPresentationDuration=\"PT10S\"><Period><AdaptationSet "
      "id=\"text\" contentType=\"text\" mimeType=\"application/mp4\" "
      "lang=\"en\"><Label>English captions</Label><Role "
      "schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"caption\"/>"
      "<Representation id=\"wvtt\" codecs=\"wvtt\"/></AdaptationSet>"
      "</Period></MPD>";
  auto parsed = manifest::ParseDashMpd(mpd);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& switching_set = *parsed->periods.front()->switching_sets.front();
  EXPECT_EQ(switching_set.type, penumbra::StreamType::kText);
  const TextTrackMetadata metadata =
      MetadataForManifestTextTrack(switching_set);
  ASSERT_TRUE(std::holds_alternative<manifest::DashTrackExtension>(
      switching_set.tracks.front()->extension));
  EXPECT_EQ(std::get<manifest::DashTrackExtension>(
                switching_set.tracks.front()->extension)
                .text_codec,
            "wvtt");
  EXPECT_EQ(metadata.kind, TextTrackKind::kCaptions);
  EXPECT_EQ(metadata.language, "en");
  EXPECT_EQ(metadata.label, "English captions");
}

TEST_F(SourceRouterTest, AddsHlsTextRenditionsToPlayerTrackList) {
  const std::string path =
      std::string(LUX_ROUTER_FIXTURE_DIR) + "/apple_multivariant.m3u8";
  std::ifstream input(path, std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::move(bytes), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/master.m3u8", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 1U);
  ASSERT_NE(tracks.item(0), nullptr);
  EXPECT_EQ(tracks.item(0)->kind(), TextTrackKind::kSubtitles);
  EXPECT_EQ(tracks.item(0)->label(), "English");
  EXPECT_EQ(tracks.item(0)->language(), "en");
}

TEST_F(SourceRouterTest, DiscoversSiblingSubtitleFilesWhenEnabled) {
  std::ifstream input(
      std::string(LUX_PROGRESSIVE_FIXTURE_DIR) + "/matroska_multi_codec.mkv",
      std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::move(bytes), true, true, 4096);
  provider_->SetSiblingFileUrls(
      {"file:///media/movie.srt", "file:///media/movie.eng.vtt"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto loader = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  TextTrackRoutingOptions options;
  options.cue_memory_budget_bytes = size_t{1024} * 1024;
  options.max_payload_bytes = 1024;
  options.auto_discover_siblings = true;
  auto routed = create("file:///media/movie.mkv", &tracks, options, {}, false,
                       {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 20 && tracks.length() < 2; ++attempt) {
    environment_.RunUntilIdle();
    provider_->StepAll();
  }
  ASSERT_EQ(tracks.length(), 2U);
  EXPECT_EQ(tracks.item(0)->kind(), TextTrackKind::kSubtitles);
  EXPECT_EQ(tracks.item(1)->kind(), TextTrackKind::kSubtitles);
  EXPECT_EQ(tracks.item(0)->language() + tracks.item(1)->language(), "eng");
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, ShowsTheWebVttTrackOfAWebMFile) {
  std::ifstream input(
      std::string(LUX_PROGRESSIVE_FIXTURE_DIR) + "/webm_webvtt.webm",
      std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  ASSERT_FALSE(bytes.empty());
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::move(bytes), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto loader = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  TextTrackRoutingOptions options;
  options.cue_memory_budget_bytes = size_t{1024} * 1024;
  options.max_payload_bytes = 1024;
  auto routed = create("file:///media/movie.webm", &tracks, options, {}, false,
                       {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  const auto serve = [this] {
    for (size_t attempt = 0; attempt < 20; ++attempt) {
      environment_.RunUntilIdle();
      provider_->StepAll();
    }
  };
  serve();
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_EQ(sink->description->streams.size(), 1U);
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(),
                         id = sink->description->streams[0].info.track_id] {
        source->RequestSamples(0, id, 100);
      }));
  serve();
  ASSERT_EQ(tracks.length(), 1U);
  const auto track = tracks.item(0);
  EXPECT_EQ(track->kind(), TextTrackKind::kSubtitles);
  EXPECT_EQ(track->label(), "webvtt");
  EXPECT_EQ(track->language(), "cat");
  const auto cues = track->cues();
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_DOUBLE_EQ(cues[0].start_time, 0.1);
  EXPECT_DOUBLE_EQ(cues[0].end_time, 0.6);
  EXPECT_EQ(cues[0].alignment, "start");
  EXPECT_DOUBLE_EQ(cues[0].line, 10.0);
  EXPECT_FALSE(cues[0].line_auto);
  ASSERT_EQ(cues[0].runs.size(), 3U);
  EXPECT_EQ(cues[0].runs[0].text, "Italic");
  EXPECT_TRUE(cues[0].runs[0].italic);
  EXPECT_EQ(cues[0].runs[1].text, " & ");
  EXPECT_TRUE(cues[0].runs[2].bold);
  ASSERT_EQ(cues[1].runs.size(), 1U);
  EXPECT_EQ(cues[1].runs[0].text, "Plain\nsecond line");
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, DoesNotDiscoverSiblingFilesWhenDisabled) {
  std::ifstream input(
      std::string(LUX_PROGRESSIVE_FIXTURE_DIR) + "/matroska_multi_codec.mkv",
      std::ios::binary);
  std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(input),
                             std::istreambuf_iterator<char>()};
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::move(bytes), true, true, 4096);
  provider_->SetSiblingFileUrls({"file:///media/movie.srt"});
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto loader = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  TextTrackRoutingOptions options;
  options.cue_memory_budget_bytes = size_t{1024} * 1024;
  options.max_payload_bytes = 1024;
  options.auto_discover_siblings = false;
  auto routed = create("file:///media/movie.mkv", &tracks, options, {}, false,
                       {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 20 && !sink->description.has_value();
       ++attempt) {
    environment_.RunUntilIdle();
    provider_->StepAll();
  }
  EXPECT_EQ(tracks.length(), 0U);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

class MatroskaAssRoutingTest : public SourceRouterTest {
 protected:
  void RouteEvents(const std::vector<std::string>& events) {
    constexpr std::string_view header =
        "[Script Info]\nPlayResX: 640\nPlayResY: 360\n[Events]\n"
        "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
        "Effect, Text\n";
    demux::test::MkvFileSpec spec;
    demux::test::MkvTrackSpec video;
    video.number = 1;
    video.codec = demux::test::MkvTestCodec::kVp9;
    demux::test::MkvTrackSpec subtitle;
    subtitle.number = 2;
    subtitle.codec = demux::test::MkvTestCodec::kAss;
    subtitle.codec_private.assign(header.begin(), header.end());
    spec.tracks = {video, subtitle};
    demux::test::MkvBlockSpec video_block;
    video_block.track = 1;
    video_block.frames = {demux::test::FrameBytes(1, 0, 16)};
    demux::test::MkvClusterSpec cluster;
    cluster.blocks = {video_block};
    int16_t offset = 0;
    for (const std::string& event : events) {
      demux::test::MkvBlockSpec subtitle_block;
      subtitle_block.track = 2;
      subtitle_block.relative_ticks = offset;
      subtitle_block.group = true;
      subtitle_block.duration = 2000;
      subtitle_block.frames.emplace_back(event.begin(), event.end());
      cluster.blocks.push_back(std::move(subtitle_block));
      offset = static_cast<int16_t>(offset + 10);
    }
    spec.clusters = {cluster};
    std::vector<uint8_t> bytes = demux::test::BuildMkv(spec).bytes;
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::move(bytes), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto loader = CreateTextTrackUrlLoader(resolver, runner_, redactor_);
    auto create = CreateSourceResolver(
        resolver, runner_,
        std::static_pointer_cast<penumbra::HttpTransport>(transport_),
        redactor_, loader);
    auto routed =
        create("file:///media/movie.mkv", &tracks_, DefaultTextOptions(), {},
               false, {}, manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    sink_ = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink = sink_] { source->Open(sink); }));
    for (size_t attempt = 0; attempt < 30 && sink_->description == std::nullopt;
         ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_TRUE(sink_->description.has_value());
    ASSERT_EQ(tracks_.length(), 1U);
    track_ = tracks_.item(0);
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get()] { source->RequestSamples(1, 1, 10); }));
    for (size_t attempt = 0;
         attempt < 30 && track_->cues().size() < events.size(); ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
  }

  TextTrackList tracks_;
  std::shared_ptr<TextTrack> track_;
  std::shared_ptr<RecordingSink> sink_;
};

TEST_F(MatroskaAssRoutingTest, RoutesMatroskaSubtitleSamplesIntoTextCues) {
  ASSERT_NO_FATAL_FAILURE(RouteEvents({"0,Default,,0,0,0,,Matroska subtitle"}));
  ASSERT_EQ(track_->kind(), TextTrackKind::kSubtitles);
  ASSERT_EQ(track_->language(), "eng");
  ASSERT_EQ(track_->cues().size(), 1U);
  EXPECT_EQ(track_->cues().front().runs.front().text, "Matroska subtitle");
  EXPECT_FALSE(sink_->error.has_value());
}

TEST_F(MatroskaAssRoutingTest, ReportsOutOfSubsetOverridesOncePerTrack) {
  ASSERT_NO_FATAL_FAILURE(RouteEvents({"0,0,Default,,0,0,0,,{\\k50}Karaoke one",
                                       "1,0,Default,,0,0,0,,{\\k20}Sing two"}));
  ASSERT_EQ(track_->cues().size(), 2U);
  EXPECT_EQ(track_->cues().front().runs.front().text, "Karaoke one");
  ASSERT_TRUE(sink_->error.has_value());
  EXPECT_EQ(sink_->error->code, base::ErrorCode::kTextFeatureUnsupported);
  EXPECT_EQ(sink_->error->severity, base::ErrorSeverity::kDegraded);
  EXPECT_EQ(sink_->error->context.at("format"), "ass");
  EXPECT_EQ(sink_->error_count, 1);
}

TEST_F(SourceRouterTest, ExposesInBandCeaCaptionsAsCaptionTracks) {
  demux::test::SyntheticSpec spec;
  spec.frames = 10;
  spec.audio = false;
  spec.captions = true;
  spec.caption_data = {0xFC, 0x14, 0x20, 0xFC, 0x14, 0x20, 0xFC, 0x48, 0x49,
                       0xFC, 0x14, 0x2F, 0xFC, 0x14, 0x2F, 0xFF, 0x06, 0x29,
                       0xFE, 0x41, 0x90, 0xFE, 0x12, 0xC5, 0xFE, 0x91, 0x9C,
                       0xFE, 0x40, 0x03, 0xFE, 0x42, 0x00};
  const demux::test::Synthetic synthetic = demux::test::BuildSynthetic(spec);
  const std::vector<uint8_t> bytes = demux::test::Flatten(synthetic.packets);
  provider_ = std::make_shared<source::test::FakeStreamProvider>(bytes, true,
                                                                 true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/captions.ts", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 30 && !sink->description.has_value();
       ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
  for (size_t attempt = 0; attempt < 30 && tracks.length() == 0; ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_EQ(tracks.length(), 2U);
  std::map<std::string, std::shared_ptr<TextTrack>> captions;
  for (size_t index = 0; index < tracks.length(); ++index) {
    const std::shared_ptr<TextTrack> track = tracks.item(index);
    ASSERT_EQ(track->kind(), TextTrackKind::kCaptions);
    EXPECT_TRUE(track->language().empty());
    captions.emplace(track->label(), track);
  }
  ASSERT_TRUE(captions.contains("CC1"));
  ASSERT_TRUE(captions.contains("SERVICE1"));
  ASSERT_FALSE(captions.at("CC1")->cues().empty());
  EXPECT_EQ(captions.at("CC1")->cues().front().runs.front().text, "HI");
  const auto digital_cues = captions.at("SERVICE1")->cues();
  ASSERT_FALSE(digital_cues.empty());
  ASSERT_EQ(digital_cues.front().runs.size(), 2U);
  EXPECT_EQ(digital_cues.front().runs.front().text, "A");
  const auto& run = digital_cues.front().runs[1];
  EXPECT_EQ(run.text, "B");
  EXPECT_TRUE(run.italic);
  EXPECT_TRUE(run.underline);
  EXPECT_TRUE(run.has_foreground_color);
  EXPECT_EQ(run.foreground_argb, 0x8055FF00U);
  const auto caption_track = captions.at("SERVICE1");
  caption_track->set_mode(TextTrackMode::kShowing);
  caption_track->Update(digital_cues.back().start_time);
  ASSERT_FALSE(caption_track->active_cues().empty());
  bool reentered_close = false;
  auto subscription = caption_track->AddCueChangeListener([&] {
    reentered_close = true;
    routed->Close();
  });
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
  EXPECT_TRUE(reentered_close);
  EXPECT_TRUE(caption_track->active_cues().empty());
  EXPECT_TRUE(caption_track->cues().empty());
}

TEST_F(SourceRouterTest, ForwardsInBandId3TagsWithTheirStreamTime) {
  demux::test::SyntheticSpec spec;
  spec.frames = 30;
  spec.audio = false;
  spec.id3 = true;
  const demux::test::Synthetic synthetic = demux::test::BuildSynthetic(spec);
  const std::vector<uint8_t> bytes = demux::test::Flatten(synthetic.packets);
  provider_ = std::make_shared<source::test::FakeStreamProvider>(bytes, true,
                                                                 true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  auto received = std::make_shared<std::vector<TimedMetadata>>();
  TextTrackRoutingOptions options = DefaultTextOptions();
  options.timed_metadata = [received](TimedMetadata metadata) {
    received->push_back(std::move(metadata));
  };
  TextTrackList tracks;
  auto routed = create("fake://example.test/tagged.ts", &tracks, options, {},
                       false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 30 && !sink->description.has_value();
       ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
  for (size_t attempt = 0; attempt < 30 && received->size() < 2; ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_EQ(received->size(), 2U);
  EXPECT_EQ(tracks.length(), 0U);
  for (const TimedMetadata& metadata : *received) {
    EXPECT_EQ(metadata.kind, TimedMetadataKind::kId3);
    EXPECT_TRUE(metadata.scheme.empty());
    EXPECT_TRUE(std::isnan(metadata.duration));
    ASSERT_EQ(metadata.payload.size(), 30U);
    EXPECT_EQ(metadata.payload[0], 'I');
    EXPECT_EQ(metadata.payload[1], 'D');
    EXPECT_EQ(metadata.payload[2], '3');
  }
  EXPECT_DOUBLE_EQ((*received)[0].start_time, 0.0);
  EXPECT_DOUBLE_EQ((*received)[1].start_time, 1.0);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, ForwardsEmsgEventsWithTheirSchemeAndTiming) {
  demux::test::TrackSpec audio;
  audio.id = 1;
  audio.timescale = 44100;
  audio.codec = demux::test::TestCodec::kAac;
  for (size_t index = 0; index < 12; ++index) {
    demux::test::SampleSpec sample;
    sample.size = 80 + static_cast<uint32_t>(index);
    sample.duration = 1024;
    audio.samples.push_back(sample);
  }
  demux::test::FragmentedSpec spec;
  spec.tracks = {audio};
  spec.boxes_before_fragment[1] = demux::test::EmsgV1(
      "urn:example:ads", "7", 1000, 5000, 2000, 99, {1, 2, 3, 4});
  const std::vector<uint8_t> bytes = demux::test::BuildFragmented(spec).bytes;
  provider_ = std::make_shared<source::test::FakeStreamProvider>(bytes, true,
                                                                 true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  auto received = std::make_shared<std::vector<TimedMetadata>>();
  TextTrackRoutingOptions options = DefaultTextOptions();
  options.timed_metadata = [received](TimedMetadata metadata) {
    received->push_back(std::move(metadata));
  };
  auto routed = create("fake://example.test/events.mp4", nullptr, options, {},
                       false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t attempt = 0; attempt < 30 && !sink->description.has_value();
       ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 1, 100); }));
  for (size_t attempt = 0; attempt < 30 && received->empty(); ++attempt) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_EQ(received->size(), 1U);
  const TimedMetadata& event = received->front();
  EXPECT_EQ(event.kind, TimedMetadataKind::kEmsg);
  EXPECT_EQ(event.scheme, "urn:example:ads");
  EXPECT_EQ(event.value, "7");
  EXPECT_EQ(event.id, 99U);
  EXPECT_DOUBLE_EQ(event.start_time, 5.0);
  EXPECT_DOUBLE_EQ(event.duration, 2.0);
  EXPECT_EQ(event.payload, (std::vector<uint8_t>{1, 2, 3, 4}));
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, PreviousSourceCaptionDoesNotBlockNewDefault) {
  demux::test::SyntheticSpec spec;
  spec.frames = 10;
  spec.audio = false;
  spec.captions = true;
  spec.caption_data = {0xFC, 0x14, 0x20, 0xFC, 0x48, 0x49, 0xFC, 0x14, 0x2F};
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      demux::test::Flatten(demux::test::BuildSynthetic(spec).packets), true,
      true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  TextTrackList tracks;
  const auto app_track = std::make_shared<TextTrack>(
      TextTrackKind::kSubtitles, "App subtitles", "en", 4096);
  tracks.Add(app_track);
  std::shared_ptr<TextTrack> previous;
  for (const bool enabled : {false, true}) {
    TextTrackRoutingOptions options = DefaultTextOptions();
    options.cea_selection = std::make_shared<CeaCaptionSelection>(tracks);
    options.cea_selection->SetPreferences(1, true, enabled);
    auto routed = create(enabled ? "fake://example.test/second.ts"
                                 : "fake://example.test/first.ts",
                         &tracks, options, {}, false, {},
                         manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
    for (int attempt = 0; attempt < 30 && !sink->description; ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_TRUE(
        runner_->PostTask([&] { routed->RequestSamples(1, 0x101, 100); }));
    for (int attempt = 0; attempt < 30 && tracks.length() < 2; ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_EQ(tracks.length(), 2U);
    ASSERT_EQ(tracks.item(0), app_track);
    auto caption = tracks.item(1);
    EXPECT_EQ(caption->label(), "CC1");
    ASSERT_FALSE(caption->cues().empty());
    if (enabled) {
      EXPECT_NE(caption, previous);
      EXPECT_EQ(caption->mode(), TextTrackMode::kShowing);
    } else {
      EXPECT_EQ(caption->mode(), TextTrackMode::kDisabled);
      caption->set_mode(TextTrackMode::kShowing);
      previous = caption;
    }
    ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
    environment_.RunUntilIdle();
    EXPECT_EQ(tracks.length(), 1U);
    EXPECT_EQ(tracks.item(0), app_track);
    EXPECT_TRUE(caption->cues().empty());
  }
}

class HlsSubtitleClockTest : public SourceRouterTest {
 protected:
  static std::string Vtt(const std::string& start, const std::string& end,
                         const std::string& text) {
    return "WEBVTT\nX-TIMESTAMP-MAP=MPEGTS:900000,LOCAL:00:00:00.000\n\n" +
           start + " --> " + end + "\n" + text + "\n";
  }

  static std::string MediaPlaylist(const std::string& prefix,
                                   const std::string& suffix, int segments,
                                   bool ended) {
    std::string playlist =
        "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n";
    for (int index = 0; index < segments; ++index) {
      playlist += "#EXTINF:2,\n";
      playlist += prefix;
      playlist += std::to_string(index);
      playlist += suffix;
      playlist += "\n";
    }
    return ended ? playlist + "#EXT-X-ENDLIST\n" : playlist;
  }

  void Publish(int segments, bool ended) {
    const std::string video = MediaPlaylist("v", ".ts", segments, ended);
    bodies_["https://media.test/video.m3u8"] = {video.begin(), video.end()};
    texts_["fake://example.test/subs.m3u8"] =
        MediaPlaylist("s", ".vtt", segments, ended);
  }

  void Open() {
    const std::string master =
        "#EXTM3U\n#EXT-X-VERSION:3\n"
        "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"English\","
        "LANGUAGE=\"en\",URI=\"subs.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=200000,RESOLUTION=160x90,"
        "CODECS=\"avc1.42c00d\",SUBTITLES=\"subs\"\n"
        "https://media.test/video.m3u8\n";
    for (uint64_t index = 0; index < 4; ++index) {
      demux::test::SyntheticSpec spec;
      spec.start += index * 180000;
      spec.audio = false;
      bodies_["https://media.test/v" + std::to_string(index) + ".ts"] =
          demux::test::Flatten(demux::test::BuildSynthetic(spec).packets);
    }
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    const TextTrackUrlLoader loader = [this](
                                          const std::string& url, size_t,
                                          const TextPayloadCallback& callback) {
      requests_.push_back(url);
      const auto found = texts_.find(url);
      if (found == texts_.end()) {
        callback(absl::NotFoundError("no such text resource"));
        return;
      }
      callback(found->second);
    };
    auto create =
        CreateSourceResolver(resolver, runner_, transport_, redactor_, loader);
    routed_ = create("fake://example.test/master.m3u8", &tracks_,
                     DefaultTextOptions(), {}, false, {},
                     manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed_, nullptr);
    ASSERT_TRUE(runner_->PostTask([this] { routed_->Open(sink_); }));
  }

  void Serve() {
    for (int attempt = 0; attempt < 30; ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
      while (served_ < transport_->Requests().size()) {
        const auto& request = transport_->Requests().at(served_);
        const auto body = bodies_.find(request->request.url);
        if (!request->cancelled) {
          ASSERT_NE(body, bodies_.end()) << request->request.url;
          transport_->Respond(served_, 200, {});
          transport_->Chunk(served_, body->second);
          transport_->Complete(served_, 200, body->second.size());
        }
        ++served_;
        environment_.RunUntilIdle();
      }
    }
  }

  void PlayFromStart() {
    ASSERT_TRUE(runner_->PostTask([this] {
      routed_->Seek(1, penumbra::MediaTime::Zero());
      routed_->RequestSamples(1, 1, 4);
    }));
    ASSERT_NO_FATAL_FAILURE(Serve());
    environment_.FastForwardBy(absl::Milliseconds(500));
    ASSERT_NO_FATAL_FAILURE(Serve());
  }

  void Advance(absl::Duration delta) {
    environment_.FastForwardBy(delta);
    ASSERT_NO_FATAL_FAILURE(Serve());
  }

  std::vector<std::pair<double, std::string>> Cues() const {
    std::vector<std::pair<double, std::string>> cues;
    for (const TextCue& cue : tracks_.item(0)->cues()) {
      cues.emplace_back(cue.start_time, cue.runs.front().text);
    }
    return cues;
  }

  size_t Loads(const std::string& name) const {
    return static_cast<size_t>(
        std::ranges::count(requests_, "fake://example.test/" + name));
  }

  void Close() {
    ASSERT_TRUE(runner_->PostTask([this] { routed_->Close(); }));
    environment_.RunUntilIdle();
  }

  std::map<std::string, std::vector<uint8_t>> bodies_;
  std::map<std::string, std::string> texts_;
  std::vector<std::string> requests_;
  std::shared_ptr<RecordingSink> sink_ = std::make_shared<RecordingSink>();
  std::unique_ptr<pipeline::SampleSource> routed_;
  TextTrackList tracks_;
  size_t served_ = 0;
};

TEST_F(HlsSubtitleClockTest, PlacesMappedCuesOnTheRebasedMediaClock) {
  Publish(2, true);
  texts_["fake://example.test/s0.vtt"] =
      Vtt("00:00:00.500", "00:00:01.500", "one");
  texts_["fake://example.test/s1.vtt"] =
      Vtt("00:00:02.500", "00:00:03.500", "two");
  Open();
  ASSERT_NO_FATAL_FAILURE(Serve());
  ASSERT_EQ(tracks_.length(), 1U);
  tracks_.item(0)->set_mode(TextTrackMode::kShowing);
  ASSERT_NO_FATAL_FAILURE(PlayFromStart());

  ASSERT_EQ(Cues().size(), 2U);
  EXPECT_NEAR(Cues()[0].first, 0.5, 0.001);
  EXPECT_NEAR(Cues()[1].first, 2.5, 0.001);
  Advance(absl::Seconds(10));
  EXPECT_EQ(Loads("subs.m3u8"), 1U);
  EXPECT_FALSE(sink_->error.has_value());
  Close();
}

TEST_F(HlsSubtitleClockTest, ReloadsALivePlaylistUntilItEnds) {
  Publish(2, false);
  texts_["fake://example.test/s0.vtt"] =
      Vtt("00:00:00.500", "00:00:01.500", "one");
  texts_["fake://example.test/s1.vtt"] =
      Vtt("00:00:02.500", "00:00:03.500", "two");
  texts_["fake://example.test/s2.vtt"] =
      Vtt("00:00:04.500", "00:00:05.500", "three");
  Open();
  ASSERT_NO_FATAL_FAILURE(Serve());
  ASSERT_EQ(tracks_.length(), 1U);
  tracks_.item(0)->set_mode(TextTrackMode::kShowing);
  ASSERT_NO_FATAL_FAILURE(PlayFromStart());
  ASSERT_EQ(Cues().size(), 2U);
  EXPECT_NEAR(Cues()[0].first, 0.5, 0.001);

  Publish(3, false);
  Advance(absl::Seconds(2));
  ASSERT_EQ(Cues().size(), 3U);
  EXPECT_NEAR(Cues()[2].first, 4.5, 0.001);
  EXPECT_EQ(Cues()[2].second, "three");
  EXPECT_EQ(Loads("s0.vtt"), 1U);
  EXPECT_EQ(Loads("s1.vtt"), 1U);
  EXPECT_EQ(Loads("s2.vtt"), 1U);

  Publish(3, true);
  Advance(absl::Seconds(2));
  const size_t reloads = Loads("subs.m3u8");
  Advance(absl::Seconds(30));
  EXPECT_EQ(Loads("subs.m3u8"), reloads);
  EXPECT_FALSE(sink_->error.has_value());
  Close();
}

TEST_F(HlsSubtitleClockTest, FollowsTheClockAcrossADiscontinuity) {
  const std::string head =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n";
  const std::string video = head +
                            "#EXTINF:2,\nv0.ts\n#EXTINF:2,\nv1.ts\n"
                            "#EXT-X-DISCONTINUITY\n"
                            "#EXTINF:2,\nv2.ts\n#EXTINF:2,\nv3.ts\n"
                            "#EXT-X-ENDLIST\n";
  bodies_["https://media.test/video.m3u8"] = {video.begin(), video.end()};
  texts_["fake://example.test/subs.m3u8"] =
      head +
      "#EXTINF:2,\ns0.vtt\n#EXTINF:2,\ns1.vtt\n#EXT-X-DISCONTINUITY\n"
      "#EXTINF:2,\ns2.vtt\n#EXT-X-ENDLIST\n";
  texts_["fake://example.test/s0.vtt"] =
      Vtt("00:00:00.500", "00:00:01.500", "one");
  texts_["fake://example.test/s1.vtt"] =
      Vtt("00:00:02.500", "00:00:03.500", "two");
  texts_["fake://example.test/s2.vtt"] =
      "WEBVTT\nX-TIMESTAMP-MAP=MPEGTS:9000000,LOCAL:00:00:00.000\n\n"
      "00:00:00.500 --> 00:00:01.500\nthree\n";
  Open();
  for (uint64_t index = 2; index < 4; ++index) {
    demux::test::SyntheticSpec spec;
    spec.start = 9000000 + ((index - 2) * 180000);
    spec.audio = false;
    bodies_["https://media.test/v" + std::to_string(index) + ".ts"] =
        demux::test::Flatten(demux::test::BuildSynthetic(spec).packets);
  }
  ASSERT_NO_FATAL_FAILURE(Serve());
  ASSERT_EQ(tracks_.length(), 1U);
  tracks_.item(0)->set_mode(TextTrackMode::kShowing);
  ASSERT_NO_FATAL_FAILURE(PlayFromStart());
  ASSERT_TRUE(runner_->PostTask([this] {
    routed_->Seek(2, penumbra::MediaTime::FromMilliseconds(4500));
    routed_->RequestSamples(2, 1, 4);
  }));
  ASSERT_NO_FATAL_FAILURE(Serve());
  Advance(absl::Seconds(1));

  ASSERT_EQ(Cues().size(), 3U);
  EXPECT_NEAR(Cues()[0].first, 0.5, 0.001);
  EXPECT_NEAR(Cues()[1].first, 2.5, 0.001);
  EXPECT_NEAR(Cues()[2].first, 4.5, 0.001);
  EXPECT_EQ(Cues()[2].second, "three");
  EXPECT_FALSE(sink_->error.has_value());
  Close();
}

class HlsCaptionSwitchTest : public SourceRouterTest,
                             public ::testing::WithParamInterface<bool> {};

TEST_P(HlsCaptionSwitchTest, CaptionTrackSurvivesVideoPidChange) {
  const bool declared = GetParam();
  const std::string caption_group = declared ? ",CLOSED-CAPTIONS=\"cc\"" : "";
  const std::string caption_rendition =
      declared
          ? "#EXT-X-MEDIA:TYPE=CLOSED-CAPTIONS,GROUP-ID=\"cc\","
            "NAME=\"English captions\",LANGUAGE=\"en\",INSTREAM-ID=\"CC1\"\n"
          : "";
  const std::string master =
      "#EXTM3U\n#EXT-X-VERSION:3\n" + caption_rendition +
      "#EXT-X-STREAM-INF:BANDWIDTH=200000,RESOLUTION=160x90,"
      "CODECS=\"avc1.42c00d\"" +
      caption_group +
      "\nhttps://media.test/low.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=400000,RESOLUTION=320x180,"
      "CODECS=\"avc1.42c00d\"" +
      caption_group + "\nhttps://media.test/high.m3u8\n";
  std::map<std::string, std::vector<uint8_t>> bodies;
  for (const bool high : {false, true}) {
    const std::string url =
        high ? "https://media.test/high" : "https://media.test/low";
    std::string playlist =
        "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
        "#EXT-X-PLAYLIST-TYPE:VOD\n";
    for (uint64_t index = 0; index < 4; ++index) {
      const std::string segment = url + "_" + std::to_string(index) + ".ts";
      playlist += "#EXTINF:2,\n" + segment + "\n";
      demux::test::SyntheticSpec spec;
      spec.start += index * 180000;
      spec.audio = false;
      spec.captions = true;
      spec.video_pid = high ? 0x201 : 0x101;
      spec.caption_data = {0xFC,
                           0x14,
                           0x20,
                           0xFC,
                           high ? uint8_t{0x48} : uint8_t{0x4C},
                           high ? uint8_t{0x49} : uint8_t{0x4F},
                           0xFC,
                           0x14,
                           0x2F};
      bodies.emplace(segment, demux::test::Flatten(
                                  demux::test::BuildSynthetic(spec).packets));
    }
    playlist += "#EXT-X-ENDLIST\n";
    bodies[url + ".m3u8"] = {playlist.begin(), playlist.end()};
  }
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  TextTrackList tracks;
  TextTrackRoutingOptions options = DefaultTextOptions();
  options.cea_selection = std::make_shared<CeaCaptionSelection>(tracks);
  options.cea_selection->SetPreferences(1, true, true);
  auto routed = create("fake://example.test/master.m3u8", &tracks, options, {},
                       false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  size_t served = 0;
  const auto serve = [&] {
    for (int attempt = 0; attempt < 30; ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
      while (served < transport_->Requests().size()) {
        const auto& url = transport_->Requests().at(served)->request.url;
        const auto body = bodies.find(url);
        ASSERT_NE(body, bodies.end()) << url;
        transport_->Respond(served, 200, {});
        transport_->Chunk(served, body->second);
        transport_->Complete(served, 200, body->second.size());
        ++served;
        environment_.RunUntilIdle();
      }
    }
  };
  ASSERT_NO_FATAL_FAILURE(serve());
  ASSERT_TRUE(sink->description.has_value());
  const auto& variants = sink->description->video_tracks;
  const auto high =
      std::ranges::find(variants, 180, &player::VideoTrack::height);
  const auto low = std::ranges::find(variants, 90, &player::VideoTrack::height);
  ASSERT_NE(high, variants.end());
  ASSERT_NE(low, variants.end());
  const std::string high_id = high->id;
  const std::string low_id = low->id;
  ASSERT_TRUE(runner_->PostTask([&] {
    EXPECT_TRUE(routed->SelectVideoTrack(low_id));
    routed->Seek(1, penumbra::MediaTime::Zero());
    routed->RequestSamples(1, 1, 4);
  }));
  ASSERT_NO_FATAL_FAILURE(serve());
  ASSERT_EQ(tracks.length(), 1U);
  const auto caption = tracks.item(0);
  EXPECT_EQ(caption->label(), declared ? "English captions" : "CC1");
  ASSERT_EQ(caption->mode(), TextTrackMode::kShowing);
  ASSERT_FALSE(caption->cues().empty());
  EXPECT_EQ(caption->cues().front().runs.front().text, "LO");
  ASSERT_TRUE(runner_->PostTask([&] {
    EXPECT_TRUE(routed->SelectVideoTrack(high_id));
    EXPECT_TRUE(routed->RestartTrack(
        1, 1,
        {.earliest = penumbra::MediaTime::FromMilliseconds(2000),
         .latest = penumbra::MediaTime::FromMilliseconds(4000)}));
    routed->RequestSamples(1, 1, 4);
  }));
  ASSERT_NO_FATAL_FAILURE(serve());
  ASSERT_EQ(tracks.length(), 1U);
  EXPECT_EQ(tracks.item(0), caption);
  EXPECT_EQ(caption->mode(), TextTrackMode::kShowing);
  const auto cues = caption->cues();
  const auto switched = std::ranges::find_if(
      cues, [](const TextCue& cue) { return cue.runs.front().text == "HI"; });
  ASSERT_NE(switched, cues.end());
  caption->Update(switched->start_time);
  ASSERT_EQ(caption->ActiveCueCount(), 1U);
  EXPECT_EQ(caption->ActiveCueAt(0)->runs.front().text, "HI");
}

INSTANTIATE_TEST_SUITE_P(CaptionDeclaration, HlsCaptionSwitchTest,
                         ::testing::Bool(),
                         [](const ::testing::TestParamInfo<bool>& info) {
                           return info.param ? "Declared" : "Undeclared";
                         });

TEST_F(SourceRouterTest, DefaultCaptionSelectionFollowsTheCeaSettings) {
  struct Case {
    uint8_t channel;
    bool prefer_708;
    bool show;
    TextTrackMode cc;
    TextTrackMode service;
  };
  const std::array<Case, 6> cases = {{
      {.channel = 1,
       .prefer_708 = true,
       .show = false,
       .cc = TextTrackMode::kDisabled,
       .service = TextTrackMode::kDisabled},
      {.channel = 1,
       .prefer_708 = true,
       .show = true,
       .cc = TextTrackMode::kDisabled,
       .service = TextTrackMode::kShowing},
      {.channel = 1,
       .prefer_708 = false,
       .show = true,
       .cc = TextTrackMode::kShowing,
       .service = TextTrackMode::kDisabled},
      {.channel = 2,
       .prefer_708 = true,
       .show = true,
       .cc = TextTrackMode::kDisabled,
       .service = TextTrackMode::kShowing},
      {.channel = 3,
       .prefer_708 = true,
       .show = true,
       .cc = TextTrackMode::kDisabled,
       .service = TextTrackMode::kDisabled},
      {.channel = 4,
       .prefer_708 = false,
       .show = true,
       .cc = TextTrackMode::kDisabled,
       .service = TextTrackMode::kDisabled},
  }};

  for (const Case& item : cases) {
    SCOPED_TRACE(testing::Message()
                 << "channel " << int{item.channel} << " prefer708 "
                 << item.prefer_708 << " show " << item.show);
    demux::test::SyntheticSpec spec;
    spec.frames = 10;
    spec.audio = false;
    spec.captions = true;
    spec.caption_data = {0xFC, 0x14, 0x20, 0xFC, 0x14, 0x20, 0xFC, 0x48, 0x49,
                         0xFC, 0x14, 0x2F, 0xFC, 0x14, 0x2F, 0xFF, 0x06, 0x29,
                         0xFE, 0x41, 0x90, 0xFE, 0x12, 0xC5, 0xFE, 0x91, 0x9C,
                         0xFE, 0x40, 0x03, 0xFE, 0x42, 0x00};
    const demux::test::Synthetic synthetic = demux::test::BuildSynthetic(spec);
    provider_ = std::make_shared<source::test::FakeStreamProvider>(
        demux::test::Flatten(synthetic.packets), true, true, 4096);
    transport_ = std::make_shared<source::test::FakeHttpTransport>();
    auto registry = std::make_shared<source::SchemeRegistry>();
    ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
    auto resolver =
        std::make_shared<source::SourceResolver>(registry, redactor_);
    auto create = CreateSourceResolver(
        resolver, runner_,
        std::static_pointer_cast<penumbra::HttpTransport>(transport_),
        redactor_);
    TextTrackRoutingOptions options = DefaultTextOptions();
    TextTrackList tracks;
    options.cea_selection = std::make_shared<CeaCaptionSelection>(tracks);
    options.cea_selection->SetPreferences(item.channel, item.prefer_708,
                                          item.show);
    auto routed = create("fake://example.test/captions.ts", &tracks, options,
                         {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
    ASSERT_NE(routed, nullptr);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get(), sink] { source->Open(sink); }));
    for (size_t attempt = 0; attempt < 30 && !sink->description.has_value();
         ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
    for (size_t attempt = 0; attempt < 30 && tracks.length() < 2; ++attempt) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
    ASSERT_EQ(tracks.length(), 2U);
    for (size_t index = 0; index < tracks.length(); ++index) {
      const std::shared_ptr<TextTrack> track = tracks.item(index);
      EXPECT_EQ(track->mode(), track->label() == "CC1" ? item.cc : item.service)
          << track->label();
    }
    ASSERT_TRUE(
        runner_->PostTask([source = routed.get()] { source->Close(); }));
    environment_.RunUntilIdle();
    EXPECT_EQ(tracks.length(), 0U);
  }
}

TEST_F(SourceRouterTest, ReordersCaptionMetadataIntoPresentationOrder) {
  demux::test::TsWriter writer;
  std::vector<demux::test::Bytes> packets;
  const auto append = [&](const std::vector<demux::test::Bytes>& items) {
    packets.insert(packets.end(), items.begin(), items.end());
  };
  append(writer.Pat({{1, 0x100}}));
  append(writer.Pmt(0x100, 1, 0x101, {{0x1B, 0x101, {}}}));
  const std::vector<uint64_t> offsets = {7200,  14400, 10800, 18000,
                                         21600, 25200, 28800, 32400};
  for (size_t i = 0; i < offsets.size(); ++i) {
    demux::test::Bytes sei;
    if (i < 3) {
      sei = demux::test::H264CaptionSei(
          {0xFF, 0x02, 0x21, 0xFE, static_cast<uint8_t>('A' + i), 0x00});
    }
    demux::test::PesOptions options;
    options.dts = 900000 + (i * 3600);
    options.pts = 900000 + offsets[i];
    options.random_access = i == 0;
    if (i == 0) {
      options.pcr = 900000 * 300;
    }
    append(writer.Pes(0x101, demux::test::H264AccessUnit(i == 0, 1500, sei),
                      options));
  }
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      demux::test::Flatten(packets), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/captions.ts", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t i = 0; i < 30 && !sink->description.has_value(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
  for (size_t i = 0; i < 30; ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_EQ(tracks.length(), 1U);
  const auto cues = tracks.item(0)->cues();
  ASSERT_EQ(cues.size(), 3U);
  EXPECT_EQ(cues[0].runs[0].text, "A");
  EXPECT_EQ(cues[1].runs[0].text, "AC");
  EXPECT_EQ(cues[2].runs[0].text, "ACB");
  EXPECT_LT(cues[0].start_time, cues[1].start_time);
  EXPECT_LT(cues[1].start_time, cues[2].start_time);
  EXPECT_DOUBLE_EQ(cues[0].end_time, cues[1].start_time);
  EXPECT_DOUBLE_EQ(cues[1].end_time, cues[2].start_time);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, CueListenerCanCloseSourceDuringCaptionUpdate) {
  demux::test::SyntheticSpec spec;
  spec.frames = 10;
  spec.audio = false;
  spec.captions = true;
  spec.caption_data = {0xFF, 0x02, 0x22, 0xFE, 0x41, 0x42};
  const auto synthetic = demux::test::BuildSynthetic(spec);
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      demux::test::Flatten(synthetic.packets), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/captions.ts", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  bool closed = false;
  std::shared_ptr<TextTrack> track;
  Subscription cue_subscription;
  auto list_subscription = tracks.AddChangeListener([&] {
    if (tracks.length() == 0 || cue_subscription.active()) {
      return;
    }
    track = tracks.item(0);
    track->set_mode(TextTrackMode::kShowing);
    track->Update(100.0);
    cue_subscription = track->AddCueChangeListener([&] {
      if (!closed) {
        closed = true;
        routed->Close();
      }
    });
  });
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t i = 0; i < 30 && !closed && !sink->description.has_value(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  if (!closed) {
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_TRUE(runner_->PostTask(
        [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
    for (size_t i = 0; i < 30 && !closed; ++i) {
      provider_->StepAll();
      environment_.RunUntilIdle();
    }
  }
  ASSERT_TRUE(closed);
  EXPECT_EQ(tracks.length(), 0U);
  ASSERT_NE(track, nullptr);
  EXPECT_TRUE(track->cues().empty());
}

TEST_F(SourceRouterTest, TrackListenerCanSeekWhenCaptionTrackIsAdded) {
  demux::test::SyntheticSpec spec;
  spec.frames = 10;
  spec.audio = false;
  spec.captions = true;
  spec.caption_data = {0xFF, 0x02, 0x22, 0xFE, 0x41, 0x42};
  const auto synthetic = demux::test::BuildSynthetic(spec);
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      demux::test::Flatten(synthetic.packets), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  TextTrackRoutingOptions options = DefaultTextOptions();
  options.cea_selection = std::make_shared<CeaCaptionSelection>(tracks);
  options.cea_selection->SetPreferences(1, true, true);
  auto routed = create("fake://example.test/captions.ts", &tracks, options, {},
                       false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  bool sought = false;
  auto subscription = tracks.AddChangeListener([&] {
    if (!sought && tracks.length() != 0) {
      sought = true;
      routed->Seek(2, penumbra::MediaTime::Zero());
    }
  });
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t i = 0; i < 30 && !sink->description.has_value(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
  for (size_t i = 0; i < 30 && !sought; ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sought);
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(2, 0x101, 100); }));
  for (size_t i = 0; i < 30; ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_EQ(tracks.length(), 1U);
  EXPECT_FALSE(tracks.item(0)->cues().empty());
  EXPECT_EQ(tracks.item(0)->mode(), TextTrackMode::kShowing);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, CueListenerCanSeekDuringCaptionUpdate) {
  demux::test::TsWriter writer;
  std::vector<demux::test::Bytes> packets;
  const auto append = [&](const std::vector<demux::test::Bytes>& items) {
    packets.insert(packets.end(), items.begin(), items.end());
  };
  append(writer.Pat({{1, 0x100}}));
  append(writer.Pmt(0x100, 1, 0x101, {{0x1B, 0x101, {}}}));
  for (size_t i = 0; i < 10; ++i) {
    demux::test::Bytes sei;
    if (i == 5) {
      sei = demux::test::H264CaptionSei({0xFF, 0x02, 0x22, 0xFE, 0x41, 0x42});
    }
    demux::test::PesOptions options;
    options.dts = 900000 + (i * 3600);
    options.pts = 907200 + (i * 3600);
    options.random_access = i == 0;
    if (i == 0) {
      options.pcr = 900000 * 300;
    }
    append(writer.Pes(0x101, demux::test::H264AccessUnit(i == 0, 1500, sei),
                      options));
  }
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      demux::test::Flatten(packets), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/captions.ts", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  bool sought = false;
  Subscription cue_subscription;
  auto list_subscription = tracks.AddChangeListener([&] {
    if (tracks.length() == 0 || cue_subscription.active()) {
      return;
    }
    const auto track = tracks.item(0);
    track->set_mode(TextTrackMode::kShowing);
    track->Update(100.0);
    cue_subscription = track->AddCueChangeListener([&] {
      if (!sought) {
        sought = true;
        routed->Seek(2, penumbra::MediaTime::FromMicroseconds(10000000));
      }
    });
  });
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  for (size_t i = 0; i < 30 && !sink->description.has_value(); ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sink->description.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [source = routed.get()] { source->RequestSamples(1, 0x101, 100); }));
  for (size_t i = 0; i < 30 && !sought; ++i) {
    provider_->StepAll();
    environment_.RunUntilIdle();
  }
  ASSERT_TRUE(sought);
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_EQ(tracks.length(), 1U);
  EXPECT_TRUE(tracks.item(0)->cues().empty());
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, LoadsHlsTextRenditionCues) {
  const std::string master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"English\","
      "LANGUAGE=\"en\",URI=\"subs/en.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"Empty URI\","
      "URI=\"\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,SUBTITLES=\"subs\"\nvideo.m3u8\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
  provider_->SetFinalUrlTransform([](const std::string&) {
    return "fake://edge.test/redirected/master.m3u8";
  });
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  const TextTrackUrlLoader loader = [](const std::string& url, size_t,
                                       const TextPayloadCallback& callback) {
    if (url == "fake://edge.test/redirected/subs/en.m3u8") {
      callback(
          std::string("#EXTM3U\n#EXT-X-TARGETDURATION:2\n"
                      "#EXTINF:2.0,\nsubtitle.vtt\n#EXT-X-ENDLIST\n"));
      return;
    }
    EXPECT_EQ(url, "fake://edge.test/redirected/subs/subtitle.vtt");
    callback(
        std::string("WEBVTT\n\n00:00:00.500 --> 00:00:01.500\n"
                    "HLS cue\n"));
  };
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/master.m3u8", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 2U);
  EXPECT_TRUE(tracks.item(1)->cues().empty());
  ASSERT_EQ(transport_->Requests().size(), 1U);
  const std::string media =
      "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2.0,\n"
      "segment.ts\n#EXT-X-ENDLIST\n";
  transport_->Respond(0, 200, {});
  transport_->Chunk(0, std::vector<uint8_t>(media.begin(), media.end()));
  transport_->Complete(0, 200, media.size());
  environment_.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_EQ(tracks.item(0)->language(), "en");
  ASSERT_EQ(tracks.item(0)->cues().size(), 1U);
  EXPECT_EQ(tracks.item(0)->cues().front().runs.front().text, "HLS cue");
  EXPECT_EQ(tracks.item(0)->cues().front().start_time, 0.5);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, OffersHlsSubtitleRenditionsToTheDefaultSelection) {
  const std::string master =
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"English\","
      "LANGUAGE=\"en\",URI=\"subs/en.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"Francais\","
      "LANGUAGE=\"fr\",DEFAULT=YES,URI=\"subs/fr.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "RESOLUTION=1280x720,SUBTITLES=\"subs\"\nvideo/720p.m3u8\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  auto create = CreateSourceResolver(resolver, runner_, transport_, redactor_);
  TextTrackList tracks;
  TextTrackRoutingOptions options = DefaultTextOptions();
  options.cea_selection = std::make_shared<CeaCaptionSelection>(tracks);
  options.cea_selection->SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = false});
  auto routed = create("fake://example.test/master.m3u8", &tracks, options, {},
                       false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 2U);
  EXPECT_EQ(tracks.item(0)->language(), "en");
  EXPECT_EQ(tracks.item(0)->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(tracks.item(1)->language(), "fr");
  EXPECT_EQ(tracks.item(1)->mode(), TextTrackMode::kShowing);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
  EXPECT_EQ(tracks.length(), 0U);
}

TEST_F(SourceRouterTest, SelectedHlsSubtitlesUseRenditionReports) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"Audio\","
      "DEFAULT=YES,AUTOSELECT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"English\","
      "LANGUAGE=\"en\",URI=\"subs/en.m3u8?token=one\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"French\","
      "LANGUAGE=\"fr\",URI=\"subs/fr.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"German\","
      "LANGUAGE=\"de\",URI=\"subs/de.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"audio\","
      "SUBTITLES=\"subs\"\nvideo.m3u8\n";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(master.begin(), master.end()), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  const std::string base = "fake://example.test/subs/";
  const std::string english = base + "en.m3u8?token=one&_HLS_msn=1&_HLS_part=0";
  const std::string french = base + "fr.m3u8?_HLS_msn=1";
  const std::string german = base + "de.m3u8?_HLS_msn=1";
  std::vector<std::string> requests;
  const TextTrackUrlLoader loader = [&](const std::string& url, size_t,
                                        const TextPayloadCallback& callback) {
    requests.push_back(url);
    if (url == german) {
      callback(absl::UnavailableError("directed request refused"));
    } else if (url == english || url == french || url == base + "de.m3u8") {
      callback(
          std::string("#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
                      "#EXTINF:4,\nsubtitle.vtt\n"));
    } else {
      EXPECT_EQ(url, base + "subtitle.vtt");
      callback(
          std::string("WEBVTT\n\n00:00:00.500 --> 00:00:01.500\n"
                      "HLS cue\n"));
    }
  };
  auto create =
      CreateSourceResolver(resolver, runner_, transport_, redactor_, loader);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/master.m3u8", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(runner_->PostTask([&] { routed->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 3U);
  ASSERT_EQ(transport_->Requests().size(), 1U);
  EXPECT_TRUE(requests.empty());
  tracks.item(0)->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_TRUE(requests.empty());

  const std::string video =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nsegment.ts\n";
  transport_->Respond(0, 200, {});
  transport_->Chunk(0, std::vector<uint8_t>(video.begin(), video.end()));
  transport_->Complete(0, 200, video.size());
  environment_.RunUntilIdle();
  EXPECT_TRUE(requests.empty());
  ASSERT_EQ(transport_->Requests().size(), 2U);
  EXPECT_TRUE(transport_->Requests()[1]->request.url.ends_with("audio.m3u8"));

  const std::string audio =
      "#EXTM3U\n#EXT-X-VERSION:9\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,PART-HOLD-BACK=6\n"
      "#EXT-X-PART-INF:PART-TARGET=2\n"
      "#EXTINF:4,\nsegment.ts\n"
      "#EXT-X-PART:DURATION=2,URI=\"part.ts\",INDEPENDENT=YES\n"
      "#EXT-X-RENDITION-REPORT:URI=\"subs/./en.m3u8?token=one\","
      "LAST-MSN=1,LAST-PART=0\n"
      "#EXT-X-RENDITION-REPORT:URI=\"subs/fr.m3u8\",LAST-MSN=1\n"
      "#EXT-X-RENDITION-REPORT:URI=\"subs/de.m3u8\",LAST-MSN=1\n";
  transport_->Respond(1, 200, {});
  transport_->Chunk(1, std::vector<uint8_t>(audio.begin(), audio.end()));
  transport_->Complete(1, 200, audio.size());
  environment_.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  EXPECT_EQ(requests,
            (std::vector<std::string>{english, base + "subtitle.vtt"}));
  ASSERT_EQ(tracks.item(0)->CueCount(), 1U);
  EXPECT_EQ(tracks.item(0)->cues().front().runs.front().text, "HLS cue");
  EXPECT_EQ(tracks.item(1)->CueCount(), 0U);

  tracks.item(0)->set_mode(TextTrackMode::kDisabled);
  tracks.item(1)->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_EQ(requests,
            (std::vector<std::string>{english, base + "subtitle.vtt", french,
                                      base + "subtitle.vtt"}));
  EXPECT_EQ(tracks.item(1)->CueCount(), 1U);
  tracks.item(1)->set_mode(TextTrackMode::kDisabled);
  tracks.item(2)->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_EQ(requests,
            (std::vector<std::string>{
                english, base + "subtitle.vtt", french, base + "subtitle.vtt",
                german, base + "de.m3u8", base + "subtitle.vtt"}));
  EXPECT_EQ(tracks.item(2)->CueCount(), 1U);
  tracks.item(2)->set_mode(TextTrackMode::kDisabled);
  tracks.item(0)->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_EQ(requests.size(), 7U);
  ASSERT_TRUE(runner_->PostTask([&] { routed->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, LoadsDashTextAdaptationSetCues) {
  const std::string mpd =
      "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" "
      "mediaPresentationDuration=\"PT2S\"><Period duration=\"PT2S\">"
      "<AdaptationSet id=\"subtitles\" contentType=\"text\" "
      "mimeType=\"text/vtt\" lang=\"en\"><Label>English</Label>"
      "<Representation id=\"en\"><SegmentTemplate timescale=\"1000\" "
      "duration=\"2000\" endNumber=\"1\" "
      "media=\"subtitle-$Number$.vtt\"/></Representation>"
      "</AdaptationSet></Period></MPD>";
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(mpd.begin(), mpd.end()), true, true, 4096);
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  const TextTrackUrlLoader loader = [](const std::string&, size_t,
                                       const TextPayloadCallback& callback) {
    callback(
        std::string("WEBVTT\n\n00:00:00.250 --> 00:00:01.250\n"
                    "DASH cue\n"));
  };
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/manifest.mpd", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 1U);
  EXPECT_EQ(tracks.item(0)->kind(), TextTrackKind::kSubtitles);
  EXPECT_EQ(tracks.item(0)->language(), "en");
  ASSERT_EQ(tracks.item(0)->cues().size(), 1U);
  EXPECT_EQ(tracks.item(0)->cues().front().runs.front().text, "DASH cue");
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

class SourceRouterDashStppTest
    : public SourceRouterTest,
      public ::testing::WithParamInterface<std::string_view> {};

INSTANTIATE_TEST_SUITE_P(Codecs, SourceRouterDashStppTest,
                         ::testing::Values("stpp", "stpp.ttml.im1t"));

TEST_P(SourceRouterDashStppTest, MapsSamplePresentationTimes) {
  const std::string mpd = absl::StrCat(
      "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" "
      "mediaPresentationDuration=\"PT9S\"><Period start=\"PT5S\" "
      "duration=\"PT4S\"><AdaptationSet id=\"text\" contentType=\"text\" "
      "mimeType=\"application/mp4\" codecs=\"",
      GetParam(),
      "\" lang=\"en\">"
      "<Representation id=\"sub\"><SegmentTemplate timescale=\"1000\" "
      "presentationTimeOffset=\"10000\" initialization=\"init.mp4\" "
      "media=\"sub-$Number$.m4s\"><SegmentTimeline>"
      "<S t=\"10000\" d=\"2000\" r=\"1\"/>"
      "</SegmentTimeline></SegmentTemplate></Representation>"
      "</AdaptationSet></Period></MPD>");
  const auto parsed = manifest::ParseDashMpd(mpd);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const std::string first_document =
      "<tt><body><div>"
      "<p begin=\"7.5s\" end=\"9s\">first</p>"
      "<p begin=\"8.95s\" end=\"10s\">outside</p>"
      "</div></body></tt>";
  const std::string second_document =
      "<tt><body><div><p begin=\"10.75s\">second</p></div></body></tt>";
  const demux::test::Bytes first_payload(first_document.begin(),
                                         first_document.end());
  const demux::test::Bytes second_payload(second_document.begin(),
                                          second_document.end());
  demux::test::TrackSpec text;
  text.codec = demux::test::TestCodec::kUnknown;
  text.edits = {demux::test::MakeEdit(2000, -1), demux::test::MakeEdit(0, 0)};
  text.samples = {
      demux::test::MakeSample(static_cast<uint32_t>(first_payload.size()), 1000,
                              250, true),
      demux::test::MakeSample(static_cast<uint32_t>(second_payload.size()),
                              2000, 0, true)};
  text.data_override = {{0, first_payload}, {1, second_payload}};
  demux::test::FragmentedSpec spec;
  spec.tracks = {text};
  spec.fragments = 2;
  spec.samples_per_fragment = 1;
  spec.tfdt_override = {{0, 7700}, {1, 10200}};
  auto file = demux::test::BuildFragmented(spec);
  constexpr std::string_view marker = "xxxx";
  std::string bytes(file.bytes.begin(), file.bytes.end());
  const auto entry = bytes.find(marker);
  ASSERT_NE(entry, std::string::npos);
  ASSERT_LT(entry, file.init_size);
  bytes.replace(entry, marker.size(), "stpp");
  const std::string init = bytes.substr(0, file.init_size);
  const std::string first =
      bytes.substr(file.fragment_offsets[0],
                   file.fragment_offsets[1] - file.fragment_offsets[0]);
  const std::string second = bytes.substr(file.fragment_offsets[1]);

  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(mpd.begin(), mpd.end()), true, true, 4096);
  provider_->SetFinalUrlTransform([](const std::string&) {
    return "fake://example.test/stream/manifest.mpd";
  });
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  const TextTrackUrlLoader loader = [init, first, second](
                                        const std::string& url, size_t,
                                        const TextPayloadCallback& callback) {
    if (url == "fake://example.test/stream/init.mp4") {
      callback(init);
    } else if (url == "fake://example.test/stream/sub-1.m4s") {
      callback(first);
    } else if (url == "fake://example.test/stream/sub-2.m4s") {
      callback(second);
    } else {
      ADD_FAILURE() << "Unexpected subtitle URL " << url;
    }
  };
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  auto routed = create("fake://origin.test/old/manifest.mpd", &tracks,
                       DefaultTextOptions(), {}, false, {},
                       manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 1U);
  const auto track = tracks.item(0);
  const auto cues = track->cues();
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_DOUBLE_EQ(cues[0].start_time, 5.0);
  EXPECT_DOUBLE_EQ(cues[0].end_time, 5.95);
  EXPECT_DOUBLE_EQ(cues[1].start_time, 7.75);
  EXPECT_DOUBLE_EQ(cues[1].end_time, 9.0);
  EXPECT_NE(cues[0].id, cues[1].id);
  track->set_mode(TextTrackMode::kShowing);
  track->Update(4.95);
  EXPECT_TRUE(track->active_cues().empty());
  track->Update(5.5);
  ASSERT_EQ(track->active_cues().size(), 1U);
  EXPECT_EQ(track->active_cues().front().runs.front().text, "first");
  track->Update(6.0);
  EXPECT_TRUE(track->active_cues().empty());
  track->Update(8.0);
  ASSERT_EQ(track->active_cues().size(), 1U);
  EXPECT_EQ(track->active_cues().front().runs.front().text, "second");
  track->Update(9.0);
  EXPECT_TRUE(track->active_cues().empty());
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
}

TEST_F(SourceRouterTest, LoadsLiveDashTextAsManifestUpdatesPublishIt) {
  const auto mpd = [](int segments) {
    const std::string repeats = std::to_string(segments - 1);
    return "<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" "
           "availabilityStartTime=\"1970-01-01T00:00:00Z\" "
           "publishTime=\"1970-01-01T00:01:0" +
           std::to_string(segments) +
           "Z\" minimumUpdatePeriod=\"PT2S\">"
           "<Period id=\"p\" start=\"PT0S\">"
           "<AdaptationSet id=\"v\" contentType=\"video\" "
           "mimeType=\"video/mp4\"><Representation id=\"v\" "
           "bandwidth=\"1000000\" codecs=\"avc1.42E01E\">"
           "<SegmentTemplate timescale=\"1\" initialization=\"init.mp4\" "
           "media=\"v-$Time$.m4s\"><SegmentTimeline><S t=\"0\" d=\"2\" "
           "r=\"" +
           repeats +
           "\"/></SegmentTimeline></SegmentTemplate></Representation>"
           "</AdaptationSet><AdaptationSet id=\"text\" "
           "contentType=\"text\" mimeType=\"text/vtt\" lang=\"en\">"
           "<Representation id=\"en\"><SegmentTemplate timescale=\"1\" "
           "media=\"s-$Time$.vtt\"><SegmentTimeline><S t=\"0\" d=\"2\" "
           "r=\"" +
           repeats +
           "\"/></SegmentTimeline></SegmentTemplate></Representation>"
           "</AdaptationSet></Period></MPD>";
  };
  const std::string initial = mpd(2);
  provider_ = std::make_shared<source::test::FakeStreamProvider>(
      std::vector<uint8_t>(initial.begin(), initial.end()), true, true, 4096);
  provider_->SetFinalUrlTransform([](const std::string&) {
    return "https://media.test/live/manifest.mpd";
  });
  transport_ = std::make_shared<source::test::FakeHttpTransport>();
  auto registry = std::make_shared<source::SchemeRegistry>();
  ASSERT_TRUE(registry->RegisterByteStream(provider_).ok());
  auto resolver = std::make_shared<source::SourceResolver>(registry, redactor_);
  std::vector<std::string> requests;
  const TextTrackUrlLoader loader = [&requests](
                                        const std::string& url, size_t,
                                        const TextPayloadCallback& callback) {
    requests.push_back(url);
    if (url.ends_with("s-2.vtt")) {
      callback(absl::NotFoundError("missing subtitle segment"));
      return;
    }
    callback(
        std::string("WEBVTT\n\n00:00:00.500 --> 00:00:01.500\nlive cue\n"));
  };
  auto create = CreateSourceResolver(
      resolver, runner_,
      std::static_pointer_cast<penumbra::HttpTransport>(transport_), redactor_,
      loader);
  TextTrackList tracks;
  auto routed =
      create("fake://example.test/manifest.mpd", &tracks, DefaultTextOptions(),
             {}, false, {}, manifest::kDefaultDashMpdMaxBytes, {});
  ASSERT_NE(routed, nullptr);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = routed.get(), sink] { source->Open(sink); }));
  environment_.RunUntilIdle();
  provider_->StepAll();
  environment_.RunUntilIdle();
  ASSERT_EQ(tracks.length(), 1U);
  const auto track = tracks.item(0);
  EXPECT_TRUE(requests.empty());

  size_t answered = 0;
  const auto refresh = [&](int segments) {
    environment_.FastForwardBy(absl::Seconds(2));
    const std::string body = mpd(segments);
    for (; answered < transport_->Requests().size(); ++answered) {
      const auto& request = transport_->Requests().at(answered);
      if (request->cancelled ||
          !request->request.url.ends_with("manifest.mpd")) {
        continue;
      }
      transport_->Respond(answered, 200, {});
      transport_->Chunk(answered,
                        std::vector<uint8_t>(body.begin(), body.end()));
      transport_->Complete(answered, 200, body.size());
      environment_.RunUntilIdle();
    }
  };
  const auto count = [&requests](const std::string& name) {
    return std::ranges::count(requests, "https://media.test/live/" + name);
  };

  track->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_EQ(count("s-0.vtt"), 1);
  EXPECT_EQ(count("s-2.vtt"), 1);
  ASSERT_EQ(track->cues().size(), 1U);
  EXPECT_DOUBLE_EQ(track->cues().front().start_time, 0.5);

  ASSERT_NO_FATAL_FAILURE(refresh(3));
  EXPECT_EQ(count("s-0.vtt"), 1);
  EXPECT_EQ(count("s-4.vtt"), 1);
  ASSERT_EQ(track->cues().size(), 2U);
  EXPECT_DOUBLE_EQ(track->cues().back().start_time, 4.5);
  EXPECT_GE(count("s-2.vtt"), 2);

  track->set_mode(TextTrackMode::kDisabled);
  environment_.RunUntilIdle();
  const size_t before = requests.size();
  ASSERT_NO_FATAL_FAILURE(refresh(4));
  EXPECT_EQ(requests.size(), before);

  track->set_mode(TextTrackMode::kShowing);
  environment_.RunUntilIdle();
  EXPECT_EQ(count("s-6.vtt"), 1);
  EXPECT_EQ(track->cues().size(), 3U);
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_EQ(tracks.length(), 1U);
  ASSERT_TRUE(runner_->PostTask([source = routed.get()] { source->Close(); }));
  environment_.RunUntilIdle();
  EXPECT_EQ(tracks.length(), 0U);
}

}
}
