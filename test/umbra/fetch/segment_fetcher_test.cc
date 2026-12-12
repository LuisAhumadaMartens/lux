#include "umbra/fetch/segment_fetcher.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fetch_test_support.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/status.h"
#include "umbra/fetch/fetch_failure.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::fetch::test {
namespace {

using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using ::testing::SizeIs;

class PassThroughDecryptor final : public penumbra::Aes128CbcDecryptor {
 public:
  penumbra::CryptoResult Update(
      std::span<const std::uint8_t> ciphertext) override {
    return penumbra::CryptoResult{.bytes = std::vector<std::uint8_t>(
                                      ciphertext.begin(), ciphertext.end()),
                                  .ok = true};
  }

  penumbra::CryptoResult Finalize() override {
    return penumbra::CryptoResult{.bytes = {}, .ok = true};
  }
};

class PassThroughCryptoProvider final : public penumbra::CryptoProvider {
 public:
  std::unique_ptr<penumbra::Aes128CbcDecryptor> CreateAes128CbcDecryptor(
      std::span<const std::uint8_t> key,
      std::span<const std::uint8_t> iv) override {
    keys.emplace_back(key.begin(), key.end());
    ivs.emplace_back(iv.begin(), iv.end());
    return std::make_unique<PassThroughDecryptor>();
  }

  std::vector<std::vector<std::uint8_t>> keys;
  std::vector<std::vector<std::uint8_t>> ivs;
};

class InvalidPaddingDecryptor final : public penumbra::Aes128CbcDecryptor {
 public:
  penumbra::CryptoResult Update(
      std::span<const std::uint8_t> ciphertext) override {
    return penumbra::CryptoResult{.bytes = {}, .ok = !ciphertext.empty()};
  }

  penumbra::CryptoResult Finalize() override { return {}; }
};

class InvalidPaddingCryptoProvider final : public penumbra::CryptoProvider {
 public:
  std::unique_ptr<penumbra::Aes128CbcDecryptor> CreateAes128CbcDecryptor(
      std::span<const std::uint8_t> key,
      std::span<const std::uint8_t> iv) override {
    if (key.size() != 16 || iv.size() != 16) {
      return nullptr;
    }
    return std::make_unique<InvalidPaddingDecryptor>();
  }
};

std::shared_ptr<const manifest::SegmentIndex> MakeEncryptedIndex(
    std::int64_t sequence, const std::string& track_id,
    const std::string& key_uri = "https://cdn.test/shared.key") {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = sequence;
  manifest::KeyReference key;
  key.method = manifest::KeyMethod::kAes128;
  key.uri = key_uri;
  key.key_format = "identity";
  parameters.key_references.push_back(key);
  manifest::Segment segment;
  segment.sequence_number = sequence;
  segment.start = penumbra::MediaTime::FromSeconds(sequence);
  segment.duration = penumbra::TimeDelta::FromSeconds(1);
  segment.uri = "https://cdn.test/" + track_id + ".m4s";
  segment.key_index = 0;
  parameters.segments.push_back(segment);
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok()) << index.status();
  return index.ok() ? *index : nullptr;
}

std::shared_ptr<const manifest::SegmentIndex> MakeRotatingIndex() {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 1;
  for (const std::uint8_t iv_last_byte : {1, 2}) {
    manifest::KeyReference key;
    key.method = manifest::KeyMethod::kAes128;
    key.uri = "https://cdn.test/rotating.key";
    key.iv = std::vector<std::uint8_t>(16, 0);
    key.iv.back() = iv_last_byte;
    key.key_format = "identity";
    parameters.key_references.push_back(std::move(key));
  }
  for (std::uint32_t key_index = 0; key_index < 2; ++key_index) {
    manifest::Segment segment;
    segment.sequence_number = 1 + key_index;
    segment.start = penumbra::MediaTime::FromSeconds(1 + key_index);
    segment.duration = penumbra::TimeDelta::FromSeconds(1);
    segment.uri =
        "https://cdn.test/rotating" + std::to_string(key_index) + ".m4s";
    segment.key_index = key_index;
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok()) << index.status();
  return index.ok() ? *index : nullptr;
}

penumbra::test::HttpScript EncryptedBodyScript() {
  penumbra::test::HttpScript script;
  script.status = 200;
  script.request_start = absl::Milliseconds(10);
  script.response_start = absl::Milliseconds(20);
  script.completion = absl::Milliseconds(30);
  script.chunks.push_back(penumbra::HttpChunk{
      .data = penumbra::SharedBytes::Adopt(std::vector<std::uint8_t>(16, 7)),
      .arrival_time = absl::Milliseconds(25)});
  return script;
}

TEST(FetchConfigTest, RejectsOutOfRangeValues) {
  EXPECT_TRUE(ValidateFetchConfig(FetchConfig{}).ok());
  FetchConfig config;
  config.max_concurrent_requests = 17;
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config = FetchConfig{};
  config.max_concurrent_requests_per_host = 0;
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config = FetchConfig{};
  config.init_cache_max_entries = 257;
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config = FetchConfig{};
  config.cmcd = CmcdConfig{.query = false,
                           .session_id = std::string(65, 'x'),
                           .format = CmcdFormat::kDash,
                           .content_id = {},
                           .playback_state = {}};
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config.cmcd->session_id = "valid";
  config.cmcd->format = static_cast<CmcdFormat>(255);
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
}

TEST(SegmentFetcherTest, SendsCmcdHeadersOnlyWhenEnabled) {
  Fixture disabled;
  disabled.Create();
  disabled.Select(StreamKind::kVideo,
                  MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  ASSERT_FALSE(disabled.transport->Requests().empty());
  EXPECT_TRUE(disabled.transport->Requests().front().headers.empty());

  Fixture enabled;
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = false,
                           .session_id = "session",
                           .format = CmcdFormat::kDash,
                           .content_id = {},
                           .playback_state = {}};
  enabled.Create(config);
  enabled.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  const auto requests = enabled.transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  ASSERT_EQ(requests[0].headers.size(), 2U);
  EXPECT_EQ(requests[0].headers[0].name, "CMCD-Object");
  EXPECT_EQ(requests[0].headers[0].value, "ot=i");
  EXPECT_EQ(requests[0].headers[1].value, "sf=d,sid=\"session\",st=v");
  ASSERT_EQ(requests[1].headers.size(), 2U);
  EXPECT_EQ(requests[1].headers[0].value, "br=2000,d=4000,ot=v");
  EXPECT_EQ(requests[1].headers[1].value, "sf=d,sid=\"session\",st=v");
}

TEST(FetchConfigTest, RejectsInvalidCmcdContentId) {
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = false,
                           .session_id = "session",
                           .format = CmcdFormat::kDash,
                           .content_id = std::string(65, 'x'),
                           .playback_state = {}};
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config.cmcd->content_id = "bad\nid";
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config.cmcd->content_id = std::string(64, 'x');
  EXPECT_TRUE(ValidateFetchConfig(config).ok());
  config.cmcd->content_id.clear();
  EXPECT_TRUE(ValidateFetchConfig(config).ok());
}

TEST(SegmentFetcherTest, CmcdContentIdAccompaniesInitAndMediaRequests) {
  for (const bool query : {false, true}) {
    SCOPED_TRACE(query);
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = query,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = "episode \"7\"",
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
    const auto requests = fixture.transport->Requests();
    ASSERT_GE(requests.size(), 2U);
    for (std::size_t i = 0; i < 2; ++i) {
      if (query) {
        EXPECT_NE(requests[i].url.find("cid%3D%22episode%20%5C%227%5C%22%22"),
                  std::string::npos)
            << requests[i].url;
      } else {
        ASSERT_EQ(requests[i].headers.size(), 2U);
        EXPECT_NE(
            requests[i].headers[1].value.find("cid=\"episode \\\"7\\\"\""),
            std::string::npos)
            << requests[i].headers[1].value;
      }
    }
  }
}

TEST(SegmentFetcherTest, CmcdPlaybackStateAnnotatesRequestsPerStream) {
  Fixture fixture;
  FetchConfig config;
  std::vector<StreamKind> asked;
  config.cmcd =
      CmcdConfig{.query = false,
                 .session_id = "session",
                 .format = CmcdFormat::kDash,
                 .content_id = {},
                 .playback_state = [&asked](StreamKind kind) {
                   asked.push_back(kind);
                   return CmcdPlaybackState{.buffer_length_ms = 1549,
                                            .measured_throughput_kbps = 15049,
                                            .top_bitrate_kbps = 6000,
                                            .deadline_ms = std::nullopt,
                                            .playback_rate_milli = std::nullopt,
                                            .buffer_starvation = false,
                                            .startup = true};
                 }};
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  const auto requests = fixture.transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  ASSERT_EQ(requests[0].headers.size(), 3U);
  EXPECT_EQ(requests[0].headers[0].value, "ot=i");
  EXPECT_EQ(requests[0].headers[1].name, "CMCD-Request");
  EXPECT_EQ(requests[0].headers[1].value, "su");
  ASSERT_EQ(requests[1].headers.size(), 3U);
  EXPECT_EQ(requests[1].headers[0].value, "br=2000,d=4000,ot=v,tb=6000");
  EXPECT_EQ(requests[1].headers[1].value, "bl=1500,mtp=15000,su");
  EXPECT_EQ(requests[1].headers[2].value, "sf=d,sid=\"session\",st=v");
  ASSERT_FALSE(asked.empty());
  for (const StreamKind kind : asked) {
    EXPECT_EQ(kind, StreamKind::kVideo);
  }
}

TEST(SegmentFetcherTest, CmcdPlaybackStateCarriesRateDeadlineAndStarvation) {
  Fixture fixture;
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = false,
                           .session_id = "session",
                           .format = CmcdFormat::kDash,
                           .content_id = {},
                           .playback_state = [](StreamKind) {
                             return CmcdPlaybackState{
                                 .buffer_length_ms = 4000,
                                 .measured_throughput_kbps = std::nullopt,
                                 .top_bitrate_kbps = std::nullopt,
                                 .deadline_ms = 2049,
                                 .playback_rate_milli = 2000,
                                 .buffer_starvation = true,
                                 .startup = false};
                           }};
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  const auto requests = fixture.transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  ASSERT_EQ(requests[0].headers.size(), 3U);
  EXPECT_EQ(requests[0].headers[0].value, "ot=i");
  EXPECT_EQ(requests[0].headers[1].name, "CMCD-Session");
  EXPECT_EQ(requests[0].headers[1].value, "pr=2,sf=d,sid=\"session\",st=v");
  EXPECT_EQ(requests[0].headers[2].name, "CMCD-Status");
  EXPECT_EQ(requests[0].headers[2].value, "bs");
  ASSERT_EQ(requests[1].headers.size(), 4U);
  EXPECT_EQ(requests[1].headers[0].value, "br=2000,d=4000,ot=v");
  EXPECT_EQ(requests[1].headers[1].value, "bl=4000,dl=2000");
  EXPECT_EQ(requests[1].headers[2].value, "pr=2,sf=d,sid=\"session\",st=v");
  EXPECT_EQ(requests[1].headers[3].value, "bs");
}

TEST(SegmentFetcherTest, CmcdPlaybackStateOmitsUnrepresentableValues) {
  for (const bool query : {false, true}) {
    SCOPED_TRACE(query);
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{
        .query = query,
        .session_id = "session",
        .format = CmcdFormat::kDash,
        .content_id = {},
        .playback_state = [](StreamKind) {
          return CmcdPlaybackState{
              .buffer_length_ms = -1,
              .measured_throughput_kbps = std::numeric_limits<int64_t>::max(),
              .top_bitrate_kbps = -5,
              .deadline_ms = std::nullopt,
              .playback_rate_milli = std::nullopt,
              .buffer_starvation = false,
              .startup = false};
        }};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeTrack("v1", StreamKind::kVideo,
                             MakeIndex(IndexOptions().Count(1).NoInit())));
    const auto requests = fixture.transport->Requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_TRUE(fixture.sink->errors.empty());
    if (query) {
      EXPECT_NE(requests[0].url.find("CMCD=br%3D2000%2Cd%3D4000%2Cot%3Dv%2C"),
                std::string::npos)
          << requests[0].url;
      EXPECT_EQ(requests[0].url.find("mtp"), std::string::npos);
    } else {
      ASSERT_EQ(requests[0].headers.size(), 2U);
      EXPECT_EQ(requests[0].headers[0].value, "br=2000,d=4000,ot=v");
    }
  }
}

TEST(SegmentFetcherTest, CmcdMediaDurationRoundsAndOmitsUnrepresentableValues) {
  for (const auto& [micros, expected] :
       {std::pair{int64_t{1500499}, "br=2000,d=1500,ot=v"},
        std::pair{int64_t{1500500}, "br=2000,d=1501,ot=v"},
        std::pair{int64_t{1000000000000000000}, "br=2000,ot=v"}}) {
    manifest::ExplicitSegmentIndexParameters parameters;
    manifest::Segment segment;
    segment.duration = penumbra::TimeDelta::FromMicroseconds(micros);
    segment.uri = "https://cdn.test/media";
    parameters.segments.push_back(segment);
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = false,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeTrack("v1", StreamKind::kVideo, *index));
    const auto requests = fixture.transport->Requests();
    ASSERT_EQ(requests.size(), 1U);
    ASSERT_EQ(requests[0].headers.size(), 2U);
    EXPECT_EQ(requests[0].headers[0].value, expected);
  }
}

TEST(SegmentFetcherTest, CmcdBitrateRoundsAndOmitsUnrepresentableValues) {
  for (const bool query : {false, true}) {
    for (const auto& [bandwidth, bitrate] :
         {std::pair{int64_t{1499}, "br=1"}, std::pair{int64_t{1500}, "br=2"},
          std::pair{int64_t{999999999999999499}, "br=999999999999999"},
          std::pair{int64_t{999999999999999500}, ""},
          std::pair{std::numeric_limits<int64_t>::max(), ""}}) {
      SCOPED_TRACE(absl::StrCat("query=", query, ", bandwidth=", bandwidth));
      Fixture fixture;
      FetchConfig config;
      config.cmcd = CmcdConfig{.query = query,
                               .session_id = "session",
                               .format = CmcdFormat::kDash,
                               .content_id = {},
                               .playback_state = {}};
      fixture.Create(config);
      fixture.Select(
          StreamKind::kVideo,
          MakeTrack("v1", StreamKind::kVideo,
                    MakeIndex(IndexOptions().Count(1).NoInit()), bandwidth));
      const auto requests = fixture.transport->Requests();
      ASSERT_EQ(requests.size(), 1U);
      EXPECT_TRUE(fixture.sink->errors.empty());
      const std::string bitrate_field = bitrate;
      if (query) {
        const std::string expected =
            bitrate_field.empty()
                ? "CMCD=d%3D4000%2Cot%3Dv"
                : absl::StrCat("CMCD=br%3D", bitrate_field.substr(3),
                               "%2Cd%3D4000%2Cot%3Dv");
        EXPECT_NE(requests[0].url.find(expected), std::string::npos);
      } else {
        ASSERT_EQ(requests[0].headers.size(), 2U);
        EXPECT_EQ(requests[0].headers[0].value,
                  absl::StrCat(bitrate_field, bitrate_field.empty() ? "" : ",",
                               "d=4000,ot=v"));
      }
    }
  }
}

TEST(SegmentFetcherTest, AppendsCmcdQueryBeforeFragmentAndKeepsExistingQuery) {
  Fixture fixture;
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = true,
                           .session_id = "session",
                           .format = CmcdFormat::kHls,
                           .content_id = {},
                           .playback_state = {}};
  fixture.Create(config);
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(
              IndexOptions().Base("https://cdn.test/a?token=x#f").NoInit())));
  const auto requests = fixture.transport->Requests();
  ASSERT_FALSE(requests.empty());
  EXPECT_TRUE(requests[0].headers.empty());
  EXPECT_NE(
      requests[0].url.find("&CMCD=br%3D2000%2Cd%3D4000%2Cot%3Da%2Csf%3Dh%2C"
                           "sid%3D%22session%22%2Cst%3Dv#"),
      std::string::npos);
}

