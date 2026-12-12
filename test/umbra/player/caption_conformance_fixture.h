#ifndef TEST_UMBRA_PLAYER_CAPTION_CONFORMANCE_FIXTURE_H_
#define TEST_UMBRA_PLAYER_CAPTION_CONFORMANCE_FIXTURE_H_

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/player/text_track.h"

namespace umbra::player::internal::test {

enum class Container { kTs, kProgressiveMp4, kFragmentedMp4 };
enum class VideoCodec { kH264, kHevc };

double CaptionFrameSeconds(Container container, std::size_t index);
std::map<std::string, std::vector<TextCue>> DecodeScriptedCaptions(
    Container container, VideoCodec codec);
std::map<std::string, std::vector<TextCue>> DecodeMp4WebVtt(
    Container container);
std::map<std::string, std::vector<TextCue>> DecodeMp4Imsc(
    Container container, std::string_view document);

}

#endif
