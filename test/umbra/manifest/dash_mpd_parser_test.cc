#include "umbra/manifest/dash_mpd_parser.h"

#include <absl/status/status.h>
#include <absl/time/time.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/status.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/manifest/validate.h"

namespace umbra::manifest {
namespace {

using ::testing::ElementsAre;

std::string ReadFixture(std::string_view name) {
  std::ifstream file(std::string(LUX_MANIFEST_FIXTURE_DIR) + "/" +
                     std::string(name));
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

TEST(DashMpdParserTest, ParsesFfmpegStaticManifest) {
  const auto result = ParseDashMpd(ReadFixture("ffmpeg-static.mpd"));
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->periods.size(), 1U);
  ASSERT_EQ(result->periods[0]->switching_sets.size(), 2U);
  ASSERT_EQ(result->periods[0]->switching_sets[0]->tracks.size(), 1U);
  ASSERT_EQ(result->periods[0]->switching_sets[1]->tracks.size(), 1U);
  const SegmentIndex* index =
      result->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "chunk-stream0-00001.m4s");
  ASSERT_FALSE(index->InitSections().empty());
  EXPECT_EQ(index->InitSections()[0].uri, "init-stream0.m4s");
  const SegmentIndex* audio =
      result->periods[0]->switching_sets[1]->tracks[0]->segments.Index();
  ASSERT_NE(audio, nullptr);
  ASSERT_FALSE(audio->InitSections().empty());
  EXPECT_EQ(audio->InitSections()[0].uri, "init-stream1.m4s");
}

TEST(DashMpdParserTest, SplitsCommaSeparatedProfiles) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S' "
      "profiles=' urn:mpeg:dash:profile:isoff-live:2011, "
      "urn:dvb:dash:profile:dvb-dash:2014 , ,third '>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_TRUE(result->dash_extension.has_value());
  EXPECT_EQ(result->dash_extension->profiles,
            (std::vector<std::string>{"urn:mpeg:dash:profile:isoff-live:2011",
                                      "urn:dvb:dash:profile:dvb-dash:2014",
                                      "third"}));
}

TEST(DashMpdParserTest, AcceptsAUtf8ByteOrderMark) {
  const std::string xml =
      "\xEF\xBB\xBF<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
      "<!-- generated -->\r\n"
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ(result->duration.InMicroseconds(), 2'000'000);
}

TEST(DashMpdParserTest, RejectsAByteOrderMarkInsideTheDocument) {
  const std::string xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>\xEF\xBB\xBF"
      "</MPD>";
  EXPECT_FALSE(ParseDashMpd(xml).ok());
}

TEST(DashMpdParserTest, TruncatesDurationFractionsBeyondMicroseconds) {
  struct Case {
    std::string_view duration;
    int64_t microseconds;
  };
  const std::array<Case, 5> cases = {
      {{.duration = "PT653.781333333S", .microseconds = 653'781'333},
       {.duration = "PT0.9999999999999S", .microseconds = 999'999},
       {.duration = "PT1.0000009S", .microseconds = 1'000'000},
       {.duration = "PT2.5000000S", .microseconds = 2'500'000},
       {.duration = "PT0H9M54.00S", .microseconds = 594'000'000}}};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.duration);
    const std::string xml = absl::StrCat(
        "<MPD type='static' mediaPresentationDuration='", test.duration,
        "'><Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentBase/>"
        "</Representation></AdaptationSet></Period></MPD>");
    const auto result = ParseDashMpd(xml);
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_EQ(result->duration.InMicroseconds(), test.microseconds);
  }
}

TEST(DashMpdParserTest, RejectsMalformedDurationFractions) {
  for (const std::string_view duration :
       {"PT1.S", "PT1.2.3S", "PT1.5M", "PT1.5H", "P1.5D", "PT1.12a456789S"}) {
    SCOPED_TRACE(duration);
    const std::string xml = absl::StrCat(
        "<MPD type='static' mediaPresentationDuration='", duration,
        "'><Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentBase/>"
        "</Representation></AdaptationSet></Period></MPD>");
    EXPECT_FALSE(ParseDashMpd(xml).ok());
  }
}

TEST(DashMpdParserTest, NumbersAdaptationSetsThatDeclareNoId) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period id='p'>"
      "<AdaptationSet mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='v$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet id='7' mimeType='audio/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='a$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet mimeType='audio/mp4' lang='fr'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='f$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& sets = result->periods.at(0)->switching_sets;
  ASSERT_EQ(sets.size(), 3U);
  EXPECT_EQ(sets[0]->id, DashSwitchingSetId("#0"));
  EXPECT_EQ(sets[1]->id, DashSwitchingSetId("7"));
  EXPECT_EQ(sets[2]->id, DashSwitchingSetId("#2"));
  EXPECT_EQ(sets[0]->tracks.at(0)->id, DashTrackId("#0", "r"));
  EXPECT_EQ(sets[2]->tracks.at(0)->id, DashTrackId("#2", "r"));
  EXPECT_NE(sets[0]->tracks.at(0)->id, sets[1]->tracks.at(0)->id);
  EXPECT_NE(sets[1]->tracks.at(0)->id, sets[2]->tracks.at(0)->id);
}

std::vector<penumbra::StreamType> SetTypesOf(std::string_view sets) {
  const std::string xml = absl::StrCat(
      "<MPD type='static' mediaPresentationDuration='PT2S'><Period id='p'>",
      sets, "</Period></MPD>");
  const auto parsed = ParseDashMpd(xml);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  std::vector<penumbra::StreamType> types;
  if (parsed.ok()) {
    for (const auto& set : parsed->periods.at(0)->switching_sets) {
      types.push_back(set->type);
    }
  }
  return types;
}

TEST(DashMpdParserTest, ReadsTheStreamTypeFromRepresentationMimeTypes) {
  const auto types = SetTypesOf(
      "<AdaptationSet><Representation id='v' mimeType='video/mp4' "
      "bandwidth='1'><SegmentTemplate media='v$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet><Representation id='a' mimeType='audio/mp4' "
      "bandwidth='1'><SegmentTemplate media='a$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet><Representation id='t' mimeType='application/mp4' "
      "codecs='stpp' bandwidth='1'><SegmentTemplate media='t$Number$.m4s' "
      "duration='1'/></Representation></AdaptationSet>");
  EXPECT_THAT(types, ElementsAre(penumbra::StreamType::kVideo,
                                 penumbra::StreamType::kAudio,
                                 penumbra::StreamType::kText));
}

TEST(DashMpdParserTest, ReadsTheStreamTypeFromContentComponentsAndCodecs) {
  const auto types = SetTypesOf(
      "<AdaptationSet><ContentComponent id='1' contentType='audio'/>"
      "<Representation id='a' bandwidth='1'><SegmentTemplate "
      "media='a$Number$.m4s' duration='1'/></Representation></AdaptationSet>"
      "<AdaptationSet codecs='mp4a.40.2'><Representation id='b' "
      "bandwidth='1'><SegmentTemplate media='b$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet><Representation id='c' codecs='ec-3' bandwidth='1'>"
      "<SegmentTemplate media='c$Number$.m4s' duration='1'/></Representation>"
      "</AdaptationSet>"
      "<AdaptationSet><Representation id='d' codecs='avc1.4d401f' "
      "bandwidth='1'><SegmentTemplate media='d$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>");
  EXPECT_THAT(
      types,
      ElementsAre(penumbra::StreamType::kAudio, penumbra::StreamType::kAudio,
                  penumbra::StreamType::kAudio, penumbra::StreamType::kVideo));
}

TEST(DashMpdParserTest, AnAdaptationSetTypeOutranksItsRepresentations) {
  const auto types = SetTypesOf(
      "<AdaptationSet contentType='video' mimeType='audio/mp4'>"
      "<Representation id='v' bandwidth='1'><SegmentTemplate "
      "media='v$Number$.m4s' duration='1'/></Representation></AdaptationSet>"
      "<AdaptationSet mimeType='audio/mp4'><Representation id='a' "
      "mimeType='video/mp4' bandwidth='1'><SegmentTemplate "
      "media='a$Number$.m4s' duration='1'/></Representation></AdaptationSet>");
  EXPECT_THAT(types, ElementsAre(penumbra::StreamType::kVideo,
                                 penumbra::StreamType::kAudio));
}

TEST(DashMpdParserTest, ReadsStartWithSapFromTheRepresentationOrItsSet) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period id='p'>"
      "<AdaptationSet id='a' mimeType='video/mp4' startWithSAP='2'>"
      "<Representation id='inherits' bandwidth='100'>"
      "<SegmentTemplate media='i$Number$.m4s' duration='1'/>"
      "</Representation>"
      "<Representation id='overrides' bandwidth='200' startWithSAP='3'>"
      "<SegmentTemplate media='o$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet>"
      "<AdaptationSet id='b' mimeType='video/mp4'>"
      "<Representation id='none' bandwidth='100'>"
      "<SegmentTemplate media='n$Number$.m4s' duration='1'/>"
      "</Representation>"
      "<Representation id='invalid' bandwidth='100' startWithSAP='9'>"
      "<SegmentTemplate media='x$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto sap = [&](size_t set, size_t track) {
    const auto* extension =
        std::get_if<DashTrackExtension>(&result->periods.at(0)
                                             ->switching_sets.at(set)
                                             ->tracks.at(track)
                                             ->extension);
    return extension == nullptr ? std::optional<int32_t>()
                                : extension->start_with_sap;
  };
  EXPECT_EQ(sap(0, 0), std::optional<int32_t>(2));
  EXPECT_EQ(sap(0, 1), std::optional<int32_t>(3));
  EXPECT_EQ(sap(1, 0), std::nullopt);
  EXPECT_EQ(sap(1, 1), std::nullopt);
}