TEST(SegmentFetcherTest, CmcdStreamTypeTracksPresentationUpdates) {
  for (const bool query : {false, true}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = query,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    auto track = MakeTrack("v1", StreamKind::kVideo, MakeIndex());
    fixture.Select(StreamKind::kVideo, track, SwitchMode::kAfterInFlight, true);
    auto requests = fixture.transport->Requests();
    ASSERT_FALSE(requests.empty());
    if (query) {
      EXPECT_NE(requests[0].url.find("%2Cst%3Dl"), std::string::npos);
    } else {
      ASSERT_EQ(requests[0].headers.size(), 2U);
      EXPECT_EQ(requests[0].headers[1].value, "sf=d,sid=\"session\",st=l");
    }
    const size_t old_count = requests.size();
    fixture.Run([&] {
      EXPECT_TRUE(
          fixture.fetcher->UpdateTrack(StreamKind::kVideo, track, false).ok());
      static_cast<void>(fixture.fetcher->Seek(Seconds(0)));
    });
    requests = fixture.transport->Requests();
    ASSERT_GT(requests.size(), old_count);
    if (query) {
      EXPECT_NE(requests[old_count].url.find("%2Cst%3Dv"), std::string::npos);
    } else {
      ASSERT_EQ(requests[old_count].headers.size(), 2U);
      EXPECT_EQ(requests[old_count].headers[1].value,
                "sf=d,sid=\"session\",st=v");
    }
  }
}

TEST(SegmentFetcherTest,
     HandlesExistingQuerySeparatorsAndRejectsDuplicateCmcd) {
  for (const auto& [suffix, expected] :
       {std::pair{"?", "?CMCD="}, std::pair{"?x=1&", "?x=1&CMCD="},
        std::pair{"#f", "?CMCD="}}) {
    manifest::ExplicitSegmentIndexParameters parameters;
    manifest::Segment segment;
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = std::string("https://cdn.test/media") + suffix;
    parameters.segments.push_back(segment);
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeTrack("v1", StreamKind::kVideo, *index));
    const auto requests = fixture.transport->Requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_NE(requests[0].url.find(expected), std::string::npos);
  }
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "https://cdn.test/media?%43MCD=old";
  parameters.segments.push_back(segment);
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  Fixture fixture;
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = true,
                           .session_id = "session",
                           .format = CmcdFormat::kDash,
                           .content_id = {},
                           .playback_state = {}};
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, *index));
  EXPECT_TRUE(fixture.transport->Requests().empty());
  ASSERT_EQ(fixture.sink->errors.size(), 1U);
  EXPECT_EQ(fixture.sink->errors[0].code(), absl::StatusCode::kInvalidArgument);
}

TEST(SegmentFetcherTest, VodRequestSequenceMatchesGoldenLog) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("init https://cdn.test/v1/init.mp4",
                          "media https://cdn.test/v1/seg0.m4s",
                          "prefetch https://cdn.test/v1/seg2.m4s",
                          "prefetch https://cdn.test/v1/seg3.m4s"));
  fixture.Settle();
  EXPECT_THAT(fixture.Log(), SizeIs(6));
  EXPECT_THAT(fixture.Log(), Contains("prefetch https://cdn.test/v1/seg4.m4s"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 1U);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
}

TEST(SegmentFetcherTest, GapSegmentsAreSkippedWithoutRequests) {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  for (std::int64_t sequence = 0; sequence < 3; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = Seconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = absl::StrCat("https://cdn.test/v1/seg", sequence, ".m4s");
    segment.gap = sequence == 1;
    parameters.segments.push_back(std::move(segment));
  }
  const auto index =
      manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, *index));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("media https://cdn.test/v1/seg0.m4s",
                          "prefetch https://cdn.test/v1/seg2.m4s"));
  for (const std::string& request : fixture.Log()) {
    EXPECT_EQ(request.find("seg1.m4s"), std::string::npos);
  }
}

TEST(SegmentFetcherTest, HlsTrailingGapsReachEndWithoutRequests) {
  const auto playlist = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/first.ts\n"
      "#EXT-X-GAP\n#EXTINF:4,\nhttps://cdn.test/gap1.ts\n"
      "#EXT-X-GAP\n#EXTINF:4,\nhttps://cdn.test/gap2.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(playlist.ok()) << playlist.status();
  const auto& index =
      playlist->periods.at(0)->switching_sets.at(0)->tracks.at(0)->segments;
  ASSERT_TRUE(index.is_resolved());
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, index.SharedIndex()));
  fixture.Settle();
  EXPECT_THAT(fixture.Log(), ElementsAre("media https://cdn.test/first.ts"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), ElementsAre(0));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
}

TEST(SegmentFetcherTest, AllGapHlsPlaylistReachesEndWithoutRequests) {
  const auto playlist = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-GAP\n#EXTINF:4,\nhttps://cdn.test/gap.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(playlist.ok()) << playlist.status();
  const auto& index =
      playlist->periods.at(0)->switching_sets.at(0)->tracks.at(0)->segments;
  ASSERT_TRUE(index.is_resolved());
  Fixture fixture;
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, index.SharedIndex()));
  EXPECT_TRUE(fixture.Log().empty());
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
}

TEST(SegmentFetcherTest, DynamicStreamEndsOnlyAtAKnownPeriodEnd) {
  const auto playlist = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.ts\n"
      "#EXTINF:4,\nhttps://cdn.test/seg1.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(playlist.ok()) << playlist.status();
  const auto& index =
      playlist->periods.at(0)->switching_sets.at(0)->tracks.at(0)->segments;
  ASSERT_TRUE(index.is_resolved());
  const std::vector<std::optional<penumbra::MediaTime>> period_ends = {
      std::nullopt, penumbra::MediaTime::FromSeconds(12),
      penumbra::MediaTime::FromSeconds(8)};
  for (const auto& period_end : period_ends) {
    SCOPED_TRACE(period_end.has_value() ? period_end->InMicroseconds() : -1);
    Fixture fixture;
    fixture.policy->Set(Seconds(8), Seconds(8));
    fixture.Create();
    fixture.Run([&] {
      StreamSelection selection;
      selection.track =
          MakeTrack("v1", StreamKind::kVideo, index.SharedIndex());
      selection.dynamic = true;
      selection.period_end = period_end;
      EXPECT_TRUE(fixture.fetcher
                      ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                    SwitchMode::kAfterInFlight)
                      .ok());
    });
    fixture.Settle();
    EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 2U);
    const bool ends = period_end.has_value() &&
                      *period_end == penumbra::MediaTime::FromSeconds(8);
    EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), ends ? 1U : 0U);
  }
}

TEST(SegmentFetcherTest, DynamicStreamEndsWhenAClosedPeriodIsExhausted) {
  const auto playlist = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.ts\n"
      "#EXTINF:4,\nhttps://cdn.test/seg1.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(playlist.ok()) << playlist.status();
  const auto& index =
      playlist->periods.at(0)->switching_sets.at(0)->tracks.at(0)->segments;
  ASSERT_TRUE(index.is_resolved());
  for (const bool closed : {false, true}) {
    SCOPED_TRACE(closed);
    Fixture fixture;
    fixture.policy->Set(Seconds(8), Seconds(8));
    fixture.Create();
    fixture.Run([&] {
      StreamSelection selection;
      selection.track =
          MakeTrack("v1", StreamKind::kVideo, index.SharedIndex());
      selection.dynamic = true;
      selection.period_end = penumbra::MediaTime::FromSeconds(12);
      selection.period_closed = closed;
      EXPECT_TRUE(fixture.fetcher
                      ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                    SwitchMode::kAfterInFlight)
                      .ok());
    });
    fixture.Settle();
    EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 2U);
    EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), closed ? 1U : 0U);
  }
}

TEST(SegmentFetcherTest, ClosingAnExhaustedDynamicPeriodReportsItsEnd) {
  const auto index = MakeIndex(IndexOptions().Count(2));
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo, MakeTrack("v1", StreamKind::kVideo, index),
                 SwitchMode::kAfterInFlight, true);
  fixture.Settle();
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 2U);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 0U);
  fixture.Run([&] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(StreamKind::kVideo,
                                  MakeTrack("v1", StreamKind::kVideo, index),
                                  true, std::nullopt, std::nullopt, true)
                    .ok());
  });
  fixture.Settle();
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
}

TEST(SegmentFetcherTest, PeriodHandoverStartsAtThePeriodBoundary) {
  IndexOptions second_options;
  second_options.First(3).Count(2);
  second_options.duration = 2;
  Fixture fixture;
  fixture.policy->Set(Seconds(12), Seconds(12));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(2))));
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 1U);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
  fixture.Run([&] {
    StreamSelection selection;
    selection.track =
        MakeTrack("v1", StreamKind::kVideo, MakeIndex(second_options));
    selection.period_start = Seconds(6);
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 3, 4));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 2U);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 2U);
}

StreamSuccessor MakeSuccessor(const std::string& base) {
  IndexOptions options;
  options.Base(base).First(2).Count(2);
  return StreamSuccessor{
      .track = MakeTrack("v1", StreamKind::kVideo, MakeIndex(options)),
      .base_url = "",
      .start = Seconds(8)};
}

std::vector<std::string> InitRequests(const Fixture& fixture) {
  std::vector<std::string> urls;
  for (const penumbra::HttpRequest& request : fixture.transport->Requests()) {
    if (request.url.ends_with("/init.mp4")) {
      urls.push_back(request.url);
    }
  }
  return urls;
}

TEST(SegmentFetcherTest, SuccessorInitialisationIsFetchedBeforeTheBoundary) {
  Fixture fixture;
  fixture.policy->Set(Seconds(20), Seconds(20));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(2))));
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v2"));
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4",
                          "https://cdn.test/v2/init.mp4"));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 1U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 1U);
  fixture.Run([&] {
    StreamSelection selection;
    selection.track = MakeSuccessor("https://cdn.test/v2").track;
    selection.period_start = Seconds(8);
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4",
                          "https://cdn.test/v2/init.mp4"));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 2U);
  ASSERT_GE(fixture.sink->events.size(), 2U);
  const auto handover_init = std::ranges::find_if(
      fixture.sink->events.rbegin(), fixture.sink->events.rend(),
      [](const Event& event) { return event.kind == Event::Kind::kInit; });
  ASSERT_NE(handover_init, fixture.sink->events.rend());
  EXPECT_TRUE(handover_init->from_cache);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3));
}

TEST(SegmentFetcherTest, SuccessorInitialisationWaitsForTheLastSegment) {
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(3))));
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v2"));
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4"));
  fixture.Run([&] {
    fixture.policy->Set(Seconds(12), Seconds(12));
    fixture.fetcher->OnBufferChanged();
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4",
                          "https://cdn.test/v2/init.mp4"));
}

TEST(SegmentFetcherTest, SuccessorInitialisationIsNotFetchedAgainWhenCached) {
  Fixture fixture;
  fixture.policy->Set(Seconds(12), Seconds(12));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(2))));
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v1"));
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4"));
}

TEST(SegmentFetcherTest, FailedSuccessorPrefetchDoesNotFailTheStream) {
  Fixture fixture;
  fixture.policy->Set(Seconds(12), Seconds(12));
  FetchConfig config;
  config.max_media_requests_per_stream = 2;
  fixture.Create(config);
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(2))));
  fixture.Run([&] {
    ASSERT_TRUE(fixture.transport->SetScript(BodyScript(500, 404)).ok());
  });
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v2"));
  });
  fixture.Settle();
  EXPECT_TRUE(fixture.sink->errors.empty());
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
}

TEST(SegmentFetcherTest, ClearingTheSuccessorStopsThePrefetch) {
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(3))));
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v2"));
    fixture.fetcher->SetSuccessor(StreamKind::kVideo, std::nullopt);
    fixture.policy->Set(Seconds(20), Seconds(20));
    fixture.fetcher->OnBufferChanged();
  });
  fixture.Settle();
  EXPECT_THAT(InitRequests(fixture),
              ElementsAre("https://cdn.test/v1/init.mp4"));
}

TEST(SegmentFetcherTest, ASelectionDiscardsAnEarlierSuccessor) {
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(3))));
  fixture.Run([&] {
    fixture.fetcher->SetSuccessor(StreamKind::kVideo,
                                  MakeSuccessor("https://cdn.test/v2"));
    StreamSelection selection;
    selection.track = MakeTrack("v1b", StreamKind::kVideo,
                                MakeIndex(IndexOptions().Count(3)));
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kCancelInFlight)
                    .ok());
    fixture.policy->Set(Seconds(20), Seconds(20));
    fixture.fetcher->OnBufferChanged();
  });
  fixture.Settle();
  const std::vector<std::string> inits = InitRequests(fixture);
  EXPECT_EQ(std::ranges::find(inits, "https://cdn.test/v2/init.mp4"),
            inits.end());
}

TEST(SegmentFetcherTest, FutureGapCanBeFilledBeforePrefetchWindowReachesIt) {
  const auto initial = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.m4s\n"
      "#EXT-X-GAP\n#EXTINF:4,\nhttps://cdn.test/seg1.m4s\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto snapshot = manifest::RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  const auto initial_track =
      (*snapshot)->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(StreamKind::kVideo, initial_track, SwitchMode::kAfterInFlight,
                 true);
  fixture.Settle();
  EXPECT_THAT(fixture.Log(), ElementsAre("media https://cdn.test/seg0.m4s"));
  const auto updated = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.m4s\n"
      "#EXTINF:4,\nhttps://cdn.test/seg1.m4s\n");
  ASSERT_TRUE(updated.ok()) << updated.status();
  const auto refreshed = manifest::RefreshPresentation(*snapshot, *updated);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  const auto refreshed_track =
      (*refreshed)->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  fixture.Run([&] {
    EXPECT_TRUE(
        fixture.fetcher->UpdateTrack(StreamKind::kVideo, refreshed_track, true)
            .ok());
    fixture.policy->Set(Seconds(8), Seconds(8));
    fixture.fetcher->OnBufferChanged();
  });
  fixture.Settle();
  EXPECT_THAT(fixture.Log(), ElementsAre("media https://cdn.test/seg0.m4s",
                                         "media https://cdn.test/seg1.m4s"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
}

TEST(SegmentFetcherTest, RefreshMarksFutureSegmentAsGapBeforeItIsRequested) {
  const auto initial = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.m4s\n"
      "#EXTINF:4,\nhttps://cdn.test/seg1.m4s\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto snapshot = manifest::RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  Fixture fixture;
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 (*snapshot)->periods.at(0)->switching_sets.at(0)->tracks.at(0),
                 SwitchMode::kAfterInFlight, true);
  fixture.Settle();
  const auto updated = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://cdn.test/seg0.m4s\n"
      "#EXT-X-GAP\n#EXTINF:4,\nhttps://cdn.test/seg1.m4s\n");
  ASSERT_TRUE(updated.ok()) << updated.status();
  const auto refreshed = manifest::RefreshPresentation(*snapshot, *updated);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  const auto track =
      (*refreshed)->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  fixture.Run([&] {
    EXPECT_TRUE(
        fixture.fetcher->UpdateTrack(StreamKind::kVideo, track, true).ok());
    fixture.policy->Set(Seconds(8), Seconds(8));
    fixture.fetcher->OnBufferChanged();
  });
  fixture.Settle();
  EXPECT_THAT(fixture.Log(), ElementsAre("media https://cdn.test/seg0.m4s"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), ElementsAre(0));
}

