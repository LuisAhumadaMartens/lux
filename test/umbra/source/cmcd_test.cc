#include "umbra/source/cmcd.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "gtest/gtest.h"

namespace umbra::source {
namespace {

std::string DecodeQuery(std::string_view text) {
  auto hex = [](char c) -> int { return c <= '9' ? c - '0' : c - 'A' + 10; };
  std::string result;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '%' && i + 2 < text.size()) {
      result += static_cast<char>((hex(text[i + 1]) * 16) + hex(text[i + 2]));
      i += 2;
    } else {
      result += text[i];
    }
  }
  return result;
}

TEST(CmcdTest, SerializesV1FieldsInBothModes) {
  CmcdData data;
  data.object_type = CmcdObjectType::kVideo;
  data.bitrate_kbps = 3200;
  data.duration_ms = 4004;
  data.buffer_length_ms = 11349;
  data.startup = true;
  data.session_id = "session";
  data.content_id = "content";
  data.streaming_format = CmcdStreamingFormat::kDash;

  const auto headers = SerializeCmcdHeaders(data);
  ASSERT_TRUE(headers.ok()) << headers.status();
  EXPECT_EQ(
      *headers,
      (CmcdHeaders{{"CMCD-Object", "br=3200,d=4004,ot=v"},
                   {"CMCD-Request", "bl=11300,su"},
                   {"CMCD-Session", "cid=\"content\",sf=d,sid=\"session\""}}));
  const auto query = SerializeCmcdQuery(data);
  ASSERT_TRUE(query.ok()) << query.status();
  EXPECT_EQ(
      *query,
      "CMCD=bl%3D11300%2Cbr%3D3200%2Ccid%3D%22content%22%2Cd%3D4004%2Cot%3Dv%2C"
      "sf%3Dd%2Csid%3D%22session%22%2Csu");
}

TEST(CmcdTest, OmissionAndRounding) {
  CmcdData data;
  EXPECT_EQ(*SerializeCmcdHeaders(data), CmcdHeaders{});
  EXPECT_EQ(*SerializeCmcdQuery(data), "");
  data.object_type = CmcdObjectType::kAudio;
  data.buffer_length_ms = 49;
  data.bitrate_kbps = 0;
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=bl%3D0%2Cbr%3D0%2Cot%3Da");
  data.buffer_length_ms = 50;
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=bl%3D100%2Cbr%3D0%2Cot%3Da");
}

TEST(CmcdTest, SerializesMeasuredThroughputAndTopBitrateForMediaObjects) {
  for (const CmcdObjectType type :
       {CmcdObjectType::kAudio, CmcdObjectType::kVideo,
        CmcdObjectType::kMuxedAudioVideo}) {
    CmcdData data;
    data.object_type = type;
    data.measured_throughput_kbps = 15049;
    data.top_bitrate_kbps = 6000;
    const auto headers = SerializeCmcdHeaders(data);
    ASSERT_TRUE(headers.ok()) << headers.status();
    ASSERT_EQ(headers->size(), 2U);
    EXPECT_EQ((*headers)[0].first, "CMCD-Object");
    EXPECT_NE((*headers)[0].second.find(",tb=6000"), std::string::npos);
    EXPECT_EQ((*headers)[1], (std::pair<std::string, std::string>{
                                 "CMCD-Request", "mtp=15000"}));
  }
  CmcdData data;
  data.object_type = CmcdObjectType::kVideo;
  data.measured_throughput_kbps = 15050;
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=mtp%3D15100%2Cot%3Dv");
  data.measured_throughput_kbps = 0;
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=mtp%3D0%2Cot%3Dv");
}

TEST(CmcdTest, ThroughputAndTopBitrateAreOmittedForOtherObjects) {
  for (const std::optional<CmcdObjectType> type :
       {std::optional<CmcdObjectType>(),
        std::optional(CmcdObjectType::kManifest),
        std::optional(CmcdObjectType::kInitialization),
        std::optional(CmcdObjectType::kKey),
        std::optional(CmcdObjectType::kOther)}) {
    CmcdData data;
    data.object_type = type;
    data.measured_throughput_kbps = 15000;
    data.top_bitrate_kbps = 6000;
    const auto headers = SerializeCmcdHeaders(data);
    ASSERT_TRUE(headers.ok()) << headers.status();
    for (const auto& [name, value] : *headers) {
      EXPECT_EQ(value.find("mtp"), std::string::npos) << name;
      EXPECT_EQ(value.find("tb"), std::string::npos) << name;
    }
  }
}