TEST(DashMpdParserTest, AMalformedStartWithSapOnARepresentationIsNotInherited) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period id='p'>"
      "<AdaptationSet id='a' mimeType='video/mp4' startWithSAP='1'>"
      "<Representation id='garbled' bandwidth='100' startWithSAP='soon'>"
      "<SegmentTemplate media='g$Number$.m4s' duration='1'/>"
      "</Representation>"
      "<Representation id='empty' bandwidth='100' startWithSAP=''>"
      "<SegmentTemplate media='e$Number$.m4s' duration='1'/>"
      "</Representation>"
      "<Representation id='absent' bandwidth='100'>"
      "<SegmentTemplate media='n$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto sap = [&](size_t track) {
    const auto* extension =
        std::get_if<DashTrackExtension>(&result->periods.at(0)
                                             ->switching_sets.at(0)
                                             ->tracks.at(track)
                                             ->extension);
    return extension == nullptr ? std::optional<int32_t>()
                                : extension->start_with_sap;
  };
  EXPECT_EQ(sap(0), std::nullopt);
  EXPECT_EQ(sap(1), std::nullopt);
  EXPECT_EQ(sap(2), std::optional<int32_t>(1));
}

TEST(DashMpdParserTest, StillRequiresARepresentationId) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period id='p'><AdaptationSet mimeType='video/mp4'>"
      "<Representation bandwidth='100'><SegmentBase/></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(DashMpdParserTest, RetainsUnresolvedParentsInRelativeBaseUrls) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>../../assets/</BaseURL><Period id='p'>"
      "<BaseURL>video/../high/</BaseURL>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1' "
      "initialization='init.mp4'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const auto* extension = std::get_if<DashTrackExtension>(&track->extension);
  ASSERT_NE(extension, nullptr);
  ASSERT_EQ(extension->base_urls.size(), 1U);
  EXPECT_EQ(extension->base_urls[0], "../../assets/high/");
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->InitSections().size(), 1U);
  EXPECT_EQ(index->InitSections()[0].uri, "../../assets/high/init.mp4");
  EXPECT_EQ(index->At(0).uri, "../../assets/high/1.m4s");
}

TEST(DashMpdParserTest, RelativeBaseCanCollapseToCurrentDirectory) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>directory/</BaseURL><Period id='p'><BaseURL>../</BaseURL>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1' "
      "initialization='init.mp4'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->InitSections().size(), 1U);
  EXPECT_EQ(index->InitSections()[0].uri, "init.mp4");
  EXPECT_EQ(index->At(0).uri, "1.m4s");
}

TEST(DashMpdParserTest, PreservesAuthorityInNestedBaseUrls) {
  for (const auto& [root, expected] :
       {std::pair{"https://cdn.example", "https://cdn.example/video/1.m4s"},
        std::pair{"//cdn.example/root/", "//cdn.example/root/video/1.m4s"},
        std::pair{"//cdn.example", "//cdn.example/video/1.m4s"}}) {
    SCOPED_TRACE(root);
    const std::string xml =
        std::string(
            "<MPD type='static' mediaPresentationDuration='PT2S'>"
            "<BaseURL>") +
        root +
        "</BaseURL><Period id='p'><BaseURL>video/</BaseURL>"
        "<AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'>"
        "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
        "</Representation></AdaptationSet></Period></MPD>";
    const auto result = ParseDashMpd(xml);
    ASSERT_TRUE(result.ok()) << result.status();
    const auto& track =
        result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
    const SegmentIndex* index = track->segments.Index();
    ASSERT_NE(index, nullptr);
    EXPECT_EQ(index->At(0).uri, expected);
  }
}

TEST(DashMpdParserTest, ResolvesRelativeBaseUrlsAgainstManifestUrl) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>assets/</BaseURL>"
      "<BaseURL>https://backup.example/video/</BaseURL>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number%05d$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result =
      ParseDashMpd(xml, "https://cdn.example/path/manifest.mpd?token=1");
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const auto* extension = std::get_if<DashTrackExtension>(&track->extension);
  ASSERT_NE(extension, nullptr);
  EXPECT_EQ(extension->base_urls,
            (std::vector<std::string>{"https://cdn.example/path/assets/",
                                      "https://backup.example/video/"}));
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "https://cdn.example/path/assets/00001.m4s");
}

TEST(DashMpdParserTest, ResolvesQueryOnlyBaseAndMediaReferences) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>?base=2</BaseURL>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentList duration='1'><SegmentURL media='?segment=3'/>"
      "</SegmentList>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result =
      ParseDashMpd(xml, "https://cdn.example/path/manifest.mpd?manifest=1");
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const auto* extension = std::get_if<DashTrackExtension>(&track->extension);
  ASSERT_NE(extension, nullptr);
  ASSERT_EQ(extension->base_urls.size(), 1U);
  EXPECT_EQ(extension->base_urls[0],
            "https://cdn.example/path/manifest.mpd?base=2");
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri,
            "https://cdn.example/path/manifest.mpd?segment=3");
}

TEST(DashMpdParserTest, KeepsAbsoluteMediaReferencesDistinctFromBaseUrls) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/path/</BaseURL>"
      "<BaseURL>https://backup.example/path/</BaseURL>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate "
      "media='https://cdn.example/path/segment-$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result =
      ParseDashMpd(xml, "https://cdn.example/path/manifest.mpd");
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "https://cdn.example/path/segment-1.m4s");
}

TEST(DashMpdParserTest, ReportsInvalidUrlReferencesAsManifestErrors) {
  for (const std::string_view body : {
           "<BaseURL>bad%zz/</BaseURL><Period id='p'>"
           "<AdaptationSet id='a'><Representation id='r'>"
           "<SegmentBase/></Representation></AdaptationSet></Period>",
           "<BaseURL>assets/</BaseURL><Period id='p'>"
           "<AdaptationSet id='a'><Representation id='r'>"
           "<SegmentList duration='1'><SegmentURL media='bad%zz.m4s'/>"
           "</SegmentList></Representation></AdaptationSet></Period>",
       }) {
    SCOPED_TRACE(body);
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT2S'>" +
        std::string(body) + "</MPD>";
    const auto result =
        ParseDashMpd(xml, "https://cdn.example/path/manifest.mpd");
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
    const auto detail = base::GetErrorDetail(result.status());
    ASSERT_TRUE(detail.ok());
    ASSERT_TRUE(detail->has_value());
    EXPECT_EQ(detail->value().code, base::ErrorCode::kManifestInvalid);
  }
}

TEST(DashMpdParserTest, NetworkPathBaseInheritsParentScheme) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/root/</BaseURL>"
      "<Period><BaseURL>//backup.example/video/</BaseURL>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& track = result->periods.at(0)->switching_sets.at(0)->tracks.at(0);
  const SegmentIndex* index = track->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "https://backup.example/video/1.m4s");
}

TEST(DashMpdParserTest, ExpandsInheritedInitializationPerRepresentation) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.test/root/</BaseURL><Period id='p'>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1' "
      "initialization='init-$$-$RepresentationID$-$Bandwidth%05d$.mp4'/>"
      "<Representation id='one' bandwidth='123'/>"
      "<Representation id='two' bandwidth='456'/>"
      "</AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->periods.size(), 1U);
  ASSERT_EQ(result->periods[0]->switching_sets.size(), 1U);
  const auto& tracks = result->periods[0]->switching_sets[0]->tracks;
  ASSERT_EQ(tracks.size(), 2U);
  const SegmentIndex* first = tracks[0]->segments.Index();
  const SegmentIndex* second = tracks[1]->segments.Index();
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_EQ(first->InitSections().size(), 1U);
  ASSERT_EQ(second->InitSections().size(), 1U);
  EXPECT_EQ(first->InitSections()[0].uri,
            "https://cdn.test/root/init-$-one-00123.mp4");
  EXPECT_EQ(second->InitSections()[0].uri,
            "https://cdn.test/root/init-$-two-00456.mp4");
}

TEST(DashMpdParserTest, RejectsInvalidInitializationTemplates) {
  for (const char* value : {"$Number$", "$Time$", "$Unknown$", "$Bandwidth",
                            "$RepresentationID%05d$"}) {
    const std::string xml =
        std::string(
            "<MPD type='static' mediaPresentationDuration='PT2S'>"
            "<Period id='p'><AdaptationSet id='a' "
            "mimeType='video/mp4'><Representation id='r' "
            "bandwidth='100'><SegmentTemplate media='$Number$.m4s' "
            "duration='1' initialization='") +
        value + "'/></Representation></AdaptationSet></Period></MPD>";
    EXPECT_FALSE(ParseDashMpd(xml).ok()) << value;
  }
}

TEST(DashMpdParserTest, RetainsInheritedInitializationRangesForIndexes) {
  for (const std::string_view kind : {"SegmentTemplate", "SegmentList"}) {
    for (const bool with_source : {false, true}) {
      SCOPED_TRACE(kind);
      SCOPED_TRACE(with_source);
      const std::string segment =
          kind == "SegmentTemplate"
              ? "<SegmentTemplate media='media-$Number$.m4s' duration='1'>"
              : "<SegmentList duration='1'><SegmentURL media='media.m4s'/>";
      const std::string xml =
          "<MPD type='static' mediaPresentationDuration='PT1S'>"
          "<BaseURL>https://cdn.example/path/video.mp4</BaseURL><Period>"
          "<AdaptationSet id='a' mimeType='video/mp4'>" +
          segment +
          (with_source ? "<Initialization sourceURL='init.mp4' range='5-9'/>"
                       : "<Initialization range='5-9'/>") +
          "</" + std::string(kind) +
          "><Representation id='r' bandwidth='100'/></AdaptationSet>"
          "</Period></MPD>";
      const auto parsed = ParseDashMpd(xml);
      ASSERT_TRUE(parsed.ok()) << parsed.status();
      const SegmentIndex* index =
          parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
      ASSERT_NE(index, nullptr);
      ASSERT_EQ(index->InitSections().size(), 1U);
      const auto& init = index->InitSections()[0];
      EXPECT_EQ(init.uri, with_source ? "https://cdn.example/path/init.mp4"
                                      : "https://cdn.example/path/video.mp4");
      ASSERT_TRUE(init.byte_range.has_value());
      EXPECT_EQ(init.byte_range->offset, 5);
      EXPECT_EQ(init.byte_range->length, 5);
      ASSERT_EQ(index->size(), 1U);
      ASSERT_TRUE(index->At(0).init_index.has_value());
      EXPECT_EQ(*index->At(0).init_index, 0U);
    }
  }
}

