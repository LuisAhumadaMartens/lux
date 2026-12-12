#include "umbra/manifest/hls_parser.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::manifest {
namespace {

std::string ReadFixture(std::string_view name) {
  const std::string path =
      std::string(LUX_MANIFEST_FIXTURE_DIR) + "/" + std::string(name);
  std::ifstream input(path);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

std::string TrackCountGolden(const Presentation& presentation) {
  const Period& period = *presentation.periods.front();
  std::size_t video_tracks = 0;
  std::size_t audio_sets = 0;
  std::size_t subtitle_sets = 0;
  for (const auto& set : period.switching_sets) {
    if (set->type == penumbra::StreamType::kVideo) {
      video_tracks = set->tracks.size();
    } else if (set->type == penumbra::StreamType::kAudio) {
      ++audio_sets;
    } else if (set->type == penumbra::StreamType::kText) {
      ++subtitle_sets;
    }
  }
  const Track& track =
      *period.FindSwitchingSet(HlsVideoSwitchingSetId())->tracks.front();
  std::ostringstream golden;
  golden << "presentation_type=dynamic\n"
         << "independent_segments="
         << (presentation.hls->independent_segments ? "true" : "false") << "\n"
         << "video_tracks=" << video_tracks << "\n"
         << "audio_switching_sets=" << audio_sets << "\n"
         << "subtitle_switching_sets=" << subtitle_sets << "\n"
         << "trick_play_tracks=" << period.trick_play.size() << "\n"
         << "first_bandwidth_bps=" << *track.bandwidth_bps << "\n"
         << "first_average_bandwidth_bps=" << *track.average_bandwidth_bps
         << "\n"
         << "allowed_audio_sets=" << track.allowed_audio.size() << "\n"
         << "session_data_entries=" << presentation.hls->session_data.size()
         << "\n";
  return golden.str();
}

std::string MediaGolden(const Presentation& presentation) {
  const Track& track =
      *presentation.periods.front()->switching_sets.front()->tracks.front();
  const Segment& segment = track.segments.Index()->At(0);
  const KeyReference& key =
      track.segments.Index()->KeyReferences()[*segment.key_index];
  std::ostringstream golden;
  golden << "presentation_type="
         << (presentation.type == PresentationType::kStatic ? "static"
                                                            : "dynamic")
         << "\n"
         << "periods=" << presentation.periods.size() << "\n"
         << "first_sequence_number=" << segment.sequence_number << "\n"
         << "first_key_method=AES-128\n"
         << "first_key_uri=" << key.uri << "\n"
         << "first_segment_parts=" << segment.hls_parts.size() << "\n"
         << "trailing_parts=" << presentation.hls->trailing_parts.size() << "\n"
         << "preload_hint_type=" << presentation.hls->preload_hint->type << "\n"
         << "preload_hint_range_start="
         << *presentation.hls->preload_hint->byte_range_start << "\n"
         << "rendition_reports=" << presentation.hls->rendition_reports.size()
         << "\n"
         << "skipped_segments=" << presentation.hls->skipped_segments << "\n"
         << "ad_breaks=" << presentation.ad_breaks.size() << "\n";
  return golden.str();
}

TEST(HlsAttributeListTest, PreservesQuotedCommasAndAttributeKinds) {
  const auto parsed = ParseHlsAttributeList(
      "BANDWIDTH=1200000,RESOLUTION=1280x720,FRAME-RATE=29.97,CODECS=\"avc1."
      "4d401f,mp4a.40.2\",NAME=\"Main\"");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->size(), 5U);
  EXPECT_EQ((*parsed)[0].value, "1200000");
  EXPECT_EQ((*parsed)[1].value, "1280x720");
  EXPECT_EQ((*parsed)[2].value, "29.97");
  EXPECT_EQ((*parsed)[3].value, "avc1.4d401f,mp4a.40.2");
  EXPECT_TRUE((*parsed)[3].quoted);
  EXPECT_TRUE((*parsed)[4].quoted);
}

TEST(HlsAttributeListTest, RejectsMalformedLists) {
  for (const std::string_view input :
       {"", "A", "=x", "A=", "A=x,", "A=x,A=y", "A=\"bad", "A=x\"y"}) {
    EXPECT_FALSE(ParseHlsAttributeList(input).ok()) << input;
  }
}

TEST(HlsAttributeListTest, ParsesEveryAttributeValueKindAsTableCases) {
  struct Case {
    std::string_view input;
    std::string_view value;
    bool quoted;
  };
  constexpr std::array<Case, 8> cases = {{
      {.input = "BANDWIDTH=1200000", .value = "1200000", .quoted = false},
      {.input = "IV=0x0011aaff", .value = "0x0011aaff", .quoted = false},
      {.input = "FRAME-RATE=29.97", .value = "29.97", .quoted = false},
      {.input = "TIME-OFFSET=-12.5", .value = "-12.5", .quoted = false},
      {.input = "CODECS=\"avc1.4d401f,mp4a.40.2\"",
       .value = "avc1.4d401f,mp4a.40.2",
       .quoted = true},
      {.input = "METHOD=AES-128", .value = "AES-128", .quoted = false},
      {.input = "RESOLUTION=1920x1080", .value = "1920x1080", .quoted = false},
      {.input = "NAME=\"English, Main\"",
       .value = "English, Main",
       .quoted = true},
  }};
  for (const Case& item : cases) {
    const auto parsed = ParseHlsAttributeList(item.input);
    ASSERT_TRUE(parsed.ok()) << item.input;
    ASSERT_EQ(parsed->size(), 1U);
    EXPECT_EQ(parsed->front().value, item.value);
    EXPECT_EQ(parsed->front().quoted, item.quoted);
  }
}

TEST(HlsAttributeListTest, RejectsMalformedAttributeSyntax) {
  constexpr std::array<std::string_view, 6> cases = {
      "",         "BANDWIDTH",       "=1200", "NAME=\"missing",
      "A=value,", "A=first,A=second"};
  for (const std::string_view item : cases) {
    const auto parsed = ParseHlsAttributeList(item);
    EXPECT_FALSE(parsed.ok()) << item;
  }
}

TEST(HlsParserTest, RejectsMalformedValuesForEveryAttributeKind) {
  constexpr std::array<std::string_view, 7> cases = {
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1x,CODECS=\"avc1.64001f\"\n"
      "video.m3u8\n",
      "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\",IV=0x00zz\n",
      "#EXTM3U\n#EXTINF:1.2.3,segment\nsegment.ts\n",
      "#EXTM3U\n#EXT-X-START:TIME-OFFSET=--1\n",
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=avc1.64001f\n"
      "video.m3u8\n",
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\","
      "HDCP-LEVEL=TYPE-3\nvideo.m3u8\n",
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\","
      "RESOLUTION=1920by1080\nvideo.m3u8\n"};
  for (const std::string_view playlist : cases) {
    EXPECT_FALSE(ParseHlsPlaylist(playlist).ok()) << playlist;
  }
}

TEST(HlsParserTest, ReportsSourceLineForDeferredVariantErrors) {
  constexpr std::array<std::string_view, 10> variants = {
      "BANDWIDTH=0",
      "BANDWIDTH=1,CODECS=\"avc1.invalid\"",
      "BANDWIDTH=1,RESOLUTION=0x720",
      "BANDWIDTH=1,FRAME-RATE=0",
      "BANDWIDTH=1,VIDEO-RANGE=INVALID",
      "BANDWIDTH=1,AVERAGE-BANDWIDTH=0",
      "BANDWIDTH=1,SCORE=invalid",
      "BANDWIDTH=1,HDCP-LEVEL=invalid",
      "BANDWIDTH=1,SUPPLEMENTAL-CODECS=\"invalid\"",
      "BANDWIDTH=1,SUPPLEMENTAL-CODECS=\"dvh1.08.04/db1p\"",
  };
  for (const std::string_view attributes : variants) {
    const std::string playlist =
        "#EXTM3U\n#EXT-X-STREAM-INF:" + std::string(attributes) +
        "\nfirst.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=2\nsecond.m3u8\n";
    const auto parsed = ParseHlsPlaylist(playlist);
    ASSERT_FALSE(parsed.ok()) << attributes;
    EXPECT_NE(parsed.status().message().find("line 2 EXT-X-STREAM-INF"),
              std::string::npos)
        << attributes << ": " << parsed.status();
  }
  const auto second = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nfirst.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=0\nsecond.m3u8\n");
  ASSERT_FALSE(second.ok());
  EXPECT_NE(second.status().message().find("line 4 EXT-X-STREAM-INF"),
            std::string::npos);
}

TEST(HlsParserTest, ParsesMultivariantPlaylistAndDeferredMedia) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\",LANGUAGE="
      "\"en\",DEFAULT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,AVERAGE-BANDWIDTH=2100000,CODECS="
      "\"avc1.64001f,mp4a.40.2\",RESOLUTION=1280x720,AUDIO=\"aud\"\n"
      "video.m3u8\n";
  HlsParserOptions options;
  options.base_uri = "https://example.test/path/master.m3u8";
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 1U);
  ASSERT_EQ(parsed->periods[0]->switching_sets.size(), 2U);
  const Period& period = *parsed->periods[0];
  const SwitchingSet* video = period.FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->tracks.size(), 1U);
  const Track& track = *video->tracks[0];
  EXPECT_EQ(track.bandwidth_bps, 2'500'000);
  EXPECT_EQ(track.average_bandwidth_bps, 2'100'000);
  EXPECT_EQ(track.allowed_audio.size(), 1U);
  ASSERT_TRUE(track.segments.Location().has_value());
  EXPECT_EQ(track.segments.Location()->uri,
            "https://example.test/path/video.m3u8");
}

TEST(HlsParserTest,
     ParseMediaPlaylistReturnsTheWholeIndexAcrossDiscontinuities) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:2.0,\na.ts\n#EXT-X-DISCONTINUITY\n#EXTINF:2.0,\nb.ts\n"
      "#EXT-X-ENDLIST\n";
  HlsParserOptions options;
  options.base_uri = "https://example.test/path/media.m3u8";
  const auto media = ParseHlsMediaPlaylist(input, options);
  ASSERT_TRUE(media.ok()) << media.status();
  EXPECT_EQ(media->type, PresentationType::kStatic);
  ASSERT_EQ(media->index->size(), 2U);
  EXPECT_EQ(media->index->At(1).uri, "https://example.test/path/b.ts");
  EXPECT_EQ(media->index->At(1).discontinuity_sequence, 1);
  EXPECT_EQ(media->index->At(1).start.InMicroseconds(), 2'000'000);
}

TEST(HlsParserTest, ParseMediaPlaylistReportsLivePlaylistsAsDynamic) {
  const auto media = ParseHlsMediaPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2.0,\na.ts\n");
  ASSERT_TRUE(media.ok()) << media.status();
  EXPECT_EQ(media->type, PresentationType::kDynamic);
}

