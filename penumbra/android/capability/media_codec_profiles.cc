#include "penumbra/android/media_codec_profiles.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "penumbra/android/platform_probe.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"

namespace penumbra::android {
namespace {

constexpr int32_t kAvcBaseline = 0x01;
constexpr int32_t kAvcMain = 0x02;
constexpr int32_t kAvcExtended = 0x04;
constexpr int32_t kAvcHigh = 0x08;
constexpr int32_t kAvcHigh10 = 0x10;
constexpr int32_t kAvcHigh422 = 0x20;
constexpr int32_t kAvcHigh444 = 0x40;
constexpr int32_t kAvcConstrainedBaseline = 0x10000;
constexpr int32_t kAvcConstrainedHigh = 0x80000;

constexpr int kAvcConstraintSet1 = 0x40;
constexpr int kAvcConstraintSet3 = 0x10;
constexpr int kAvcConstrainedHighSets = 0x0C;
constexpr int kAvcLevel11 = 11;
constexpr int kAvcLevel1b = 9;

constexpr int32_t kHevcMain = 0x01;
constexpr int32_t kHevcMain10 = 0x02;
constexpr int32_t kHevcMainStill = 0x04;
constexpr int32_t kHevcMain10Hdr10 = 0x1000;
constexpr int32_t kHevcMain10Hdr10Plus = 0x2000;

constexpr int32_t kVp9Profile0 = 0x01;
constexpr int32_t kVp9Profile1 = 0x02;
constexpr int32_t kVp9Profile2 = 0x04;
constexpr int32_t kVp9Profile3 = 0x08;
constexpr int32_t kVp9Profile2Hdr = 0x1000;
constexpr int32_t kVp9Profile3Hdr = 0x2000;
constexpr int32_t kVp9Profile2Hdr10Plus = 0x4000;
constexpr int32_t kVp9Profile3Hdr10Plus = 0x8000;

constexpr int32_t kAv1Main8 = 0x01;
constexpr int32_t kAv1Main10 = 0x02;
constexpr int32_t kAv1Main10Hdr10 = 0x1000;
constexpr int32_t kAv1Main10Hdr10Plus = 0x2000;

constexpr std::array<int, 20> kAvcLevels = {10, 9,  11, 12, 13, 20, 21,
                                            22, 30, 31, 32, 40, 41, 42,
                                            50, 51, 52, 60, 61, 62};
constexpr std::array<int, 13> kHevcLevels = {30,  60,  63,  90,  93,  120, 123,
                                             150, 153, 156, 180, 183, 186};
constexpr std::array<int, 14> kVp9Levels = {10, 11, 20, 21, 30, 31, 40,
                                            41, 50, 51, 52, 60, 61, 62};
constexpr int kMaximumAv1Level = 23;
constexpr int32_t kHevcHighTierLevels = 0x2AAAAAA;

struct ProfileSet {
  std::array<int32_t, 4> profiles = {};
};

std::optional<ProfileSet> AcceptedProfiles(
    const reference_player::ParsedCodec& codec) {
  switch (codec.codec) {
    case CodecId::kH264:
      switch (codec.profile) {
        case 66:
          if ((codec.constraints & kAvcConstraintSet1) != 0) {
            return ProfileSet{{kAvcBaseline, kAvcConstrainedBaseline}};
          }
          return ProfileSet{{kAvcBaseline}};
        case 77:
          return ProfileSet{{kAvcMain}};
        case 88:
          return ProfileSet{{kAvcExtended}};
        case 100:
          if ((codec.constraints & kAvcConstrainedHighSets) ==
              kAvcConstrainedHighSets) {
            return ProfileSet{{kAvcHigh, kAvcConstrainedHigh}};
          }
          return ProfileSet{{kAvcHigh}};
        case 110:
          return ProfileSet{{kAvcHigh10}};
        case 122:
          return ProfileSet{{kAvcHigh422}};
        case 244:
          return ProfileSet{{kAvcHigh444}};
        default:
          return std::nullopt;
      }
    case CodecId::kHevc:
      switch (codec.profile) {
        case 1:
          return ProfileSet{{kHevcMain}};
        case 2:
          return ProfileSet{
              {kHevcMain10, kHevcMain10Hdr10, kHevcMain10Hdr10Plus}};
        case 3:
          return ProfileSet{{kHevcMainStill}};
        default:
          return std::nullopt;
      }
    case CodecId::kVp9:
      switch (codec.profile) {
        case 0:
          return ProfileSet{{kVp9Profile0}};
        case 1:
          return ProfileSet{{kVp9Profile1}};
        case 2:
          return ProfileSet{
              {kVp9Profile2, kVp9Profile2Hdr, kVp9Profile2Hdr10Plus}};
        case 3:
          return ProfileSet{
              {kVp9Profile3, kVp9Profile3Hdr, kVp9Profile3Hdr10Plus}};
        default:
          return std::nullopt;
      }
    case CodecId::kAv1:
      if (codec.profile != 0) {
        return std::nullopt;
      }
      if (codec.bit_depth > 8) {
        return ProfileSet{{kAv1Main10, kAv1Main10Hdr10, kAv1Main10Hdr10Plus}};
      }
      return ProfileSet{
          {kAv1Main8, kAv1Main10, kAv1Main10Hdr10, kAv1Main10Hdr10Plus}};
    case CodecId::kAac:
      return ProfileSet{{codec.profile}};
    default:
      return std::nullopt;
  }
}

template <size_t N>
std::optional<int> RankOf(const std::array<int, N>& levels, int level) {
  const auto found = std::ranges::find(levels, level);
  if (found == levels.end()) {
    return std::nullopt;
  }
  return static_cast<int>(found - levels.begin());
}

std::optional<int32_t> RequiredLevel(
    const reference_player::ParsedCodec& codec) {
  switch (codec.codec) {
    case CodecId::kH264: {
      const bool level_1b = codec.level == kAvcLevel11 &&
                            codec.profile != 100 &&
                            (codec.constraints & kAvcConstraintSet3) != 0;
      const std::optional<int> rank =
          RankOf(kAvcLevels, level_1b ? kAvcLevel1b : codec.level);
      if (!rank.has_value()) {
        return std::nullopt;
      }
      return int32_t{1} << *rank;
    }
    case CodecId::kHevc: {
      const std::optional<int> rank = RankOf(kHevcLevels, codec.level);
      if (!rank.has_value()) {
        return std::nullopt;
      }
      return int32_t{1} << ((*rank * 2) + (codec.high_tier ? 1 : 0));
    }
    case CodecId::kVp9: {
      const std::optional<int> rank = RankOf(kVp9Levels, codec.level);
      if (!rank.has_value()) {
        return std::nullopt;
      }
      return int32_t{1} << *rank;
    }
    case CodecId::kAv1:
      if (codec.level < 0 || codec.level > kMaximumAv1Level) {
        return std::nullopt;
      }
      return int32_t{1} << codec.level;
    default:
      return std::nullopt;
  }
}

}

std::optional<std::string_view> MimeTypeFor(CodecId codec) {
  switch (codec) {
    case CodecId::kH264:
      return "video/avc";
    case CodecId::kHevc:
      return "video/hevc";
    case CodecId::kVp8:
      return "video/x-vnd.on2.vp8";
    case CodecId::kVp9:
      return "video/x-vnd.on2.vp9";
    case CodecId::kAv1:
      return "video/av01";
    case CodecId::kAac:
      return "audio/mp4a-latm";
    case CodecId::kMp3:
      return "audio/mpeg";
    case CodecId::kAc3:
      return "audio/ac3";
    case CodecId::kEac3:
      return "audio/eac3";
    case CodecId::kFlac:
      return "audio/flac";
    case CodecId::kOpus:
      return "audio/opus";
    case CodecId::kVorbis:
      return "audio/vorbis";
    case CodecId::kUnknown:
    case CodecId::kTheora:
      return std::nullopt;
  }
  return std::nullopt;
}

std::optional<ListedProfiles> ListedProfilesFor(
    const DecoderDescription& decoder,
    const reference_player::ParsedCodec& codec) {
  ListedProfiles listed;
  if (codec.profile < 0 || decoder.profile_levels.empty()) {
    return listed;
  }
  const std::optional<ProfileSet> accepted = AcceptedProfiles(codec);
  if (!accepted.has_value()) {
    return std::nullopt;
  }
  if (codec.level >= 0) {
    const std::optional<int32_t> required = RequiredLevel(codec);
    if (!required.has_value()) {
      return std::nullopt;
    }
    listed.level = *required;
  }
  for (const ProfileLevel& entry : decoder.profile_levels) {
    const bool profile_matches =
        entry.profile != 0 &&
        std::ranges::find(accepted->profiles, entry.profile) !=
            accepted->profiles.end();
    const bool tier_matches =
        !codec.high_tier || (entry.level & kHevcHighTierLevels) != 0;
    const bool level_matches =
        listed.level == 0 || (tier_matches && entry.level >= listed.level);
    if (profile_matches && level_matches &&
        std::ranges::find(listed.profiles, entry.profile) ==
            listed.profiles.end()) {
      listed.profiles.push_back(entry.profile);
    }
  }
  if (listed.profiles.empty()) {
    return std::nullopt;
  }
  return listed;
}

bool DecoderListsCodec(const DecoderDescription& decoder,
                       const reference_player::ParsedCodec& codec) {
  return ListedProfilesFor(decoder, codec).has_value();
}

}