TEST(DashMpdParserTest, RejectsInvalidInitializationRangesWithoutSourceUrl) {
  for (const std::string_view kind :
       {"SegmentTemplate", "SegmentList", "SegmentBase"}) {
    SCOPED_TRACE(kind);
    std::string attributes;
    if (kind == "SegmentTemplate") {
      attributes = " media='media-$Number$.m4s' duration='1'";
    } else if (kind == "SegmentList") {
      attributes = " duration='1'";
    }
    std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT1S'><Period>"
        "<AdaptationSet id='a' mimeType='video/mp4'><Representation id='r' "
        "bandwidth='100'><";
    xml += kind;
    xml += attributes;
    xml += "><Initialization range='9-5'/>";
    if (kind == "SegmentList") {
      xml += "<SegmentURL media='media.m4s'/>";
    }
    xml += "</";
    xml += kind;
    xml += "></Representation></AdaptationSet></Period></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
  }
}

std::string TimeText(penumbra::TimeDelta duration) {
  return duration.is_finite() ? std::to_string(duration.InMicroseconds())
                              : "unknown";
}

std::string StreamTypeText(penumbra::StreamType type) {
  if (type == penumbra::StreamType::kAudio) {
    return "audio";
  }
  if (type == penumbra::StreamType::kText) {
    return "text";
  }
  return "video";
}

void AppendExplicitSegments(std::ostringstream& summary,
                            const ExplicitSegmentIndex& index);
void AppendDeferredIndex(std::ostringstream& summary,
                         const IndexLocation& location);
void AppendTrackBases(std::ostringstream& summary, const Track& track);
void AppendInitSections(std::ostringstream& summary, const SegmentIndex* index);

void AppendProtectionSummary(std::ostringstream& summary,
                             const ProtectionInfo& protection) {
  summary << "protection="
          << (protection.scheme == penumbra::EncryptionScheme::kCbcs ? "cbcs"
                                                                     : "cenc")
          << " systems=" << protection.system_ids.size()
          << " init_data=" << protection.init_data.size() << " key=";
  if (protection.default_key_id.has_value()) {
    constexpr std::string_view digits = "0123456789abcdef";
    for (const std::uint8_t byte : *protection.default_key_id) {
      summary << digits.at(byte >> 4) << digits.at(byte & 15);
    }
  }
  summary << '\n';
}

void AppendIndexSummary(std::ostringstream& summary, const Track& track) {
  const SegmentIndex* index = track.segments.Index();
  summary << "track bandwidth=" << track.bandwidth_bps.value_or(0)
          << " segments=" << (index == nullptr ? 0 : index->size()) << '\n';
  if (const auto* template_index =
          dynamic_cast<const TemplateSegmentIndex*>(index)) {
    summary << "runs=";
    bool first = true;
    for (const TimelineRun& run : template_index->Runs()) {
      if (!first) {
        summary << ',';
      }
      summary << run.start_ticks << ':' << run.duration_ticks << ':'
              << run.count;
      first = false;
    }
    summary << '\n';
  } else if (const auto* explicit_index =
                 dynamic_cast<const ExplicitSegmentIndex*>(index)) {
    AppendExplicitSegments(summary, *explicit_index);
  } else if (track.segments.Location().has_value()) {
    AppendDeferredIndex(summary, *track.segments.Location());
  }
  AppendTrackBases(summary, track);
  AppendInitSections(summary, index);
}

void AppendExplicitSegments(std::ostringstream& summary,
                            const ExplicitSegmentIndex& index) {
  for (const Segment& segment : index.Segments()) {
    summary << "segment=" << segment.sequence_number << ':' << segment.uri;
    if (segment.byte_range.has_value()) {
      summary << ':' << segment.byte_range->offset << ':'
              << segment.byte_range->length;
    }
    summary << '\n';
  }
}

void AppendDeferredIndex(std::ostringstream& summary,
                         const IndexLocation& location) {
  summary << "deferred="
          << (location.source == IndexLocation::Source::kDashSegmentIndexBox
                  ? "dash-sidx"
                  : "dash-base");
  if (location.byte_range.has_value()) {
    summary << ':' << location.byte_range->offset << ':'
            << location.byte_range->length;
  }
  summary << '\n';
}

void AppendTrackBases(std::ostringstream& summary, const Track& track) {
  const auto* extension = std::get_if<DashTrackExtension>(&track.extension);
  if (extension == nullptr) {
    return;
  }
  for (const std::string& base : extension->base_urls) {
    summary << "base=" << base << '\n';
  }
}

void AppendInitSections(std::ostringstream& summary,
                        const SegmentIndex* index) {
  if (index == nullptr) {
    return;
  }
  for (const InitSection& init : index->InitSections()) {
    summary << "init=" << init.uri;
    if (init.byte_range.has_value()) {
      summary << ':' << init.byte_range->offset << ':'
              << init.byte_range->length;
    }
    summary << '\n';
  }
}

void AppendSetSummary(std::ostringstream& summary, const SwitchingSet& set) {
  summary << "set type=" << StreamTypeText(set.type)
          << " language=" << set.language << " roles=" << set.roles.size()
          << " accessibility=" << set.accessibility.size()
          << " essential=" << set.essential_properties.size()
          << " supplemental=" << set.supplemental_properties.size()
          << " channels=" << set.channels.channel_count << '\n';
  if (set.protection.has_value()) {
    AppendProtectionSummary(summary, *set.protection);
  }
  for (const auto& track : set.tracks) {
    AppendIndexSummary(summary, *track);
  }
}

void AppendPeriodSummary(std::ostringstream& summary, const Period& period) {
  summary << "period=" << period.id.Value()
          << " start_us=" << period.start.InMicroseconds()
          << " duration_us=" << TimeText(period.duration) << '\n';
  for (const auto& set : period.switching_sets) {
    AppendSetSummary(summary, *set);
  }
}

void AppendLiveSummary(std::ostringstream& summary, const LiveInfo& live) {
  summary << "live time_shift_us="
          << (live.time_shift_depth.has_value()
                  ? TimeText(*live.time_shift_depth)
                  : "unset")
          << " delay_us="
          << (live.suggested_presentation_delay.has_value()
                  ? TimeText(*live.suggested_presentation_delay)
                  : "unset")
          << " update_us="
          << (live.minimum_update_period.has_value()
                  ? TimeText(*live.minimum_update_period)
                  : "unset")
          << " target_us="
          << (live.target_segment_duration.has_value()
                  ? TimeText(*live.target_segment_duration)
                  : "unset")
          << " publish="
          << (live.publish_time.has_value() ? "present" : "absent") << '\n';
}

void AppendMetadataSummary(std::ostringstream& summary,
                           const DashPresentationExtension& extension) {
  summary << "metadata profiles=" << extension.profiles.size()
          << " min_buffer_us="
          << (extension.min_buffer_time.has_value()
                  ? TimeText(*extension.min_buffer_time)
                  : "unset")
          << " max_segment_us="
          << (extension.max_segment_duration.has_value()
                  ? TimeText(*extension.max_segment_duration)
                  : "unset")
          << " locations=" << extension.locations.size()
          << " patches=" << extension.patch_locations.size()
          << " utc=" << extension.utc_timings.size() << '\n';
}

std::string GoldenSummary(const Presentation& presentation) {
  std::ostringstream summary;
  summary << "presentation type="
          << (presentation.type == PresentationType::kDynamic ? "dynamic"
                                                              : "static")
          << " duration_us=" << TimeText(presentation.duration) << '\n';
  for (const auto& period : presentation.periods) {
    AppendPeriodSummary(summary, *period);
  }
  if (presentation.live.has_value()) {
    AppendLiveSummary(summary, *presentation.live);
  }
  if (presentation.dash_extension.has_value()) {
    AppendMetadataSummary(summary, *presentation.dash_extension);
  }
  for (const AdBreak& ad_break : presentation.ad_breaks) {
    summary << "ad=" << ad_break.id
            << " start_us=" << ad_break.start.InMicroseconds()
            << " duration_us=" << TimeText(ad_break.duration) << '\n';
  }
  return summary.str();
}

void ExpectGolden(std::string_view fixture) {
  const std::string xml = ReadFixture(std::string(fixture) + ".mpd");
  const std::string golden = ReadFixture(std::string(fixture) + ".golden");
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(GoldenSummary(*parsed), golden);
}

TEST(DashMpdParserTest, ParsesAStaticPresentation) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'><Period id='p' "
      "duration='PT4S'><AdaptationSet id='a' mimeType='video/mp4' "
      "codecs='avc1.64001f'><Representation id='r' "
      "bandwidth='1000'><SegmentTemplate media='v-$Number$.m4s' duration='2' "
      "timescale='1'/></Representation></AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 1U);
  ASSERT_EQ(parsed->periods[0]->switching_sets.size(), 1U);
  ASSERT_EQ(parsed->periods[0]->switching_sets[0]->tracks.size(), 1U);
  EXPECT_EQ(parsed->periods[0]->switching_sets[0]->tracks[0]->bandwidth_bps,
            1000);
}

TEST(DashMpdParserTest, ReadsDolbyVisionFromInheritedAndOverriddenCodecs) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'><Period "
      "duration='PT4S'><AdaptationSet id='v' mimeType='video/mp4' "
      "codecs='dvh1.08.04'><SegmentTemplate media='$Number$.m4s' "
      "duration='2'/><Representation id='inherited' bandwidth='1000'/>"
      "<Representation id='ordinary' bandwidth='900' codecs='avc1.64001f'/>"
      "<Representation id='override' bandwidth='800' codecs='dvh1.08.04'/>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& tracks = parsed->periods.front()->switching_sets.front()->tracks;
  ASSERT_EQ(tracks.size(), 3U);
  for (const std::size_t index : {0U, 2U}) {
    const auto& format = std::get<VideoTrackFormat>(tracks[index]->format);
    ASSERT_TRUE(format.dolby_vision.has_value());
    EXPECT_EQ(format.dolby_vision->profile, 8);
    EXPECT_EQ(format.dolby_vision->level, 4);
    EXPECT_EQ(format.dolby_vision->base_layer_compatibility_id, 0);
  }
  EXPECT_FALSE(
      std::get<VideoTrackFormat>(tracks[1]->format).dolby_vision.has_value());
}