TEST(CmcdTest, RejectsInvalidThroughputAndTopBitrate) {
  for (const std::int64_t value :
       {std::int64_t{-1}, kCmcdMaxInteger - 49, kCmcdMaxInteger + 1}) {
    CmcdData data;
    data.object_type = CmcdObjectType::kVideo;
    data.measured_throughput_kbps = value;
    EXPECT_FALSE(SerializeCmcdQuery(data).ok()) << value;
    data.object_type = CmcdObjectType::kManifest;
    EXPECT_FALSE(SerializeCmcdHeaders(data).ok()) << value;
  }
  for (const std::int64_t value : {std::int64_t{-1}, kCmcdMaxInteger + 1}) {
    CmcdData data;
    data.object_type = CmcdObjectType::kAudio;
    data.top_bitrate_kbps = value;
    EXPECT_FALSE(SerializeCmcdHeaders(data).ok()) << value;
  }
  CmcdData data;
  data.object_type = CmcdObjectType::kAudio;
  data.top_bitrate_kbps = kCmcdMaxInteger;
  EXPECT_TRUE(SerializeCmcdQuery(data).ok());
}

TEST(CmcdTest, MatchesCtaWaveManifestStartupExampleInV1Form) {
  CmcdData data;
  data.content_id = "content-id-123";
  data.object_type = CmcdObjectType::kManifest;
  data.streaming_format = CmcdStreamingFormat::kDash;
  data.session_id = "session-id-123";
  data.stream_type = CmcdStreamType::kVod;
  data.startup = true;
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Object", "ot=m"},
                         {"CMCD-Request", "su"},
                         {"CMCD-Session",
                          "cid=\"content-id-123\",sf=d,"
                          "sid=\"session-id-123\",st=v"}}));
  EXPECT_EQ(*SerializeCmcdQuery(data),
            "CMCD=cid%3D%22content-id-123%22%2Cot%3Dm%2Csf%3Dd%2C"
            "sid%3D%22session-id-123%22%2Cst%3Dv%2Csu");
}

TEST(CmcdTest, MatchesCtaWaveStandardSegmentExamplesInV1Form) {
  CmcdData data;
  data.content_id = "content-id-123";
  data.object_type = CmcdObjectType::kAudio;
  data.session_id = "session-id-123";
  data.stream_type = CmcdStreamType::kVod;
  data.bitrate_kbps = 320;
  data.duration_ms = 2000;
  data.buffer_length_ms = 2000;
  data.measured_throughput_kbps = 15000;
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Object", "br=320,d=2000,ot=a"},
                         {"CMCD-Request", "bl=2000,mtp=15000"},
                         {"CMCD-Session",
                          "cid=\"content-id-123\",sid=\"session-id-123\","
                          "st=v"}}));
  EXPECT_EQ(*SerializeCmcdQuery(data),
            "CMCD=bl%3D2000%2Cbr%3D320%2Ccid%3D%22content-id-123%22%2C"
            "d%3D2000%2Cmtp%3D15000%2Cot%3Da%2Csid%3D%22session-id-123%22%2C"
            "st%3Dv");
}

TEST(CmcdTest, MatchesCtaWaveMinimalExampleInV1Form) {
  CmcdData data;
  data.content_id = "content-id-123";
  data.session_id = "session-id-123";
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Session",
                          "cid=\"content-id-123\",sid=\"session-id-123\""}}));
  EXPECT_EQ(*SerializeCmcdQuery(data),
            "CMCD=cid%3D%22content-id-123%22%2Csid%3D%22session-id-123%22");
}

CmcdData CtaFullExample() {
  CmcdData data;
  data.buffer_length_ms = 21300;
  data.bitrate_kbps = 3200;
  data.buffer_starvation = true;
  data.content_id = "faec5fc2-ac30-11eabb37-0242ac130002";
  data.duration_ms = 4004;
  data.deadline_ms = 18500;
  data.measured_throughput_kbps = 48100;
  data.next_object_request = "..%2Ftesting%2F3.m4v";
  data.next_range_request = "12323-48763";
  data.object_type = CmcdObjectType::kVideo;
  data.playback_rate_milli = 1080;
  data.requested_max_throughput_kbps = 15000;
  data.streaming_format = CmcdStreamingFormat::kHls;
  data.session_id = "6e2fb550-c457-11e9-bb97-0800200c9a66";
  data.stream_type = CmcdStreamType::kVod;
  data.startup = true;
  data.top_bitrate_kbps = 6000;
  return data;
}