TEST(HlsParserTest, FractionalDurationsKeepSegmentsContiguousInMicroseconds) {
  std::string input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:11\n#EXT-X-VERSION:4\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n";
  const std::array<std::string_view, 4> durations = {"9.9766", "10.01",
                                                     "9.9433", "10.01"};
  for (int segment = 0; segment < 200; ++segment) {
    input += "#EXTINF:" +
             std::string(durations.at(static_cast<size_t>(segment) % 4)) +
             ",\t\n";
    input += "#EXT-X-BYTERANGE:1000@" + std::to_string(segment * 1000) + "\n";
    input += "main.ts\n";
  }
  input += "#EXT-X-ENDLIST\n";
  const auto media = ParseHlsMediaPlaylist(input);
  ASSERT_TRUE(media.ok()) << media.status();
  EXPECT_EQ(media->type, PresentationType::kStatic);
  ASSERT_EQ(media->index->size(), 200U);
  for (std::size_t i = 1; i < media->index->size(); ++i) {
    EXPECT_EQ(media->index->At(i).start, media->index->At(i - 1).End()) << i;
  }
  EXPECT_EQ(media->index->At(0).duration.InMicroseconds(), 9'976'600);
  EXPECT_EQ(media->index->At(1).start.InMicroseconds(), 9'976'600);
  EXPECT_EQ(media->index->At(2).start.InMicroseconds(), 19'986'600);
}

TEST(HlsParserTest, FractionalDurationsKeepDatesAndAdBreaksOnTheSameTimeline) {
  const std::string input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:11\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:9.9766,\na.ts\n#EXTINF:10.01,\nb.ts\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:19.986Z\",DURATION=2\n"
      "#EXTINF:9.9433,\nc.ts\n#EXT-X-ENDLIST\n";
  const auto parsed = ParseHlsPlaylist(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  EXPECT_EQ(index->At(2).start.InMicroseconds(), 19'986'600);
  EXPECT_EQ(index->At(2).program_date_time,
            absl::FromUnixMillis(1'704'067'219'986) + absl::Microseconds(600));
  EXPECT_EQ(parsed->duration.InMicroseconds(), 29'929'900);
}

TEST(HlsParserTest, ParseMediaPlaylistRejectsMultivariantPlaylists) {
  EXPECT_FALSE(ParseHlsMediaPlaylist("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\n"
                                     "low.m3u8\n")
                   .ok());
}

TEST(HlsParserTest, MapsAppleHdrVideoRangeToH273TransferCodePoints) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"hvc1.2.4.L153.B0\","
      "VIDEO-RANGE=PQ,SUPPLEMENTAL-CODECS=\"dvh1.08.04\"\n"
      "video/pq.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,CODECS=\"hvc1.2.4.L153.B0\","
      "VIDEO-RANGE=HLG\nvideo/hlg.m3u8\n";
  const auto parsed = ParseHlsPlaylist(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SwitchingSet* set =
      parsed->periods.front()->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(set, nullptr);
  ASSERT_EQ(set->tracks.size(), 2U);
  const auto& pq = std::get<VideoTrackFormat>(set->tracks[0]->format);
  const auto& hlg = std::get<VideoTrackFormat>(set->tracks[1]->format);
  EXPECT_EQ(pq.range, VideoRange::kPq);
  EXPECT_EQ(pq.color.transfer, 16);
  ASSERT_TRUE(pq.dolby_vision.has_value());
  EXPECT_EQ(pq.dolby_vision->profile, 8);
  EXPECT_EQ(pq.dolby_vision->level, 4);
  EXPECT_EQ(hlg.range, VideoRange::kHlg);
  EXPECT_EQ(hlg.color.transfer, 18);
}

TEST(HlsParserTest, RejectsDolbyVisionWithoutItsDeclaredBaseCodec) {
  for (const std::string_view codecs :
       {"avc1.640028", "mp4a.40.2", "dvh1.08.04", ""}) {
    const std::string input =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"" +
        std::string(codecs) +
        "\",VIDEO-RANGE=PQ,SUPPLEMENTAL-CODECS=\"dvh1.08.04/db1p\"\n"
        "video.m3u8\n";
    EXPECT_FALSE(ParseHlsPlaylist(input).ok()) << codecs;
  }
  constexpr std::string_view multiple =
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
      "CODECS=\"hvc1.2.4.L153.B0\",VIDEO-RANGE=PQ,"
      "SUPPLEMENTAL-CODECS=\"dvh1.08.04/db1p,dav1.10.04/db1p\"\n"
      "video.m3u8\n";
  EXPECT_FALSE(ParseHlsPlaylist(multiple).ok());
}

TEST(HlsParserTest, KeepsRenditionMetadataAndUnifiesSetsAcrossGroups) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"main\",NAME=\"English\","
      "LANGUAGE=\"en\",ASSOC-LANGUAGE=\"es\",CHANNELS=\"6/JOC\","
      "CHARACTERISTICS=\"public.accessibility.commentary\","
      "URI=\"audio-main.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"alt\",NAME=\"English\","
      "LANGUAGE=\"en\",ASSOC-LANGUAGE=\"es\",CHANNELS=\"6/JOC\","
      "CHARACTERISTICS=\"public.accessibility.commentary\","
      "URI=\"audio-alt.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=CLOSED-CAPTIONS,GROUP-ID=\"cc\","
      "NAME=\"English CC\",LANGUAGE=\"en\",INSTREAM-ID=\"CC1\","
      "CHARACTERISTICS=\"public.accessibility.transcribes-spoken-dialog\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"muxed\",NAME=\"Muxed\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"main\",NAME=\"Muxed\","
      "LANGUAGE=\"en\",URI=\"audio-extra.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=3000000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "AUDIO=\"main\",CLOSED-CAPTIONS=\"cc\"\nvideo.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "AUDIO=\"muxed\",CLOSED-CAPTIONS=\"NONE\"\nvideo-muxed.m3u8\n";
  HlsParserOptions options;
  options.base_uri = "https://media.example.test/master.m3u8";
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const Period& period = *parsed->periods.front();
  const SwitchingSetId audio_id = HlsRenditionSwitchingSetId(
      HlsRenditionKey{.type = RenditionType::kAudio,
                      .group_id = "main",
                      .name = "English",
                      .language = "en",
                      .characteristics = "public.accessibility.commentary"});
  const SwitchingSet* audio = period.FindSwitchingSet(audio_id);
  ASSERT_NE(audio, nullptr);
  ASSERT_EQ(audio->tracks.size(), 2U);
  EXPECT_EQ(audio->roles, std::vector<Role>{Role::kCommentary});
  EXPECT_EQ(audio->channels.channel_count, 6);
  EXPECT_TRUE(audio->channels.object_based);
  const auto* audio_extension =
      std::get_if<HlsTrackExtension>(&audio->tracks.front()->extension);
  ASSERT_NE(audio_extension, nullptr);
  EXPECT_FALSE(audio->tracks.front()->IsMuxedAudio());
  EXPECT_EQ(audio_extension->associated_language, "es");
  EXPECT_EQ(audio_extension->channels, std::vector<std::string>{"6/JOC"});
  ASSERT_TRUE(parsed->hls.has_value());
  const auto cc = std::ranges::find_if(
      parsed->hls->renditions, [](const HlsRendition& value) {
        return value.type == RenditionType::kClosedCaptions;
      });
  ASSERT_NE(cc, parsed->hls->renditions.end());
  EXPECT_EQ(cc->in_stream_id, "CC1");
  EXPECT_EQ(cc->characteristics,
            std::vector<std::string>{
                "public.accessibility.transcribes-spoken-dialog"});
  const SwitchingSet* video = period.FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->tracks.size(), 2U);
  const HlsRenditionKey muxed_key{.type = RenditionType::kAudio,
                                  .group_id = "muxed",
                                  .name = "Muxed",
                                  .language = "en",
                                  .characteristics = ""};
  const SwitchingSetId muxed_id = HlsRenditionSwitchingSetId(muxed_key);
  const SwitchingSet* muxed_set = period.FindSwitchingSet(muxed_id);
  ASSERT_NE(muxed_set, nullptr);
  EXPECT_TRUE(muxed_set->is_default);
  EXPECT_TRUE(muxed_set->autoselect);
  ASSERT_EQ(muxed_set->tracks.size(), 2U);
  const Track* muxed = muxed_set->FindTrack(HlsRenditionTrackId(muxed_key));
  ASSERT_NE(muxed, nullptr);
  EXPECT_TRUE(muxed->IsMuxedAudio());
  EXPECT_EQ(muxed->segments.Index(), nullptr);
  EXPECT_FALSE(muxed->segments.Location().has_value());
  EXPECT_EQ(std::get<HlsTrackExtension>(muxed->extension).audio_group, "muxed");
  const Track& alternate = *muxed_set->tracks[1];
  EXPECT_FALSE(alternate.IsMuxedAudio());
  ASSERT_TRUE(alternate.segments.Location().has_value());
  EXPECT_EQ(alternate.segments.Location()->uri,
            "https://media.example.test/audio-extra.m3u8");
  EXPECT_EQ(std::get<HlsTrackExtension>(alternate.extension).audio_group,
            "main");
  EXPECT_EQ(video->tracks[0]->allowed_audio,
            (std::vector<SwitchingSetId>{audio_id, muxed_id}));
  EXPECT_EQ(video->tracks[1]->allowed_audio,
            std::vector<SwitchingSetId>{muxed_id});
}

TEST(HlsParserTest, SeveralEmbeddedRenditionsShareOneAnonymousAudioTrack) {
  const std::string english =
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n";
  const std::string french =
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"French\","
      "LANGUAGE=\"fr\",CHARACTERISTICS=\"public.accessibility.describes-"
      "video\"\n";
  for (const auto& declarations : {english + french, french + english}) {
    SCOPED_TRACE(declarations);
    auto parsed = ParseHlsPlaylist(
        "#EXTM3U\n" + declarations +
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Spanish\","
        "LANGUAGE=\"es\",URI=\"es.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=300000,AUDIO=\"aud\"\nvideo.m3u8\n");
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    ASSERT_TRUE(parsed->hls.has_value());
    EXPECT_EQ(parsed->hls->renditions.size(), 3U);
    const Period& period = *parsed->periods.front();
    const SwitchingSet* video =
        period.FindSwitchingSet(HlsVideoSwitchingSetId());
    ASSERT_NE(video, nullptr);
    ASSERT_EQ(video->tracks.size(), 1U);
    const auto& allowed = video->tracks.front()->allowed_audio;
    ASSERT_EQ(allowed.size(), 2U);
    const SwitchingSet* embedded = period.FindSwitchingSet(allowed[0]);
    ASSERT_NE(embedded, nullptr);
    ASSERT_EQ(embedded->tracks.size(), 1U);
    EXPECT_TRUE(embedded->tracks.front()->IsMuxedAudio());
    EXPECT_EQ(embedded->tracks.front()->id, HlsEmbeddedAudioTrackId("aud"));
    EXPECT_TRUE(embedded->is_default);
    EXPECT_TRUE(embedded->autoselect);
    EXPECT_EQ(embedded->label, "Embedded audio");
    EXPECT_TRUE(embedded->language.empty());
    EXPECT_TRUE(embedded->roles.empty());
    const SwitchingSet* external = period.FindSwitchingSet(allowed[1]);
    ASSERT_NE(external, nullptr);
    ASSERT_EQ(external->tracks.size(), 1U);
    EXPECT_FALSE(external->tracks.front()->IsMuxedAudio());
    EXPECT_EQ(external->language, "es");
    EXPECT_EQ(period.switching_sets.size(), 3U);
  }
}