TEST(DashMpdParserTest, RetainsTextCodecsWhenReadingMetadataBeforeFormat) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'><Period "
      "duration='PT4S'><AdaptationSet id='t' mimeType='text/mp4' "
      "codecs='wvtt'><SegmentTemplate media='$Number$.m4s' duration='2'/>"
      "<Representation id='inherited' bandwidth='1000'/>"
      "<Representation id='override' bandwidth='900' codecs='stpp'/>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& tracks = parsed->periods.front()->switching_sets.front()->tracks;
  ASSERT_EQ(tracks.size(), 2U);
  for (const auto& track : tracks) {
    EXPECT_TRUE(std::holds_alternative<TextTrackFormat>(track->format));
    EXPECT_TRUE(track->codecs.empty());
  }
  EXPECT_EQ(std::get<DashTrackExtension>(tracks[0]->extension).text_codec,
            "wvtt");
  EXPECT_EQ(std::get<DashTrackExtension>(tracks[1]->extension).text_codec,
            "stpp");
}

TEST(DashMpdParserTest, ReadsCicpPropertiesWithRepresentationPrecedence) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'><Period "
      "duration='PT4S'><AdaptationSet id='v' mimeType='video/mp4' "
      "codecs='hvc1.2.4.L153.B0'><SupplementalProperty "
      "schemeIdUri='urn:mpeg:mpegB:cicp:ColourPrimaries' value='9'/>"
      "<SupplementalProperty "
      "schemeIdUri='urn:mpeg:mpegB:cicp:TransferCharacteristics' "
      "value='16'/><SupplementalProperty "
      "schemeIdUri='urn:mpeg:mpegB:cicp:MatrixCoefficients' value='9'/>"
      "<Representation id='pq' bandwidth='1000'><SupplementalProperty "
      "schemeIdUri='urn:mpeg:mpegB:cicp:TransferCharacteristics' "
      "value='18'/><SegmentTemplate "
      "media='v-$Number$.m4s' duration='2' timescale='1'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& track =
      parsed->periods.front()->switching_sets.front()->tracks[0];
  const auto& format = std::get<VideoTrackFormat>(track->format);
  EXPECT_EQ(format.color.primaries, 9);
  EXPECT_EQ(format.color.transfer, 18);
  EXPECT_EQ(format.color.matrix, 9);
  EXPECT_EQ(format.range, VideoRange::kHlg);
}

TEST(DashMpdParserTest, RejectsExternalEntityDeclarations) {
  EXPECT_FALSE(
      ParseDashMpd("<!DOCTYPE MPD SYSTEM 'https://invalid.test/x'><MPD/>")
          .ok());
  EXPECT_FALSE(
      ParseDashMpd("<!DOCTYPE MPD [<!ENTITY a 'x'><!ENTITY b '&a;&a;'>]><MPD/>")
          .ok());
}

TEST(DashMpdParserTest, EnforcesTheInputByteLimit) {
  EXPECT_FALSE(ParseDashMpd("<MPD/>", 4).ok());
}

TEST(DashMpdParserTest, ParsesFractionalSecondsAndDayComponentsExactly) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='P1DT1.25S'><Period id='p' "
      "duration='P1DT1.25S'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' "
      "bandwidth='1000'><SegmentBase/></Representation></AdaptationSet></"
      "Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->duration.InMicroseconds(), 86'401'250'000LL);
}

TEST(DashMpdParserTest, ResolvesCalendarDurationAgainstTheAvailabilityAnchor) {
  constexpr std::string_view xml =
      "<MPD type='static' availabilityStartTime='2024-01-31T00:00:00Z' "
      "mediaPresentationDuration='P1M'><Period id='p' "
      "duration='P1M'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' "
      "bandwidth='1000'><SegmentBase/></Representation></AdaptationSet></"
      "Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->duration.InMicroseconds(), 2'505'600'000'000LL);
  EXPECT_EQ(parsed->periods[0]->duration.InMicroseconds(), 2'505'600'000'000LL);
}

TEST(DashMpdParserTest, RejectsCalendarDurationsThatOverflowTheMonthCount) {
  for (const std::string_view duration :
       {"P9223372036854775807M", "P768614336404564650Y",
        "P9223372036854775807Y1M"}) {
    const std::string xml = absl::StrCat(
        "<MPD type='static' mediaPresentationDuration='", duration,
        "'><Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentBase/>"
        "</Representation></AdaptationSet></Period></MPD>");
    EXPECT_FALSE(ParseDashMpd(xml).ok()) << duration;
  }
}

TEST(DashMpdParserTest, UsesTheRemainingPresentationDurationForTheLastPeriod) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT10S'><Period id='p' "
      "start='PT3S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentBase/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->periods[0]->duration.InMicroseconds(), 7'000'000);
}

TEST(DashMpdParserTest, InfersPeriodDurationsFromTheNextExplicitStart) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT12S'>"
      "<Period id='first' start='PT0S'><AdaptationSet id='a0' "
      "mimeType='video/mp4'><Representation id='r0' bandwidth='100'>"
      "<SegmentTemplate media='a-$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='second' start='PT4S'><AdaptationSet id='a1' "
      "mimeType='video/mp4'><Representation id='r1' bandwidth='100'>"
      "<SegmentTemplate media='b-$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='third' start='PT10S'><AdaptationSet id='a2' "
      "mimeType='video/mp4'>"
      "<Representation id='r2' bandwidth='100'><SegmentTemplate "
      "media='c-$Number$.m4s' duration='1'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 3U);
  EXPECT_EQ(parsed->periods[0]->start.InMicroseconds(), 0);
  EXPECT_EQ(parsed->periods[0]->duration.InMicroseconds(), 4'000'000);
  EXPECT_EQ(parsed->periods[1]->start.InMicroseconds(), 4'000'000);
  EXPECT_EQ(parsed->periods[1]->duration.InMicroseconds(), 6'000'000);
  EXPECT_EQ(parsed->periods[2]->start.InMicroseconds(), 10'000'000);
  EXPECT_EQ(parsed->periods[2]->duration.InMicroseconds(), 2'000'000);
}

TEST(DashMpdParserTest, RejectsNonIncreasingPeriodStartsWithExplicitDurations) {
  for (const std::string_view type : {"static", "dynamic"}) {
    for (const std::string_view second_start : {"PT0S", "PT1S"}) {
      SCOPED_TRACE(type);
      SCOPED_TRACE(second_start);
      const std::string xml = "<MPD type='" + std::string(type) +
                              "'><Period start='PT1S' duration='PT1S'/>"
                              "<Period start='" +
                              std::string(second_start) +
                              "' duration='PT1S'/></MPD>";
      EXPECT_EQ(ParseDashMpd(xml).status().code(),
                absl::StatusCode::kInvalidArgument);
    }
  }
}

TEST(DashMpdParserTest, LeavesFinalPeriodWithImplicitStartOpenEnded) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period id='first' duration='PT4S'>"
      "<AdaptationSet id='a0' mimeType='video/mp4'><Representation id='r0' "
      "bandwidth='100'><SegmentTemplate media='a-$Number$.m4s' "
      "duration='1'/></Representation></AdaptationSet></Period>"
      "<Period id='early'><AdaptationSet id='a1' mimeType='video/mp4'>"
      "<Representation id='r1' bandwidth='100'><SegmentTemplate "
      "media='b-$Number$.m4s' duration='1'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 2U);
  EXPECT_EQ(parsed->periods[1]->start.InMicroseconds(), 4'000'000);
  EXPECT_TRUE(parsed->periods[1]->duration.is_unknown());
}

TEST(DashMpdParserTest, OmitsUntimedEarlyPeriodsUntilTheirStartIsKnown) {
  constexpr std::string_view early =
      "<MPD type='dynamic' availabilityStartTime='2024-01-01T00:00:00Z' "
      "publishTime='2024-01-01T00:00:04Z'>"
      "<Period id='first' start='PT0S'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='early'/><Period id='later'/></MPD>";
  const auto parsed = ParseDashMpd(early);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 1U);
  EXPECT_TRUE(parsed->periods[0]->duration.is_unknown());
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 4U);
  EXPECT_EQ(
      parsed->FindPeriod(penumbra::MediaTime::FromMicroseconds(3'000'000)),
      parsed->periods[0].get());

  constexpr std::string_view timed =
      "<MPD type='dynamic' availabilityStartTime='2024-01-01T00:00:00Z' "
      "publishTime='2024-01-01T00:00:04Z'>"
      "<Period id='first' start='PT0S'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='early' start='PT4S'><AdaptationSet id='b' "
      "mimeType='video/mp4'><Representation id='s' bandwidth='100'>"
      "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
  const auto updated = ParseDashMpd(timed);
  ASSERT_TRUE(updated.ok()) << updated.status();
  ASSERT_EQ(updated->periods.size(), 2U);
  EXPECT_EQ(updated->periods[0]->duration.InMicroseconds(), 4'000'000);
  EXPECT_EQ(
      updated->FindPeriod(penumbra::MediaTime::FromMicroseconds(4'000'000)),
      updated->periods[1].get());
}