TEST(SegmentFetcherTest, SharedKeyUriIsFetchedOnceAcrossStreams) {
  Fixture fixture;
  auto crypto = std::make_shared<PassThroughCryptoProvider>();
  fixture.sink->stream_media = true;
  ASSERT_TRUE(fixture.transport->SetScript(EncryptedBodyScript()).ok());
  fixture.Run([&fixture, &crypto] {
    FetcherDependencies dependencies;
    dependencies.transport = fixture.transport;
    dependencies.crypto = crypto;
    dependencies.runner = fixture.runner;
    dependencies.sink = fixture.sink;
    dependencies.policy = fixture.policy;
    dependencies.timing = fixture.timing;
    dependencies.resolver = fixture.resolver;
    auto created =
        SegmentFetcher::Create(std::move(dependencies), FetchConfig{});
    ASSERT_TRUE(created.ok()) << created.status();
    fixture.fetcher = *std::move(created);
  });
  fixture.Select(StreamKind::kVideo, MakeTrack("video", StreamKind::kVideo,
                                               MakeEncryptedIndex(1, "video")));
  fixture.Select(StreamKind::kAudio, MakeTrack("audio", StreamKind::kAudio,
                                               MakeEncryptedIndex(2, "audio")));
  fixture.Settle();
  size_t key_requests = 0;
  for (const penumbra::HttpRequest& request : fixture.transport->Requests()) {
    if (request.url == "https://cdn.test/shared.key") {
      ++key_requests;
    }
  }
  EXPECT_EQ(key_requests, 1U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), ElementsAre(1));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kAudio), ElementsAre(2));
  EXPECT_THAT(fixture.sink->media_chunk_sizes, SizeIs(2));
  ASSERT_THAT(crypto->ivs, SizeIs(2));
  EXPECT_EQ(crypto->ivs[0].size(), 16U);
  EXPECT_EQ(crypto->ivs[0][15], 1U);
  EXPECT_EQ(crypto->ivs[1][15], 2U);
}

void ExpectKeyPlaybackCmcd(const penumbra::HttpRequest& request, int mode,
                           bool dynamic, const std::string& key_url) {
  const bool key = request.request_class == penumbra::RequestClass::kManifest;
  if (!key) {
    EXPECT_EQ(request.url.find("token=x"), std::string::npos);
    EXPECT_EQ(request.url.find("ot%3Dk"), std::string::npos);
  }
  if (mode == 0) {
    EXPECT_TRUE(request.headers.empty());
    EXPECT_EQ(request.url.find("CMCD="), std::string::npos);
    if (key) {
      EXPECT_EQ(request.url, key_url);
    }
  } else if (mode == 1) {
    ASSERT_EQ(request.headers.size(), 2U);
    EXPECT_EQ(request.headers[1].name, "CMCD-Session");
    EXPECT_EQ(
        request.headers[1].value,
        absl::StrCat("sf=h,sid=\"playback-session\",st=", dynamic ? "l" : "v"));
    if (key) {
      EXPECT_EQ(request.url, key_url);
      EXPECT_EQ(request.headers[0].name, "CMCD-Object");
      EXPECT_EQ(request.headers[0].value, "ot=k");
    }
  } else {
    EXPECT_TRUE(request.headers.empty());
    EXPECT_NE(request.url.find("sid%3D%22playback-session%22"),
              std::string::npos);
    if (key) {
      EXPECT_EQ(request.url,
                absl::StrCat("https://cdn.test/shared.key?token=x&CMCD="
                             "ot%3Dk%2Csf%3Dh%2C"
                             "sid%3D%22playback-session%22%2Cst%3D",
                             dynamic ? "l" : "v", "#f"));
    }
  }
}

TEST(SegmentFetcherTest,
     KeyCmcdUsesPlaybackSessionWithoutChangingCacheIdentity) {
  for (const bool dynamic : {false, true}) {
    for (const int mode : {0, 1, 2}) {
      SCOPED_TRACE(absl::StrCat("mode=", mode, ", dynamic=", dynamic));
      Fixture fixture;
      auto crypto = std::make_shared<PassThroughCryptoProvider>();
      ASSERT_TRUE(fixture.transport->SetScript(EncryptedBodyScript()).ok());
      FetchConfig config;
      if (mode != 0) {
        config.cmcd = CmcdConfig{.query = mode == 2,
                                 .session_id = "playback-session",
                                 .format = CmcdFormat::kHls,
                                 .content_id = {},
                                 .playback_state = {}};
      }
      fixture.Run([&] {
        FetcherDependencies dependencies;
        dependencies.transport = fixture.transport;
        dependencies.crypto = crypto;
        dependencies.runner = fixture.runner;
        dependencies.sink = fixture.sink;
        dependencies.policy = fixture.policy;
        auto created = SegmentFetcher::Create(std::move(dependencies), config);
        ASSERT_TRUE(created.ok()) << created.status();
        fixture.fetcher = *std::move(created);
      });
      const std::string key_url = "https://cdn.test/shared.key?token=x#f";
      fixture.Select(StreamKind::kVideo,
                     MakeTrack("video", StreamKind::kVideo,
                               MakeEncryptedIndex(1, "video", key_url)),
                     SwitchMode::kAfterInFlight, dynamic);
      fixture.Select(StreamKind::kAudio,
                     MakeTrack("audio", StreamKind::kAudio,
                               MakeEncryptedIndex(2, "audio", key_url)),
                     SwitchMode::kAfterInFlight, dynamic);
      fixture.Settle();
      ASSERT_TRUE(fixture.sink->errors.empty());
      EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
                  ElementsAre(1));
      EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kAudio),
                  ElementsAre(2));
      fixture.Run(
          [&] { static_cast<void>(fixture.fetcher->Seek(Seconds(0))); });
      fixture.Settle();
      ASSERT_TRUE(fixture.sink->errors.empty());
      size_t key_requests = 0;
      for (const auto& request : fixture.transport->Requests()) {
        if (request.request_class == penumbra::RequestClass::kManifest) {
          ++key_requests;
        }
        ExpectKeyPlaybackCmcd(request, mode, dynamic, key_url);
      }
      EXPECT_EQ(key_requests, 1U);
      EXPECT_THAT(crypto->keys, SizeIs(4));
    }
  }
}

TEST(SegmentFetcherTest, RejectsExistingKeyCmcdQueryBeforeDispatch) {
  for (const std::string parameter : {"CMCD", "%43MCD"}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kHls,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(
        StreamKind::kVideo,
        MakeTrack("video", StreamKind::kVideo,
                  MakeEncryptedIndex(
                      1, "video",
                      "https://cdn.test/key?token=x&" + parameter + "=old#f")));
    EXPECT_TRUE(fixture.transport->Requests().empty());
    ASSERT_THAT(fixture.sink->errors, SizeIs(1));
    EXPECT_EQ(fixture.sink->errors.front().code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(SegmentFetcherTest, InvalidPaddingCarriesMediaCorruptDetail) {
  Fixture fixture;
  auto crypto = std::make_shared<InvalidPaddingCryptoProvider>();
  ASSERT_TRUE(fixture.transport->SetScript(EncryptedBodyScript()).ok());
  fixture.Run([&fixture, &crypto] {
    FetcherDependencies dependencies;
    dependencies.transport = fixture.transport;
    dependencies.crypto = crypto;
    dependencies.runner = fixture.runner;
    dependencies.sink = fixture.sink;
    dependencies.policy = fixture.policy;
    dependencies.timing = fixture.timing;
    dependencies.resolver = fixture.resolver;
    auto created =
        SegmentFetcher::Create(std::move(dependencies), FetchConfig{});
    ASSERT_TRUE(created.ok()) << created.status();
    fixture.fetcher = *std::move(created);
  });
  fixture.Select(StreamKind::kVideo, MakeTrack("video", StreamKind::kVideo,
                                               MakeEncryptedIndex(1, "video")));
  fixture.Settle();
  ASSERT_THAT(fixture.sink->errors, SizeIs(1));
  auto detail = base::GetErrorDetail(fixture.sink->errors.front());
  ASSERT_TRUE(detail.ok());
  ASSERT_TRUE(detail->has_value());
  EXPECT_EQ(detail->value().code, base::ErrorCode::kMediaCorrupt);
  EXPECT_EQ(fixture.sink->errors.front().message(),
            "LUX-3001: Media data is corrupt");
}

TEST(SegmentFetcherTest, KeyRotationFetchesUpdatedTagForTheSameUri) {
  Fixture fixture;
  auto crypto = std::make_shared<PassThroughCryptoProvider>();
  ASSERT_TRUE(fixture.transport->SetScript(EncryptedBodyScript()).ok());
  fixture.Run([&fixture, &crypto] {
    FetcherDependencies dependencies;
    dependencies.transport = fixture.transport;
    dependencies.crypto = crypto;
    dependencies.runner = fixture.runner;
    dependencies.sink = fixture.sink;
    dependencies.policy = fixture.policy;
    dependencies.timing = fixture.timing;
    dependencies.resolver = fixture.resolver;
    auto created =
        SegmentFetcher::Create(std::move(dependencies), FetchConfig{});
    ASSERT_TRUE(created.ok()) << created.status();
    fixture.fetcher = *std::move(created);
  });
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("video", StreamKind::kVideo, MakeRotatingIndex()));
  fixture.Settle();
  size_t key_requests = 0;
  for (const penumbra::HttpRequest& request : fixture.transport->Requests()) {
    if (request.url == "https://cdn.test/rotating.key") {
      ++key_requests;
    }
  }
  EXPECT_EQ(key_requests, 2U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(1, 2));
  ASSERT_THAT(crypto->ivs, SizeIs(2));
  EXPECT_EQ(crypto->ivs[0][15], 1U);
  EXPECT_EQ(crypto->ivs[1][15], 2U);
}

TEST(SegmentFetcherTest, InsecureKeyUriRequiresOptIn) {
  Fixture fixture;
  fixture.Create();
  auto track =
      MakeTrack("video", StreamKind::kVideo,
                MakeEncryptedIndex(1, "video", "http://cdn.test/shared.key"));
  fixture.Run([&fixture, &track] {
    StreamSelection selection;
    selection.track = track;
    selection.base_url = "https://cdn.test/list.m3u8";
    ASSERT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->events, SizeIs(1));
  EXPECT_EQ(fixture.sink->events.front().kind, Event::Kind::kError);
  EXPECT_TRUE(fixture.transport->Requests().empty());
}

TEST(SegmentFetcherTest, DeliversInSequenceOrderAfterInit) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  ASSERT_GE(fixture.sink->events.size(), 2U);
  EXPECT_EQ(fixture.sink->events[0].kind, Event::Kind::kInit);
  EXPECT_EQ(fixture.sink->events[1].kind, Event::Kind::kMedia);
  EXPECT_EQ(fixture.sink->events[1].bytes, 1000U);
}

TEST(SegmentFetcherTest, InitSegmentIsFetchedOncePerRepresentation) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  fixture.Run([&fixture] { fixture.fetcher->Seek(Seconds(0)); });
  fixture.Settle();
  size_t init_requests = 0;
  for (const std::string& line : fixture.Log()) {
    if (line.starts_with("init ")) {
      ++init_requests;
    }
  }
  EXPECT_EQ(init_requests, 1U);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kInit), 2U);
  EXPECT_TRUE(fixture.sink->events.back().kind == Event::Kind::kEnd);
  size_t cached = 0;
  for (const Event& event : fixture.sink->events) {
    if (event.kind == Event::Kind::kInit && event.from_cache) {
      ++cached;
    }
  }
  EXPECT_EQ(cached, 1U);
  size_t cache_size = 0;
  fixture.Run([&] { cache_size = fixture.fetcher->InitCacheSize(); });
  EXPECT_EQ(cache_size, 1U);
}

TEST(SegmentFetcherTest, SeekDropsEverythingRequestedBeforeIt) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.transport->Pump(3);
  uint64_t generation = 0;
  fixture.Run([&] { generation = fixture.fetcher->Seek(Seconds(24)); });
  fixture.policy->Set(Seconds(32), Seconds(40));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  fixture.Settle();
  const std::vector<int64_t> sequences =
      fixture.sink->MediaSequences(StreamKind::kVideo);
  ASSERT_FALSE(sequences.empty());
  EXPECT_EQ(sequences.front(), 6);
  for (const Event& event : fixture.sink->events) {
    EXPECT_EQ(event.generation, generation);
    if (event.kind == Event::Kind::kMedia) {
      EXPECT_GE(event.sequence, 6);
    }
  }
}

TEST(SegmentFetcherTest, SeekCancelsInFlightRequests) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  EXPECT_GT(fixture.InFlight(), 0U);
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Run([&] { fixture.fetcher->Seek(Seconds(20)); });
  EXPECT_EQ(fixture.InFlight(), 0U);
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
}

std::optional<uint64_t> RestartStream(Fixture& fixture, StreamKind kind,
                                      int64_t earliest, int64_t latest,
                                      RestartAlignment alignment) {
  std::optional<uint64_t> generation;
  fixture.Run([&] {
    generation =
        fixture.fetcher->RestartStream(kind, {.earliest = Seconds(earliest),
                                              .latest = Seconds(latest),
                                              .alignment = alignment});
  });
  return generation;
}

std::vector<int64_t> MediaSequencesAfterRestart(Fixture& fixture,
                                                StreamKind kind,
                                                uint64_t generation) {
  std::vector<int64_t> sequences;
  for (const Event& event : fixture.sink->events) {
    if (event.kind == Event::Kind::kMedia && event.stream == kind &&
        event.generation == generation) {
      sequences.push_back(event.sequence);
    }
  }
  return sequences;
}

class RestartStreamTest : public ::testing::Test {
 protected:
  void SelectVideo(size_t count = 10) {
    fixture.Create();
    fixture.policy->Set(Seconds(8), Seconds(8));
    fixture.Select(StreamKind::kVideo,
                   MakeTrack("v1", StreamKind::kVideo,
                             MakeIndex(IndexOptions().Count(count))));
    fixture.Settle();
    fixture.sink->events.clear();
  }

  void Resume() {
    fixture.policy->Set(Seconds(80), Seconds(80));
    fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
    fixture.Settle();
  }

  Fixture fixture;
};

TEST(SegmentFetcherTest, AHoldKeepsASelectionFromRequestingAnything) {
  Fixture fixture;
  fixture.Create();
  std::optional<SegmentFetcher::Hold> hold;
  fixture.Run([&] { hold.emplace(fixture.fetcher->HoldScheduling()); });
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  EXPECT_EQ(fixture.InFlight(), 0U);
  EXPECT_TRUE(fixture.transport->Requests().empty());
  fixture.Run([&] { hold.reset(); });
  EXPECT_GT(fixture.InFlight(), 0U);
}

TEST(SegmentFetcherTest, SchedulingResumesWhenTheLastHoldIsReleased) {
  Fixture fixture;
  fixture.Create();
  std::optional<SegmentFetcher::Hold> first;
  std::optional<SegmentFetcher::Hold> second;
  fixture.Run([&] {
    first.emplace(fixture.fetcher->HoldScheduling());
    second.emplace(fixture.fetcher->HoldScheduling());
  });
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.Run([&] { first.reset(); });
  EXPECT_EQ(fixture.InFlight(), 0U);
  fixture.Run([&] { second.reset(); });
  EXPECT_GT(fixture.InFlight(), 0U);
}

TEST(SegmentFetcherTest, AMovedHoldReleasesOnlyOnce) {
  Fixture fixture;
  fixture.Create();
  std::optional<SegmentFetcher::Hold> original;
  std::optional<SegmentFetcher::Hold> other;
  fixture.Run([&] {
    original.emplace(fixture.fetcher->HoldScheduling());
    other.emplace(fixture.fetcher->HoldScheduling());
  });
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.Run([&] {
    const SegmentFetcher::Hold moved(std::move(*original));
    original.reset();
    EXPECT_EQ(fixture.InFlight(), 0U);
  });
  EXPECT_EQ(fixture.InFlight(), 0U);
  fixture.Run([&] { other.reset(); });
  EXPECT_GT(fixture.InFlight(), 0U);
}

TEST(SegmentFetcherTest,
     ARestartInstalledUnderAHoldRequestsOnlyTheNewPosition) {
  Fixture fixture;
  fixture.Create();
  fixture.policy->Set(Seconds(80), Seconds(80));
  std::optional<SegmentFetcher::Hold> hold;
  fixture.Run([&] { hold.emplace(fixture.fetcher->HoldScheduling()); });
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 24, 40,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  EXPECT_TRUE(fixture.transport->Requests().empty());
  fixture.Run([&] { hold.reset(); });
  fixture.Settle();
  const std::vector<int64_t> sequences =
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation);
  ASSERT_FALSE(sequences.empty());
  EXPECT_EQ(sequences.front(), 6);
  EXPECT_TRUE(
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, 0).empty());
}