TEST(HlsParserTest, AnonymousAudioSetPreservesGroupDeclarationsAndFlags) {
  const auto group = [](std::string_view id, std::string_view language,
                        std::string_view flags) {
    const std::string tag =
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"" + std::string(id) + "\",";
    return tag + "NAME=\"A\",LANGUAGE=\"en\"\n" + tag +
           R"(NAME="B",LANGUAGE=")" + std::string(language) + "\"" +
           std::string(flags) + "\n";
  };
  auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n" + group("low", "es", ",DEFAULT=YES,AUTOSELECT=YES") +
      group("high", "es", ",DEFAULT=YES,AUTOSELECT=YES") +
      group("french", "fr", ",DEFAULT=YES,AUTOSELECT=YES") +
      group("manual", "es", "") +
      "#EXT-X-STREAM-INF:BANDWIDTH=300000,AUDIO=\"low\"\nlow.m3u8\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  EXPECT_EQ(parsed->hls->renditions.size(), 8U);
  const auto& period = *parsed->periods.front();
  const auto* low = period.FindSwitchingSetOf(HlsEmbeddedAudioTrackId("low"));
  const auto* high = period.FindSwitchingSetOf(HlsEmbeddedAudioTrackId("high"));
  const auto* french =
      period.FindSwitchingSetOf(HlsEmbeddedAudioTrackId("french"));
  const auto* manual =
      period.FindSwitchingSetOf(HlsEmbeddedAudioTrackId("manual"));
  ASSERT_NE(low, nullptr);
  ASSERT_NE(french, nullptr);
  ASSERT_NE(manual, nullptr);
  ASSERT_NE(high, nullptr);
  EXPECT_NE(low->id, high->id);
  const auto declarations = [](const SwitchingSet* set) -> const auto& {
    return std::get<HlsTrackExtension>(set->tracks.front()->extension)
        .embedded_audio_declarations;
  };
  EXPECT_EQ(declarations(low), declarations(high));
  EXPECT_EQ(declarations(low), declarations(manual));
  EXPECT_NE(declarations(low), declarations(french));
  EXPECT_NE(french, low);
  EXPECT_NE(manual, low);
  EXPECT_TRUE(low->is_default);
  EXPECT_TRUE(low->autoselect);
  EXPECT_FALSE(manual->is_default);
  EXPECT_FALSE(manual->autoselect);
}

TEST(HlsParserTest, AnonymousAudioIdentitySurvivesGroupChangesAndLongNames) {
  const auto group = [](std::string_view id) {
    const std::string tag =
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"" + std::string(id) + "\",NAME=\"";
    return tag + "English\",LANGUAGE=\"en\"\n" + tag +
           std::string(kMaxIdBytes, 'x') + "\",LANGUAGE=\"es\"\n";
  };
  const std::string video =
      "#EXT-X-STREAM-INF:BANDWIDTH=300000,AUDIO=\"current\"\nlow.m3u8\n";
  auto before =
      ParseHlsPlaylist("#EXTM3U\n" + group("alpha") + group("current") + video);
  auto after =
      ParseHlsPlaylist("#EXTM3U\n" + group("current") + group("zulu") + video);
  ASSERT_TRUE(before.ok()) << before.status();
  ASSERT_TRUE(after.ok()) << after.status();
  const auto track = HlsEmbeddedAudioTrackId("current");
  const auto* original = before->periods.front()->FindSwitchingSetOf(track);
  const auto* updated = after->periods.front()->FindSwitchingSetOf(track);
  ASSERT_NE(original, nullptr);
  ASSERT_NE(updated, nullptr);
  EXPECT_EQ(original->id, updated->id);
  EXPECT_EQ(*original->tracks.front(), *updated->tracks.front());
}

TEST(HlsParserTest, KeepsTheExternalAudioWhenAMuxedDeclarationRepeatsItsId) {
  const std::string tag =
      R"(#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="Main")";
  const std::string muxed = tag + ",DEFAULT=YES\n";
  const std::string external = tag + ",URI=\"main.m3u8\"\n";
  for (const auto& declarations : {muxed + external, external + muxed}) {
    SCOPED_TRACE(declarations);
    auto parsed = ParseHlsPlaylist(
        "#EXTM3U\n" + declarations +
        "#EXT-X-STREAM-INF:BANDWIDTH=300000,AUDIO=\"aud\"\nvideo.m3u8\n");
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    const auto id = HlsRenditionSwitchingSetId({.type = RenditionType::kAudio,
                                                .group_id = "aud",
                                                .name = "Main",
                                                .language = "",
                                                .characteristics = ""});
    const auto* set = parsed->periods.front()->FindSwitchingSet(id);
    ASSERT_NE(set, nullptr);
    ASSERT_EQ(set->tracks.size(), 1U);
    EXPECT_FALSE(set->is_default);
    EXPECT_FALSE(set->tracks.front()->IsMuxedAudio());
    ASSERT_TRUE(set->tracks.front()->segments.Location().has_value());
    EXPECT_EQ(set->tracks.front()->segments.Location()->uri, "main.m3u8");
  }
}

TEST(HlsParserTest, RetainsAlternateVideoRenditionsAndVariantGroup) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"angles\",NAME=\"Main\","
      "DEFAULT=YES,AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=VIDEO,GROUP-ID=\"angles\",NAME=\"Other\","
      "LANGUAGE=\"en\",ASSOC-LANGUAGE=\"es\","
      "CHARACTERISTICS=\"public.accessibility.sign-language\","
      "URI=\"other.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,VIDEO=\"angles\"\nmain.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000\nplain.m3u8\n";
  const auto parsed = ParseHlsPlaylist(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->renditions.size(), 2U);
  const HlsRendition& main = parsed->hls->renditions[0];
  EXPECT_EQ(main.type, RenditionType::kVideo);
  EXPECT_EQ(main.group_id, "angles");
  EXPECT_EQ(main.name, "Main");
  EXPECT_TRUE(main.is_default);
  EXPECT_TRUE(main.autoselect);
  EXPECT_FALSE(main.uri.has_value());
  const HlsRendition& other = parsed->hls->renditions[1];
  EXPECT_EQ(other.type, RenditionType::kVideo);
  EXPECT_EQ(other.uri, "other.m3u8");
  EXPECT_EQ(other.language, "en");
  EXPECT_EQ(other.associated_language, "es");
  EXPECT_EQ(other.characteristics,
            std::vector<std::string>{"public.accessibility.sign-language"});
  const Period& period = *parsed->periods.front();
  ASSERT_EQ(period.switching_sets.size(), 1U);
  const SwitchingSet* variants =
      period.FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(variants, nullptr);
  ASSERT_EQ(variants->tracks.size(), 2U);
  const auto* first =
      std::get_if<HlsTrackExtension>(&variants->tracks[0]->extension);
  const auto* second =
      std::get_if<HlsTrackExtension>(&variants->tracks[1]->extension);
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(first->video_group, "angles");
  EXPECT_FALSE(second->video_group.has_value());
  const auto initial = RefreshPresentation(nullptr, *parsed);
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto refreshed = RefreshPresentation(*initial, *parsed);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ(*initial, *refreshed);
}

TEST(HlsParserTest, ParsesMediaSegmentsAndSplitsPeriodsAtDiscontinuities) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:5\n#EXT-X-MEDIA-SEQUENCE:17\n"
      "#EXTINF:4.5,first\na.ts\n#EXT-X-DISCONTINUITY\n"
      "#EXTINF:3,second\nb.ts\n#EXT-X-ENDLIST\n";
  HlsParserOptions options;
  options.base_uri = "https://example.test/media/index.m3u8";
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->type, PresentationType::kStatic);
  ASSERT_EQ(parsed->periods.size(), 2U);
  EXPECT_EQ(parsed->periods[0]->id, HlsPeriodId(0));
  EXPECT_EQ(parsed->periods[1]->id, HlsPeriodId(1));
  const Track& first = *parsed->periods[0]->switching_sets[0]->tracks[0];
  ASSERT_TRUE(first.segments.is_resolved());
  EXPECT_EQ(first.segments.Index()->At(0).sequence_number, 17);
  EXPECT_EQ(first.segments.Index()->At(0).uri,
            "https://example.test/media/a.ts");
  EXPECT_EQ(first.segments.Index()->At(0).duration,
            penumbra::TimeDelta::FromMicroseconds(4'500'000));
}

TEST(HlsParserTest, AlignsPeriodsByDiscontinuitySequenceAcrossSegmentCounts) {
  const auto first = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DISCONTINUITY-SEQUENCE:7\n"
      "#EXTINF:4,a\na0.ts\n#EXTINF:4,b\na1.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,c\na2.ts\n");
  const auto second = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DISCONTINUITY-SEQUENCE:7\n"
      "#EXTINF:4,a\nb0.ts\n#EXTINF:2,b\nb1.ts\n#EXTINF:2,c\nb2.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,d\nb3.ts\n");
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_EQ(first->periods.size(), 2U);
  ASSERT_EQ(second->periods.size(), 2U);
  EXPECT_EQ(first->periods[1]->id, HlsPeriodId(8));
  EXPECT_EQ(second->periods[1]->id, HlsPeriodId(8));
  EXPECT_EQ(first->periods[1]->start, second->periods[1]->start);
  EXPECT_EQ(first->periods[1]->start,
            penumbra::MediaTime::FromMicroseconds(8'000'000));
  EXPECT_EQ(first->periods[1]
                ->switching_sets[0]
                ->tracks[0]
                ->segments.Index()
                ->At(0)
                .sequence_number,
            2);
  EXPECT_EQ(second->periods[1]
                ->switching_sets[0]
                ->tracks[0]
                ->segments.Index()
                ->At(0)
                .sequence_number,
            3);
}

