#ifndef UMBRA_PLAYER_INTERNAL_TEXT_LIMITS_H_
#define UMBRA_PLAYER_INTERNAL_TEXT_LIMITS_H_

#include <atomic>
#include <cstddef>
#include <memory>

namespace umbra::player::internal {

inline constexpr std::size_t kDefaultWebVttCueTextBytes = 65536;
inline constexpr std::size_t kDefaultTtmlDocumentBytes = 4194304;

struct TextLiveLimits {
  std::atomic<std::size_t> cue_memory_budget_bytes{1048576};
  std::atomic<std::size_t> webvtt_max_cue_text_bytes{
      kDefaultWebVttCueTextBytes};
};

struct TextParseOptions {
  bool webvtt_style_blocks = true;
  std::size_t ttml_max_document_bytes = kDefaultTtmlDocumentBytes;
  std::shared_ptr<const TextLiveLimits> live_limits;

  [[nodiscard]] std::size_t WebVttMaxCueTextBytes() const {
    return live_limits == nullptr
               ? kDefaultWebVttCueTextBytes
               : live_limits->webvtt_max_cue_text_bytes.load();
  }
};

}

#endif