TEST_F(RestartStreamTest, TheSegmentContainingTheEarliestTimeIsFetchedFirst) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 22, 30,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  const std::vector<int64_t> sequences =
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation);
  ASSERT_FALSE(sequences.empty());
  EXPECT_EQ(sequences.front(), 5);
  EXPECT_EQ(sequences.back(), 9);
}

TEST_F(RestartStreamTest,
       TheFirstSegmentAtOrAfterTheEarliestTimeIsFetchedFirst) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 22, 40,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_EQ(MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation)
                .front(),
            6);
}

TEST_F(RestartStreamTest, ASegmentStartingAtTheEarliestTimeIsUsed) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 24, 40,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_EQ(MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation)
                .front(),
            6);
}

TEST_F(RestartStreamTest, NeverStartsPastTheSegmentContainingTheLatestTime) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 22, 23,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_EQ(MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation)
                .front(),
            5);
}

TEST_F(RestartStreamTest,
       TheLastSegmentIsUsedWhenNoneStartsAfterTheEarliestTime) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 38, 39,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_EQ(
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation),
      (std::vector<int64_t>{9}));
}

TEST_F(RestartStreamTest, AnEarliestTimeBeyondTheIndexEndsTheStream) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 60, 70,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_TRUE(
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation)
          .empty());
  ASSERT_FALSE(fixture.sink->events.empty());
  EXPECT_EQ(fixture.sink->events.back().kind, Event::Kind::kEnd);
  EXPECT_EQ(fixture.sink->events.back().generation, *generation);
}

TEST_F(RestartStreamTest,
       InFlightRequestsAreCancelledAndNothingStartsUntilScheduled) {
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  ASSERT_GT(fixture.InFlight(), 0U);
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 20, 30,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  EXPECT_EQ(fixture.InFlight(), 0U);
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
  fixture.policy->Set(Seconds(80), Seconds(80));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  EXPECT_GT(fixture.InFlight(), 0U);
}

TEST_F(RestartStreamTest, NothingFromTheEarlierPositionIsDelivered) {
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.transport->Pump(2);
  fixture.sink->events.clear();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 28, 36,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  for (const Event& event : fixture.sink->events) {
    EXPECT_EQ(event.generation, *generation);
    if (event.kind == Event::Kind::kMedia) {
      EXPECT_GE(event.sequence, 7);
    }
  }
}

TEST_F(RestartStreamTest,
       TheInitialisationSegmentIsDeliveredAgainFromTheCache) {
  SelectVideo();
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 20, 30,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  ASSERT_FALSE(fixture.sink->events.empty());
  EXPECT_EQ(fixture.sink->events.front().kind, Event::Kind::kInit);
  EXPECT_TRUE(fixture.sink->events.front().from_cache);
  EXPECT_EQ(fixture.sink->events.front().generation, *generation);
  size_t init_requests = 0;
  for (const std::string& line : fixture.Log()) {
    if (line.starts_with("init ")) {
      ++init_requests;
    }
  }
  EXPECT_EQ(init_requests, 1U);
}

TEST_F(RestartStreamTest, TheOtherStreamKeepsItsRequestsAndItsGeneration) {
  fixture.Create();
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(IndexOptions().Base("https://cdn.test/a1").Count(10))));
  fixture.Settle();
  fixture.policy->Set(Seconds(8), Seconds(8));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  fixture.sink->events.clear();
  const size_t video_in_flight = fixture.InFlight();
  const auto generation =
      RestartStream(fixture, StreamKind::kAudio, 24, 32,
                    RestartAlignment::kSegmentContainingEarliest);
  ASSERT_TRUE(generation.has_value());
  EXPECT_LE(fixture.InFlight(), video_in_flight);
  Resume();
  const std::vector<int64_t> video =
      MediaSequencesAfterRestart(fixture, StreamKind::kVideo, 0);
  EXPECT_TRUE(video.empty());
  for (const Event& event : fixture.sink->events) {
    if (event.stream == StreamKind::kAudio) {
      EXPECT_EQ(event.generation, *generation);
    } else {
      EXPECT_LT(event.generation, *generation);
    }
  }
  const std::vector<int64_t> audio =
      MediaSequencesAfterRestart(fixture, StreamKind::kAudio, *generation);
  ASSERT_FALSE(audio.empty());
  EXPECT_EQ(audio.front(), 6);
}

TEST_F(RestartStreamTest, ADeferredIndexIsResolvedBeforeTheStartIsChosen) {
  fixture.resolver->index = MakeIndex(IndexOptions().Count(10).NoInit());
  fixture.Create();
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"));
  const auto generation =
      RestartStream(fixture, StreamKind::kVideo, 22, 40,
                    RestartAlignment::kFirstSegmentAtOrAfterEarliest);
  ASSERT_TRUE(generation.has_value());
  Resume();
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 1U);
  EXPECT_EQ(MediaSequencesAfterRestart(fixture, StreamKind::kVideo, *generation)
                .front(),
            6);
}

TEST_F(RestartStreamTest,
       ASelectionDropsTheAlignmentOfARestartThatWaitsForItsIndex) {
  fixture.resolver->index = MakeIndex(IndexOptions().Count(10).NoInit());
  fixture.Create();
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"));
  ASSERT_TRUE(RestartStream(fixture, StreamKind::kVideo, 22, 40,
                            RestartAlignment::kFirstSegmentAtOrAfterEarliest)
                  .has_value());
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack(
          "v2", StreamKind::kVideo,
          MakeIndex(IndexOptions().Base("https://cdn.test/v2").Count(10))),
      SwitchMode::kCancelInFlight);
  Resume();
  const std::vector<int64_t> sequences =
      fixture.sink->MediaSequences(StreamKind::kVideo);
  ASSERT_FALSE(sequences.empty());
  EXPECT_EQ(sequences.front(), 5);
}

TEST_F(RestartStreamTest, RefusesWhatItCannotRestartAndChangesNothing) {
  fixture.Create();
  EXPECT_FALSE(RestartStream(fixture, StreamKind::kVideo, 0, 4,
                             RestartAlignment::kSegmentContainingEarliest)
                   .has_value());
  SelectVideo();
  EXPECT_FALSE(RestartStream(fixture, StreamKind::kAudio, 0, 4,
                             RestartAlignment::kSegmentContainingEarliest)
                   .has_value());
  EXPECT_FALSE(RestartStream(fixture, StreamKind::kVideo, 8, 4,
                             RestartAlignment::kSegmentContainingEarliest)
                   .has_value());
  std::optional<uint64_t> unknown;
  fixture.Run([&] {
    unknown = fixture.fetcher->RestartStream(
        StreamKind::kVideo,
        {.earliest = penumbra::MediaTime::Unknown(),
         .latest = Seconds(4),
         .alignment = RestartAlignment::kSegmentContainingEarliest});
  });
  EXPECT_FALSE(unknown.has_value());
  Resume();
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo),
            (std::vector<int64_t>{2, 3, 4, 5, 6, 7, 8, 9}));
}

TEST_F(RestartStreamTest, AFailedStreamRefusesARestart) {
  penumbra::test::HttpScript failing = BodyScript();
  failing.status = 404;
  ASSERT_TRUE(fixture.transport->SetScript(failing).ok());
  fixture.Create();
  fixture.policy->Set(Seconds(80), Seconds(80));
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().NoInit().Count(3))));
  fixture.Settle();
  ASSERT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kError);
  EXPECT_FALSE(RestartStream(fixture, StreamKind::kVideo, 4, 8,
                             RestartAlignment::kSegmentContainingEarliest)
                   .has_value());
}

TEST(SegmentFetcherTest, ConcurrencyLimitsAreNeverExceeded) {
  Fixture fixture;
  FetchConfig config;
  config.max_concurrent_requests = 3;
  config.max_media_requests = 2;
  config.max_prefetch_requests = 1;
  fixture.Create(config);
  fixture.policy->Set(Seconds(8), Seconds(40));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(IndexOptions().Base("https://cdn.test/a1").Count(10))));
  size_t maximum = 0;
  fixture.Settle(&maximum);
  EXPECT_LE(maximum, 3U);
  EXPECT_GE(maximum, 1U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), SizeIs(10));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kAudio), SizeIs(10));
}

void ExpectASwitchWithQueuedSegmentsBetweenRequestsLeavesNoGap(
    const std::shared_ptr<const manifest::Track>& first,
    const std::shared_ptr<const manifest::Track>& second,
    const std::string& base_url) {
  Fixture fixture;
  FetchConfig config;
  config.max_media_requests = 2;
  config.max_prefetch_requests = 2;
  fixture.Create(config);
  fixture.policy->Set(Seconds(12), Seconds(28));
  const auto select = [&](const std::shared_ptr<const manifest::Track>& track) {
    fixture.Run([&] {
      StreamSelection selection;
      selection.track = track;
      selection.base_url = base_url;
      EXPECT_TRUE(fixture.fetcher
                      ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                    SwitchMode::kAfterInFlight)
                      .ok());
    });
  };
  select(first);
  select(second);
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4, 5, 6));
  std::vector<std::string> tracks;
  for (const Event& event : fixture.sink->events) {
    if (event.kind == Event::Kind::kMedia) {
      tracks.push_back(event.track);
    }
  }
  EXPECT_THAT(tracks, ElementsAre(first->id.Value(), first->id.Value(),
                                  first->id.Value(), first->id.Value(),
                                  first->id.Value(), second->id.Value(),
                                  second->id.Value()));
  std::vector<std::string> media_urls;
  for (const penumbra::HttpRequest& request : fixture.transport->Requests()) {
    if (request.url.ends_with(".m4s")) {
      media_urls.push_back(request.url);
    }
  }
  std::ranges::sort(media_urls);
  EXPECT_EQ(std::ranges::adjacent_find(media_urls), media_urls.end());
}

TEST(SegmentFetcherTest, ASwitchAfterInFlightLeavesNoGapBetweenRenditions) {
  ExpectASwitchWithQueuedSegmentsBetweenRequestsLeavesNoGap(
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))),
      MakeTrack(
          "v2", StreamKind::kVideo,
          MakeIndex(IndexOptions().Base("https://cdn.test/v2").Count(10))),
      "");
}

TEST(SegmentFetcherTest, ADashSwitchAfterInFlightLeavesNoGapBetweenRenditions) {
  const auto presentation = manifest::ParseDashMpd(
      "<?xml version='1.0'?>"
      "<MPD xmlns='urn:mpeg:dash:schema:mpd:2011' type='static' "
      "mediaPresentationDuration='PT40S' minBufferTime='PT2S' "
      "profiles='urn:mpeg:dash:profile:isoff-live:2011'>"
      "<Period><AdaptationSet mimeType='video/mp4' segmentAlignment='true'>"
      "<SegmentTemplate timescale='1' duration='4' startNumber='0' "
      "initialization='$RepresentationID$/init.mp4' "
      "media='$RepresentationID$/seg$Number$.m4s'/>"
      "<Representation id='v1' bandwidth='2000000' width='1280' height='720' "
      "codecs='avc1.64001f'/>"
      "<Representation id='v2' bandwidth='500000' width='640' height='360' "
      "codecs='avc1.64001f'/>"
      "</AdaptationSet></Period></MPD>",
      "https://cdn.test/");
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  const auto& tracks =
      presentation->periods.at(0)->switching_sets.at(0)->tracks;
  ASSERT_EQ(tracks.size(), 2U);
  ExpectASwitchWithQueuedSegmentsBetweenRequestsLeavesNoGap(
      tracks.at(0), tracks.at(1), "https://cdn.test/");
}

TEST(SegmentFetcherTest, PerHostLimitHoldsRequestsBack) {
  Fixture fixture;
  FetchConfig config;
  config.max_concurrent_requests_per_host = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  EXPECT_EQ(fixture.InFlight(), 1U);
  size_t maximum = 0;
  fixture.Settle(&maximum);
  EXPECT_EQ(maximum, 1U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4));
}

TEST(SegmentFetcherTest, PerClassCapsApply) {
  Fixture fixture;
  FetchConfig config;
  config.max_media_requests = 1;
  config.max_prefetch_requests = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("init https://cdn.test/v1/init.mp4",
                          "media https://cdn.test/v1/seg0.m4s",
                          "prefetch https://cdn.test/v1/seg2.m4s"));
}

TEST(SegmentFetcherTest, ManifestAndInitRequestsGoBeforeMedia) {
  Fixture fixture;
  FetchConfig config;
  config.max_concurrent_requests = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  EXPECT_THAT(fixture.Log(), ElementsAre("init https://cdn.test/v1/init.mp4"));
}

TEST(SegmentFetcherTest, ASampleCarriesTheBytesAndTimeOfTheLink) {
  Fixture fixture;
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  ASSERT_FALSE(fixture.timing->samples.empty());
  const TransferSample& first = fixture.timing->samples.front();
  EXPECT_EQ(first.kind, StreamKind::kVideo);
  EXPECT_EQ(first.request_class, penumbra::RequestClass::kInit);
  EXPECT_EQ(first.bytes, 1000U);
  EXPECT_EQ(first.time_to_first_byte, absl::Milliseconds(50));
  EXPECT_EQ(first.transfer_time, absl::Milliseconds(200));
}

penumbra::test::HttpScript LinkScript(size_t body_bytes, absl::Duration end) {
  penumbra::test::HttpScript script;
  script.request_start = absl::ZeroDuration();
  script.response_start = absl::ZeroDuration();
  penumbra::HttpChunk chunk;
  chunk.data =
      penumbra::SharedBytes::Adopt(std::vector<uint8_t>(body_bytes, 1));
  chunk.arrival_time = end;
  script.chunks.push_back(std::move(chunk));
  script.completion = end;
  return script;
}

TEST(SegmentFetcherTest, NetworkIntervalExcludesDelayedBodyDelivery) {
  Fixture fixture;
  auto script = LinkScript(1000, absl::Milliseconds(500));
  script.response_start = absl::Milliseconds(250);
  script.network_interval = penumbra::HttpNetworkInterval{
      .start = absl::Milliseconds(40), .end = absl::Milliseconds(300)};
  ASSERT_TRUE(fixture.transport->SetScript(std::move(script)).ok());
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(1).NoInit())));
  fixture.Run([&] { EXPECT_EQ(fixture.transport->Pump(2), 2U); });
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(
              IndexOptions().Base("https://cdn.test/a1").Count(1).NoInit())));
  EXPECT_EQ(fixture.InFlight(), 2U);
  fixture.Run([&] { EXPECT_EQ(fixture.transport->Pump(1), 1U); });
  ASSERT_THAT(fixture.timing->samples, SizeIs(1));
  const TransferSample& sample = fixture.timing->samples.front();
  EXPECT_EQ(sample.bytes, 1000U);
  EXPECT_EQ(sample.time_to_first_byte, absl::Milliseconds(40));
  EXPECT_EQ(sample.transfer_time, absl::Milliseconds(260));
}

TEST(SegmentFetcherTest, OverlappingRequestsGiveOneSampleOfTheSharedLink) {
  Fixture fixture;
  ASSERT_TRUE(
      fixture.transport->SetScript(LinkScript(1'000'000, absl::Seconds(4)))
          .ok());
  fixture.policy->Set(Seconds(16), Seconds(16));
  FetchConfig config;
  config.max_media_requests_per_stream = 4;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(4).NoInit())));
  ASSERT_THAT(fixture.Log(), SizeIs(4));
  fixture.Run([&] { fixture.transport->Pump(); });
  ASSERT_THAT(fixture.timing->samples, SizeIs(1));
  const TransferSample& sample = fixture.timing->samples.front();
  EXPECT_EQ(sample.bytes, 4'000'000U);
  EXPECT_EQ(sample.transfer_time, absl::Seconds(4));
  EXPECT_EQ(sample.kind, StreamKind::kVideo);
  EXPECT_EQ(sample.request_class, penumbra::RequestClass::kMedia);
}