TEST(HlsParserTest, JoinsMediaPeriodsIntoOneTrackWithTheWholeIndex) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:5\n"
      "#EXT-X-DISCONTINUITY-SEQUENCE:3\n"
      "#EXTINF:4,a\na0.ts\n#EXTINF:4,b\na1.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,c\nb0.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:2,d\nc0.ts\n#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 3U);
  const auto joined =
      JoinHlsMediaPeriods(std::make_shared<const Presentation>(*parsed));
  ASSERT_EQ(joined->periods.size(), 3U);
  for (std::size_t period = 0; period < joined->periods.size(); ++period) {
    EXPECT_EQ(joined->periods[period]->id, parsed->periods[period]->id);
    EXPECT_EQ(joined->periods[period]->start, parsed->periods[period]->start);
    ASSERT_EQ(joined->periods[period]->switching_sets.size(), 1U);
    ASSERT_EQ(joined->periods[period]->switching_sets[0]->tracks.size(), 1U);
    const Track& track = *joined->periods[period]->switching_sets[0]->tracks[0];
    EXPECT_EQ(track.id, TrackId("hls/media"));
    const SegmentIndex* index = track.segments.Index();
    ASSERT_NE(index, nullptr);
    ASSERT_EQ(index->size(), 4U);
    EXPECT_EQ(index->FirstSequenceNumber(), 5);
    EXPECT_EQ(index->At(0).uri, "a0.ts");
    EXPECT_EQ(index->At(1).discontinuity_sequence, 3);
    EXPECT_EQ(index->At(2).uri, "b0.ts");
    EXPECT_EQ(index->At(2).discontinuity_sequence, 4);
    EXPECT_EQ(index->At(3).uri, "c0.ts");
    EXPECT_EQ(index->At(3).discontinuity_sequence, 5);
    EXPECT_EQ(index->End(), penumbra::MediaTime::FromSeconds(14));
  }
  const auto again = JoinHlsMediaPeriods(joined);
  EXPECT_EQ(again, joined);
}

TEST(HlsParserTest, LeavesPresentationsWithoutSeveralMediaPeriodsUnjoined) {
  const auto single = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4,a\na.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(single.ok()) << single.status();
  const auto shared_single = std::make_shared<const Presentation>(*single);
  EXPECT_EQ(JoinHlsMediaPeriods(shared_single), shared_single);

  const auto master = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000000\nv.m3u8\n");
  ASSERT_TRUE(master.ok()) << master.status();
  const auto shared_master = std::make_shared<const Presentation>(*master);
  EXPECT_EQ(JoinHlsMediaPeriods(shared_master), shared_master);
  EXPECT_EQ(JoinHlsMediaPeriods(nullptr), nullptr);
}

TEST(HlsParserTest, AppliesQueryAndImportedVariablesAndRejectsUndefinedNames) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-DEFINE:QUERYPARAM=token\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{token}/video.m3u8\n";
  HlsParserOptions options;
  options.query_parameters.emplace("token", "a1");
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto invalid = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{missing}.m3u8\n");
  EXPECT_FALSE(invalid.ok());
  EXPECT_NE(invalid.status().message().find("line 3 URI"), std::string::npos);
  HlsParserOptions imported;
  imported.imported_variables.emplace("host", "cdn.test");
  const auto with_import = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:IMPORT=host\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://{host}/video.m3u8\n",
      imported);
  EXPECT_TRUE(with_import.ok()) << with_import.status();
}

TEST(HlsParserTest, MultivariantPlaylistRetainsDefinedVariables) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:NAME=\"host\",VALUE=\"cdn.test\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://{$host}/video.m3u8\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->variables.size(), 1U);
  EXPECT_EQ(parsed->hls->variables.at("host"), "cdn.test");
}

TEST(HlsParserTest, MediaPlaylistDoesNotExportImportedVariables) {
  HlsParserOptions options;
  options.base_uri = "https://cdn.test/media.m3u8";
  options.imported_variables.emplace("host", "cdn.test");
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:IMPORT=\"host\"\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\nhttps://{$host}/segment.ts\n",
      options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  EXPECT_TRUE(parsed->hls->variables.empty());
}

TEST(HlsParserTest, ExpandsStandardVariableReferencesInPlaylistUris) {
  HlsParserOptions options;
  options.query_parameters.emplace("token", "a1");
  const auto master = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:QUERYPARAM=\"token\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{$token}/{$token}.m3u8\n",
      options);
  ASSERT_TRUE(master.ok()) << master.status();
  const auto* video =
      master->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_TRUE(video->tracks[0]->segments.Location().has_value());
  EXPECT_EQ(video->tracks[0]->segments.Location()->uri,
            "https://cdn.test/a1/a1.m3u8");

  options.imported_variables.emplace("host", "cdn.test");
  const auto media = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:IMPORT=\"host\"\n"
      "#EXT-X-TARGETDURATION:5\n#EXTINF:5,\n"
      "https://{$host}/segment.ts\n#EXT-X-ENDLIST\n",
      options);
  ASSERT_TRUE(media.ok()) << media.status();
  EXPECT_EQ(media->periods[0]
                ->switching_sets[0]
                ->tracks[0]
                ->segments.Index()
                ->At(0)
                .uri,
            "https://cdn.test/segment.ts");

  const auto undefined = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{$missing}.m3u8\n");
  EXPECT_FALSE(undefined.ok());
}

TEST(HlsParserTest, PreservesUnmatchedBracesAfterVariableReferences) {
  HlsParserOptions options;
  options.query_parameters.emplace("token", "a1");
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:QUERYPARAM=\"token\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{token}/{$token}/open-{tail{\n",
      options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* video =
      parsed->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_TRUE(video->tracks[0]->segments.Location().has_value());
  EXPECT_EQ(video->tracks[0]->segments.Location()->uri,
            "https://cdn.test/a1/a1/open-{tail{");
}

TEST(HlsParserTest, ExpandsStandardReferencesAfterLiteralOpeningBraces) {
  HlsParserOptions options;
  options.query_parameters.emplace("token", "a1");
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-DEFINE:QUERYPARAM=\"token\"\n"
      "#EXT-X-SESSION-DATA:DATA-ID=\"example\",URI=\"open-{{$token}\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{token}/open-{{$token}/x{prefix-{$token}\n",
      options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->session_data.size(), 1U);
  EXPECT_EQ(parsed->hls->session_data[0].uri, "open-{a1");
  const auto* video =
      parsed->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_TRUE(video->tracks[0]->segments.Location().has_value());
  EXPECT_EQ(video->tracks[0]->segments.Location()->uri,
            "https://cdn.test/a1/open-{a1/x{prefix-a1");

  const auto undefined = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/open-{{$missing}\n");
  EXPECT_FALSE(undefined.ok());
  EXPECT_NE(undefined.status().message().find("undefined variable reference"),
            std::string::npos);
}

TEST(HlsParserTest, PreservesUnmatchedBracesInUriAttributes) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-SESSION-DATA:DATA-ID=\"example\",URI=\"https://cdn.test/open{\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/close}.m3u8\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->session_data.size(), 1U);
  EXPECT_EQ(parsed->hls->session_data[0].uri, "https://cdn.test/open{");
  const auto* video =
      parsed->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_TRUE(video->tracks[0]->segments.Location().has_value());
  EXPECT_EQ(video->tracks[0]->segments.Location()->uri,
            "https://cdn.test/close}.m3u8");
}

TEST(HlsParserTest, RejectsUnterminatedStandardVariableReferences) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{$token\n");
  EXPECT_FALSE(parsed.ok());
  EXPECT_NE(parsed.status().message().find("unterminated variable reference"),
            std::string::npos);
  const auto after_literal = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "https://cdn.test/{literal/{$token\n");
  EXPECT_FALSE(after_literal.ok());
  EXPECT_NE(
      after_literal.status().message().find("unterminated variable reference"),
      std::string::npos);
}

TEST(HlsParserTest, IgnoresUnknownTagsAndUnknownRequiredVariant) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-VENDOR-THING:yes\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\",REQ-FOO=YES\n"
      "ignored.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000,CODECS=\"avc1.64001f\",VENDOR=x\n"
      "kept.m3u8\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* video =
      parsed->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->tracks.size(), 1U);
  EXPECT_EQ(video->tracks[0]->bandwidth_bps, 2000);
}

TEST(HlsParserTest, KeepsRangesKeysGapsAndOnlyInterstitialDateRanges) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:5\n"
      "#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"10@2\"\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\",IV="
      "0x00000000000000000000000000000001\n"
      "#EXT-X-DATERANGE:ID=ordinary,CLASS=\"com.example.marker\",DURATION=2\n"
      "#EXT-X-DATERANGE:ID=ad1,CLASS=\"com.apple.hls.interstitial\",DURATION="
      "2\n"
      "#EXT-X-BYTERANGE:20@12\n#EXT-X-BITRATE:750\n#EXT-X-GAP\n"
      "#EXTINF:4,\nsegment.ts\n"
      "#EXT-X-ENDLIST\n";
  HlsParserOptions options;
  options.base_uri = "https://example.test/media/list.m3u8";
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->ad_breaks.size(), 1U);
  EXPECT_EQ(parsed->ad_breaks[0].id, "ad1");
  const Track& track = *parsed->periods[0]->switching_sets[0]->tracks[0];
  ASSERT_TRUE(track.segments.is_resolved());
  const SegmentIndex& index = *track.segments.Index();
  const Segment segment = index.At(0);
  EXPECT_TRUE(segment.gap);
  EXPECT_EQ(segment.bitrate_kbps, std::nullopt);
  ASSERT_TRUE(segment.byte_range.has_value());
  EXPECT_EQ(segment.byte_range->offset, 12);
  EXPECT_EQ(segment.byte_range->length, 20);
  ASSERT_TRUE(segment.init_index.has_value());
  EXPECT_EQ(index.InitSections()[*segment.init_index].uri,
            "https://example.test/media/init.mp4");
  ASSERT_TRUE(segment.key_index.has_value());
  EXPECT_EQ(index.KeyReferences()[*segment.key_index].uri,
            "https://example.test/media/key.bin");
  EXPECT_EQ(index.KeyReferences()[*segment.key_index].iv.size(), 16U);
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->date_ranges.size(), 2U);
  EXPECT_EQ(parsed->hls->date_ranges[0].attributes.at("CLASS"),
            "com.example.marker");
  EXPECT_EQ(parsed->hls->date_ranges[1].attributes.at("DURATION"), "2");
}