TEST(DashMpdParserTest, RejectsUndeterminedPeriodStartsOutsideEarlyTail) {
  constexpr std::string_view static_mpd =
      "<MPD type='static' mediaPresentationDuration='PT10S'>"
      "<Period id='first' start='PT0S'/><Period id='missing'/></MPD>";
  EXPECT_EQ(ParseDashMpd(static_mpd).status().code(),
            absl::StatusCode::kInvalidArgument);

  constexpr std::string_view dynamic_mpd =
      "<MPD type='dynamic'><Period id='first' start='PT0S'/>"
      "<Period id='early'/><Period id='timed' start='PT10S'/></MPD>";
  EXPECT_EQ(ParseDashMpd(dynamic_mpd).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(DashMpdParserTest, ParsesDateTimeFractionsAndOffsetsExactly) {
  constexpr std::string_view xml =
      "<MPD type='dynamic' availabilityStartTime="
      "'2024-03-01T01:00:00.125+01:00' publishTime="
      "'2024-03-01T00:00:00.25Z'><Period id='p'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->live.has_value());
  ASSERT_TRUE(parsed->live->availability_start_time.has_value());
  ASSERT_TRUE(parsed->live->publish_time.has_value());
  absl::Time expected_availability;
  absl::Time expected_publish;
  std::string error;
  ASSERT_TRUE(absl::ParseTime("%Y-%m-%d%ET%H:%M:%E*S%Ez",
                              "2024-03-01T00:00:00.125Z",
                              &expected_availability, &error));
  ASSERT_TRUE(absl::ParseTime("%Y-%m-%d%ET%H:%M:%E*S%Ez",
                              "2024-03-01T00:00:00.25Z", &expected_publish,
                              &error));
  EXPECT_EQ(*parsed->live->availability_start_time, expected_availability);
  EXPECT_EQ(*parsed->live->publish_time, expected_publish);
}

TEST(DashMpdParserTest, ResolvesAbsoluteRelativeAndHierarchicalBaseUrls) {
  constexpr std::string_view xml =
      "<MPD type='static' "
      "mediaPresentationDuration='PT4S'><BaseURL>https://cdn.example/root/</"
      "BaseURL><Period id='p' "
      "duration='PT4S'><BaseURL>video/</BaseURL><AdaptationSet id='a' "
      "mimeType='video/mp4'><BaseURL>../renditions/</BaseURL><Representation "
      "id='r' bandwidth='1000'><BaseURL>high/</BaseURL><SegmentTemplate "
      "media='$Number$.m4s' "
      "duration='2'/></Representation></AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "https://cdn.example/root/renditions/high/1.m4s");
}

TEST(DashMpdParserTest, DecodesXmlEntitiesInTemplateUrls) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT1S'>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='seg-$Number$.m4s?x=1&amp;y=&lt;&gt;&quot;&apos;&amp;amp;' "
      "initialization='init.mp4?x=1&amp;y=2&#38;z=3' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).uri, "seg-1.m4s?x=1&y=<>\"'&amp;");
  ASSERT_EQ(index->InitSections().size(), 1U);
  EXPECT_EQ(index->InitSections()[0].uri, "init.mp4?x=1&y=2&z=3");
}

TEST(DashMpdParserTest, DecodesXmlEntitiesInBaseUrlText) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT1S'>"
      "<BaseURL>https://cdn.example/video.mp4?x=1&amp;<!--c-->"
      "y=&lt;&gt;&quot;&apos;&amp;amp;&#x26;z=3</BaseURL>"
      "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentBase indexRange='0-1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& provider =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments;
  ASSERT_TRUE(provider.Location().has_value());
  EXPECT_EQ(provider.Location()->uri,
            "https://cdn.example/video.mp4?x=1&y=<>\"'&amp;&z=3");
}

TEST(DashMpdParserTest, RejectsInvalidXmlEntitiesInTextAndAttributes) {
  for (const std::string_view entity : {"&unknown;",
                                        "&amp",
                                        "&",
                                        "&&amp;",
                                        "&#0;",
                                        "&#8;",
                                        "&#11;",
                                        "&#31;",
                                        "&#xD800;",
                                        "&#xDFFF;",
                                        "&#xFFFE;",
                                        "&#xFFFF;",
                                        "&#x110000;",
                                        "&#1114112;",
                                        "&#4294967296;",
                                        "&#999999999999999999999999;",
                                        "&#x100000000;",
                                        "&#;",
                                        "&#x;",
                                        "&#X41;",
                                        "&#-1;",
                                        "&# +1;",
                                        "&#1a;",
                                        "&#x1g;",
                                        "&#x 41;",
                                        "&#65"}) {
    for (const bool attribute : {false, true}) {
      const std::string xml =
          "<MPD type='static' mediaPresentationDuration='PT1S' " +
          std::string(attribute ? "value='" + std::string(entity) + "'" : "") +
          ">" +
          (attribute ? "" : "<BaseURL>" + std::string(entity) + "</BaseURL>") +
          "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
          "<Representation id='r' bandwidth='100'><SegmentBase/>"
          "</Representation></AdaptationSet></Period></MPD>";
      const auto parsed = ParseDashMpd(xml);
      EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument)
          << entity << " attribute=" << attribute;
    }
  }
}

TEST(DashMpdParserTest, DecodesNumericXmlReferencesInLicenceUrls) {
  for (const auto& [reference, expected] :
       {std::pair{"&#9;&#10;&#13;&#32;", "\x09\x0a\x0d\x20"},
        std::pair{"&#x7F;&#128;&#x7ff;&#2048;",
                  "\x7f\xc2\x80\xdf\xbf\xe0\xa0\x80"},
        std::pair{"&#xD7FF;&#xE000;&#65533;",
                  "\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbd"},
        std::pair{"&#x10000;&#128512;&#x10FFFF;",
                  "\xf0\x90\x80\x80\xf0\x9f\x98\x80\xf4\x8f\xbf\xbf"},
        std::pair{"&#000000000000000000000065;&#x0004a;&#38;amp;",
                  "AJ&amp;"}}) {
    for (const bool attribute : {false, true}) {
      const std::string url = "https://e.test/" + std::string(reference) + "z";
      const std::string laurl = attribute ? "<Laurl licenseUrl='" + url + "'/>"
                                          : "<Laurl>" + url + "</Laurl>";
      const std::string xml =
          "<MPD type='static' mediaPresentationDuration='PT1S'>"
          "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
          "<ContentProtection schemeIdUri='urn:mpeg:dash:mp4protection:2011' "
          "value='cenc'>" +
          laurl +
          "</ContentProtection><Representation id='r' bandwidth='100'>"
          "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
      const auto parsed = ParseDashMpd(xml);
      EXPECT_TRUE(parsed.ok())
          << reference << " attribute=" << attribute << " " << parsed.status();
      if (!parsed.ok()) {
        continue;
      }
      const auto& protection =
          parsed->periods[0]->switching_sets[0]->protection;
      ASSERT_TRUE(protection.has_value());
      EXPECT_EQ(protection->key_uri,
                "https://e.test/" + std::string(expected) + "z")
          << reference << " attribute=" << attribute;
    }
  }
}

TEST(DashMpdParserTest, InheritsAndOverridesTemplateAttributesAtEveryLevel) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT6S'>"
      "<SegmentTemplate media='v-$Number$.m4s' duration='2' "
      "startNumber='5'/><Period id='p' duration='PT6S'>"
      "<AdaptationSet id='a' mimeType='video/mp4'><SegmentTemplate "
      "startNumber='8'/><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate startNumber='11'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(0).sequence_number, 11);
  EXPECT_EQ(index->At(0).uri, "v-11.m4s");
  EXPECT_EQ(index->At(2).uri, "v-13.m4s");
}

TEST(DashMpdParserTest, LimitsTemplateSegmentsByEndNumber) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT20S'><Period id='p' "
      "duration='PT20S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Number$.m4s' duration='2' startNumber='5' endNumber='7'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(2).sequence_number, 7);
}

TEST(DashMpdParserTest, EndNumberBoundsLongTemplatesBeforeSegmentLimit) {
  for (const std::string_view addressing :
       {"duration='2'/>",
        "><SegmentTimeline><S t='0' d='2'/><S d='2' r='-1'/>"
        "</SegmentTimeline></SegmentTemplate>"}) {
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT20000002S'>"
        "<Period><AdaptationSet id='a' "
        "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
        "<SegmentTemplate media='$Number$-$Time$.m4s' startNumber='5' "
        "endNumber='7' " +
        std::string(addressing) +
        "</Representation></AdaptationSet></Period></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status() << addressing;
    const SegmentIndex* index =
        parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(index->size(), 3U);
    EXPECT_EQ(index->At(2).uri, "7-4.m4s");
  }
}

TEST(DashMpdParserTest, EndNumberCapsTimelineBeforeLaterRuns) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT20S'>"
      "<Period><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' startNumber='5' endNumber='6'>"
      "<SegmentTimeline><S d='2' r='9'/><S d='2' r='-1'/>"
      "</SegmentTimeline></SegmentTemplate></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 2U);
  EXPECT_EQ(index->At(1).sequence_number, 6);
}

TEST(DashMpdParserTest, RejectsInvalidTemplateEndNumber) {
  for (const std::string_view end :
       {"-1", "4", "10000005", "9223372036854775807", "9223372036854775808",
        "invalid"}) {
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT20S'>"
        "<Period><AdaptationSet id='a' "
        "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
        "<SegmentTemplate media='$Number$.m4s' duration='1' startNumber='5' "
        "endNumber='" +
        std::string(end) +
        "'/></Representation></AdaptationSet></Period></MPD>";
    EXPECT_FALSE(ParseDashMpd(xml).ok()) << end;
  }
}

TEST(DashMpdParserTest, ExpandsNegativeTimelineRepeatToPeriodEnd) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT5S'><Period id='p' "
      "duration='PT5S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1' presentationTimeOffset='0'>"
      "<SegmentTimeline><S t='0' d='2' r='-1'/></SegmentTimeline>"
      "</SegmentTemplate></Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(2).start, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(index->At(2).duration, penumbra::TimeDelta::FromSeconds(2));
}

TEST(DashMpdParserTest, BoundsOpenSegmentListRepeatByListedUrls) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentList startNumber='5'><SegmentTimeline>"
      "<S t='0' d='1'/><S t='3' d='2' r='-1'/></SegmentTimeline>"
      "<SegmentURL media='one.m4s'/><SegmentURL media='two.m4s'/>"
      "<SegmentURL media='three.m4s'/></SegmentList></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(0).start, penumbra::MediaTime::FromSeconds(0));
  EXPECT_EQ(index->At(1).start, penumbra::MediaTime::FromSeconds(3));
  EXPECT_EQ(index->At(2).start, penumbra::MediaTime::FromSeconds(5));
  EXPECT_EQ(index->At(2).sequence_number, 7);
  EXPECT_EQ(index->At(2).uri, "three.m4s");
}