TEST(SegmentFetcherTest, ARequestIsInFlightPerStreamByDefault) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(5))));
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(IndexOptions().Base("https://cdn.test/a1").Count(5))));
  const auto started = [&](const std::string& track) {
    return std::ranges::count_if(fixture.Log(), [&](const std::string& line) {
      return line.starts_with("media ") &&
             line.find("/" + track + "/") != std::string::npos;
    });
  };
  const auto delivered = [&](StreamKind kind) {
    return static_cast<std::ptrdiff_t>(
        fixture.sink->MediaSequences(kind).size());
  };
  size_t steps = 0;
  do {
    EXPECT_LE(started("v1") - delivered(StreamKind::kVideo), 1);
    EXPECT_LE(started("a1") - delivered(StreamKind::kAudio), 1);
    ++steps;
    fixture.Run([&] { fixture.transport->Pump(1); });
  } while (fixture.InFlight() > 0 && steps < 1000);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kAudio),
              ElementsAre(0, 1, 2, 3, 4));
}

TEST(SegmentFetcherTest, ARaisedStreamLimitStartsMoreMediaRequests) {
  Fixture fixture;
  FetchConfig config;
  config.max_media_requests_per_stream = 2;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("init https://cdn.test/v1/init.mp4",
                          "media https://cdn.test/v1/seg0.m4s",
                          "media https://cdn.test/v1/seg1.m4s",
                          "prefetch https://cdn.test/v1/seg2.m4s",
                          "prefetch https://cdn.test/v1/seg3.m4s"));
}

TEST(SegmentFetcherTest, TheMediaRequestLimitPerStreamMustBePositive) {
  FetchConfig config;
  config.max_media_requests_per_stream = 0;
  EXPECT_FALSE(ValidateFetchConfig(config).ok());
  config.max_media_requests_per_stream = 1;
  EXPECT_TRUE(ValidateFetchConfig(config).ok());
}

TEST(SegmentFetcherTest, ACancelledRequestKeepsItsBytesForTheNextSample) {
  Fixture fixture;
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.policy->Set(Seconds(8), Seconds(8));
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(10).NoInit())));
  fixture.Run([&] { fixture.transport->Pump(2); });
  ASSERT_TRUE(fixture.timing->samples.empty());
  fixture.Run([&] { fixture.fetcher->Seek(Seconds(20)); });
  fixture.policy->Set(Seconds(28), Seconds(28));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  fixture.Settle();
  ASSERT_FALSE(fixture.timing->samples.empty());
  EXPECT_EQ(fixture.timing->samples.front().bytes, 1500U);
  uint64_t total = 0;
  for (const TransferSample& sample : fixture.timing->samples) {
    total += sample.bytes;
  }
  EXPECT_EQ(total % 500U, 0U);
}

TEST(SegmentFetcherTest, ACacheHitContributesNoBytesToASample) {
  Fixture fixture;
  penumbra::test::HttpScript script = BodyScript();
  script.cache_hit = true;
  ASSERT_TRUE(fixture.transport->SetScript(std::move(script)).ok());
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  EXPECT_THAT(fixture.timing->samples, IsEmpty());
  EXPECT_FALSE(fixture.timing->hints.empty());
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 5U);
}

TEST(SegmentFetcherTest, ADecisionPostedByTheSinkAppliesToTheNextMediaRequest) {
  Fixture fixture;
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.policy->Set(Seconds(8), Seconds(8));
  fixture.Create(config);
  const auto lower = MakeTrack(
      "v2", StreamKind::kVideo,
      MakeIndex(IndexOptions().Base("https://cdn.test/v2").Count(5).NoInit()));
  bool decided = false;
  fixture.timing->on_sample = [&](const TransferSample& sample) {
    static_cast<void>(sample);
    if (decided) {
      return;
    }
    decided = true;
    fixture.runner->PostTask([&] {
      StreamSelection selection;
      selection.track = lower;
      EXPECT_TRUE(fixture.fetcher
                      ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                    SwitchMode::kAfterInFlight)
                      .ok());
    });
  };
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(5).NoInit())));
  EXPECT_THAT(fixture.Log(), ElementsAre("media https://cdn.test/v1/seg0.m4s"));

  fixture.Run([&] { fixture.transport->Pump(4); });

  ASSERT_TRUE(decided);
  ASSERT_GE(fixture.Log().size(), 2U);
  EXPECT_EQ(fixture.Log().at(1), "media https://cdn.test/v2/seg1.m4s");
  for (const std::string& line : fixture.Log()) {
    EXPECT_EQ(line.find("v1/seg1.m4s"), std::string::npos) << line;
  }
}

TEST(SegmentFetcherTest, TheMediaSlotIsNotHeldWithoutATimingSink) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(3).NoInit())));
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2));
}

TEST(SegmentFetcherTest, AnIndexRequestGivesNoSample) {
  Fixture fixture;
  fixture.transport->SetSerialTimeline(true);
  fixture.resolver->index = MakeIndex(IndexOptions().Count(2).NoInit());
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"));
  fixture.Settle();
  ASSERT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 2U);
  uint64_t total = 0;
  for (const TransferSample& sample : fixture.timing->samples) {
    EXPECT_EQ(sample.request_class, penumbra::RequestClass::kMedia);
    total += sample.bytes;
  }
  EXPECT_EQ(total, 2000U);
}

TEST(SegmentFetcherTest, AKeyRequestFeedsTheLinkMeter) {
  Fixture fixture;
  fixture.transport->SetSerialTimeline(true);
  auto crypto = std::make_shared<PassThroughCryptoProvider>();
  fixture.sink->stream_media = true;
  ASSERT_TRUE(fixture.transport->SetScript(EncryptedBodyScript()).ok());
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Run([&] {
    FetcherDependencies dependencies;
    dependencies.transport = fixture.transport;
    dependencies.crypto = crypto;
    dependencies.runner = fixture.runner;
    dependencies.sink = fixture.sink;
    dependencies.policy = fixture.policy;
    dependencies.timing = fixture.timing;
    dependencies.resolver = fixture.resolver;
    auto created = SegmentFetcher::Create(std::move(dependencies), config);
    ASSERT_TRUE(created.ok()) << created.status();
    fixture.fetcher = *std::move(created);
  });
  fixture.Select(StreamKind::kVideo, MakeTrack("video", StreamKind::kVideo,
                                               MakeEncryptedIndex(1, "video")));
  fixture.Settle();
  const size_t requests = fixture.transport->Requests().size();
  ASSERT_GE(requests, 2U);
  uint64_t total = 0;
  size_t key_samples = 0;
  for (const TransferSample& sample : fixture.timing->samples) {
    total += sample.bytes;
    if (sample.request_class == penumbra::RequestClass::kManifest) {
      ++key_samples;
    }
  }
  EXPECT_EQ(total, 16U * requests);
  EXPECT_EQ(key_samples, 1U);
}

TEST(SegmentFetcherTest, ACacheHitOverlappingANetworkRequestLeavesNoBytes) {
  Fixture fixture;
  FetchConfig config;
  config.link_min_sample_bytes = 1;
  fixture.Create(config);
  penumbra::test::HttpScript network =
      LinkScript(1'000'000, absl::Milliseconds(1000));
  network.response_start = absl::Milliseconds(500);
  ASSERT_TRUE(fixture.transport->SetScript(std::move(network)).ok());
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(1).NoInit())));
  penumbra::test::HttpScript cached =
      LinkScript(4'000'000, absl::Milliseconds(2000));
  cached.chunks.front().arrival_time = absl::Milliseconds(100);
  cached.cache_hit = true;
  ASSERT_TRUE(fixture.transport->SetScript(std::move(cached)).ok());
  fixture.Select(
      StreamKind::kAudio,
      MakeTrack(
          "a1", StreamKind::kAudio,
          MakeIndex(
              IndexOptions().Base("https://cdn.test/a1").Count(1).NoInit())));
  ASSERT_THAT(fixture.Log(), SizeIs(2));

  fixture.Settle();

  ASSERT_THAT(fixture.timing->samples, SizeIs(1));
  const TransferSample& sample = fixture.timing->samples.front();
  EXPECT_EQ(sample.bytes, 1'000'000U);
  EXPECT_EQ(sample.transfer_time, absl::Milliseconds(500));
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo).size(), 1U);
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kAudio).size(), 1U);
}

TEST(SegmentFetcherTest, ResponseHintsCarryCmsdValuesOfMediaResponses) {
  Fixture fixture;
  penumbra::test::HttpScript script = BodyScript();
  script.headers.push_back(
      {.name = "CMSD-Dynamic", .value = "\"edge-1\";etp=4200;mb=3000"});
  ASSERT_TRUE(fixture.transport->SetScript(std::move(script)).ok());
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  ASSERT_FALSE(fixture.timing->hints.empty());
  for (const ResponseHints& hints : fixture.timing->hints) {
    EXPECT_EQ(hints.request_class, penumbra::RequestClass::kMedia);
    EXPECT_EQ(hints.cmsd_estimated_throughput_kbps, std::make_optional(4200));
    EXPECT_EQ(hints.cmsd_max_bitrate_kbps, std::make_optional(3000));
  }
}

TEST(SegmentFetcherTest, ResponseHintsWithoutCmsdHeadersCarryNoValues) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Settle();
  ASSERT_FALSE(fixture.timing->hints.empty());
  for (const ResponseHints& hints : fixture.timing->hints) {
    EXPECT_FALSE(hints.cmsd_estimated_throughput_kbps.has_value());
    EXPECT_FALSE(hints.cmsd_max_bitrate_kbps.has_value());
  }
}

TEST(SegmentFetcherTest, ByteRangesBecomeRangeRequests) {
  Fixture fixture;
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(250, 206)).ok());
  FetchConfig config;
  config.max_media_requests_per_stream = 2;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(2).Ranges(500))));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("init https://cdn.test/v1/init.mp4 [0+500]",
                          "media https://cdn.test/v1/seg0.m4s [0+500]",
                          "media https://cdn.test/v1/seg1.m4s [500+500]"));
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
}

TEST(SegmentFetcherTest, RangeAnsweredWithFullBodyIsAnError) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(1).Ranges())));
  fixture.Settle();
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kError);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kError), 1U);
}

TEST(SegmentFetcherTest, ShortRangeBodyIsAnError) {
  Fixture fixture;
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(100, 206)).ok());
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(1).Ranges())));
  fixture.Settle();
  ASSERT_THAT(fixture.sink->events, SizeIs(1));
  EXPECT_EQ(fixture.sink->events[0].code, absl::StatusCode::kDataLoss);
}

TEST(SegmentFetcherTest, HttpErrorStopsTheStreamUntilRetry) {
  Fixture fixture;
  penumbra::test::HttpScript failing = BodyScript();
  failing.status = 404;
  ASSERT_TRUE(fixture.transport->SetScript(failing).ok());
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().NoInit())));
  fixture.Settle();
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kError);
  ASSERT_THAT(fixture.sink->events, SizeIs(1));
  EXPECT_EQ(fixture.sink->events[0].code, absl::StatusCode::kNotFound);
  EXPECT_EQ(fixture.InFlight(), 0U);
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript()).ok());
  fixture.Run([&] { fixture.fetcher->Retry(StreamKind::kVideo); });
  fixture.Settle();
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4));
}

TEST(SegmentFetcherTest, TransportErrorFailsOnlyThatStream) {
  Fixture fixture;
  penumbra::test::HttpScript failing = BodyScript();
  failing.chunks.clear();
  failing.failure = absl::UnavailableError("connection reset");
  failing.completion = failing.response_start;
  ASSERT_TRUE(fixture.transport->SetScript(failing).ok());
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().NoInit())));
  fixture.Settle();
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kError);
  EXPECT_EQ(fixture.State(StreamKind::kAudio), LoaderState::kIdle);
}

TEST(SegmentFetcherTest, GoalsHoldLoadingUntilTheBufferDrains) {
  Fixture fixture;
  fixture.Create();
  fixture.policy->Set(Seconds(4), Seconds(8));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(10))));
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kIdle);
  fixture.policy->Set(Seconds(12), Seconds(16));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3));
}

TEST(SegmentFetcherTest, ByteBudgetLimitsTheQueue) {
  Fixture fixture;
  FetchConfig config;
  config.max_media_requests_per_stream = 4;
  fixture.Create(config);
  fixture.policy->windows[0].byte_budget = uint64_t{2'000'000} * 4 / 8 * 2;
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo,
                           MakeIndex(IndexOptions().Count(10).NoInit())));
  EXPECT_THAT(fixture.Log(), SizeIs(2));
  size_t maximum = 0;
  fixture.Settle(&maximum);
  EXPECT_LE(maximum, 2U);
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3, 4));
}

TEST(SegmentFetcherTest, PrefetchBecomesMediaWhenDemandGrows) {
  Fixture fixture;
  FetchConfig config;
  config.max_media_requests = 1;
  config.max_prefetch_requests = 1;
  fixture.Create(config);
  fixture.policy->Set(Seconds(4), Seconds(12));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().NoInit())));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("media https://cdn.test/v1/seg0.m4s",
                          "prefetch https://cdn.test/v1/seg1.m4s"));
  fixture.policy->Set(Seconds(20), Seconds(20));
  fixture.Settle();
  EXPECT_THAT(fixture.Log()[2], "media https://cdn.test/v1/seg2.m4s");
}

TEST(SegmentFetcherTest, SwitchAfterInFlightKeepsOrderAndFetchesNewInit) {
  Fixture fixture;
  fixture.Create();
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo, MakeIndex(IndexOptions().Count(5))));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v2", StreamKind::kVideo,
                MakeIndex(IndexOptions().Base("https://cdn.test/v2").Count(5))),
      SwitchMode::kAfterInFlight);
  fixture.policy->Set(Seconds(20), Seconds(20));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
  fixture.Settle();
  std::vector<std::string> tracks;
  for (const Event& event : fixture.sink->events) {
    if (event.kind == Event::Kind::kMedia || event.kind == Event::Kind::kInit) {
      tracks.push_back(event.track);
    }
  }
  ASSERT_FALSE(tracks.empty());
  EXPECT_EQ(tracks.front(), "v1");
  EXPECT_EQ(tracks.back(), "v2");
  const auto first_v2 = std::ranges::find(tracks, "v2");
  EXPECT_TRUE(std::ranges::none_of(
      first_v2, tracks.end(),
      [](const std::string& track) { return track == "v1"; }));
  EXPECT_EQ(fixture.sink->MediaSequences(StreamKind::kVideo),
            (std::vector<int64_t>{0, 1, 2, 3, 4}));
}

TEST(SegmentFetcherTest, EmergencySwitchCancelsInFlightRequests) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.transport->Pump(1);
  fixture.policy->Set(Seconds(4), Seconds(4));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v2", StreamKind::kVideo,
                MakeIndex(IndexOptions().Base("https://cdn.test/v2"))),
      SwitchMode::kCancelInFlight);
  fixture.Settle();
  for (const Event& event : fixture.sink->events) {
    EXPECT_EQ(event.track, "v2");
  }
  EXPECT_FALSE(fixture.sink->events.empty());
  EXPECT_EQ(fixture.sink->events.front().kind, Event::Kind::kInit);
}

TEST(SegmentFetcherTest, SelectingMismatchedTrackFails) {
  Fixture fixture;
  fixture.Create();
  absl::Status status;
  fixture.Run([&] {
    StreamSelection selection;
    selection.track = MakeTrack("a1", StreamKind::kAudio, MakeIndex());
    status = fixture.fetcher->SelectTrack(
        StreamKind::kVideo, std::move(selection), SwitchMode::kAfterInFlight);
  });
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
}

