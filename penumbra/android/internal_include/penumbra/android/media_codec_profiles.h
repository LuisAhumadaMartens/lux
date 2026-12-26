#ifndef PENUMBRA_ANDROID_MEDIA_CODEC_PROFILES_H_
#define PENUMBRA_ANDROID_MEDIA_CODEC_PROFILES_H_

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "penumbra/android/platform_probe.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"

namespace penumbra::android {

std::optional<std::string_view> MimeTypeFor(CodecId codec);

struct ListedProfiles {
  std::vector<int32_t> profiles;
  int32_t level = 0;
};

std::optional<ListedProfiles> ListedProfilesFor(
    const DecoderDescription& decoder,
    const reference_player::ParsedCodec& codec);

bool DecoderListsCodec(const DecoderDescription& decoder,
                       const reference_player::ParsedCodec& codec);

}

#endif
