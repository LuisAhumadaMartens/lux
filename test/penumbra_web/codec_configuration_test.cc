#include "penumbra/web/webcodecs/codec_configuration.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

StreamInfo Video(CodecId codec, std::string codec_string,
                 std::vector<uint8_t> config) {
  StreamInfo info;
  info.track_id = 1;
  info.codec = codec;
  info.codec_string = std::move(codec_string);
  info.codec_config = SharedBytes::Adopt(std::move(config));
  VideoInfo video;
  video.coded_width = 1920;
  video.coded_height = 1088;
  video.display_width = 1920;
  video.display_height = 1080;
  info.format = video;
  return info;
}

StreamInfo Audio(CodecId codec, std::string codec_string,
                 std::vector<uint8_t> config) {
  StreamInfo info;
  info.track_id = 2;
  info.codec = codec;
  info.codec_string = std::move(codec_string);
  info.codec_config = SharedBytes::Adopt(std::move(config));
  AudioInfo audio;
  audio.sample_rate = 48000;
  audio.channel_count = 2;
  info.format = audio;
  return info;
}

const std::vector<uint8_t> kAvcC = {1, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0, 0};

TEST(WebCodecsCodecStringTest, KeepsAnH264StringFromTheStream) {
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "avc1.4d401f", kAvcC)),
            "avc1.4d401f");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "avc3.640028", kAvcC)),
            "avc3.640028");
}

TEST(WebCodecsCodecStringTest, DerivesAnH264StringFromAvcC) {
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "", kAvcC)),
            "avc1.640028");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "", {})), std::nullopt);
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "", {2, 1, 2, 3})),
            std::nullopt);
}

TEST(WebCodecsCodecStringTest, RejectsStringsThatAreNotPlainCodecNames) {
  EXPECT_EQ(
      WebCodecsCodecString(Video(CodecId::kH264, "avc1.640028, vp8", kAvcC)),
      "avc1.640028");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "avc1.64 0028", {})),
            std::nullopt);
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kH264, "vp09.00.10.08", kAvcC)),
            "avc1.640028");
}

TEST(WebCodecsCodecStringTest, DerivesAnHevcStringFromHvcC) {
  const std::vector<uint8_t> hvcc = {1,    0x01, 0x60, 0x00, 0x00, 0x00, 0xB0,
                                     0x00, 0x00, 0x00, 0x00, 0x00, 93};
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kHevc, "", hvcc)),
            "hvc1.1.6.L93.B0");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kHevc, "hev1.2.4.L120.90", {})),
            "hev1.2.4.L120.90");
}

TEST(WebCodecsCodecStringTest, DerivesAnHevcStringWithTierAndSpace) {
  const std::vector<uint8_t> hvcc = {1,    0x62, 0x20, 0x00, 0x00, 0x00, 0x90,
                                     0x01, 0x00, 0x00, 0x00, 0x00, 120};
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kHevc, "", hvcc)),
            "hvc1.A2.4.H120.90.1");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kHevc, "", {1, 2, 3})),
            std::nullopt);
}

TEST(WebCodecsCodecStringTest, MapsVp8ToItsFixedName) {
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kVp8, "", {})), "vp8");
}

TEST(WebCodecsCodecStringTest, DerivesAVp9StringFromVpcC) {
  const std::vector<uint8_t> vpcc = {1, 0, 0, 0, 2, 31, 0xA0, 2, 2, 2, 0, 0};
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kVp9, "", vpcc)),
            "vp09.02.31.10");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kVp9, "vp09.00.41.08", vpcc)),
            "vp09.00.41.08");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kVp9, "", {})),
            "vp09.00.10.08");
}

TEST(WebCodecsCodecStringTest, DerivesAnAv1StringFromAv1C) {
  EXPECT_EQ(
      WebCodecsCodecString(Video(CodecId::kAv1, "", {0x81, 0x08, 0x0C, 0x00})),
      "av01.0.08M.08");
  EXPECT_EQ(
      WebCodecsCodecString(Video(CodecId::kAv1, "", {0x81, 0x4D, 0xC0, 0x00})),
      "av01.2.13H.10");
  EXPECT_EQ(
      WebCodecsCodecString(Video(CodecId::kAv1, "", {0x81, 0x4D, 0x60, 0x00})),
      "av01.2.13M.12");
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kAv1, "", {})),
            "av01.0.08M.08");
  EXPECT_EQ(WebCodecsCodecString(
                Video(CodecId::kAv1, "av01.0.12M.10", {0x81, 0x08, 0x0C, 0})),
            "av01.0.12M.10");
}