TEST(DashMpdParserTest, SegmentListRepeatStillRespectsPeriodEnd) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period duration='PT2S'><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentList><SegmentTimeline><S d='1' r='-1'/></SegmentTimeline>"
      "<SegmentURL media='one.m4s'/><SegmentURL media='two.m4s'/>"
      "<SegmentURL media='three.m4s'/></SegmentList></Representation>"
      "</AdaptationSet></Period></MPD>";
  EXPECT_FALSE(ParseDashMpd(xml).ok());
}

TEST(DashMpdParserTest, OpenTemplateRepeatStillNeedsAvailabilityHorizon) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period><AdaptationSet id='a' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='$Number$.m4s' endNumber='3'>"
      "<SegmentTimeline><S d='1' r='-1'/></SegmentTimeline>"
      "</SegmentTemplate></Representation></AdaptationSet></Period></MPD>";
  EXPECT_FALSE(ParseDashMpd(xml).ok());
}

TEST(DashMpdParserTest, PreservesTimelineGaps) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'><Period id='p' "
      "duration='PT4S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1'><SegmentTimeline>"
      "<S t='0' d='1' r='1'/><S t='3' d='1'/>"
      "</SegmentTimeline></SegmentTemplate></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  EXPECT_EQ(index->FindByTime(penumbra::MediaTime::FromSeconds(2)),
            std::nullopt);
  EXPECT_EQ(index->FindByTime(penumbra::MediaTime::FromSeconds(3)), 2U);
}

TEST(DashMpdParserTest, NegativeRepeatHandlesLargeTimescalesWithoutOverflow) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT3S'><Period id='p' "
      "duration='PT3S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1000000000000'><SegmentTimeline>"
      "<S t='0' d='1000000000000' r='-1'/></SegmentTimeline>"
      "</SegmentTemplate></Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(2).uri, "2000000000000.m4s");
}

TEST(DashMpdParserTest, RejectsOverflowingSegmentListTicks) {
  constexpr std::array<std::string_view, 2> attributes = {
      "duration='9223372036854775807'",
      "duration='1000000000000' "
      "presentationTimeOffset='9223372036854000000'"};
  for (const auto attribute : attributes) {
    SCOPED_TRACE(attribute);
    const std::string xml =
        "<MPD type='dynamic'><Period><AdaptationSet id='a' "
        "mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'>"
        "<SegmentList timescale='1000000000000' " +
        std::string(attribute) +
        "><SegmentURL media='one.m4s'/><SegmentURL media='two.m4s'/>"
        "</SegmentList></Representation></AdaptationSet></Period></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
    EXPECT_NE(
        parsed.status().message().find("SegmentList tick range overflows"),
        std::string_view::npos);
  }
}

TEST(DashMpdParserTest, RejectsOverflowingSegmentListOffset) {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 2> ticks =
      {std::pair{"-9223372036854000000", "9223372036854000000"},
       std::pair{"9223371036854000000", "-9223372036854000000"}};
  for (const auto& [start, offset] : ticks) {
    SCOPED_TRACE(start);
    const std::string xml =
        "<MPD type='dynamic'><Period><AdaptationSet id='a' "
        "mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'>"
        "<SegmentList timescale='1000000000000' presentationTimeOffset='" +
        std::string(offset) + "'><SegmentTimeline><S t='" + std::string(start) +
        "' d='1000000'/></SegmentTimeline><SegmentURL media='one.m4s'/>"
        "</SegmentList></Representation></AdaptationSet></Period></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
    EXPECT_NE(
        parsed.status().message().find("SegmentList time is out of range"),
        std::string_view::npos);
  }
}

TEST(DashMpdParserTest, RejectsOverflowingSegmentListSequence) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentList duration='1' startNumber='9223372036854775807'>"
      "<SegmentURL media='one.m4s'/></SegmentList>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_FALSE(parsed.ok());
  EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(
      parsed.status().message().find("SegmentList sequence number overflows"),
      std::string_view::npos);
}

TEST(DashMpdParserTest, RejectsOverflowingEventStreamOffset) {
  constexpr std::array<std::pair<std::string_view, std::string_view>, 2> ticks =
      {std::pair{"-9223372036854775808", "9223372036854775807"},
       std::pair{"9223372036854775807", "-9223372036854775808"}};
  for (const auto& [start, offset] : ticks) {
    SCOPED_TRACE(start);
    const std::string xml =
        "<MPD type='dynamic'><Period><EventStream presentationTimeOffset='" +
        std::string(offset) + "'><Event presentationTime='" +
        std::string(start) +
        "'/></EventStream><AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentBase/></Representation>"
        "</AdaptationSet></Period></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
  }
}

TEST(DashMpdParserTest, RejectsOverflowingPeriodEnd) {
  constexpr std::array<std::string_view, 4> attributes = {
      "start='PT9223372036854S' duration='PT1S'",
      "start='PT9223372036854S' duration='PT0.775807S'",
      "start='PT9223372036854.775807S'", "duration='PT9223372036854.775807S'"};
  for (const auto attribute : attributes) {
    SCOPED_TRACE(attribute);
    const std::string xml =
        "<MPD type='dynamic'><Period " + std::string(attribute) + "/></MPD>";
    const auto parsed = ParseDashMpd(xml);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
    EXPECT_NE(parsed.status().message().find("Period time is out of range"),
              std::string_view::npos);
  }
}

TEST(DashMpdParserTest, RejectsOverflowingEventStreamPeriodStart) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'><Period start='PT9223372036854S'>"
      "<EventStream><Event presentationTime='1'/></EventStream>"
      "</Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_FALSE(parsed.ok());
  EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_NE(
      parsed.status().message().find("EventStream presentationTime is invalid"),
      std::string_view::npos);
}

TEST(DashMpdParserTest, PreservesFiniteTimingBoundaries) {
  constexpr std::string_view xml =
      "<MPD type='dynamic'>"
      "<Period start='PT9223372036854S' duration='PT0.775806S'>"
      "<EventStream presentationTimeOffset='-1' timescale='1000000'>"
      "<Event presentationTime='0'/></EventStream>"
      "<AdaptationSet id='a' mimeType='video/mp4'><Representation id='r' "
      "bandwidth='100'><SegmentBase/></Representation></AdaptationSet>"
      "</Period><Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentBase/></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 2U);
  EXPECT_EQ(parsed->periods[1]->start.InMicroseconds(), 9223372036854775806LL);
  ASSERT_EQ(parsed->ad_breaks.size(), 1U);
  EXPECT_EQ(parsed->ad_breaks[0].start.InMicroseconds(), 9223372036854000001LL);

  constexpr std::string_view list =
      "<MPD type='dynamic'><Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentList timescale='1000000000000' duration='1000000000000' "
      "presentationTimeOffset='9223370036854775807' "
      "startNumber='9223372036854775805'>"
      "<SegmentURL media='one.m4s'/><SegmentURL media='two.m4s'/>"
      "</SegmentList></Representation></AdaptationSet></Period></MPD>";
  const auto parsed_list = ParseDashMpd(list);
  ASSERT_TRUE(parsed_list.ok()) << parsed_list.status();
  const SegmentIndex* index =
      parsed_list->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 2U);
  EXPECT_EQ(index->At(1).start, penumbra::MediaTime::FromSeconds(1));
  EXPECT_EQ(index->At(1).sequence_number, 9223372036854775806LL);
}

TEST(DashMpdParserTest, DurationTemplateHandlesLargeTimescale) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT3S'><Period "
      "duration='PT3S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1000000000000' "
      "duration='1000000000000'/></Representation></AdaptationSet>"
      "</Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(2).uri, "2000000000000.m4s");
}

TEST(DashMpdParserTest, DynamicTimelineBoundsLargeTimescale) {
  constexpr std::string_view xml =
      "<MPD type='dynamic' availabilityStartTime='2024-01-01T00:00:00Z' "
      "publishTime='2024-01-01T00:00:02.5Z'><Period>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1000000000000'><SegmentTimeline>"
      "<S t='0' d='1000000000000' r='3'/></SegmentTimeline>"
      "</SegmentTemplate></Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 2U);
  EXPECT_EQ(index->At(1).uri, "1000000000000.m4s");
}

TEST(DashMpdParserTest, BoundsOpenDynamicTimelineAtPublishTime) {
  constexpr std::string_view xml =
      "<MPD type='dynamic' availabilityStartTime='2024-01-01T00:00:00Z' "
      "publishTime='2024-01-01T00:00:02.5Z'><Period>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1'><SegmentTimeline>"
      "<S t='0' d='1' r='-1'/></SegmentTimeline>"
      "</SegmentTemplate></Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 2U);
  EXPECT_EQ(index->At(1).uri, "1.m4s");
}

TEST(DashMpdParserTest, RejectsUnrepresentableTemplateHorizon) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT10S'><Period "
      "duration='PT10S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Number$.m4s' timescale='1000000000000000000' "
      "duration='1000000000000000000'/></Representation></AdaptationSet>"
      "</Period></MPD>";
  EXPECT_FALSE(ParseDashMpd(xml).ok());
}

TEST(DashMpdParserTest, IncludesPartialFinalDurationTemplateSegment) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2.5S'><Period "
      "duration='PT2.5S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Number$.m4s' timescale='1' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3U);
}

TEST(DashMpdParserTest, IncludesPartialFinalNegativeRepeatSegment) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2.5S'><Period "
      "duration='PT2.5S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentTemplate "
      "media='$Time$.m4s' timescale='1'><SegmentTimeline>"
      "<S t='0' d='1' r='-1'/></SegmentTimeline></SegmentTemplate>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->size(), 3U);
}