TEST(HlsParserTest, ParsesSampleEncryptionMethodsAndKeyFormatMetadata) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:5\n"
      "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"fairplay.key\","
      "KEYFORMAT=\"com.apple.streamingkeydelivery\","
      "KEYFORMATVERSIONS=\"1/2\"\n"
      "#EXTINF:4,\nsegment.ts\n"
      "#EXT-X-KEY:METHOD=SAMPLE-AES-CTR,URI=\"widevine.key\","
      "KEYFORMAT=\"urn:uuid:EDEF8BA9-79D6-4ACE-A3C8-27DCD51D21ED\"\n"
      "#EXTINF:4,\nsegment.m4s\n#EXT-X-ENDLIST\n";
  const auto parsed = ParseHlsPlaylist(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex& index = *parsed->periods.front()
                                   ->switching_sets.front()
                                   ->tracks.front()
                                   ->segments.Index();
  ASSERT_EQ(index.KeyReferences().size(), 2U);
  const KeyReference& sample_aes = index.KeyReferences()[0];
  EXPECT_EQ(sample_aes.method, KeyMethod::kSampleAes);
  EXPECT_EQ(sample_aes.key_system, KeySystem::kFairPlay);
  EXPECT_EQ(sample_aes.key_format, "com.apple.streamingkeydelivery");
  EXPECT_EQ(sample_aes.key_format_versions, "1/2");
  const KeyReference& sample_aes_ctr = index.KeyReferences()[1];
  EXPECT_EQ(sample_aes_ctr.method, KeyMethod::kSampleAesCtr);
  EXPECT_EQ(sample_aes_ctr.key_system, KeySystem::kWidevine);
  EXPECT_EQ(sample_aes_ctr.key_format,
            "urn:uuid:EDEF8BA9-79D6-4ACE-A3C8-27DCD51D21ED");
  EXPECT_EQ(sample_aes_ctr.key_format_versions, "1");
  EXPECT_EQ(index.At(0).key_index, 0U);
  EXPECT_EQ(index.At(1).key_index, 1U);
}

TEST(HlsParserTest, MapsSessionKeyFormatsAndWarnsForUnknownFormats) {
  constexpr std::string_view input =
      "#EXTM3U\n"
      "#EXT-X-SESSION-KEY:METHOD=AES-128,URI=\"identity.key\"\n"
      "#EXT-X-SESSION-KEY:METHOD=SAMPLE-AES,URI=\"widevine.key\","
      "KEYFORMAT=\"urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed\"\n"
      "#EXT-X-SESSION-KEY:METHOD=SAMPLE-AES,URI=\"fairplay.key\","
      "KEYFORMAT=\"com.apple.streamingkeydelivery\"\n"
      "#EXT-X-SESSION-KEY:METHOD=SAMPLE-AES-CTR,URI=\"playready.key\","
      "KEYFORMAT=\"com.microsoft.playready\"\n"
      "#EXT-X-SESSION-KEY:METHOD=SAMPLE-AES,URI=\"vendor.key\","
      "KEYFORMAT=\"com.example.unknown\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "media.m3u8\n";
  std::vector<std::string> warnings;
  HlsParserOptions options;
  options.warning_sink = [&warnings](std::string_view warning) {
    warnings.emplace_back(warning);
  };
  const auto parsed = ParseHlsPlaylist(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  const std::vector<KeyReference>& keys = parsed->hls->session_keys;
  ASSERT_EQ(keys.size(), 5U);
  EXPECT_EQ(keys[0].key_format, "identity");
  EXPECT_EQ(keys[0].key_format_versions, "1");
  EXPECT_EQ(keys[0].key_system, KeySystem::kIdentity);
  EXPECT_EQ(keys[1].key_system, KeySystem::kWidevine);
  EXPECT_EQ(keys[2].key_system, KeySystem::kFairPlay);
  EXPECT_EQ(keys[3].key_system, KeySystem::kPlayReady);
  EXPECT_EQ(keys[4].key_system, KeySystem::kUnknown);
  EXPECT_EQ(keys[4].key_format, "com.example.unknown");
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_NE(warnings.front().find("unknown key system"), std::string::npos);
}

TEST(HlsParserTest, RejectsEmptyKeyFormatVersions) {
  for (const std::string_view tag : {"EXT-X-KEY", "EXT-X-SESSION-KEY"}) {
    const std::string input =
        "#EXTM3U\n#" + std::string(tag) +
        ":METHOD=AES-128,URI=\"key\",KEYFORMATVERSIONS=\"\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=1000\nmedia.m3u8\n";
    const auto parsed = ParseHlsPlaylist(input);
    ASSERT_FALSE(parsed.ok()) << tag;
    EXPECT_NE(parsed.status().message().find("KEYFORMATVERSIONS"),
              std::string_view::npos);
  }
}

TEST(HlsParserTest, RetainsUnknownKeyFormatAsEncryptedWithoutWarningSink) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"vendor.key\","
      "KEYFORMAT=\"com.example.unknown\"\n"
      "#EXTINF:4,\nsegment.ts\n#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex& index = *parsed->periods.front()
                                   ->switching_sets.front()
                                   ->tracks.front()
                                   ->segments.Index();
  const Segment segment = index.At(0);
  ASSERT_TRUE(segment.key_index.has_value());
  const KeyReference& key = index.KeyReferences()[*segment.key_index];
  EXPECT_EQ(key.key_format, "com.example.unknown");
  EXPECT_EQ(key.key_system, KeySystem::kUnknown);
}

TEST(HlsParserTest, ReanchorsDateRangesAndMergesUpdatesById) {
  const std::string first_playlist =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\",DURATION=2,"
      "SCTE35-OUT=\"/DAv///////////w==\",X-CUSTOM=one\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:05.250Z\n"
      "#EXTINF:4,second\nb.ts\n";
  const auto first = ParseHlsPlaylist(first_playlist);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_EQ(first->ad_breaks.size(), 1U);
  EXPECT_EQ(first->ad_breaks[0].start,
            penumbra::MediaTime::FromMicroseconds(1'250'000));
  ASSERT_TRUE(
      first->periods[0]->switching_sets[0]->tracks[0]->segments.is_resolved());
  EXPECT_EQ(first->periods[0]
                ->switching_sets[0]
                ->tracks[0]
                ->segments.Index()
                ->At(0)
                .program_date_time,
            absl::FromUnixMillis(1'704'067'200'000));
  EXPECT_EQ(ProgramDateTimeAt(*first,
                              penumbra::MediaTime::FromMicroseconds(4'125'000)),
            absl::FromUnixMillis(1'704'067'205'375));

  const auto base = RefreshPresentation(nullptr, *first);
  ASSERT_TRUE(base.ok()) << base.status();
  const std::string update_playlist =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\",DURATION=2,"
      "END-DATE=\"2024-01-01T00:00:03.250Z\","
      "SCTE35-OUT=\"/DAv///////////w==\",X-CUSTOM=one\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:05.250Z\n"
      "#EXTINF:4,second\nb.ts\n";
  const auto update = ParseHlsPlaylist(update_playlist);
  ASSERT_TRUE(update.ok()) << update.status();
  const auto merged = RefreshPresentation(*base, *update);
  ASSERT_TRUE(merged.ok()) << merged.status();
  ASSERT_EQ((*merged)->hls->date_ranges.size(), 1U);
  EXPECT_EQ((*merged)->hls->date_ranges[0].attributes.at("END-DATE"),
            "2024-01-01T00:00:03.250Z");

  const auto conflict = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\",DURATION=2,"
      "SCTE35-OUT=\"different\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:05.250Z\n"
      "#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(conflict.ok()) << conflict.status();
  std::vector<std::string> warnings;
  const auto non_strict = RefreshPresentation(
      *base, *conflict, [&warnings](std::string_view warning) {
        warnings.emplace_back(warning);
      });
  ASSERT_TRUE(non_strict.ok()) << non_strict.status();
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_NE(warnings.front().find("SCTE35-OUT"), std::string::npos);
  EXPECT_EQ((*non_strict)->hls->date_ranges[0].attributes.at("SCTE35-OUT"),
            "different");
  HlsParserOptions strict_options;
  strict_options.strict = true;
  const auto strict_conflict = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\",DURATION=2,"
      "SCTE35-OUT=\"different\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:05.250Z\n"
      "#EXTINF:4,second\nb.ts\n",
      strict_options);
  ASSERT_TRUE(strict_conflict.ok()) << strict_conflict.status();
  EXPECT_FALSE(RefreshPresentation(*base, *strict_conflict).ok());
}

TEST(HlsParserTest, MergesRepeatedDateRangeTagsWithinAPlaylist) {
  constexpr std::string_view playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00Z\n"
      "#EXTINF:4,\na.ts\n"
      "#EXT-X-DATERANGE:ID=ad,END-DATE=\"2024-01-01T00:00:03.250Z\","
      "DURATION=2\n"
      "#EXTINF:4,\nb.ts\n";
  const auto parsed = ParseHlsPlaylist(playlist);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->date_ranges.size(), 1U);
  EXPECT_EQ(parsed->hls->date_ranges[0].attributes.at("END-DATE"),
            "2024-01-01T00:00:03.250Z");
  ASSERT_EQ(parsed->ad_breaks.size(), 1U);
  EXPECT_EQ(parsed->ad_breaks[0].start,
            penumbra::MediaTime::FromMicroseconds(1'250'000));
  EXPECT_EQ(parsed->ad_breaks[0].duration, penumbra::TimeDelta::FromSeconds(2));
  HlsParserOptions strict_options;
  strict_options.strict = true;
  const auto strict = ParseHlsPlaylist(playlist, strict_options);
  ASSERT_TRUE(strict.ok()) << strict.status();
  EXPECT_EQ(strict->hls->date_ranges.size(), 1U);
  EXPECT_EQ(strict->ad_breaks.size(), 1U);
}

TEST(HlsParserTest, StrictClasslessDateRangesSurviveRefresh) {
  HlsParserOptions options;
  options.strict = true;
  constexpr std::string_view first_playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=\"marker\",START-DATE=\"2024-01-01T00:00:01Z\","
      "X-VALUE=\"one\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00Z\n"
      "#EXTINF:4,\na.ts\n";
  constexpr std::string_view update_playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=\"marker\",START-DATE=\"2024-01-01T00:00:01Z\","
      "END-DATE=\"2024-01-01T00:00:03Z\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00Z\n"
      "#EXTINF:4,\na.ts\n";
  const auto first = ParseHlsPlaylist(first_playlist, options);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_TRUE(first->ad_breaks.empty());
  const auto base = RefreshPresentation(nullptr, *first);
  ASSERT_TRUE(base.ok()) << base.status();
  const auto update = ParseHlsPlaylist(update_playlist, options);
  ASSERT_TRUE(update.ok()) << update.status();
  const auto merged = RefreshPresentation(*base, *update);
  ASSERT_TRUE(merged.ok()) << merged.status();
  ASSERT_EQ((*merged)->hls->date_ranges.size(), 1U);
  EXPECT_EQ((*merged)->hls->date_ranges[0].attributes.at("X-VALUE"), "one");
  EXPECT_EQ((*merged)->hls->date_ranges[0].attributes.at("END-DATE"),
            "2024-01-01T00:00:03Z");
  EXPECT_TRUE((*merged)->ad_breaks.empty());
}