TEST(WebCodecsCodecStringTest, DerivesAnAacStringFromItsObjectType) {
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAac, "", {0x12, 0x10})),
            "mp4a.40.2");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAac, "", {0x2B, 0x92, 0x08})),
            "mp4a.40.5");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAac, "", {})), "mp4a.40.2");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAac, "mp4a.40.29", {})),
            "mp4a.40.29");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAac, "", {0xF8, 0x40})),
            "mp4a.40.34");
}

TEST(WebCodecsCodecStringTest, NamesTheOtherAudioCodecs) {
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kMp3, "mp4a.6B", {})), "mp3");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kOpus, "Opus", {})), "opus");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kVorbis, "", {1})), "vorbis");
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kFlac, "fLaC", {1})), "flac");
}

TEST(WebCodecsCodecStringTest, NamesPcmFromTheStringOrTheSampleFormat) {
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kUnknown, "pcm-s24", {})),
            "pcm-s24");
  StreamInfo info = Audio(CodecId::kUnknown, "pcm", {});
  std::get<AudioInfo>(info.format).sample_format = SampleFormat::kF32;
  EXPECT_EQ(WebCodecsCodecString(info), "pcm-f32");
  std::get<AudioInfo>(info.format).sample_format = SampleFormat::kS16;
  EXPECT_EQ(WebCodecsCodecString(info), "pcm-s16");
  std::get<AudioInfo>(info.format).sample_format = SampleFormat::kU8;
  EXPECT_EQ(WebCodecsCodecString(info), "pcm-u8");
  std::get<AudioInfo>(info.format).sample_format = SampleFormat::kS32;
  EXPECT_EQ(WebCodecsCodecString(info), "pcm-s32");
  std::get<AudioInfo>(info.format).sample_format = SampleFormat::kS16Planar;
  EXPECT_EQ(WebCodecsCodecString(info), std::nullopt);
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kUnknown, "wavpack", {})),
            std::nullopt);
}

TEST(WebCodecsCodecStringTest, HasNoStringForCodecsTheBrowserDoesNotDecode) {
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kAc3, "ac-3", {})),
            std::nullopt);
  EXPECT_EQ(WebCodecsCodecString(Audio(CodecId::kEac3, "ec-3", {})),
            std::nullopt);
  EXPECT_EQ(WebCodecsCodecString(Video(CodecId::kTheora, "theora", {})),
            std::nullopt);
}

TEST(MakeCodecConfigurationTest, CarriesTheVideoSizesAndAcceleration) {
  auto configuration =
      MakeCodecConfiguration(Video(CodecId::kH264, "avc1.640028", kAvcC),
                             HardwareAcceleration::kPreferSoftware);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->type, StreamType::kVideo);
  EXPECT_EQ(configuration->codec, "avc1.640028");
  EXPECT_EQ(configuration->description, kAvcC);
  EXPECT_EQ(configuration->coded_width, 1920);
  EXPECT_EQ(configuration->coded_height, 1088);
  EXPECT_EQ(configuration->display_width, 1920);
  EXPECT_EQ(configuration->display_height, 1080);
  EXPECT_EQ(configuration->hardware_acceleration,
            HardwareAcceleration::kPreferSoftware);
}

TEST(MakeCodecConfigurationTest, FillsAMissingSizeFromTheOtherOne) {
  StreamInfo info = Video(CodecId::kVp8, "", {});
  auto& video = std::get<VideoInfo>(info.format);
  video.coded_width = 0;
  video.coded_height = 0;
  auto configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->coded_width, 1920);
  EXPECT_EQ(configuration->coded_height, 1080);
  video.coded_width = 640;
  video.coded_height = 480;
  video.display_width = 0;
  video.display_height = 0;
  configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->display_width, 640);
  EXPECT_EQ(configuration->display_height, 480);
}