TEST(DashMpdParserTest, RetainsSegmentBaseRangesAndInitializationLocation) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL><Period id='p' "
      "duration='PT2S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'><SegmentBase indexRange='100-"
      "199' indexRangeExact='true'><Initialization range='0-99'/>"
      "</SegmentBase></Representation></AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndexProvider& provider =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments;
  ASSERT_FALSE(provider.is_resolved());
  ASSERT_TRUE(provider.Location().has_value());
  EXPECT_EQ(provider.Location()->source,
            IndexLocation::Source::kDashSegmentIndexBox);
  EXPECT_EQ(provider.Location()->uri, "https://cdn.example/video.mp4");
  ASSERT_TRUE(provider.Location()->byte_range.has_value());
  EXPECT_EQ(provider.Location()->byte_range->offset, 100);
  EXPECT_EQ(provider.Location()->byte_range->length, 100);
  EXPECT_TRUE(provider.Location()->index_range_exact);
  ASSERT_TRUE(provider.Location()->init_section.has_value());
  EXPECT_EQ(provider.Location()->init_section->uri,
            "https://cdn.example/video.mp4");
  ASSERT_TRUE(provider.Location()->init_section->byte_range.has_value());
  EXPECT_EQ(provider.Location()->init_section->byte_range->offset, 0);
  EXPECT_EQ(provider.Location()->init_section->byte_range->length, 100);
}

TEST(DashMpdParserTest, RetainsInheritedSegmentBaseTimelineMapping) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT12S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period id='p' start='PT10S' duration='PT2S'>"
      "<AdaptationSet id='a' mimeType='video/mp4'>"
      "<SegmentBase timescale='1000' presentationTimeOffset='500'/>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentBase indexRange='100-199'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& location =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Location();
  ASSERT_TRUE(location.has_value());
  EXPECT_EQ(location->period_start.InMicroseconds(), 10000000);
  EXPECT_EQ(location->timescale, 1000);
  EXPECT_EQ(location->presentation_time_offset, 500);
}

TEST(DashMpdParserTest, RejectsInvalidSegmentBaseTimelineMapping) {
  for (const std::string_view attributes :
       {"timescale='0'", "timescale='4294967296'", "timescale='invalid'",
        "presentationTimeOffset='-1'", "presentationTimeOffset='invalid'"}) {
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT2S'>"
        "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
        "<Period id='p' duration='PT2S'>"
        "<AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentBase " +
        std::string(attributes) +
        " indexRange='100-199'/></Representation></AdaptationSet></Period></"
        "MPD>";
    EXPECT_FALSE(ParseDashMpd(xml).ok()) << attributes;
  }
}

TEST(DashMpdParserTest, MatchesTemplateTimelineExpectedModelGolden) {
  ExpectGolden("template-timeline");
}

TEST(DashMpdParserTest, MatchesSegmentListAndSidxExpectedModelGolden) {
  ExpectGolden("list-and-sidx");
}

TEST(DashMpdParserTest, SegmentListReferencesItsInitialisation) {
  for (const bool with_init : {false, true}) {
    SCOPED_TRACE(with_init);
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT2S'>"
        "<Period id='p'><AdaptationSet id='a' mimeType='video/mp4'>"
        "<Representation id='r' bandwidth='100'><SegmentList duration='1'>" +
        std::string(with_init ? "<Initialization sourceURL='init.mp4'/>" : "") +
        "<SegmentURL media='one.m4s'/><SegmentURL media='two.m4s'/>"
        "</SegmentList></Representation></AdaptationSet></Period></MPD>";
    const auto parsed =
        ParseDashMpd(xml, "https://cdn.example/path/manifest.mpd");
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    const SegmentIndex* index = parsed->periods.at(0)
                                    ->switching_sets.at(0)
                                    ->tracks.at(0)
                                    ->segments.Index();
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(index->size(), 2U);
    ASSERT_EQ(index->InitSections().size(), with_init ? 1U : 0U);
    for (std::size_t i = 0; i < index->size(); ++i) {
      if (with_init) {
        ASSERT_TRUE(index->At(i).init_index.has_value());
        EXPECT_EQ(index->InitSections().at(*index->At(i).init_index).uri,
                  "init.mp4");
      } else {
        EXPECT_FALSE(index->At(i).init_index.has_value());
      }
    }
  }
}

TEST(DashMpdParserTest, SegmentListUsesBaseUrlForRangeOnlySegments) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT3S'>"
      "<BaseURL>https://cdn.example/video.mp4?token=1</BaseURL>"
      "<Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<SegmentList duration='1'><Initialization range='0-9'/>"
      "<SegmentURL mediaRange='10-19'/><SegmentURL media='' "
      "mediaRange='20-29'/><SegmentURL media='other.mp4' "
      "mediaRange='30-39'/></SegmentList>"
      "<Representation id='r' bandwidth='100'/>"
      "</AdaptationSet></Period></MPD>";
  const auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index = parsed->periods.at(0)
                                  ->switching_sets.at(0)
                                  ->tracks.at(0)
                                  ->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  ASSERT_EQ(index->InitSections().size(), 1U);
  EXPECT_EQ(index->InitSections().front().uri,
            "https://cdn.example/video.mp4?token=1");
  for (std::size_t i = 0; i < index->size(); ++i) {
    const auto segment = index->At(i);
    EXPECT_EQ(segment.uri, i == 2 ? "https://cdn.example/other.mp4"
                                  : "https://cdn.example/video.mp4?token=1");
    ASSERT_TRUE(segment.byte_range.has_value());
    EXPECT_EQ(segment.byte_range->offset, 10 * (i + 1));
    EXPECT_EQ(segment.byte_range->length, 10);
    ASSERT_TRUE(segment.init_index.has_value());
    EXPECT_EQ(*segment.init_index, 0U);
  }
}

TEST(DashMpdParserTest, RejectsInvalidRangeOnlySegmentListRange) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT1S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentList duration='1'><SegmentURL mediaRange='10-9'/>"
      "</SegmentList></Representation></AdaptationSet></Period></MPD>";
  EXPECT_FALSE(ParseDashMpd(xml).ok());
}

TEST(DashMpdParserTest, MatchesLiveEventsAndProtectionExpectedModelGolden) {
  ExpectGolden("live-events");
}

TEST(DashMpdParserTest, NormalisesProtectionSystemsAndRetainsPsshAndLicence) {
  constexpr std::string_view xml = R"(
    <MPD type="static" mediaPresentationDuration="PT1S">
      <Period id="p" duration="PT1S"><AdaptationSet id="a" mimeType="video/mp4">
        <ContentProtection schemeIdUri="urn:mpeg:dash:mp4protection:2011"
          value="cbcs" cenc:default_KID="00112233-4455-6677-8899-AABBCCDDEEFF"/>
        <ContentProtection schemeIdUri="URN:UUID:EDEF8BA9-79D6-4ACE-A3C8-27DCD51D21ED">
          <cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
          <cenc:pssh>
            AAAAOHBzc2gBAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAEAESIzRFVmd4iZqrvM3e7/AAAABHRlc3Q=
          </cenc:pssh>
          <cenc:pssh>AAAAAXBzc2gAAAAAAAAALAAAAADt74upedZKzqPIJ9zVHSHtAAAABHRlc3Q=</cenc:pssh>
          <cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
          <dashif:Laurl licenseUrl="https://example.test/licence?a=1&amp;b=2"/>
        </ContentProtection>
        <ContentProtection schemeIdUri="urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed"/>
        <ContentProtection schemeIdUri="urn:uuid:9a04f079-9840-4286-ab92-e65be0885f95"/>
        <ContentProtection schemeIdUri="urn:uuid:94ce86fb-07ff-4f43-adb8-93d2fa968ca2"/>
        <ContentProtection schemeIdUri="urn:uuid:1077efec-c0b2-4d02-ace3-3c1e52e2fb4b"/>
        <Representation id="r" bandwidth="100"><SegmentBase/></Representation>
      </AdaptationSet></Period>
    </MPD>)";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& protection = parsed->periods[0]->switching_sets[0]->protection;
  ASSERT_TRUE(protection.has_value());
  EXPECT_EQ(protection->scheme, penumbra::EncryptionScheme::kCbcs);
  const SystemId kid = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                        0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff};
  EXPECT_EQ(protection->default_key_id, kid);
  const SystemId widevine = {0xed, 0xef, 0x8b, 0xa9, 0x79, 0xd6, 0x4a, 0xce,
                             0xa3, 0xc8, 0x27, 0xdc, 0xd5, 0x1d, 0x21, 0xed};
  ASSERT_EQ(protection->system_ids.size(), 4U);
  EXPECT_EQ(protection->system_ids[0], widevine);
  EXPECT_EQ(protection->system_ids[1],
            (SystemId{0x9a, 0x04, 0xf0, 0x79, 0x98, 0x40, 0x42, 0x86, 0xab,
                      0x92, 0xe6, 0x5b, 0xe0, 0x88, 0x5f, 0x95}));
  EXPECT_EQ(protection->system_ids[2],
            (SystemId{0x94, 0xce, 0x86, 0xfb, 0x07, 0xff, 0x4f, 0x43, 0xad,
                      0xb8, 0x93, 0xd2, 0xfa, 0x96, 0x8c, 0xa2}));
  EXPECT_EQ(protection->system_ids[3],
            (SystemId{0x10, 0x77, 0xef, 0xec, 0xc0, 0xb2, 0x4d, 0x02, 0xac,
                      0xe3, 0x3c, 0x1e, 0x52, 0xe2, 0xfb, 0x4b}));
  ASSERT_EQ(protection->init_data.size(), 3U);
  EXPECT_EQ(protection->init_data[0].system_id, widevine);
  EXPECT_EQ(protection->init_data[0].data.size(), 36U);
  EXPECT_EQ(protection->init_data[1].system_id, widevine);
  EXPECT_EQ(protection->init_data[1].data.size(), 56U);
  EXPECT_EQ(protection->init_data[2].system_id, widevine);
  EXPECT_EQ(protection->init_data[2].data.size(), 44U);
  EXPECT_EQ(protection->key_uri, "https://example.test/licence?a=1&b=2");
}