TEST(HlsParserTest, StrictEndOnNextRequiresClassAndExcludesEndAndDuration) {
  HlsParserOptions options;
  options.strict = true;
  const std::string prefix =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=\"marker\",START-DATE=\"2024-01-01T00:00:01Z\",";
  const std::string suffix =
      "\n#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00Z\n"
      "#EXTINF:4,\na.ts\n";
  constexpr std::string_view end_date =
      "CLASS=\"example\",END-ON-NEXT=YES,"
      "END-DATE=\"2024-01-01T00:00:02Z\"";
  const auto parse = [&](std::string_view attributes) {
    std::string playlist = prefix;
    playlist.append(attributes);
    playlist.append(suffix);
    return ParseHlsPlaylist(playlist, options);
  };
  for (const std::string_view attributes : std::array<std::string_view, 5>{
           "END-ON-NEXT=YES", "END-ON-NEXT=NO",
           "CLASS=\"example\",END-ON-NEXT=NO",
           "CLASS=\"example\",END-ON-NEXT=YES,DURATION=1", end_date}) {
    EXPECT_FALSE(parse(attributes).ok()) << attributes;
  }
  EXPECT_TRUE(parse("CLASS=\"example\",END-ON-NEXT=YES").ok());
}

TEST(HlsParserTest, StrictRefreshValidatesMergedEndOnNextAttributes) {
  constexpr std::string_view first_playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-START:TIME-OFFSET=-2\n"
      "#EXT-X-DATERANGE:ID=marker,CLASS=\"example\",END-ON-NEXT=YES\n"
      "#EXTINF:4,\na.ts\n";
  HlsParserOptions options;
  options.strict = true;
  const auto first = ParseHlsPlaylist(first_playlist, options);
  ASSERT_TRUE(first.ok()) << first.status();
  const auto base = RefreshPresentation(nullptr, *first);
  ASSERT_TRUE(base.ok()) << base.status();

  for (const std::string_view attribute :
       {"DURATION=1", "END-DATE=\"2024-01-01T00:00:02Z\""}) {
    const std::string update_playlist =
        "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
        "#EXT-X-DATERANGE:ID=marker," +
        std::string(attribute) + "\n#EXTINF:4,\na.ts\n";
    const auto update = ParseHlsPlaylist(update_playlist, options);
    ASSERT_TRUE(update.ok()) << update.status();
    const auto result = RefreshPresentation(*base, *update);
    EXPECT_FALSE(result.ok()) << attribute;
    EXPECT_NE(result.status().message().find("END-ON-NEXT"),
              std::string_view::npos);

    options.strict = false;
    const auto permissive_update = ParseHlsPlaylist(update_playlist, options);
    ASSERT_TRUE(permissive_update.ok()) << permissive_update.status();
    const auto permissive = RefreshPresentation(*base, *permissive_update);
    ASSERT_TRUE(permissive.ok()) << permissive.status();
    options.strict = true;
  }

  const auto valid_update = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=marker,X-EXAMPLE=\"value\"\n"
      "#EXTINF:4,\na.ts\n",
      options);
  ASSERT_TRUE(valid_update.ok()) << valid_update.status();
  const auto valid = RefreshPresentation(*base, *valid_update);
  ASSERT_TRUE(valid.ok()) << valid.status();
  EXPECT_EQ((*valid)->hls->date_ranges[0].attributes.at("END-ON-NEXT"), "YES");
  EXPECT_EQ((*valid)->hls->date_ranges[0].attributes.at("X-EXAMPLE"), "value");

  const auto with_duration = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=marker,CLASS=\"example\",DURATION=1\n"
      "#EXTINF:4,\na.ts\n",
      options);
  ASSERT_TRUE(with_duration.ok()) << with_duration.status();
  const auto duration_base = RefreshPresentation(nullptr, *with_duration);
  ASSERT_TRUE(duration_base.ok()) << duration_base.status();
  EXPECT_FALSE(RefreshPresentation(*duration_base, *first).ok());

  const HlsParserOptions permissive_options;
  const auto invalid_previous = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=marker,CLASS=\"example\",END-ON-NEXT=YES,"
      "DURATION=1\n"
      "#EXTINF:4,\na.ts\n",
      permissive_options);
  ASSERT_TRUE(invalid_previous.ok()) << invalid_previous.status();
  const auto permissive_base = RefreshPresentation(nullptr, *invalid_previous);
  ASSERT_TRUE(permissive_base.ok()) << permissive_base.status();
  const auto strict_without_range = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\na.ts\n",
      options);
  ASSERT_TRUE(strict_without_range.ok()) << strict_without_range.status();
  EXPECT_FALSE(
      RefreshPresentation(*permissive_base, *strict_without_range).ok());

  const auto permissive_without_range =
      ParseHlsPlaylist("#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXTINF:4,\na.ts\n",
                       permissive_options);
  ASSERT_TRUE(permissive_without_range.ok())
      << permissive_without_range.status();
  const auto relaxed = RefreshPresentation(*base, *permissive_without_range);
  ASSERT_TRUE(relaxed.ok()) << relaxed.status();
  ASSERT_TRUE((*relaxed)->hls.has_value());
  EXPECT_FALSE((*relaxed)->hls->strict_date_ranges);
  EXPECT_EQ((*relaxed)->hls->start_offset, (*base)->hls->start_offset);
}

TEST(HlsParserTest, RepeatedDateRangeConflictFollowsStrictMode) {
  constexpr std::string_view playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=marker,CLASS=\"example\",X-VALUE=one\n"
      "#EXT-X-DATERANGE:ID=marker,X-VALUE=two\n"
      "#EXTINF:4,\na.ts\n";
  std::vector<std::string> warnings;
  HlsParserOptions options;
  options.warning_sink = [&warnings](std::string_view warning) {
    warnings.emplace_back(warning);
  };
  const auto parsed = ParseHlsPlaylist(playlist, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->hls->date_ranges.size(), 1U);
  EXPECT_EQ(parsed->hls->date_ranges[0].attributes.at("X-VALUE"), "two");
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_NE(warnings[0].find("X-VALUE"), std::string::npos);
  options.strict = true;
  EXPECT_FALSE(ParseHlsPlaylist(playlist, options).ok());
}

TEST(HlsParserTest, RepeatedInterstitialRetainsItsOriginalFallbackStart) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,\na.ts\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\"\n"
      "#EXTINF:4,\nb.ts\n"
      "#EXT-X-DATERANGE:ID=ad,DURATION=2\n"
      "#EXTINF:4,\nc.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->ad_breaks.size(), 1U);
  EXPECT_EQ(parsed->ad_breaks[0].start, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(parsed->ad_breaks[0].duration, penumbra::TimeDelta::FromSeconds(2));
}

TEST(HlsParserTest, ConflictingDateRangeClassRemovesInterstitial) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\"\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"example\"\n"
      "#EXTINF:4,\na.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->hls->date_ranges.size(), 1U);
  EXPECT_EQ(parsed->hls->date_ranges[0].attributes.at("CLASS"), "example");
  EXPECT_TRUE(parsed->ad_breaks.empty());
}

TEST(HlsParserTest, MapsInterstitialDatesUsingTheLatestApplicableAnchor) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=first,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\"\n"
      "#EXT-X-DATERANGE:ID=second,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:05.375Z\"\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:05.250Z\n"
      "#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->ad_breaks.size(), 2U);
  EXPECT_EQ(parsed->ad_breaks[0].start,
            penumbra::MediaTime::FromMicroseconds(1'250'000));
  EXPECT_EQ(parsed->ad_breaks[1].start,
            penumbra::MediaTime::FromMicroseconds(4'125'000));
  EXPECT_EQ(ProgramDateTimeAt(*parsed, parsed->ad_breaks[1].start),
            absl::FromUnixMillis(1'704'067'205'375));
}

TEST(HlsParserTest, MapsInterstitialDateBeforeTheFirstAnchor) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls.interstitial\","
      "START-DATE=\"2024-01-01T00:00:01.250Z\"\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:04.000Z\n"
      "#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->ad_breaks.size(), 1U);
  EXPECT_EQ(parsed->ad_breaks[0].start,
            penumbra::MediaTime::FromMicroseconds(1'250'000));
}

TEST(HlsParserTest, MapsSegmentsBeforeTheFirstProgramDateTime) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:2.125,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n"
      "#EXTINF:1.500,second\nb.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:04.000Z\n"
      "#EXTINF:4,third\nc.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:10.000Z\n"
      "#EXTINF:4,fourth\nd.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(
      ProgramDateTimeAt(*parsed, penumbra::MediaTime::FromMicroseconds(0)),
      absl::FromUnixMillis(1'704'067'200'375));
  EXPECT_EQ(ProgramDateTimeAt(*parsed,
                              penumbra::MediaTime::FromMicroseconds(2'250'000)),
            absl::FromUnixMillis(1'704'067'202'625));
  EXPECT_EQ(ProgramDateTimeAt(*parsed,
                              penumbra::MediaTime::FromMicroseconds(3'625'000)),
            absl::FromUnixMillis(1'704'067'204'000));
  EXPECT_EQ(ProgramDateTimeAt(*parsed,
                              penumbra::MediaTime::FromMicroseconds(7'625'000)),
            absl::FromUnixMillis(1'704'067'210'000));
}

TEST(HlsParserTest, LeavesProgramDateTimeAbsentWithoutAnAnchor) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_FALSE(
      ProgramDateTimeAt(*parsed, penumbra::MediaTime::FromMicroseconds(0)));
}

TEST(HlsParserTest, TimelineStartDateIsTheDateOfPresentationTimeZero) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:2.125,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n"
      "#EXTINF:1.500,second\nb.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:04.000Z\n"
      "#EXTINF:4,third\nc.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(TimelineStartDate(*parsed),
            absl::FromUnixMillis(1'704'067'200'375));
  EXPECT_EQ(TimelineStartDate(*parsed),
            ProgramDateTimeAt(*parsed, penumbra::MediaTime::Zero()));
}

TEST(HlsParserTest, TimelineStartDateUsesTheEarliestSegmentAnchor) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.250Z\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-03-01T12:00:00.000Z\n"
      "#EXTINF:4,second\nb.ts\n#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(TimelineStartDate(*parsed),
            absl::FromUnixMillis(1'704'067'200'250));
}

TEST(HlsParserTest, TimelineStartDateIsAbsentWithoutAnAnchor) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_FALSE(TimelineStartDate(*parsed));
}

TEST(HlsParserTest, TimelineStartDateIsAbsentForEmptyAndNonHlsPresentations) {
  Presentation presentation;
  EXPECT_FALSE(TimelineStartDate(presentation));
  presentation.protocol = Protocol::kDash;
  EXPECT_FALSE(TimelineStartDate(presentation));
}