TEST(SegmentFetcherTest, DeferredIndexIsResolvedThroughTheResolver) {
  Fixture fixture;
  fixture.resolver->index = MakeIndex(IndexOptions().Count(2).NoInit());
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"));
  EXPECT_THAT(fixture.Log(),
              ElementsAre("manifest https://cdn.test/v1/media.m3u8"));
  EXPECT_EQ(fixture.State(StreamKind::kVideo), LoaderState::kLoadingIndex);
  fixture.Settle();
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 1U);
  EXPECT_THAT(fixture.resolver->urls,
              ElementsAre("https://cdn.test/v1/media.m3u8"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
}

TEST(SegmentFetcherTest, DynamicHlsIndexWaitsForRuntimeRefreshWithoutResolver) {
  Fixture fixture;
  fixture.Run([&fixture] {
    FetcherDependencies dependencies;
    dependencies.transport = fixture.transport;
    dependencies.runner = fixture.runner;
    dependencies.sink = fixture.sink;
    dependencies.policy = fixture.policy;
    dependencies.timing = fixture.timing;
    auto created =
        SegmentFetcher::Create(std::move(dependencies), FetchConfig{});
    ASSERT_TRUE(created.ok()) << created.status();
    fixture.fetcher = *std::move(created);
  });
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"),
                 SwitchMode::kAfterInFlight, true);
  EXPECT_EQ(fixture.State(StreamKind::kVideo),
            LoaderState::kWaitingForAvailability);
  EXPECT_TRUE(fixture.sink->errors.empty());

  fixture.Run([&fixture] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(
                        StreamKind::kVideo,
                        MakeTrack("v1", StreamKind::kVideo,
                                  MakeIndex(IndexOptions().Count(2).NoInit())),
                        true)
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1));
}

TEST(SegmentFetcherTest, ReplacesAnInFlightIndexWhenItsLocationChanges) {
  Fixture fixture;
  fixture.resolver->index = MakeIndex(IndexOptions().Count(1).NoInit());
  fixture.Create();
  const auto original = MakeDeferredTrack("v1", "https://cdn.test/old.mpd");
  fixture.Select(StreamKind::kVideo, original);
  fixture.Run([&] {
    EXPECT_TRUE(
        fixture.fetcher->UpdateTrack(StreamKind::kVideo, original, false).ok());
  });
  EXPECT_THAT(fixture.Log(), ElementsAre("manifest https://cdn.test/old.mpd"));
  const auto updated = MakeDeferredTrack("v1", "https://cdn.test/new.mpd");
  fixture.Run([&] {
    EXPECT_TRUE(
        fixture.fetcher->UpdateTrack(StreamKind::kVideo, updated, false).ok());
  });
  EXPECT_THAT(fixture.Log(), ElementsAre("manifest https://cdn.test/old.mpd",
                                         "manifest https://cdn.test/new.mpd"));
  fixture.Settle();
  EXPECT_THAT(fixture.resolver->urls, ElementsAre("https://cdn.test/new.mpd"));
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 1U);
}

TEST(SegmentFetcherTest, BaseChangeCancelsMediaFromTheOldDeferredIndex) {
  Fixture fixture;
  const auto original = MakeDeferredTrack("v1", "index.mpd");
  fixture.resolver->indexes["https://old.test/index.mpd"] =
      MakeIndex(IndexOptions().Base("https://old.test").Count(1).NoInit());
  fixture.resolver->indexes["https://new.test/index.mpd"] =
      MakeIndex(IndexOptions().Base("https://new.test").Count(1).NoInit());
  fixture.Create();
  fixture.Run([&] {
    StreamSelection selection;
    selection.track = original;
    selection.base_url = "https://old.test/manifest.mpd?token=1";
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  for (int i = 0; i < 10 && fixture.resolver->urls.empty(); ++i) {
    fixture.transport->Pump(1);
    fixture.env.RunUntilIdle();
  }
  ASSERT_THAT(fixture.resolver->urls,
              ElementsAre("https://old.test/index.mpd"));
  ASSERT_EQ(fixture.sink->Count(Event::Kind::kMedia), 0U);
  ASSERT_TRUE(
      std::ranges::any_of(fixture.transport->Requests(), [](const auto& r) {
        return r.url.starts_with("https://old.test/") &&
               r.request_class == penumbra::RequestClass::kMedia;
      }));
  const auto count_before_refresh = fixture.transport->Requests().size();
  fixture.Run([&] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(StreamKind::kVideo, original, false,
                                  "https://old.test/manifest.mpd?token=2")
                    .ok());
  });
  EXPECT_EQ(fixture.transport->Requests().size(), count_before_refresh);
  fixture.Run([&] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(StreamKind::kVideo, original, false,
                                  "https://new.test/manifest.mpd")
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(
      fixture.resolver->urls,
      ElementsAre("https://old.test/index.mpd", "https://new.test/index.mpd"));
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), ElementsAre(0));
  EXPECT_TRUE(
      std::ranges::any_of(fixture.transport->Requests(), [](const auto& r) {
        return r.url.starts_with("https://new.test/") &&
               r.request_class == penumbra::RequestClass::kMedia;
      }));
}

TEST(SegmentFetcherTest, ReplacingDeferredIndexCancelsItsQueuedMedia) {
  Fixture fixture;
  fixture.resolver->index =
      MakeIndex(IndexOptions().Base("https://old.test").Count(1).NoInit());
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://old.test/index.mpd"));
  for (int i = 0; i < 10 && fixture.resolver->urls.empty(); ++i) {
    fixture.transport->Pump(1);
    fixture.env.RunUntilIdle();
  }
  ASSERT_THAT(fixture.resolver->urls,
              ElementsAre("https://old.test/index.mpd"));
  ASSERT_TRUE(
      std::ranges::any_of(fixture.transport->Requests(), [](const auto& r) {
        return r.url.starts_with("https://old.test/") &&
               r.request_class == penumbra::RequestClass::kMedia;
      }));
  const auto replacement = MakeTrack(
      "v1", StreamKind::kVideo,
      MakeIndex(IndexOptions().Base("https://new.test").Count(1).NoInit()));
  fixture.Run([&] {
    EXPECT_TRUE(
        fixture.fetcher->UpdateTrack(StreamKind::kVideo, replacement, false)
            .ok());
  });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo), ElementsAre(0));
  EXPECT_TRUE(
      std::ranges::any_of(fixture.transport->Requests(), [](const auto& r) {
        return r.url.starts_with("https://new.test/") &&
               r.request_class == penumbra::RequestClass::kMedia;
      }));
}

std::shared_ptr<const manifest::Track> MakeDashDeferredTrack(
    const std::string& uri, bool ranged) {
  manifest::Track track = *MakeDeferredTrack("v1", uri);
  manifest::IndexLocation location;
  location.source = ranged
                        ? manifest::IndexLocation::Source::kDashSegmentIndexBox
                        : manifest::IndexLocation::Source::kDashSegmentBase;
  location.uri = uri;
  if (ranged) {
    location.byte_range = manifest::ByteRange{.offset = 123, .length = 500};
  }
  track.segments = manifest::SegmentIndexProvider::Deferred(location);
  return manifest::Freeze(std::move(track));
}

void CheckDashIndexCmcd(bool ranged, bool dynamic, int mode) {
  SCOPED_TRACE(
      absl::StrCat("ranged=", ranged, ", dynamic=", dynamic, ", mode=", mode));
  const std::string url = "https://cdn.test/video.mp4?token=x#f";
  Fixture fixture;
  auto script = BodyScript(ranged ? 250 : 500, ranged ? 206 : 200);
  script.final_url = "https://redirect.test/different.mp4";
  ASSERT_TRUE(fixture.transport->SetScript(script).ok());
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.resolver->index = MakeIndex(IndexOptions().Count(1).NoInit());
  FetchConfig config;
  if (mode != 0) {
    config.cmcd = CmcdConfig{.query = mode == 2,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
  }
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo, MakeDashDeferredTrack(url, ranged),
                 SwitchMode::kAfterInFlight, dynamic);
  const auto requests = fixture.transport->Requests();
  ASSERT_THAT(requests, SizeIs(1));
  const auto& request = requests.front();
  EXPECT_EQ(request.request_class, penumbra::RequestClass::kManifest);
  if (ranged) {
    ASSERT_TRUE(request.range.has_value());
    EXPECT_EQ(request.range->offset, 123);
    EXPECT_EQ(request.range->length, 500);
  } else {
    EXPECT_FALSE(request.range.has_value());
  }
  if (mode == 0) {
    EXPECT_EQ(request.url, url);
    EXPECT_TRUE(request.headers.empty());
  } else if (mode == 1) {
    EXPECT_EQ(request.url, url);
    ASSERT_THAT(request.headers, SizeIs(2));
    EXPECT_EQ(request.headers[0].name, "CMCD-Object");
    EXPECT_EQ(request.headers[0].value, "ot=o");
    EXPECT_EQ(request.headers[1].name, "CMCD-Session");
    EXPECT_EQ(request.headers[1].value,
              absl::StrCat("sf=d,sid=\"session\",st=", dynamic ? "l" : "v"));
  } else {
    EXPECT_TRUE(request.headers.empty());
    EXPECT_EQ(request.url,
              absl::StrCat("https://cdn.test/video.mp4?token=x&CMCD="
                           "ot%3Do%2Csf%3Dd%2Csid%3D%22session%22%2Cst%3D",
                           dynamic ? "l" : "v", "#f"));
  }
  fixture.Settle();
  EXPECT_TRUE(fixture.sink->errors.empty());
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 1U);
  EXPECT_THAT(fixture.resolver->urls, ElementsAre(url));
}

TEST(SegmentFetcherTest, DashIndexCmcdPreservesLogicalUrlAndRange) {
  for (const bool ranged : {false, true}) {
    for (const bool dynamic : {false, true}) {
      for (const int mode : {0, 1, 2}) {
        CheckDashIndexCmcd(ranged, dynamic, mode);
      }
    }
  }
}

TEST(SegmentFetcherTest, DashIndexQueryRejectsExistingCmcdBeforeDispatch) {
  for (const std::string parameter : {"CMCD", "%43MCD"}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeDashDeferredTrack("https://cdn.test/video.mp4?token=x&" +
                                             parameter + "=old#f",
                                         true));
    EXPECT_TRUE(fixture.transport->Requests().empty());
    ASSERT_THAT(fixture.sink->errors, SizeIs(1));
    EXPECT_EQ(fixture.sink->errors.front().code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(SegmentFetcherTest, DashIndexExistingCmcdIsUntouchedOutsideQueryMode) {
  const std::string url = "https://cdn.test/video.mp4?CMCD=old#f";
  for (const bool enabled : {false, true}) {
    Fixture fixture;
    FetchConfig config;
    if (enabled) {
      config.cmcd = CmcdConfig{.query = false,
                               .session_id = "session",
                               .format = CmcdFormat::kDash,
                               .content_id = {},
                               .playback_state = {}};
    }
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo, MakeDashDeferredTrack(url, false));
    const auto requests = fixture.transport->Requests();
    ASSERT_THAT(requests, SizeIs(1));
    EXPECT_EQ(requests.front().url, url);
    EXPECT_EQ(requests.front().headers.size(), enabled ? 2U : 0U);
    EXPECT_TRUE(fixture.sink->errors.empty());
  }
}

TEST(SegmentFetcherTest, HlsIndexCmcdUsesCleanRedirectedBase) {
  for (const bool dynamic : {false, true}) {
    for (const int mode : {0, 1, 2}) {
      SCOPED_TRACE(absl::StrCat("dynamic=", dynamic, ", mode=", mode));
      Fixture fixture;
      auto script = BodyScript();
      const std::string redirected =
          "https://redirect.test/new/media.m3u8?token=redirect#f";
      script.final_url =
          mode == 2 ? absl::StrCat(redirected.substr(0, redirected.find('#')),
                                   "&CMCD=ot%3Dm%2Csf%3Dh%2Csid%3D%22session%"
                                   "22%2Cst%3D",
                                   dynamic ? "l" : "v", "#f")
                    : redirected;
      ASSERT_TRUE(fixture.transport->SetScript(script).ok());
      fixture.resolver->index =
          MakeIndex(IndexOptions().Base("media").Count(1).NoInit());
      FetchConfig config;
      if (mode != 0) {
        config.cmcd = CmcdConfig{.query = mode == 2,
                                 .session_id = "session",
                                 .format = CmcdFormat::kHls,
                                 .content_id = {},
                                 .playback_state = {}};
      }
      fixture.Create(config);
      const std::string url = "https://cdn.test/media.m3u8?token=x#f";
      fixture.Run([&] {
        StreamSelection selection;
        selection.track = MakeDeferredTrack("v1", "media.m3u8?token=x#f");
        selection.base_url = "https://cdn.test/master.m3u8";
        selection.dynamic = dynamic;
        EXPECT_TRUE(fixture.fetcher
                        ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                      SwitchMode::kAfterInFlight)
                        .ok());
      });
      auto requests = fixture.transport->Requests();
      ASSERT_THAT(requests, SizeIs(1));
      const auto& request = requests.front();
      EXPECT_EQ(request.request_class, penumbra::RequestClass::kManifest);
      EXPECT_FALSE(request.range.has_value());
      if (mode == 0) {
        EXPECT_EQ(request.url, url);
        EXPECT_TRUE(request.headers.empty());
      } else if (mode == 1) {
        EXPECT_EQ(request.url, url);
        ASSERT_THAT(request.headers, SizeIs(2));
        EXPECT_EQ(request.headers[0].name, "CMCD-Object");
        EXPECT_EQ(request.headers[0].value, "ot=m");
        EXPECT_EQ(request.headers[1].name, "CMCD-Session");
        EXPECT_EQ(
            request.headers[1].value,
            absl::StrCat("sf=h,sid=\"session\",st=", dynamic ? "l" : "v"));
      } else {
        EXPECT_TRUE(request.headers.empty());
        EXPECT_EQ(request.url,
                  absl::StrCat("https://cdn.test/media.m3u8?token=x&CMCD="
                               "ot%3Dm%2Csf%3Dh%2Csid%3D%22session%22%2Cst%3D",
                               dynamic ? "l" : "v", "#f"));
      }
      fixture.Settle();
      EXPECT_TRUE(fixture.sink->errors.empty());
      EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 1U);
      EXPECT_THAT(fixture.resolver->urls, ElementsAre(redirected));
      requests = fixture.transport->Requests();
      ASSERT_THAT(requests, SizeIs(2));
      EXPECT_EQ(requests[1].url,
                mode == 2 ? absl::StrCat(
                                "https://redirect.test/new/media/seg0.m4s?CMCD="
                                "br%3D2000%2Cd%3D4000%2Csf%3Dh%2Csid%"
                                "3D%22session%22%2Cst%3D",
                                dynamic ? "l" : "v")
                          : "https://redirect.test/new/media/seg0.m4s");
      if (mode == 1) {
        ASSERT_THAT(requests[1].headers, SizeIs(2));
        EXPECT_EQ(requests[1].headers[0].value, "br=2000,d=4000");
        EXPECT_EQ(
            requests[1].headers[1].value,
            absl::StrCat("sf=h,sid=\"session\",st=", dynamic ? "l" : "v"));
      } else {
        EXPECT_TRUE(requests[1].headers.empty());
      }
    }
  }
}

TEST(SegmentFetcherTest, HlsRedirectRejectsAmbiguousInjectedCmcd) {
  for (const char* const final_url :
       {"https://redirect.test/p.m3u8?CMCD=changed",
        "https://redirect.test/p.m3u8?CMCD=ot%3Dm%2Csf%3Dh%2Csid%3D%22session%"
        "22%2Cst%3Dv&CMCD=ot%3Dm%2Csf%3Dh%2Csid%3D%22session%22%2Cst%3Dv"}) {
    Fixture fixture;
    auto script = BodyScript();
    script.final_url = final_url;
    ASSERT_TRUE(fixture.transport->SetScript(script).ok());
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kHls,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeDeferredTrack("v1", "https://cdn.test/media.m3u8"));
    fixture.Settle();
    ASSERT_THAT(fixture.sink->errors, SizeIs(1));
    EXPECT_EQ(fixture.sink->errors.front().code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(fixture.resolver->urls.empty());
    EXPECT_THAT(fixture.transport->Requests(), SizeIs(1));
  }
}

TEST(SegmentFetcherTest, HlsRedirectRejectsHttpsDowngrade) {
  Fixture fixture;
  auto script = BodyScript();
  script.final_url = "http://redirect.test/media.m3u8";
  ASSERT_TRUE(fixture.transport->SetScript(script).ok());
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/media.m3u8"));
  fixture.Settle();
  ASSERT_THAT(fixture.sink->errors, SizeIs(1));
  EXPECT_EQ(fixture.sink->errors.front().code(),
            absl::StatusCode::kPermissionDenied);
  EXPECT_TRUE(fixture.resolver->urls.empty());
  EXPECT_THAT(fixture.transport->Requests(), SizeIs(1));
}

