#include "penumbra/android/media_codec_profiles.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "penumbra/android/platform_probe.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"

namespace penumbra::android {
namespace {

bool Lists(int32_t profile, int32_t level, std::string_view codec_string) {
  DecoderDescription decoder;
  decoder.profile_levels = {{.profile = profile, .level = level}};
  const auto parsed = reference_player::ParseCodecString(codec_string);
  EXPECT_TRUE(parsed.has_value()) << codec_string;
  return parsed.has_value() && DecoderListsCodec(decoder, *parsed);
}

TEST(MediaCodecProfilesTest, MapsEveryPlayableCodecToAMimeType) {
  EXPECT_EQ(MimeTypeFor(CodecId::kH264), "video/avc");
  EXPECT_EQ(MimeTypeFor(CodecId::kHevc), "video/hevc");
  EXPECT_EQ(MimeTypeFor(CodecId::kVp8), "video/x-vnd.on2.vp8");
  EXPECT_EQ(MimeTypeFor(CodecId::kVp9), "video/x-vnd.on2.vp9");
  EXPECT_EQ(MimeTypeFor(CodecId::kAv1), "video/av01");
  EXPECT_EQ(MimeTypeFor(CodecId::kAac), "audio/mp4a-latm");
  EXPECT_EQ(MimeTypeFor(CodecId::kMp3), "audio/mpeg");
  EXPECT_EQ(MimeTypeFor(CodecId::kAc3), "audio/ac3");
  EXPECT_EQ(MimeTypeFor(CodecId::kEac3), "audio/eac3");
  EXPECT_EQ(MimeTypeFor(CodecId::kFlac), "audio/flac");
  EXPECT_EQ(MimeTypeFor(CodecId::kOpus), "audio/opus");
  EXPECT_EQ(MimeTypeFor(CodecId::kVorbis), "audio/vorbis");
  EXPECT_EQ(MimeTypeFor(CodecId::kTheora), std::nullopt);
  EXPECT_EQ(MimeTypeFor(CodecId::kUnknown), std::nullopt);
}

TEST(MediaCodecProfilesTest, ComparesAvcLevelsInPlatformOrder) {
  EXPECT_TRUE(Lists(0x08, 0x800, "avc1.640028"));
  EXPECT_TRUE(Lists(0x08, 0x10000, "avc1.640028"));
  EXPECT_FALSE(Lists(0x08, 0x400, "avc1.640028"));
  EXPECT_TRUE(Lists(0x10000, 0x100, "avc1.42E01E"));
  EXPECT_FALSE(Lists(0x02, 0x100, "avc1.42E01E"));
}

TEST(MediaCodecProfilesTest, ComparesHevcLevelsAcrossTiers) {
  EXPECT_TRUE(Lists(0x01, 0x1000, "hvc1.1.6.L123.B0"));
  EXPECT_TRUE(Lists(0x01, 0x2000, "hvc1.1.6.L123.B0"));
  EXPECT_FALSE(Lists(0x01, 0x400, "hvc1.1.6.L123.B0"));
  EXPECT_TRUE(Lists(0x1000, 0x10000, "hvc1.2.4.L153.B0"));
}

TEST(MediaCodecProfilesTest, HonoursAvcConstraintFlags) {
  EXPECT_FALSE(Lists(0x10000, 0x100, "avc1.42001E"));
  EXPECT_TRUE(Lists(0x01, 0x100, "avc1.42001E"));
  EXPECT_TRUE(Lists(0x80000, 0x800, "avc1.640C28"));
  EXPECT_FALSE(Lists(0x80000, 0x800, "avc1.640028"));
  EXPECT_TRUE(Lists(0x10000, 0x02, "avc1.42F00B"));
  EXPECT_FALSE(Lists(0x10000, 0x02, "avc1.42E00B"));
}

TEST(MediaCodecProfilesTest, RequiresAHighTierDecoderForHighTierStreams) {
  EXPECT_FALSE(Lists(0x01, 0x10000, "hvc1.1.6.H153.B0"));
  EXPECT_TRUE(Lists(0x01, 0x20000, "hvc1.1.6.H153.B0"));
  EXPECT_FALSE(Lists(0x01, 0x40000, "hvc1.1.6.H153.B0"));
  EXPECT_TRUE(Lists(0x01, 0x20000, "hvc1.1.6.L153.B0"));
}

TEST(MediaCodecProfilesTest, SeparatesVp9AndAv1BitDepths) {
  EXPECT_TRUE(Lists(0x01, 0x80, "vp09.00.41.08"));
  EXPECT_FALSE(Lists(0x01, 0x80, "vp09.02.41.10"));
  EXPECT_TRUE(Lists(0x1000, 0x80, "vp09.02.41.10"));
  EXPECT_TRUE(Lists(0x01, 0x100, "av01.0.08M.08"));
  EXPECT_TRUE(Lists(0x02, 0x100, "av01.0.08M.08"));
  EXPECT_FALSE(Lists(0x01, 0x100, "av01.0.08M.10"));
  EXPECT_FALSE(Lists(0x02, 0x80, "av01.0.08M.10"));
}

TEST(MediaCodecProfilesTest, AcceptsADecoderThatListsNoProfiles) {
  const DecoderDescription decoder;
  const auto parsed = reference_player::ParseCodecString("vp09.00.41.08");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_TRUE(DecoderListsCodec(
      decoder, parsed.value_or(reference_player::ParsedCodec())));
}

TEST(MediaCodecProfilesTest, NamesTheListedProfilesThatReachTheLevel) {
  DecoderDescription decoder;
  decoder.profile_levels = {{.profile = 0x01, .level = 0x100},
                            {.profile = 0x10000, .level = 0x4000},
                            {.profile = 0x10000, .level = 0x800},
                            {.profile = 0x08, .level = 0x4000}};
  const auto listed = [&decoder](std::string_view codec_string) {
    const auto parsed = reference_player::ParseCodecString(codec_string);
    EXPECT_TRUE(parsed.has_value()) << codec_string;
    return ListedProfilesFor(decoder,
                             parsed.value_or(reference_player::ParsedCodec()));
  };

  const std::optional<ListedProfiles> low = listed("avc1.42E01E");
  ASSERT_TRUE(low.has_value());
  EXPECT_EQ(low.value_or(ListedProfiles()).profiles,
            (std::vector<int32_t>{0x01, 0x10000}));
  EXPECT_EQ(low.value_or(ListedProfiles()).level, 0x100);
  const std::optional<ListedProfiles> high = listed("avc1.42E028");
  ASSERT_TRUE(high.has_value());
  EXPECT_EQ(high.value_or(ListedProfiles()).profiles,
            (std::vector<int32_t>{0x10000}));
  EXPECT_EQ(high.value_or(ListedProfiles()).level, 0x800);
  EXPECT_FALSE(listed("avc1.42E033").has_value());
  EXPECT_FALSE(listed("avc1.4D401E").has_value());
  const std::optional<ListedProfiles> bare = listed("avc1");
  ASSERT_TRUE(bare.has_value());
  EXPECT_TRUE(bare.value_or(ListedProfiles()).profiles.empty());
  EXPECT_EQ(bare.value_or(ListedProfiles()).level, 0);
}

TEST(MediaCodecProfilesTest, RejectsProfilesAndLevelsItDoesNotKnow) {
  EXPECT_FALSE(Lists(0x08, 0x800, "avc1.7A0028"));
  EXPECT_FALSE(Lists(0x08, 0x10000, "avc1.6400FF"));
  EXPECT_FALSE(Lists(0x01, 0x100, "av01.1.08M.08"));
}

}
}