TEST(HlsParserTest, ProgramDateTimeFollowsRoundedPresentationTimeline) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:00.000Z\n";
  for (int i = 0; i < 3000; ++i) {
    playlist += "#EXTINF:1.0000005,\na.ts\n";
  }
  playlist +=
      "#EXT-X-DISCONTINUITY\n"
      "#EXTINF:1.0000005,\nb.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T01:00:00.000Z\n"
      "#EXTINF:1.0000005,\nc.ts\n"
      "#EXTINF:1.0000005,\nd.ts\n#EXT-X-ENDLIST\n";
  const auto parsed = ParseHlsPlaylist(playlist);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->periods.size(), 2U);
  const auto& second_period = *parsed->periods[1];
  const SegmentIndex* index =
      second_period.switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  ASSERT_EQ(index->size(), 3U);
  const auto first = index->At(0).start;
  const auto anchor = index->At(1).start;
  const auto after_anchor = index->At(2).start;
  EXPECT_EQ(ProgramDateTimeAt(*parsed, first),
            absl::FromUnixMillis(1'704'067'200'000) +
                absl::Microseconds(first.InMicroseconds()));
  EXPECT_EQ(ProgramDateTimeAt(*parsed, after_anchor),
            absl::FromUnixMillis(1'704'070'800'000) +
                absl::Microseconds((after_anchor - anchor).InMicroseconds()));
}

TEST(HlsParserTest, RefreshFillsMissingProgramDateTimesFromLaterAnchor) {
  const auto initial = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto previous = RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(previous.ok()) << previous.status();
  const auto update = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-PROGRAM-DATE-TIME:2024-01-01T00:00:04.500Z\n"
      "#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(update.ok()) << update.status();
  const auto refreshed = RefreshPresentation(*previous, *update);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ(ProgramDateTimeAt(**refreshed,
                              penumbra::MediaTime::FromMicroseconds(125'000)),
            absl::FromUnixMillis(1'704'067'200'625));
}

TEST(HlsParserTest, RefreshRejectsSegmentsMovedAcrossDiscontinuityPeriods) {
  const auto initial = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto previous = RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(previous.ok()) << previous.status();

  const auto moved_earlier = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DISCONTINUITY-SEQUENCE:1\n"
      "#EXTINF:4,first\na.ts\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(moved_earlier.ok()) << moved_earlier.status();
  const auto earlier = RefreshPresentation(*previous, *moved_earlier);
  ASSERT_FALSE(earlier.ok());
  EXPECT_NE(earlier.status().message().find("discontinuity of segment 0"),
            std::string_view::npos);

  const auto tagged_earlier = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-DISCONTINUITY\n"
      "#EXTINF:4,first\na.ts\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(tagged_earlier.ok()) << tagged_earlier.status();
  const auto tagged = RefreshPresentation(*previous, *tagged_earlier);
  ASSERT_FALSE(tagged.ok());
  EXPECT_NE(tagged.status().message().find("discontinuity of segment 0"),
            std::string_view::npos);

  const auto moved_later = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(moved_later.ok()) << moved_later.status();
  const auto later = RefreshPresentation(*previous, *moved_later);
  ASSERT_FALSE(later.ok());
  EXPECT_NE(later.status().message().find("discontinuity of segment 1"),
            std::string_view::npos);
}

TEST(HlsParserTest, RefreshAcceptsUnchangedAndNewDiscontinuityPeriods) {
  const auto initial = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto previous = RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(previous.ok()) << previous.status();
  const auto update = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,second\nb.ts\n"
      "#EXT-X-DISCONTINUITY\n#EXTINF:4,third\nc.ts\n");
  ASSERT_TRUE(update.ok()) << update.status();
  const auto refreshed = RefreshPresentation(*previous, *update);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  EXPECT_EQ((*refreshed)->periods.size(), 3U);

  const auto disjoint = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:2\n#EXT-X-DISCONTINUITY-SEQUENCE:2\n"
      "#EXTINF:4,third\nc.ts\n");
  ASSERT_TRUE(disjoint.ok()) << disjoint.status();
  const auto replaced = RefreshPresentation(*previous, *disjoint);
  EXPECT_TRUE(replaced.ok()) << replaced.status();
}

TEST(HlsParserTest, RefreshUpdatesGapFlagsOnOverlappingSegments) {
  const auto initial = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-GAP\n#EXTINF:4,first\na.ts\n"
      "#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(initial.ok()) << initial.status();
  const auto previous = RefreshPresentation(nullptr, *initial);
  ASSERT_TRUE(previous.ok()) << previous.status();
  const auto update = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:4,first\na.ts\n"
      "#EXT-X-GAP\n#EXTINF:4,second\nb.ts\n");
  ASSERT_TRUE(update.ok()) << update.status();
  const auto refreshed = RefreshPresentation(*previous, *update);
  ASSERT_TRUE(refreshed.ok()) << refreshed.status();
  const SegmentIndex& before =
      *(*previous)->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  const SegmentIndex& after =
      *(*refreshed)->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  EXPECT_TRUE(before.At(0).gap);
  EXPECT_FALSE(before.At(1).gap);
  EXPECT_FALSE(after.At(0).gap);
  EXPECT_TRUE(after.At(1).gap);
  EXPECT_GT((*refreshed)->generation, (*previous)->generation);
}

TEST(HlsParserTest, CarriesActiveKeyIntoInitialisationSection) {
  HlsParserOptions options;
  options.base_uri = "https://example.test/media/list.m3u8";
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:5\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\"\n"
      "#EXT-X-MAP:URI=\"init.mp4\"\n"
      "#EXTINF:4,\nsegment.ts\n#EXT-X-ENDLIST\n",
      options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const Track& track = *parsed->periods[0]->switching_sets[0]->tracks[0];
  ASSERT_TRUE(track.segments.is_resolved());
  const SegmentIndex& index = *track.segments.Index();
  ASSERT_EQ(index.InitSections().size(), 1U);
  ASSERT_TRUE(index.InitSections()[0].key_index.has_value());
  EXPECT_EQ(index.InitSections()[0].key_index, index.At(0).key_index);
}

TEST(HlsParserTest, KeepsSessionSteeringAndLowLatencyModelFields) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-VERSION:9\n"
      "#EXT-X-INDEPENDENT-SEGMENTS\n"
      "#EXT-X-START:TIME-OFFSET=-15.25,PRECISE=YES\n"
      "#EXT-X-SESSION-DATA:DATA-ID=\"com.example.title\",VALUE=\"Film\","
      "LANGUAGE=\"en\"\n"
      "#EXT-X-SESSION-KEY:METHOD=AES-128,URI=\"key.bin\"\n"
      "#EXT-X-CONTENT-STEERING:SERVER-URI=\"steering.json\",PATHWAY-ID=\"a\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"English\","
      "LANGUAGE=\"en\",DEFAULT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"text\",NAME=\"English\","
      "LANGUAGE=\"en\",URI=\"text.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=3000000,AVERAGE-BANDWIDTH=2500000,"
      "CODECS=\"avc1.64001f,mp4a.40.2\",RESOLUTION=1920x1080,"
      "FRAME-RATE=59.94,SCORE=1.0,SUPPLEMENTAL-CODECS=\"avc1.64001f\","
      "PATHWAY-ID=\"cdn-a\",STABLE-VARIANT-ID=\"v720\","
      "HDCP-LEVEL=TYPE-1,AUDIO=\"audio\","
      "SUBTITLES=\"text\"\nvideo.m3u8\n"
      "#EXT-X-I-FRAME-STREAM-INF:BANDWIDTH=500000,URI=\"iframe.m3u8\"\n";
  HlsParserOptions options;
  options.base_uri = "https://media.example.test/master.m3u8";
  const auto parsed_master = ParseHlsPlaylist(master, options);
  ASSERT_TRUE(parsed_master.ok()) << parsed_master.status();
  ASSERT_TRUE(parsed_master->hls.has_value());
  EXPECT_TRUE(parsed_master->hls->independent_segments);
  EXPECT_EQ(parsed_master->hls->program_id, std::nullopt);
  EXPECT_EQ(parsed_master->hls->start_offset,
            penumbra::TimeDelta::FromMicroseconds(-15'250'000));
  EXPECT_TRUE(parsed_master->hls->start_time_precise);
  ASSERT_EQ(parsed_master->hls->session_data.size(), 1U);
  EXPECT_EQ(parsed_master->hls->session_data[0].value, "Film");
  ASSERT_EQ(parsed_master->hls->session_keys.size(), 1U);
  ASSERT_TRUE(parsed_master->hls->content_steering.has_value());
  EXPECT_EQ(parsed_master->hls->content_steering->server_uri,
            "https://media.example.test/steering.json");
  const auto* video =
      parsed_master->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->tracks.size(), 1U);
  const Track& track = *video->tracks[0];
  EXPECT_EQ(track.average_bandwidth_bps, 2'500'000);
  EXPECT_EQ(track.allowed_audio.size(), 1U);
  const auto* extension = std::get_if<HlsTrackExtension>(&track.extension);
  ASSERT_NE(extension, nullptr);
  EXPECT_EQ(extension->hdcp_level, HdcpLevel::kType1);
  EXPECT_EQ(extension->score, 1.0);
  EXPECT_EQ(extension->supplemental_codecs, "avc1.64001f");
  EXPECT_EQ(extension->pathway_id, "cdn-a");
  EXPECT_EQ(extension->stable_variant_id, "v720");
  ASSERT_EQ(parsed_master->periods[0]->trick_play.size(), 1U);
  ASSERT_EQ(parsed_master->periods[0]->switching_sets.size(), 3U);

  constexpr std::string_view media =
      "#EXTM3U\n#EXT-X-VERSION:9\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:40\n#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,"
      "CAN-SKIP-UNTIL=24.0,HOLD-BACK=12.0,PART-HOLD-BACK=1.5,"
      "CAN-SKIP-DATERANGES=YES\n#EXT-X-PART-INF:PART-TARGET=0.5\n"
      "#EXT-X-SKIP:SKIPPED-SEGMENTS=2\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"part40.0.m4s\",INDEPENDENT=YES\n"
      "#EXT-X-PRELOAD-HINT:TYPE=PART,URI=\"part42.0.m4s\","
      "BYTERANGE-START=100\n"
      "#EXT-X-RENDITION-REPORT:URI=\"audio.m3u8\",LAST-MSN=42,LAST-PART=0\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\"\n"
      "#EXTINF:4,segment\nsegment42.m4s\n#EXT-X-DISCONTINUITY\n"
      "#EXTINF:3,segment\nsegment43.m4s\n#EXT-X-ENDLIST\n";
  const auto parsed_media = ParseHlsPlaylist(media, options);
  ASSERT_TRUE(parsed_media.ok()) << parsed_media.status();
  ASSERT_TRUE(parsed_media->hls.has_value());
  EXPECT_EQ(parsed_media->hls->skipped_segments, 2);
  EXPECT_TRUE(parsed_media->hls->can_block_reload);
  EXPECT_TRUE(parsed_media->hls->can_skip_date_ranges);
  EXPECT_EQ(parsed_media->hls->can_skip_until,
            penumbra::TimeDelta::FromMicroseconds(24'000'000));
  EXPECT_EQ(parsed_media->hls->part_target_duration,
            penumbra::TimeDelta::FromMicroseconds(500'000));
  ASSERT_TRUE(parsed_media->hls->preload_hint.has_value());
  EXPECT_EQ(parsed_media->hls->preload_hint->byte_range_start, 100);
  ASSERT_EQ(parsed_media->hls->rendition_reports.size(), 1U);
  EXPECT_EQ(parsed_media->hls->rendition_reports[0].last_part, 0);
  ASSERT_EQ(parsed_media->periods.size(), 2U);
  const Segment first = parsed_media->periods[0]
                            ->switching_sets[0]
                            ->tracks[0]
                            ->segments.Index()
                            ->At(0);
  EXPECT_EQ(first.sequence_number, 42);
  ASSERT_EQ(first.hls_parts.size(), 1U);
  EXPECT_TRUE(first.hls_parts[0].independent);
}

TEST(HlsParserTest, ResolvesImplicitPartRangesFromPreviousPart) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"media.mp4\",BYTERANGE=\"10@5\"\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"media.mp4\",BYTERANGE=\"20\"\n"
      "#EXTINF:1,\nmedia.mp4\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"media.mp4\",BYTERANGE=\"5@30\"\n"
      "#EXT-X-PART:DURATION=0.5,URI=\"media.mp4\",BYTERANGE=\"3\"\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto segment =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index()->At(0);
  ASSERT_EQ(segment.hls_parts.size(), 2U);
  ASSERT_TRUE(segment.hls_parts[1].byte_range.has_value());
  EXPECT_EQ(segment.hls_parts[1].byte_range->offset, 15);
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_EQ(parsed->hls->trailing_parts.size(), 2U);
  ASSERT_TRUE(parsed->hls->trailing_parts[1].byte_range.has_value());
  EXPECT_EQ(parsed->hls->trailing_parts[1].byte_range->offset, 35);
}