TEST(SegmentFetcherTest, HlsRedirectBaseSurvivesSeekAndUnchangedTrackUpdate) {
  Fixture fixture;
  auto script = BodyScript();
  script.final_url = "https://redirect.test/new/media.m3u8";
  ASSERT_TRUE(fixture.transport->SetScript(script).ok());
  fixture.resolver->index = MakeIndex(IndexOptions().Base("relative").Count(1));
  fixture.Create();
  auto track = MakeDeferredTrack("v1", "media.m3u8");
  fixture.Run([&] {
    StreamSelection selection;
    selection.track = track;
    selection.base_url = "https://cdn.test/master.m3u8";
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  fixture.Settle();
  fixture.Run([&] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(StreamKind::kVideo, track, false,
                                  "https://cdn.test/master.m3u8")
                    .ok());
    static_cast<void>(fixture.fetcher->Seek(Seconds(0)));
  });
  const auto requests = fixture.transport->Requests();
  ASSERT_THAT(requests, SizeIs(4));
  EXPECT_EQ(requests[1].url, "https://redirect.test/new/relative/init.mp4");
  EXPECT_EQ(requests[2].url, "https://redirect.test/new/relative/seg0.m4s");
  EXPECT_EQ(requests[3].url, "https://redirect.test/new/relative/seg0.m4s");
  EXPECT_THAT(fixture.resolver->urls,
              ElementsAre("https://redirect.test/new/media.m3u8"));
}

TEST(SegmentFetcherTest, HlsIndexQueryHandlesSeparatorsAndRejectsExistingCmcd) {
  for (const auto& [suffix, expected] :
       {std::pair{"?", "?CMCD="}, std::pair{"?x=1&", "?x=1&CMCD="},
        std::pair{"#f", "?CMCD="}}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kHls,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(
        StreamKind::kVideo,
        MakeDeferredTrack("v1",
                          absl::StrCat("https://cdn.test/media.m3u8", suffix)));
    const auto requests = fixture.transport->Requests();
    ASSERT_THAT(requests, SizeIs(1));
    EXPECT_NE(requests.front().url.find(expected), std::string::npos);
  }
  for (const std::string parameter : {"CMCD", "%43MCD"}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = true,
                             .session_id = "session",
                             .format = CmcdFormat::kHls,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo,
                   MakeDeferredTrack("v1", "https://cdn.test/media.m3u8?" +
                                               parameter + "=old#f"));
    EXPECT_TRUE(fixture.transport->Requests().empty());
    ASSERT_THAT(fixture.sink->errors, SizeIs(1));
    EXPECT_EQ(fixture.sink->errors.front().code(),
              absl::StatusCode::kInvalidArgument);
    EXPECT_TRUE(fixture.resolver->urls.empty());
  }
}

TEST(SegmentFetcherTest, HlsIndexExistingCmcdIsUntouchedOutsideQueryMode) {
  const std::string url = "https://cdn.test/media.m3u8?CMCD=old#f";
  for (const bool enabled : {false, true}) {
    Fixture fixture;
    FetchConfig config;
    if (enabled) {
      config.cmcd = CmcdConfig{.query = false,
                               .session_id = "session",
                               .format = CmcdFormat::kHls,
                               .content_id = {},
                               .playback_state = {}};
    }
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo, MakeDeferredTrack("v1", url));
    const auto requests = fixture.transport->Requests();
    ASSERT_THAT(requests, SizeIs(1));
    EXPECT_EQ(requests.front().url, url);
    EXPECT_EQ(requests.front().headers.size(), enabled ? 2U : 0U);
    EXPECT_TRUE(fixture.sink->errors.empty());
  }
}

TEST(SegmentFetcherTest, HlsIndexFailureRetainsLogicalUrl) {
  Fixture fixture;
  auto script = BodyScript(500, 404);
  script.final_url = "https://redirect.test/media.m3u8?CMCD=redirected";
  ASSERT_TRUE(fixture.transport->SetScript(script).ok());
  FetchConfig config;
  config.cmcd = CmcdConfig{.query = true,
                           .session_id = "session",
                           .format = CmcdFormat::kHls,
                           .content_id = {},
                           .playback_state = {}};
  fixture.Create(config);
  const std::string url = "https://cdn.test/media.m3u8?token=x#f";
  fixture.Select(StreamKind::kVideo, MakeDeferredTrack("v1", url));
  fixture.Settle();
  ASSERT_THAT(fixture.sink->errors, SizeIs(1));
  EXPECT_EQ(fixture.sink->errors.front().code(), absl::StatusCode::kNotFound);
  const auto failure = GetFetchFailure(fixture.sink->errors.front());
  ASSERT_TRUE(failure.has_value());
  EXPECT_EQ(failure->url, url);
  EXPECT_EQ(failure->request_class, penumbra::RequestClass::kManifest);
  EXPECT_EQ(failure->http_status, 404);
  EXPECT_TRUE(fixture.resolver->urls.empty());
}

TEST(SegmentFetcherTest, MismatchedIndexFormatDoesNotCarryCmcd) {
  for (const bool query : {false, true}) {
    Fixture fixture;
    FetchConfig config;
    config.cmcd = CmcdConfig{.query = query,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    const std::string url = "https://cdn.test/media.m3u8?token=x#f";
    fixture.Select(StreamKind::kVideo, MakeDeferredTrack("v1", url));
    const auto requests = fixture.transport->Requests();
    ASSERT_THAT(requests, SizeIs(1));
    EXPECT_EQ(requests.front().url, url);
    EXPECT_TRUE(requests.front().headers.empty());

    Fixture dash_fixture;
    config.cmcd = CmcdConfig{.query = query,
                             .session_id = "session",
                             .format = CmcdFormat::kHls,
                             .content_id = {},
                             .playback_state = {}};
    dash_fixture.Create(config);
    const std::string dash_url = "https://cdn.test/video.mp4?token=x#f";
    dash_fixture.Select(StreamKind::kVideo,
                        MakeDashDeferredTrack(dash_url, false));
    const auto dash_requests = dash_fixture.transport->Requests();
    ASSERT_THAT(dash_requests, SizeIs(1));
    EXPECT_EQ(dash_requests.front().url, dash_url);
    EXPECT_TRUE(dash_requests.front().headers.empty());
  }
}

TEST(SegmentFetcherTest, CombinesDashRangesAndKeepsIndependentSlicesAlive) {
  struct Case {
    manifest::ByteRange index;
    manifest::ByteRange init;
    manifest::ByteRange combined;
  };
  const std::vector<Case> cases = {
      {.index = {.offset = 10, .length = 4},
       .init = {.offset = 6, .length = 4},
       .combined = {.offset = 6, .length = 8}},
      {.index = {.offset = 6, .length = 4},
       .init = {.offset = 10, .length = 4},
       .combined = {.offset = 6, .length = 8}},
      {.index = {.offset = 10, .length = 6},
       .init = {.offset = 6, .length = 6},
       .combined = {.offset = 6, .length = 10}},
      {.index = {.offset = 8, .length = 2},
       .init = {.offset = 6, .length = 8},
       .combined = {.offset = 6, .length = 8}},
      {.index = {.offset = 6, .length = 8},
       .init = {.offset = 8, .length = 2},
       .combined = {.offset = 6, .length = 8}},
      {.index = {.offset = 14, .length = 4},
       .init = {.offset = 6, .length = 4},
       .combined = {.offset = 6, .length = 12}},
      {.index = {.offset = 6, .length = 4},
       .init = {.offset = 18, .length = 4},
       .combined = {.offset = 6, .length = 16}},
      {.index = {.offset = 131072, .length = 4},
       .init = {.offset = 0, .length = 65536},
       .combined = {.offset = 0, .length = 131076}},
  };
  for (const auto& test : cases) {
    Fixture fixture;
    manifest::IndexLocation location;
    location.source = manifest::IndexLocation::Source::kDashSegmentBase;
    location.uri = "https://cdn.test/video.mp4";
    location.byte_range = test.index;
    location.init_section = manifest::InitSection{.uri = location.uri,
                                                  .byte_range = test.init,
                                                  .key_index = std::nullopt};
    manifest::ExplicitSegmentIndexParameters parameters;
    parameters.init_sections.push_back(*location.init_section);
    manifest::Segment segment;
    segment.sequence_number = 0;
    segment.start = Seconds(0);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = "https://cdn.test/segment.m4s";
    segment.init_index = 0;
    parameters.segments.push_back(segment);
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    fixture.resolver->index = *index;
    manifest::Track track = *MakeDeferredTrack("v1", location.uri);
    track.segments = manifest::SegmentIndexProvider::Deferred(location);
    penumbra::test::HttpScript script;
    script.status = 206;
    std::vector<std::uint8_t> body;
    for (auto i = test.combined.offset;
         i < test.combined.offset + test.combined.length; ++i) {
      body.push_back(static_cast<std::uint8_t>(i));
    }
    const auto middle = body.size() / 2;
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(
             std::span<const std::uint8_t>(body).first(middle)),
         .arrival_time = absl::ZeroDuration()});
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(
             std::span<const std::uint8_t>(body).subspan(middle)),
         .arrival_time = absl::ZeroDuration()});
    ASSERT_TRUE(fixture.transport->SetScript(std::move(script)).ok());
    FetchConfig config;
    config.init_cache_max_entries = 1;
    config.cmcd = CmcdConfig{.query = false,
                             .session_id = "session",
                             .format = CmcdFormat::kDash,
                             .content_id = {},
                             .playback_state = {}};
    fixture.Create(config);
    fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
    auto requests = fixture.transport->Requests();
    ASSERT_EQ(requests.size(), 1U);
    ASSERT_THAT(requests[0].headers, SizeIs(2));
    EXPECT_EQ(requests[0].headers[0].value, "ot=o");
    EXPECT_EQ(requests[0].headers[1].value, "sf=d,sid=\"session\",st=v");
    ASSERT_TRUE(requests[0].range.has_value());
    EXPECT_EQ(requests[0].range->offset, test.combined.offset);
    EXPECT_EQ(requests[0].range->length, test.combined.length);
    fixture.transport->Pump();
    fixture.env.RunUntilIdle();
    ASSERT_EQ(fixture.resolver->bodies.size(), 1U);
    EXPECT_EQ(fixture.resolver->ranges[0], location.byte_range);
    const auto index_bytes = fixture.resolver->bodies[0];
    ASSERT_EQ(index_bytes.size(), test.index.length);
    for (size_t i = 0; i < index_bytes.size(); ++i) {
      EXPECT_EQ(index_bytes.span()[i],
                static_cast<std::uint8_t>(test.index.offset + i));
    }
    ASSERT_EQ(fixture.sink->init_bytes.size(), 1U);
    const auto init_bytes = fixture.sink->init_bytes[0];
    ASSERT_EQ(init_bytes.size(), test.init.length);
    for (size_t i = 0; i < init_bytes.size(); ++i) {
      EXPECT_EQ(init_bytes.span()[i],
                static_cast<std::uint8_t>(test.init.offset + i));
    }
    EXPECT_TRUE(fixture.sink->events[1].from_cache);
    requests = fixture.transport->Requests();
    EXPECT_EQ(std::ranges::count_if(requests,
                                    [](const auto& request) {
                                      return request.request_class ==
                                             penumbra::RequestClass::kInit;
                                    }),
              0);
    fixture.Run([&] { fixture.fetcher.reset(); });
    EXPECT_EQ(index_bytes.span().front(),
              static_cast<std::uint8_t>(test.index.offset));
    EXPECT_EQ(init_bytes.span().front(),
              static_cast<std::uint8_t>(test.init.offset));
  }
}

TEST(SegmentFetcherTest, CombinedInitSurvivesSeekDuringIndexCallback) {
  Fixture fixture;
  manifest::IndexLocation location;
  location.source = manifest::IndexLocation::Source::kDashSegmentBase;
  location.uri = "https://cdn.test/video.mp4";
  location.byte_range = manifest::ByteRange{.offset = 4, .length = 4};
  location.init_section = manifest::InitSection{
      .uri = location.uri,
      .byte_range = manifest::ByteRange{.offset = 0, .length = 4},
      .key_index = std::nullopt};
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.init_sections.push_back(*location.init_section);
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = Seconds(0);
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "https://cdn.test/segment.m4s";
  segment.init_index = 0;
  parameters.segments.push_back(segment);
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  fixture.resolver->index = *index;
  manifest::Track track = *MakeDeferredTrack("v1", location.uri);
  track.segments = manifest::SegmentIndexProvider::Deferred(location);
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(4, 206)).ok());
  FetchConfig config;
  config.init_cache_max_entries = 1;
  fixture.Create(config);
  fixture.sink->on_index_resolved = [&](StreamKind) {
    fixture.fetcher->Seek(Seconds(0));
  };
  fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
  fixture.transport->Pump();
  fixture.env.RunUntilIdle();
  ASSERT_EQ(fixture.sink->init_bytes.size(), 1U);
  EXPECT_THAT(fixture.sink->init_bytes[0].span(), ElementsAre(1, 1, 1, 1));
  for (const auto& request : fixture.transport->Requests()) {
    EXPECT_NE(request.request_class, penumbra::RequestClass::kInit);
  }
}

void CheckCombinedInitAfterEviction(bool seek_during_init) {
  Fixture fixture;
  manifest::IndexLocation video;
  video.source = manifest::IndexLocation::Source::kDashSegmentBase;
  video.uri = "https://cdn.test/video.mp4";
  video.byte_range = manifest::ByteRange{.offset = 4, .length = 4};
  video.init_section = manifest::InitSection{
      .uri = video.uri,
      .byte_range = manifest::ByteRange{.offset = 0, .length = 4},
      .key_index = std::nullopt};
  manifest::IndexLocation audio = video;
  audio.uri = "https://cdn.test/audio.mp4";
  audio.init_section->uri = audio.uri;
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.init_sections.push_back(*video.init_section);
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = Seconds(0);
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "https://cdn.test/segment.m4s";
  segment.init_index = 0;
  parameters.segments.push_back(segment);
  auto audio_parameters = parameters;
  audio_parameters.init_sections[0] = *audio.init_section;
  auto audio_index =
      manifest::ExplicitSegmentIndex::Create(std::move(audio_parameters));
  ASSERT_TRUE(audio_index.ok()) << audio_index.status();
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  fixture.resolver->index = *index;
  fixture.resolver->indexes[audio.uri] = *audio_index;
  manifest::Track video_track = *MakeDeferredTrack("v1", video.uri);
  video_track.segments = manifest::SegmentIndexProvider::Deferred(video);
  manifest::Track audio_track = *MakeDeferredTrack("a1", audio.uri);
  audio_track.format = manifest::AudioTrackFormat{};
  audio_track.segments = manifest::SegmentIndexProvider::Deferred(audio);
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(4, 206)).ok());
  FetchConfig config;
  config.init_cache_max_entries = 1;
  fixture.Create(config);
  fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(video_track)));
  fixture.Select(StreamKind::kAudio, manifest::Freeze(std::move(audio_track)));
  ASSERT_EQ(fixture.transport->Requests().size(), 2U);
  bool reentered = false;
  std::optional<uint64_t> seek_generation;
  fixture.sink->on_index_resolved = [&](StreamKind kind) {
    if (kind == StreamKind::kVideo) {
      reentered = true;
      fixture.transport->Pump();
      fixture.env.RunUntilIdle();
    }
  };
  fixture.sink->on_init_segment = [&](StreamKind kind) {
    if (seek_during_init && kind == StreamKind::kVideo &&
        !seek_generation.has_value()) {
      seek_generation = fixture.fetcher->Seek(Seconds(0));
    }
  };
  for (int i = 0; i < 4; ++i) {
    ASSERT_EQ(fixture.transport->Pump(1), 1U);
  }
  fixture.env.RunUntilIdle();
  EXPECT_TRUE(reentered);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kIndex), 2U);
  std::vector<uint64_t> video_init_generations;
  for (const Event& event : fixture.sink->events) {
    if (event.kind == Event::Kind::kInit &&
        event.stream == StreamKind::kVideo) {
      video_init_generations.push_back(event.generation);
    }
  }
  if (seek_during_init) {
    ASSERT_TRUE(seek_generation.has_value());
    ASSERT_EQ(video_init_generations.size(), 2U);
    EXPECT_NE(video_init_generations[0], *seek_generation);
    EXPECT_EQ(video_init_generations[1], *seek_generation);
  } else {
    EXPECT_EQ(video_init_generations.size(), 1U);
  }
  for (const auto& bytes : fixture.sink->init_bytes) {
    EXPECT_THAT(bytes.span(), ElementsAre(1, 1, 1, 1));
  }
  for (const auto& request : fixture.transport->Requests()) {
    EXPECT_NE(request.request_class, penumbra::RequestClass::kInit);
  }
}