TEST(CmcdTest, MatchesCtaFullHeaderExample) {
  EXPECT_EQ(
      *SerializeCmcdHeaders(CtaFullExample()),
      (CmcdHeaders{{"CMCD-Object", "br=3200,d=4004,ot=v,tb=6000"},
                   {"CMCD-Request",
                    "bl=21300,dl=18500,mtp=48100,nor=\"..%2Ftesting%2F3.m4v\","
                    "nrr=\"12323-48763\",su"},
                   {"CMCD-Session",
                    "cid=\"faec5fc2-ac30-11eabb37-0242ac130002\",pr=1.08,sf=h,"
                    "sid=\"6e2fb550-c457-11e9-bb97-0800200c9a66\",st=v"},
                   {"CMCD-Status", "bs,rtp=15000"}}));
}

TEST(CmcdTest, MatchesCtaFullQueryExample) {
  EXPECT_EQ(*SerializeCmcdQuery(CtaFullExample()),
            "CMCD=bl%3D21300%2Cbr%3D3200%2Cbs%2C"
            "cid%3D%22faec5fc2-ac30-11eabb37-0242ac130002%22%2Cd%3D4004%2C"
            "dl%3D18500%2Cmtp%3D48100%2C"
            "nor%3D%22..%252Ftesting%252F3.m4v%22%2Cnrr%3D%2212323-48763%22%2C"
            "ot%3Dv%2Cpr%3D1.08%2Crtp%3D15000%2Csf%3Dh%2C"
            "sid%3D%226e2fb550-c457-11e9-bb97-0800200c9a66%22%2Cst%3Dv%2Csu%2C"
            "tb%3D6000");
}

TEST(CmcdTest, SerialisesPlaybackRateAsATrimmedDecimal) {
  for (const auto& [milli, text] :
       {std::pair<std::int64_t, std::string_view>{0, "0"},
        {500, "0.5"},
        {1000, "1"},
        {1250, "1.25"},
        {2000, "2"},
        {1005, "1.005"},
        {62, "0.062"},
        {16000, "16"}}) {
    CmcdData data;
    data.playback_rate_milli = milli;
    const auto headers = SerializeCmcdHeaders(data);
    ASSERT_TRUE(headers.ok()) << headers.status();
    EXPECT_EQ(
        *headers,
        (CmcdHeaders{{"CMCD-Session", std::string("pr=") + std::string(text)}}))
        << milli;
  }
}

TEST(CmcdTest, DeadlineAppliesOnlyToMediaObjectsAndRoundsToHundreds) {
  CmcdData data;
  data.object_type = CmcdObjectType::kAudio;
  data.deadline_ms = 18449;
  EXPECT_EQ(
      *SerializeCmcdHeaders(data),
      (CmcdHeaders{{"CMCD-Object", "ot=a"}, {"CMCD-Request", "dl=18400"}}));
  data.object_type = CmcdObjectType::kInitialization;
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Object", "ot=i"}}));
  data.object_type = CmcdObjectType::kVideo;
  data.deadline_ms = -1;
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
}

TEST(CmcdTest, BufferStarvationIsAKeyWithoutAValueOnAnyObject) {
  CmcdData data;
  data.buffer_starvation = true;
  data.object_type = CmcdObjectType::kManifest;
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Object", "ot=m"}, {"CMCD-Status", "bs"}}));
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=bs%2Cot%3Dm");
}

TEST(CmcdTest, RejectsInvalidRateAndNextRequestValues) {
  CmcdData data;
  data.playback_rate_milli = -1;
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data.playback_rate_milli = kCmcdMaxInteger + 1;
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data = CmcdData();
  data.next_object_request = std::string(1025, 'a');
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data.next_object_request = std::string(1024, 'a');
  EXPECT_TRUE(SerializeCmcdHeaders(data).ok());
  data.next_object_request = "caf\xc3\xa9";
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data = CmcdData();
  data.next_range_request = "1-2\"";
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Request", "nrr=\"1-2\\\"\""}}));
  data = CmcdData();
  data.object_type = CmcdObjectType::kVideo;
  data.requested_max_throughput_kbps = -1;
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
}