TEST(MakeCodecConfigurationTest, AnnexBVideoCarriesNoDescription) {
  StreamInfo info = Video(CodecId::kH264, "avc1.640028", kAvcC);
  info.nal_unit_framing = NalUnitFraming::kAnnexB;
  auto configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());
  info.codec = CodecId::kHevc;
  info.codec_string = "hvc1.1.6.L93.B0";
  configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());
}

TEST(MakeCodecConfigurationTest, VideoWithoutAConfigurationHasNoDescription) {
  auto configuration =
      MakeCodecConfiguration(Video(CodecId::kH264, "avc1.640028", {}),
                             HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());
}

TEST(MakeCodecConfigurationTest, LengthPrefixedVideoNeedsItsRecord) {
  StreamInfo info = Video(CodecId::kH264, "avc1.640028", {});
  info.nal_unit_framing = NalUnitFraming::kLengthPrefixed;
  EXPECT_EQ(MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  info.codec = CodecId::kHevc;
  info.codec_string = "hvc1.1.6.L93.B0";
  EXPECT_EQ(MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(MakeCodecConfigurationTest, Av1UsesItsRecordForTheCodecStringOnly) {
  const auto configuration =
      MakeCodecConfiguration(Video(CodecId::kAv1, "", {0x81, 0x08, 0x0C, 0x00}),
                             HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->codec, "av01.0.08M.08");
  EXPECT_TRUE(configuration->description.empty());
}

TEST(MakeCodecConfigurationTest, VideoCodecsWithoutRecordsHaveNoDescription) {
  for (const CodecId codec : {CodecId::kVp8, CodecId::kVp9}) {
    auto configuration =
        MakeCodecConfiguration(Video(codec, "", {1, 0, 0, 0, 0, 10, 0x80}),
                               HardwareAcceleration::kNoPreference);
    ASSERT_TRUE(configuration.ok());
    EXPECT_TRUE(configuration->description.empty());
  }
}

TEST(MakeCodecConfigurationTest, AacDescriptionFollowsTheFraming) {
  StreamInfo info = Audio(CodecId::kAac, "mp4a.40.2", {0x12, 0x10});
  auto configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kPreferHardware);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description, (std::vector<uint8_t>{0x12, 0x10}));
  EXPECT_EQ(configuration->sample_rate, 48000);
  EXPECT_EQ(configuration->channel_count, 2);
  EXPECT_EQ(configuration->hardware_acceleration,
            HardwareAcceleration::kNoPreference);

  info.aac_framing = AacFraming::kAdts;
  configuration =
      MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());

  info.aac_framing = AacFraming::kRaw;
  info.codec_config = {};
  EXPECT_EQ(MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(MakeCodecConfigurationTest, ConvertsAnMp4OpusRecordToAnOpusHead) {
  const std::vector<uint8_t> ops = {0,    2,    0x01, 0x38, 0x00, 0x00,
                                    0xBB, 0x80, 0xFF, 0xF6, 0};
  auto configuration = MakeCodecConfiguration(
      Audio(CodecId::kOpus, "opus", ops), HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  const std::vector<uint8_t> head = {'O',  'p',  'u',  's',  'H',  'e',  'a',
                                     'd',  1,    2,    0x38, 0x01, 0x80, 0xBB,
                                     0x00, 0x00, 0xF6, 0xFF, 0};
  EXPECT_EQ(configuration->description, head);
}

TEST(MakeCodecConfigurationTest, ConvertsAnOpusRecordWithAChannelTable) {
  const std::vector<uint8_t> ops = {0, 6, 0, 0, 0, 0, 0xBB, 0x80, 0, 0,
                                    1, 4, 2, 0, 4, 1, 2,    3,    5};
  auto configuration = MakeCodecConfiguration(
      Audio(CodecId::kOpus, "opus", ops), HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  ASSERT_EQ(configuration->description.size(), 19U + 2U + 6U);
  EXPECT_EQ(configuration->description[10], 0);
  EXPECT_EQ(configuration->description[18], 1);
  EXPECT_EQ(configuration->description[19], 4);
  EXPECT_EQ(configuration->description[26], 5);
}

TEST(MakeCodecConfigurationTest, PassesAnOpusHeadThroughAndAllowsNone) {
  const std::vector<uint8_t> head = {'O', 'p', 'u', 's', 'H', 'e',  'a',
                                     'd', 1,   2,   0,   0,   0x80, 0xBB,
                                     0,   0,   0,   0,   0};
  auto configuration = MakeCodecConfiguration(
      Audio(CodecId::kOpus, "opus", head), HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description, head);
  configuration = MakeCodecConfiguration(Audio(CodecId::kOpus, "opus", {}),
                                         HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());
}

TEST(MakeCodecConfigurationTest, RejectsInvalidOpusRecords) {
  const std::vector<std::vector<uint8_t>> records = {
      {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2},
      {0, 2, 0, 0},
      {1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
      {0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1},
  };
  for (const auto& record : records) {
    EXPECT_EQ(MakeCodecConfiguration(Audio(CodecId::kOpus, "opus", record),
                                     HardwareAcceleration::kNoPreference)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(MakeCodecConfigurationTest, BuildsAFlacDescriptionFromEachForm) {
  std::vector<uint8_t> streaminfo(34, 7);
  std::vector<uint8_t> expected = {'f', 'L', 'a', 'C', 0x80, 0, 0, 0x22};
  expected.insert(expected.end(), streaminfo.begin(), streaminfo.end());

  auto configuration =
      MakeCodecConfiguration(Audio(CodecId::kFlac, "flac", streaminfo),
                             HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description, expected);

  configuration =
      MakeCodecConfiguration(Audio(CodecId::kFlac, "flac", expected),
                             HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description, expected);

  std::vector<uint8_t> dfla = {0, 0, 0, 0};
  dfla.insert(dfla.end(), expected.begin() + 4, expected.end());
  configuration = MakeCodecConfiguration(Audio(CodecId::kFlac, "flac", dfla),
                                         HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description, expected);
}

TEST(MakeCodecConfigurationTest, RejectsInvalidFlacRecords) {
  const std::vector<std::vector<uint8_t>> records = {
      {}, {'f', 'L', 'a', 'C'}, {1, 2, 3}, {0, 0, 0, 0}};
  for (const auto& record : records) {
    EXPECT_EQ(MakeCodecConfiguration(Audio(CodecId::kFlac, "flac", record),
                                     HardwareAcceleration::kNoPreference)
                  .status()
                  .code(),
              absl::StatusCode::kInvalidArgument);
  }
}

TEST(MakeCodecConfigurationTest, VorbisNeedsItsHeaderPackets) {
  EXPECT_EQ(MakeCodecConfiguration(Audio(CodecId::kVorbis, "vorbis", {}),
                                   HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  auto configuration = MakeCodecConfiguration(
      Audio(CodecId::kVorbis, "vorbis", {2, 30, 40, 1, 2, 3}),
      HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_EQ(configuration->description.size(), 6U);
}

TEST(MakeCodecConfigurationTest, Mp3HasNoDescription) {
  auto configuration = MakeCodecConfiguration(
      Audio(CodecId::kMp3, "mp3", {9, 9}), HardwareAcceleration::kNoPreference);
  ASSERT_TRUE(configuration.ok());
  EXPECT_TRUE(configuration->description.empty());
}

TEST(MakeCodecConfigurationTest, RefusesWhatTheBrowserCannotDecode) {
  EXPECT_EQ(MakeCodecConfiguration(Audio(CodecId::kAc3, "ac-3", {}),
                                   HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  StreamInfo text;
  text.format = TextInfo{};
  EXPECT_EQ(MakeCodecConfiguration(text, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(MakeCodecConfigurationTest, AudioNeedsARateAndAChannelCount) {
  StreamInfo info = Audio(CodecId::kMp3, "mp3", {});
  std::get<AudioInfo>(info.format).sample_rate = 0;
  EXPECT_EQ(MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  info = Audio(CodecId::kMp3, "mp3", {});
  std::get<AudioInfo>(info.format).channel_count = 0;
  EXPECT_EQ(MakeCodecConfiguration(info, HardwareAcceleration::kNoPreference)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

}
}