TEST(DashMpdParserTest, IgnoresMalformedOrMismatchedProtectionData) {
  constexpr std::string_view xml = R"(
    <MPD type="static" mediaPresentationDuration="PT1S">
      <Period id="p" duration="PT1S"><AdaptationSet id="a" mimeType="video/mp4">
        <ContentProtection schemeIdUri="urn:mpeg:dash:mp4protection:2011"
          default_KID="00112233-4455-6677-8899-aabbccddeef-">
          <cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0=</cenc:pssh>
          <cenc:pssh>AAAAIHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
          <cenc:pssh>AAAAOHBzc2gBAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAIAESIzRFVmd4iZqrvM3e7/AAAABHRlc3Q=</cenc:pssh>
          <cenc:pssh>AAAAJHBzc2gCAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
        </ContentProtection>
        <ContentProtection schemeIdUri="urn:uuid:9a04f079-9840-4286-ab92-e65be0885f95">
          <cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
        </ContentProtection>
        <ContentProtection schemeIdUri="urn:uuid:00000000-0000-0000-0000-000000000000">
          <cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXN0</cenc:pssh>
        </ContentProtection>
        <Representation id="r" bandwidth="100"><SegmentBase/></Representation>
      </AdaptationSet></Period>
    </MPD>)";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto& protection = parsed->periods[0]->switching_sets[0]->protection;
  ASSERT_TRUE(protection.has_value());
  EXPECT_FALSE(protection->default_key_id.has_value());
  EXPECT_EQ(protection->system_ids.size(), 1U);
  EXPECT_TRUE(protection->init_data.empty());
}

TEST(DashMpdParserTest, LimitsDistinctProtectionInitDataDuringParsing) {
  constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string xml =
      "<MPD type='static' mediaPresentationDuration='PT1S'>"
      "<Period id='p' duration='PT1S'><AdaptationSet id='a' "
      "mimeType='video/mp4'><ContentProtection "
      "schemeIdUri='urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed'>";
  for (std::size_t i = 0; i < kMaxProtectionEntries; ++i) {
    xml += "<cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZX";
    xml += alphabet[i / alphabet.size()];
    xml += alphabet[i % alphabet.size()];
    xml += "</cenc:pssh>";
  }
  const std::string suffix =
      "</ContentProtection><Representation id='r' bandwidth='100'>"
      "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
  const std::string duplicate =
      "<cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXAA"
      "</cenc:pssh>";
  auto at_limit = ParseDashMpd(xml + duplicate + suffix);
  ASSERT_TRUE(at_limit.ok()) << at_limit.status();
  EXPECT_EQ(
      at_limit->periods[0]->switching_sets[0]->protection->init_data.size(),
      kMaxProtectionEntries);
  auto over_limit =
      ParseDashMpd(xml +
                   "<cenc:pssh>AAAAJHBzc2gAAAAA7e+LqXnWSs6jyCfc1R0h7QAAAAR0ZXBA"
                   "</cenc:pssh>" +
                   suffix);
  ASSERT_FALSE(over_limit.ok());
  EXPECT_NE(over_limit.status().message().find("too many protection entries"),
            std::string_view::npos);
}

TEST(DashMpdParserTest, RejectsUnsupportedMp4ProtectionSchemesAtEitherLevel) {
  for (const std::string_view value :
       {"cens", "cbc1", "", "cenc:", "cenc:123456789", "cenc:1g", "cenc:1:2"}) {
    for (const bool representation_level : {false, true}) {
      const std::string protection =
          "<ContentProtection schemeIdUri='urn:mpeg:dash:mp4protection:2011' "
          "value='" +
          std::string(value) + "'/>";
      const std::string xml =
          "<MPD type='static' mediaPresentationDuration='PT1S'>"
          "<Period id='p' duration='PT1S'><AdaptationSet id='a' "
          "mimeType='video/mp4'><ContentProtection "
          "schemeIdUri='urn:mpeg:dash:mp4protection:2011' value='cenc'/>" +
          (representation_level ? "" : protection) +
          "<Representation id='r' bandwidth='100'>" +
          (representation_level ? protection : "") +
          "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
      auto parsed = ParseDashMpd(xml);
      ASSERT_FALSE(parsed.ok()) << value << " " << representation_level;
      EXPECT_NE(
          parsed.status().message().find("unsupported DASH encryption scheme"),
          std::string_view::npos);
    }
  }
}

TEST(DashMpdParserTest, AcceptsVersionQualifiedMp4ProtectionSchemes) {
  for (const auto& [value, scheme] :
       {std::pair{"cenc:00010000", penumbra::EncryptionScheme::kCenc},
        std::pair{"CBCS:a", penumbra::EncryptionScheme::kCbcs}}) {
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT1S'>"
        "<Period id='p' duration='PT1S'><AdaptationSet id='a' "
        "mimeType='video/mp4'><ContentProtection "
        "schemeIdUri='urn:mpeg:dash:mp4protection:2011' value='" +
        std::string(value) +
        "'/><Representation id='r' bandwidth='100'><SegmentBase/>"
        "</Representation></AdaptationSet></Period></MPD>";
    auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << value << " " << parsed.status();
    const auto& protection = parsed->periods[0]->switching_sets[0]->protection;
    ASSERT_TRUE(protection.has_value());
    EXPECT_EQ(protection->scheme, scheme);
  }
}

TEST(DashMpdParserTest, PreservesSplitLicenceText) {
  for (const auto& [text, expected] :
       {std::pair{" https://e.test/<!--x-->license?a=1&amp;<!--x-->b=2 ",
                  "https://e.test/license?a=1&b=2"},
        std::pair{" https://e.test/a <!--x--> b ", "https://e.test/a  b"}}) {
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT1S'>"
        "<Period id='p' duration='PT1S'><AdaptationSet id='a' "
        "mimeType='video/mp4'><ContentProtection "
        "schemeIdUri='urn:mpeg:dash:mp4protection:2011' value='cenc'>"
        "<Laurl>" +
        std::string(text) +
        "</Laurl></ContentProtection><Representation id='r' bandwidth='100'>"
        "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
    auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    const auto& protection = parsed->periods[0]->switching_sets[0]->protection;
    ASSERT_TRUE(protection.has_value());
    EXPECT_EQ(protection->key_uri, expected);
  }
}

TEST(DashMpdParserTest, DecodesLicenceEntitiesExactlyOnce) {
  for (const bool attribute : {false, true}) {
    const std::string laurl =
        attribute
            ? "<dashif:Laurl licenseUrl='https://example.test/?x=&amp;amp;'/>"
            : "<dashif:Laurl>https://example.test/?x=&amp;amp;</dashif:Laurl>";
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT1S'>"
        "<Period id='p' duration='PT1S'><AdaptationSet id='a' "
        "mimeType='video/mp4'><ContentProtection "
        "schemeIdUri='urn:mpeg:dash:mp4protection:2011' value='cenc'>" +
        laurl +
        "</ContentProtection><Representation id='r' bandwidth='100'>"
        "<SegmentBase/></Representation></AdaptationSet></Period></MPD>";
    auto parsed = ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    const auto& protection = parsed->periods[0]->switching_sets[0]->protection;
    ASSERT_TRUE(protection.has_value());
    EXPECT_EQ(protection->key_uri, "https://example.test/?x=&amp;");
  }
}

TEST(DashMpdParserTest, ExcludesAdaptationWithUnknownEssentialProperty) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT1S'><Period id='p' "
      "duration='PT1S'><AdaptationSet id='a' mimeType='video/mp4'>"
      "<EssentialProperty schemeIdUri='urn:unknown' value='x'/>"
      "<Representation id='r'><SegmentBase/></Representation>"
      "</AdaptationSet><AdaptationSet id='known' mimeType='audio/mp4'>"
      "<Representation id='a' bandwidth='100'><SegmentBase/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto parsed = ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods[0]->switching_sets.size(), 1U);
  EXPECT_EQ(parsed->periods[0]->switching_sets[0]->id,
            DashSwitchingSetId("known"));
}

TEST(DashMpdParserTest, ReadsPeriodContinuityAndConnectivityDescriptors) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT6S'>"
      "<Period id='a' duration='PT2S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='a$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='b' duration='PT2S'>"
      "<SupplementalProperty "
      "schemeIdUri='urn:mpeg:dash:period-continuity:2015' value='a'/>"
      "<AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='b$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='c' duration='PT2S'>"
      "<EssentialProperty "
      "schemeIdUri='urn:mpeg:dash:period-connectivity:2015' value='b, a'/>"
      "<SupplementalProperty "
      "schemeIdUri='urn:mpeg:dash:period-continuity:2015' value=' '/>"
      "<AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='c$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ(result->periods.size(), 3U);
  const Period& first = *result->periods[0];
  const Period& second = *result->periods[1];
  const Period& third = *result->periods[2];
  EXPECT_TRUE(first.continuous_with.empty());
  EXPECT_FALSE(first.IsConnectedWith(second.id));
  EXPECT_TRUE(second.IsContinuousWith(first.id));
  EXPECT_TRUE(second.IsConnectedWith(first.id));
  EXPECT_FALSE(second.IsContinuousWith(third.id));
  EXPECT_TRUE(third.continuous_with.empty());
  EXPECT_FALSE(third.IsContinuousWith(second.id));
  EXPECT_TRUE(third.IsConnectedWith(second.id));
  EXPECT_TRUE(third.IsConnectedWith(first.id));
}

TEST(DashMpdParserTest, IgnoresPeriodLinksToUnknownSchemes) {
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'>"
      "<Period id='a' duration='PT2S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='a$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period>"
      "<Period id='b' duration='PT2S'>"
      "<SupplementalProperty schemeIdUri='urn:example:continuity' value='a'/>"
      "<AdaptationSet id='v' mimeType='video/mp4'>"
      "<Representation id='r' bandwidth='100'>"
      "<SegmentTemplate media='b$Number$.m4s' duration='1'/>"
      "</Representation></AdaptationSet></Period></MPD>";
  const auto result = ParseDashMpd(xml);
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_FALSE(result->periods[1]->IsConnectedWith(result->periods[0]->id));
}

}
}