TEST(CmcdTest, BufferLengthAppliesOnlyToAudioAndVideoObjects) {
  for (const auto& [type, token] :
       {std::pair{CmcdObjectType::kAudio, "a"},
        std::pair{CmcdObjectType::kVideo, "v"},
        std::pair{CmcdObjectType::kMuxedAudioVideo, "av"}}) {
    CmcdData data;
    data.object_type = type;
    data.buffer_length_ms = 12345;
    EXPECT_EQ(*SerializeCmcdHeaders(data),
              (CmcdHeaders{{"CMCD-Object", std::string("ot=") + token},
                           {"CMCD-Request", "bl=12300"}}));
    EXPECT_EQ(*SerializeCmcdQuery(data),
              std::string("CMCD=bl%3D12300%2Cot%3D") + token);
  }
  for (const auto& [type, token] :
       {std::pair{CmcdObjectType::kManifest, "m"},
        std::pair{CmcdObjectType::kInitialization, "i"},
        std::pair{CmcdObjectType::kCaption, "c"},
        std::pair{CmcdObjectType::kTimedText, "tt"},
        std::pair{CmcdObjectType::kKey, "k"},
        std::pair{CmcdObjectType::kOther, "o"}}) {
    CmcdData data;
    data.object_type = type;
    data.buffer_length_ms = 12345;
    EXPECT_EQ(*SerializeCmcdHeaders(data),
              (CmcdHeaders{{"CMCD-Object", std::string("ot=") + token}}));
    EXPECT_EQ(*SerializeCmcdQuery(data), std::string("CMCD=ot%3D") + token);
  }
  CmcdData data;
  data.buffer_length_ms = 12345;
  data.session_id = "session";
  EXPECT_EQ(*SerializeCmcdHeaders(data),
            (CmcdHeaders{{"CMCD-Session", "sid=\"session\""}}));
  EXPECT_EQ(*SerializeCmcdQuery(data), "CMCD=sid%3D%22session%22");
}

TEST(CmcdTest, SerializesObjectAndFormatTokens) {
  for (const auto& [type, token] :
       {std::pair{CmcdObjectType::kManifest, "m"},
        std::pair{CmcdObjectType::kAudio, "a"},
        std::pair{CmcdObjectType::kVideo, "v"},
        std::pair{CmcdObjectType::kMuxedAudioVideo, "av"},
        std::pair{CmcdObjectType::kInitialization, "i"},
        std::pair{CmcdObjectType::kCaption, "c"},
        std::pair{CmcdObjectType::kTimedText, "tt"},
        std::pair{CmcdObjectType::kKey, "k"},
        std::pair{CmcdObjectType::kOther, "o"}}) {
    CmcdData data;
    data.object_type = type;
    EXPECT_EQ(*SerializeCmcdQuery(data), std::string("CMCD=ot%3D") + token);
  }
  for (const auto& [format, token] :
       {std::pair{CmcdStreamingFormat::kDash, "d"},
        std::pair{CmcdStreamingFormat::kHls, "h"},
        std::pair{CmcdStreamingFormat::kSmooth, "s"},
        std::pair{CmcdStreamingFormat::kOther, "o"}}) {
    CmcdData data;
    data.streaming_format = format;
    EXPECT_EQ(*SerializeCmcdQuery(data), std::string("CMCD=sf%3D") + token);
  }
}

TEST(CmcdTest, SerializesStreamTypeInBothModes) {
  for (const auto& [type, token] : {std::pair{CmcdStreamType::kLive, "l"},
                                    std::pair{CmcdStreamType::kVod, "v"}}) {
    CmcdData data;
    data.stream_type = type;
    EXPECT_EQ(*SerializeCmcdHeaders(data),
              (CmcdHeaders{{"CMCD-Session", std::string("st=") + token}}));
    EXPECT_EQ(*SerializeCmcdQuery(data), std::string("CMCD=st%3D") + token);
  }
}