TEST(HlsParserTest, RejectsInvalidImplicitAndOverflowingPartRanges) {
  for (const std::string_view parts : {
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10\"\n",
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10@0\"\n"
           "#EXT-X-PART:DURATION=0.5,URI=\"b\",BYTERANGE=\"10\"\n",
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10@0\"\n"
           "#EXTINF:1,\na\n"
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10\"\n",
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10@0\"\n"
           "#EXT-X-PART:DURATION=0.5,URI=\"a\"\n"
           "#EXT-X-PART:DURATION=0.5,URI=\"a\",BYTERANGE=\"10\"\n",
           "#EXT-X-PART:DURATION=0.5,URI=\"a\","
           "BYTERANGE=\"2@9223372036854775806\"\n",
       }) {
    const auto parsed =
        ParseHlsPlaylist(std::string("#EXTM3U\n#EXT-X-TARGETDURATION:4\n") +
                         std::string(parts) + "#EXTINF:1,\na\n");
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kInvalidArgument)
        << parts;
  }
}

TEST(HlsParserTest, ParsesLegacyProgrammeId) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-PROGRAM-ID:42\n"
      "#EXTINF:1,\nfirst.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  EXPECT_EQ(parsed->hls->program_id, 42);
  const auto invalid = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-PROGRAM-ID:invalid\n"
      "#EXTINF:1,\nfirst.ts\n");
  EXPECT_FALSE(invalid.ok());
}

TEST(HlsParserTest, PersistsBitrateUntilNextTag) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n"
      "#EXTINF:1,\nfirst.ts\n"
      "#EXT-X-BITRATE:750\n#EXTINF:1,\nsecond.ts\n"
      "#EXTINF:1,\nthird.ts\n"
      "#EXT-X-BYTERANGE:10@0\n#EXTINF:1,\nranged.ts\n"
      "#EXTINF:1,\nnext.ts\n"
      "#EXT-X-BITRATE:900\n#EXTINF:1,\nlast.ts\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const SegmentIndex* index =
      parsed->periods[0]->switching_sets[0]->tracks[0]->segments.Index();
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->At(0).bitrate_kbps, std::nullopt);
  EXPECT_EQ(index->At(1).bitrate_kbps, 750);
  EXPECT_EQ(index->At(2).bitrate_kbps, 750);
  EXPECT_EQ(index->At(3).bitrate_kbps, std::nullopt);
  EXPECT_EQ(index->At(4).bitrate_kbps, 750);
  EXPECT_EQ(index->At(5).bitrate_kbps, 900);
}

TEST(HlsParserTest, MasterPresentationTypeFollowsLoadedMediaPlaylists) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"avc1.64001f\"\n"
      "media.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000,CODECS=\"avc1.64001f\"\n"
      "media-hd.m3u8\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  Presentation master = *parsed;
  const std::array<PresentationType, 2> loaded_types = {
      PresentationType::kStatic, PresentationType::kDynamic};
  const std::array<PresentationType, 1> partial_types = {
      PresentationType::kStatic};
  EXPECT_FALSE(
      SetHlsPresentationTypeFromMediaPlaylists(master, partial_types).ok());
  ASSERT_TRUE(
      SetHlsPresentationTypeFromMediaPlaylists(master, loaded_types).ok());
  EXPECT_EQ(master.type, PresentationType::kDynamic);
  ASSERT_TRUE(master.live.has_value());
  const std::array<PresentationType, 2> static_types = {
      PresentationType::kStatic, PresentationType::kStatic};
  ASSERT_TRUE(
      SetHlsPresentationTypeFromMediaPlaylists(master, static_types).ok());
  EXPECT_EQ(master.type, PresentationType::kStatic);
  EXPECT_FALSE(master.live.has_value());
}

TEST(HlsParserTest, RetainsIFrameOnlyMediaPlaylistMode) {
  const auto parsed = ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-I-FRAMES-ONLY\n#EXTINF:1.0,frame\nframe.ts\n"
      "#EXT-X-ENDLIST\n");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const Track& track =
      *parsed->periods.front()->switching_sets.front()->tracks.front();
  const auto* extension = std::get_if<HlsTrackExtension>(&track.extension);
  ASSERT_NE(extension, nullptr);
  EXPECT_TRUE(extension->i_frames_only);
}

TEST(HlsParserGoldenTest, MatchesAppleStyleMultivariantModel) {
  HlsParserOptions options;
  options.base_uri = "https://media.example.test/master.m3u8";
  const auto parsed =
      ParseHlsPlaylist(ReadFixture("apple_multivariant.m3u8"), options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  EXPECT_EQ(TrackCountGolden(*parsed),
            ReadFixture("apple_multivariant.golden"));
}

TEST(HlsParserTest, SaturatesSegmentTimesInsteadOfOverflowing) {
  constexpr std::string_view input =
      "#EXTM3U\n#EXT-X-TARGETDURATION:10\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:222222222222222222222.0,\na.ts\n"
      "#EXTINF:222222222222222222222.0,\nb.ts\n#EXT-X-ENDLIST\n";
  const auto parsed = ParseHlsPlaylist(input);
  if (parsed.ok()) {
    EXPECT_GT(parsed->duration.InMicroseconds(), 0);
  }
}

TEST(HlsParserGoldenTest, MatchesAppleStyleEncryptedLowLatencyModel) {
  HlsParserOptions options;
  options.base_uri = "https://media.example.test/live/index.m3u8";
  const auto parsed =
      ParseHlsPlaylist(ReadFixture("apple_low_latency_media.m3u8"), options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  EXPECT_EQ(MediaGolden(*parsed),
            ReadFixture("apple_low_latency_media.golden"));
}

TEST(HlsPlaylistTest, RejectsSegmentDurationsBeyondTheMicrosecondRange) {
  EXPECT_FALSE(ParseHlsPlaylist("#EXTM3U\n#EXT-X-TARGETDURATION:10\n"
                                "#EXTINF:222222222222222225.0,\nsegment.ts\n")
                   .ok());
}

TEST(HlsParserTest, ChecksInterstitialOffsetConversionRange) {
  for (const std::string_view attribute :
       {"X-RESUME-OFFSET", "X-PLAYOUT-LIMIT"}) {
    const auto playlist = [attribute](std::string_view value) {
      return std::string(
                 "#EXTM3U\n#EXT-X-TARGETDURATION:5\n"
                 "#EXT-X-DATERANGE:ID=ad,CLASS=\"com.apple.hls."
                 "interstitial\",") +
             std::string(attribute) + "=" + std::string(value) +
             "\n#EXTINF:4,\nsegment.ts\n#EXT-X-ENDLIST\n";
    };
    for (const std::string_view value :
         {"-1", "9223372036854.775", "99999999999999999999"}) {
      const auto parsed = ParseHlsPlaylist(playlist(value));
      EXPECT_FALSE(parsed.ok()) << attribute << "=" << value;
      EXPECT_NE(parsed.status().message().find(attribute),
                std::string_view::npos);
    }
    for (const auto& [value, expected] : std::array{
             std::pair{"1.25", 1'250'000LL},
             std::pair{"9000000000000", 9'000'000'000'000'000'000LL},
             std::pair{"9223372036854.774", 9'223'372'036'854'773'760LL}}) {
      const auto parsed = ParseHlsPlaylist(playlist(value));
      ASSERT_TRUE(parsed.ok()) << parsed.status();
      ASSERT_EQ(parsed->ad_breaks.size(), 1U);
      const auto& offset = attribute == "X-RESUME-OFFSET"
                               ? parsed->ad_breaks[0].resume_offset
                               : parsed->ad_breaks[0].playout_limit;
      ASSERT_TRUE(offset.has_value());
      EXPECT_EQ(offset->InMicroseconds(), expected);
    }
  }
}

TEST(HlsParserTest, ChecksFrameRateConversionRange) {
  const auto playlist = [](std::string_view rate) {
    return std::string(
               "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000,"
               "CODECS=\"avc1.64001f\",FRAME-RATE=") +
           std::string(rate) + "\nvideo.m3u8\n";
  };
  for (const std::string_view rate :
       {"9223372036854775", "99999999999999999999"}) {
    const auto parsed = ParseHlsPlaylist(playlist(rate));
    EXPECT_FALSE(parsed.ok()) << rate;
    EXPECT_NE(parsed.status().message().find("FRAME-RATE"),
              std::string_view::npos);
  }
  const auto parsed = ParseHlsPlaylist(playlist("29.97"));
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto* video =
      parsed->periods[0]->FindSwitchingSet(HlsVideoSwitchingSetId());
  ASSERT_NE(video, nullptr);
  ASSERT_EQ(video->tracks.size(), 1U);
  const auto& format = std::get<VideoTrackFormat>(video->tracks[0]->format);
  EXPECT_EQ(format.frame_rate, penumbra::Rational::Create(2997, 100));
}

}
}