TEST(SegmentFetcherTest, CombinedInitSurvivesEvictionBeforePlanning) {
  CheckCombinedInitAfterEviction(false);
}

TEST(SegmentFetcherTest, CombinedInitSurvivesSeekDuringInitAfterEviction) {
  CheckCombinedInitAfterEviction(true);
}

TEST(SegmentFetcherTest, SeparateDashRangesFetchInitializationNormally) {
  for (const bool different_url : {false, true}) {
    Fixture fixture;
    manifest::IndexLocation location;
    location.source = manifest::IndexLocation::Source::kDashSegmentBase;
    location.uri = "https://cdn.test/video.mp4";
    location.byte_range = manifest::ByteRange{.offset = 18, .length = 4};
    location.init_section = manifest::InitSection{
        .uri = different_url ? "https://cdn.test/init.mp4" : location.uri,
        .byte_range = manifest::ByteRange{.offset = 5, .length = 4},
        .key_index = std::nullopt};
    if (different_url) {
      location.init_section->byte_range->offset = 14;
    }
    manifest::ExplicitSegmentIndexParameters parameters;
    parameters.init_sections.push_back(*location.init_section);
    manifest::Segment segment;
    segment.sequence_number = 0;
    segment.start = Seconds(0);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = "https://cdn.test/segment.m4s";
    segment.init_index = 0;
    parameters.segments.push_back(segment);
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    fixture.resolver->index = *index;
    manifest::Track track = *MakeDeferredTrack("v1", location.uri);
    track.segments = manifest::SegmentIndexProvider::Deferred(location);
    auto script = BodyScript(2, 206);
    ASSERT_TRUE(fixture.transport->SetScript(script).ok());
    fixture.Create();
    fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
    fixture.transport->Pump();
    fixture.env.RunUntilIdle();
    const auto requests = fixture.transport->Requests();
    ASSERT_GE(requests.size(), 2U);
    const auto init = std::ranges::find_if(requests, [](const auto& request) {
      return request.request_class == penumbra::RequestClass::kInit;
    });
    ASSERT_NE(init, requests.end());
    EXPECT_EQ(init->url, location.init_section->uri);
    ASSERT_TRUE(init->range.has_value());
    EXPECT_EQ(init->range->offset, location.init_section->byte_range->offset);
    EXPECT_EQ(init->range->length, location.init_section->byte_range->length);
    fixture.transport->Pump();
    fixture.env.RunUntilIdle();
    ASSERT_EQ(fixture.sink->init_bytes.size(), 1U);
    EXPECT_EQ(fixture.sink->init_bytes[0].size(), 4U);
    EXPECT_FALSE(fixture.sink->events[1].from_cache);
  }
}

TEST(SegmentFetcherTest, RejectsIncompleteCombinedDashResponse) {
  Fixture fixture;
  manifest::IndexLocation location;
  location.source = manifest::IndexLocation::Source::kDashSegmentBase;
  location.uri = "https://cdn.test/video.mp4";
  location.byte_range = manifest::ByteRange{.offset = 4, .length = 4};
  location.init_section = manifest::InitSection{
      .uri = location.uri,
      .byte_range = manifest::ByteRange{.offset = 0, .length = 4},
      .key_index = std::nullopt};
  manifest::Track track = *MakeDeferredTrack("v1", location.uri);
  track.segments = manifest::SegmentIndexProvider::Deferred(location);
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(2, 206)).ok());
  fixture.Create();
  fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
  fixture.Settle();
  EXPECT_TRUE(fixture.resolver->bodies.empty());
  EXPECT_TRUE(fixture.sink->init_bytes.empty());
  ASSERT_EQ(fixture.sink->errors.size(), 1U);
  EXPECT_EQ(fixture.sink->errors[0].code(), absl::StatusCode::kDataLoss);
}

TEST(SegmentFetcherTest, CancelledCombinedDashRequestDoesNotPopulateCache) {
  Fixture fixture;
  manifest::IndexLocation location;
  location.source = manifest::IndexLocation::Source::kDashSegmentBase;
  location.uri = "https://cdn.test/video.mp4";
  location.byte_range = manifest::ByteRange{.offset = 4, .length = 4};
  location.init_section = manifest::InitSection{
      .uri = location.uri,
      .byte_range = manifest::ByteRange{.offset = 0, .length = 4},
      .key_index = std::nullopt};
  manifest::Track track = *MakeDeferredTrack("v1", location.uri);
  track.segments = manifest::SegmentIndexProvider::Deferred(location);
  ASSERT_TRUE(fixture.transport->SetScript(BodyScript(4, 206)).ok());
  fixture.Create();
  fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
  fixture.Run([&] { fixture.fetcher->ClearTrack(StreamKind::kVideo); });
  fixture.Settle();
  EXPECT_TRUE(fixture.resolver->bodies.empty());
  EXPECT_TRUE(fixture.sink->init_bytes.empty());
  size_t cache_size = 1;
  fixture.Run([&] { cache_size = fixture.fetcher->InitCacheSize(); });
  EXPECT_EQ(cache_size, 0U);
}

TEST(SegmentFetcherTest, RejectsOverflowingDashIndexRangeBeforeRequest) {
  Fixture fixture;
  manifest::IndexLocation location;
  location.source = manifest::IndexLocation::Source::kDashSegmentBase;
  location.uri = "https://cdn.test/video.mp4";
  location.byte_range = manifest::ByteRange{
      .offset = std::numeric_limits<std::int64_t>::max() - 1, .length = 4};
  location.init_section = manifest::InitSection{
      .uri = location.uri,
      .byte_range = manifest::ByteRange{.offset = 0, .length = 4},
      .key_index = std::nullopt};
  manifest::Track track = *MakeDeferredTrack("v1", location.uri);
  track.segments = manifest::SegmentIndexProvider::Deferred(location);
  fixture.Create();
  fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
  EXPECT_TRUE(fixture.transport->Requests().empty());
  ASSERT_EQ(fixture.sink->errors.size(), 1U);
  EXPECT_EQ(fixture.sink->errors[0].code(), absl::StatusCode::kInvalidArgument);
}

TEST(SegmentFetcherTest, DoesNotCombineIneligibleDashRanges) {
  struct Case {
    std::optional<manifest::ByteRange> index;
    std::optional<manifest::ByteRange> init;
    std::string init_uri;
    manifest::IndexLocation::Source source;
  };
  using Source = manifest::IndexLocation::Source;
  const auto max = std::numeric_limits<std::int64_t>::max();
  const std::vector<Case> cases = {
      {.index = manifest::ByteRange{.offset = 18, .length = 4},
       .init = manifest::ByteRange{.offset = 5, .length = 4},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 131073, .length = 65536},
       .init = manifest::ByteRange{.offset = 0, .length = 65536},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 10, .length = 4},
       .init = manifest::ByteRange{.offset = 6, .length = 4},
       .init_uri = "https://cdn.test/other.mp4",
       .source = Source::kDashSegmentBase},
      {.index = std::nullopt,
       .init = manifest::ByteRange{.offset = 6, .length = 4},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 10, .length = 4},
       .init = std::nullopt,
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 10, .length = 4},
       .init = manifest::ByteRange{.offset = max - 1, .length = 4},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 10, .length = 4},
       .init = manifest::ByteRange{.offset = -1, .length = 4},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kDashSegmentBase},
      {.index = manifest::ByteRange{.offset = 10, .length = 4},
       .init = manifest::ByteRange{.offset = 6, .length = 4},
       .init_uri = "https://cdn.test/video.mp4",
       .source = Source::kHlsMediaPlaylist},
  };
  for (const auto& test : cases) {
    Fixture fixture;
    manifest::IndexLocation location;
    location.source = test.source;
    location.uri = "https://cdn.test/video.mp4";
    location.byte_range = test.index;
    location.init_section = manifest::InitSection{.uri = test.init_uri,
                                                  .byte_range = test.init,
                                                  .key_index = std::nullopt};
    manifest::Track track = *MakeDeferredTrack("v1", location.uri);
    track.segments = manifest::SegmentIndexProvider::Deferred(location);
    fixture.Create();
    fixture.Select(StreamKind::kVideo, manifest::Freeze(std::move(track)));
    const auto requests = fixture.transport->Requests();
    ASSERT_EQ(requests.size(), 1U);
    EXPECT_EQ(requests[0].range.has_value(), test.index.has_value());
    if (test.index.has_value()) {
      EXPECT_EQ(requests[0].range->offset, test.index->offset);
      EXPECT_EQ(requests[0].range->length, test.index->length);
    }
  }
}

TEST(SegmentFetcherTest, LiveStreamWaitsForNewSegments) {
  Fixture fixture;
  fixture.Create();
  fixture.policy->Set(Seconds(60), Seconds(60));
  auto first = MakeTrack("v1", StreamKind::kVideo,
                         MakeIndex(IndexOptions().Count(2).NoInit()));
  fixture.Select(StreamKind::kVideo, first, SwitchMode::kAfterInFlight, true);
  fixture.Settle();
  EXPECT_EQ(fixture.State(StreamKind::kVideo),
            LoaderState::kWaitingForAvailability);
  EXPECT_EQ(fixture.sink->Count(Event::Kind::kEnd), 0U);
  fixture.Run([&] {
    EXPECT_TRUE(fixture.fetcher
                    ->UpdateTrack(
                        StreamKind::kVideo,
                        MakeTrack("v1", StreamKind::kVideo,
                                  MakeIndex(IndexOptions().Count(4).NoInit())),
                        true)
                    .ok());
  });
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(0, 1, 2, 3));
  EXPECT_EQ(fixture.State(StreamKind::kVideo),
            LoaderState::kWaitingForAvailability);
}

TEST(SegmentFetcherTest, LiveWindowThatMovedForwardSkipsToItsStart) {
  Fixture fixture;
  fixture.Create();
  fixture.policy->Set(Seconds(80), Seconds(80));
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack("v1", StreamKind::kVideo,
                MakeIndex(IndexOptions().Count(3).First(10).NoInit())),
      SwitchMode::kAfterInFlight, true);
  fixture.Settle();
  EXPECT_THAT(fixture.sink->MediaSequences(StreamKind::kVideo),
              ElementsAre(10, 11, 12));
}

TEST(SegmentFetcherTest, ClearTrackCancelsAndIdles) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeTrack("v1", StreamKind::kVideo, MakeIndex()));
  fixture.Run([&] { fixture.fetcher->ClearTrack(StreamKind::kVideo); });
  EXPECT_EQ(fixture.InFlight(), 0U);
  fixture.Settle();
  EXPECT_TRUE(fixture.sink->events.empty());
}

TEST(SegmentFetcherTest, RelativeSegmentUrlsResolveAgainstTheBaseUrl) {
  Fixture fixture;
  fixture.Create();
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.start = Seconds(0);
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "../media/seg0.m4s";
  parameters.segments.push_back(segment);
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok());
  fixture.Run([&] {
    StreamSelection selection;
    selection.track = MakeTrack("v1", StreamKind::kVideo, *index);
    selection.base_url = "https://cdn.test/final/path/main.m3u8";
    EXPECT_TRUE(fixture.fetcher
                    ->SelectTrack(StreamKind::kVideo, std::move(selection),
                                  SwitchMode::kAfterInFlight)
                    .ok());
  });
  EXPECT_THAT(fixture.Log(),
              ElementsAre("media https://cdn.test/final/media/seg0.m4s"));
}

struct SegmentSpan {
  std::int64_t start_seconds;
  std::int64_t duration_seconds;
  bool gap;
};

std::shared_ptr<const manifest::SegmentIndex> MakeSpanIndex(
    const std::vector<SegmentSpan>& spans) {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  std::int64_t sequence = 0;
  for (const SegmentSpan& span : spans) {
    manifest::Segment segment;
    segment.sequence_number = sequence++;
    segment.start = Seconds(span.start_seconds);
    segment.duration = penumbra::TimeDelta::FromSeconds(span.duration_seconds);
    segment.uri = absl::StrCat("https://cdn.test/v1/seg",
                               segment.sequence_number, ".m4s");
    segment.gap = span.gap;
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok()) << index.status();
  return index.ok() ? *index : nullptr;
}

std::optional<penumbra::TimeDelta> NextDuration(Fixture& fixture,
                                                StreamKind kind) {
  std::optional<penumbra::TimeDelta> result;
  fixture.Run([&] { result = fixture.fetcher->NextSegmentDuration(kind); });
  return result;
}

void FetchUpTo(Fixture& fixture, std::int64_t seconds) {
  fixture.policy->Set(Seconds(seconds), Seconds(seconds));
  fixture.Run([&] { fixture.fetcher->OnBufferChanged(); });
}

TEST(SegmentFetcherTest, NextSegmentDurationFollowsTheFrontier) {
  Fixture fixture;
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Create();
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo), std::nullopt);
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack(
          "v1", StreamKind::kVideo,
          MakeSpanIndex(
              {{.start_seconds = 0, .duration_seconds = 2, .gap = false},
               {.start_seconds = 2, .duration_seconds = 3, .gap = false},
               {.start_seconds = 5, .duration_seconds = 5, .gap = false}})));
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(2));
  EXPECT_EQ(NextDuration(fixture, StreamKind::kAudio), std::nullopt);
  FetchUpTo(fixture, 1);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(3));
  fixture.Settle();
  FetchUpTo(fixture, 3);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(5));
  FetchUpTo(fixture, 10);
  fixture.Settle();
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo), std::nullopt);
}

TEST(SegmentFetcherTest, NextSegmentDurationIncludesPlannedMedia) {
  Fixture fixture;
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack(
          "v1", StreamKind::kVideo,
          MakeSpanIndex(
              {{.start_seconds = 0, .duration_seconds = 2, .gap = false},
               {.start_seconds = 2, .duration_seconds = 3, .gap = false},
               {.start_seconds = 5, .duration_seconds = 5, .gap = false}})));
  ASSERT_EQ(fixture.InFlight(), 1U);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(3));
}

TEST(SegmentFetcherTest, NextSegmentDurationSkipsGapsAndIndexHoles) {
  Fixture fixture;
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.Create();
  fixture.Select(
      StreamKind::kVideo,
      MakeTrack(
          "v1", StreamKind::kVideo,
          MakeSpanIndex(
              {{.start_seconds = 0, .duration_seconds = 2, .gap = false},
               {.start_seconds = 2, .duration_seconds = 2, .gap = true},
               {.start_seconds = 4, .duration_seconds = 1, .gap = false},
               {.start_seconds = 9, .duration_seconds = 7, .gap = false},
               {.start_seconds = 16, .duration_seconds = 1, .gap = false}})));
  FetchUpTo(fixture, 1);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(1));
  fixture.Settle();
  FetchUpTo(fixture, 5);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(7));
}

TEST(SegmentFetcherTest, NextSegmentDurationWaitsForADeferredIndex) {
  Fixture fixture;
  fixture.policy->Set(Seconds(0), Seconds(0));
  fixture.resolver->index = MakeSpanIndex(
      {{.start_seconds = 0, .duration_seconds = 3, .gap = false},
       {.start_seconds = 3, .duration_seconds = 6, .gap = false}});
  fixture.Create();
  fixture.Select(StreamKind::kVideo,
                 MakeDeferredTrack("v1", "https://cdn.test/v1/media.m3u8"));
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo), std::nullopt);
  fixture.Settle();
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(3));
  FetchUpTo(fixture, 1);
  EXPECT_EQ(NextDuration(fixture, StreamKind::kVideo),
            penumbra::TimeDelta::FromSeconds(6));
}

}
}