TEST(CmcdTest, EscapesEveryPrintableCharacterInBothModes) {
  for (int c = 0x20; c <= 0x7e; ++c) {
    CmcdData data;
    data.content_id = std::string(1, static_cast<char>(c));
    std::string quoted = "cid=\"";
    if (c == '"' || c == '\\') {
      quoted += '\\';
    }
    quoted += static_cast<char>(c);
    quoted += '"';
    const auto headers = SerializeCmcdHeaders(data);
    ASSERT_TRUE(headers.ok()) << c;
    EXPECT_EQ(*headers, (CmcdHeaders{{"CMCD-Session", quoted}})) << c;
    const auto query = SerializeCmcdQuery(data);
    ASSERT_TRUE(query.ok()) << c;
    ASSERT_EQ(query->substr(0, 5), "CMCD=");
    EXPECT_EQ(DecodeQuery(query->substr(5)), quoted) << c;
    EXPECT_EQ(query->find('&'), std::string::npos) << c;
    EXPECT_EQ(query->find('#'), std::string::npos) << c;
  }
  CmcdData data;
  data.session_id = "a\"\\,&=%#";
  EXPECT_EQ(*SerializeCmcdQuery(data),
            "CMCD=sid%3D%22a%5C%22%5C%5C%2C%26%3D%25%23%22");
}

TEST(CmcdTest, RejectsInvalidIdsAndNumbers) {
  CmcdData data;
  data.session_id = std::string(64, 'x');
  EXPECT_TRUE(SerializeCmcdHeaders(data).ok());
  data.session_id = std::string(65, 'x');
  EXPECT_EQ(SerializeCmcdHeaders(data).status().code(),
            absl::StatusCode::kInvalidArgument);
  for (int c = 0; c <= 255; ++c) {
    if (c >= 0x20 && c <= 0x7e) {
      continue;
    }
    data.session_id = std::string(1, static_cast<char>(c));
    EXPECT_FALSE(SerializeCmcdQuery(data).ok()) << c;
  }
  data.session_id.reset();
  data.bitrate_kbps = -1;
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data.bitrate_kbps = 999999999999999;
  EXPECT_TRUE(SerializeCmcdHeaders(data).ok());
  data.bitrate_kbps = 1000000000000000;
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data.bitrate_kbps.reset();
  data.duration_ms = -1;
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data.duration_ms = 999999999999999;
  EXPECT_TRUE(SerializeCmcdHeaders(data).ok());
  data.duration_ms = 1000000000000000;
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data.duration_ms.reset();
  data.object_type = CmcdObjectType::kAudio;
  data.buffer_length_ms = -1;
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data.buffer_length_ms = 999999999999949;
  EXPECT_TRUE(SerializeCmcdQuery(data).ok());
  data.buffer_length_ms = 999999999999950;
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data.buffer_length_ms = std::numeric_limits<std::int64_t>::max();
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
}

TEST(CmcdTest, RejectsInvalidEnums) {
  CmcdData data;
  data.object_type = static_cast<CmcdObjectType>(-1);
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
  data.object_type.reset();
  data.streaming_format = static_cast<CmcdStreamingFormat>(-1);
  EXPECT_FALSE(SerializeCmcdQuery(data).ok());
  data.streaming_format.reset();
  data.stream_type = static_cast<CmcdStreamType>(-1);
  EXPECT_FALSE(SerializeCmcdHeaders(data).ok());
}

TEST(CmcdTest, QueryInsertionAndRemovalPreserveOtherParameters) {
  std::string url = "https://example.test/a?token=1#fragment";
  ASSERT_TRUE(AddCmcdQuery(url, "CMCD=ot%3Dm").ok());
  EXPECT_EQ(url, "https://example.test/a?token=1&CMCD=ot%3Dm#fragment");
  auto removed = RemoveInjectedCmcdQuery(
      "https://edge.test/a?first=1&%43MCD=ot%3dm&last=2#f", "CMCD=ot%3Dm");
  ASSERT_TRUE(removed.ok()) << removed.status();
  EXPECT_EQ(*removed, "https://edge.test/a?first=1&last=2#f");
  removed = RemoveInjectedCmcdQuery(
      "https://edge.test/a?CMCD=other&CMCD=ot%3Dm&x=1", "CMCD=ot%3Dm");
  ASSERT_TRUE(removed.ok());
  EXPECT_EQ(*removed, "https://edge.test/a?CMCD=other&x=1");
  EXPECT_FALSE(RemoveInjectedCmcdQuery("https://edge.test/a?CMCD=changed&x=1",
                                       "CMCD=ot%3Dm")
                   .ok());
  EXPECT_FALSE(RemoveInjectedCmcdQuery("https://e/a?CMCD=ot%3Dm&CMCD=ot%3Dm",
                                       "CMCD=ot%3Dm")
                   .ok());
  url = "https://example.test/a?%43MCD=other";
  EXPECT_FALSE(AddCmcdQuery(url, "CMCD=ot%3Dm").ok());
}

}
}
