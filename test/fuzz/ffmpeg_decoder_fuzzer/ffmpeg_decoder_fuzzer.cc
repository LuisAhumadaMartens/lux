#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include "absl/status/status.h"
#include "fuzz_target.h"
#include "penumbra/desktop/ffmpeg_decoder.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"

extern "C" {
#include "libavcodec/codec.h"
#include "libavcodec/codec_id.h"
#include "libavutil/log.h"
}

namespace {

constexpr int64_t kMaxFuzzPixels = 2097152;
constexpr size_t kMaxSampleBytes = size_t{1} << 20;
constexpr unsigned kHevcBit = 1;
constexpr unsigned kFramingShift = 1;
constexpr unsigned kFramingMask = 3;
constexpr unsigned kConfigBit = 8;
constexpr std::array<uint8_t, 4> kNalLengthSizes = {0, 4, 2, 1};

struct FuzzInput {
  std::span<const uint8_t> codec_config;
  std::span<const uint8_t> sample;
};

FuzzInput SplitInput(std::span<const uint8_t> bytes, bool configured) {
  if (!configured || bytes.size() < 2) {
    return {.codec_config = {}, .sample = bytes};
  }
  const size_t declared = (size_t{bytes[0]} << 8U) | bytes[1];
  const size_t length = std::min(declared, bytes.size() - 2);
  return {.codec_config = bytes.subspan(2, length),
          .sample = bytes.subspan(2 + length)};
}

class FuzzCallbacks final : public penumbra::DecoderCallbacks {
 public:
  absl::Status OnDecoded(penumbra::DecoderEvent event) override {
    const std::scoped_lock lock(mutex_);
    if (std::holds_alternative<penumbra::NeedsData>(event.detail)) {
      ++grants_;
    } else {
      const auto* error = std::get_if<penumbra::PortError>(&event.detail);
      finished_ =
          finished_ ||
          std::holds_alternative<penumbra::StateChanged>(event.detail) ||
          (error != nullptr &&
           error->recovery != penumbra::RecoveryHint::kTransient);
    }
    wake_.notify_all();
    return absl::OkStatus();
  }

  void WaitForGrantOrFinish(size_t previous_grants) {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [this, previous_grants] {
      return grants_ > previous_grants || finished_;
    });
  }

  [[nodiscard]] size_t Grants() const {
    const std::scoped_lock lock(mutex_);
    return grants_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  size_t grants_ = 0;
  bool finished_ = false;
};

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (size == 0) {
    return 0;
  }
  av_log_set_level(AV_LOG_QUIET);
  const std::span<const uint8_t> input(data, size);
  const unsigned selector = input.front();
  const bool hevc = (selector & kHevcBit) != 0;
  const uint8_t nal_length_size =
      kNalLengthSizes.at((selector >> kFramingShift) & kFramingMask);
  const FuzzInput parts =
      SplitInput(input.subspan(1), (selector & kConfigBit) != 0);
  const AVCodecID av_codec = hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
  const penumbra::CodecId codec =
      hevc ? penumbra::CodecId::kHevc : penumbra::CodecId::kH264;
  const AVCodec* decoder = avcodec_find_decoder(av_codec);
  if (decoder == nullptr) {
    return 0;
  }

  penumbra::StreamInfo info;
  info.track_id = 1;
  info.codec = codec;
  info.nal_unit_framing = nal_length_size == 0
                              ? penumbra::NalUnitFraming::kAnnexB
                              : penumbra::NalUnitFraming::kLengthPrefixed;
  info.nal_length_size = nal_length_size;
  info.codec_config = penumbra::SharedBytes::Copy(parts.codec_config);
  info.time_base = penumbra::Rational::Of(1, 90000);
  penumbra::VideoInfo video;
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  video.frame_rate = penumbra::Rational::Of(30, 1);
  info.format = video;
  const penumbra::StreamConfig config{
      .info = std::move(info),
      .encryption_scheme = std::nullopt,
      .output_mode = penumbra::OutputMode::kTexture};
  const auto callbacks = std::make_shared<FuzzCallbacks>();
  penumbra::desktop::FfmpegDecoderOptions options;
  options.max_video_pixels = kMaxFuzzPixels;
  auto created = penumbra::desktop::FfmpegDecoder::Create(*decoder, config, 1,
                                                          callbacks, options);
  if (!created.ok()) {
    return 0;
  }
  std::unique_ptr<penumbra::Decoder> instance = std::move(*created);
  callbacks->WaitForGrantOrFinish(0);
  if (callbacks->Grants() == 0) {
    static_cast<void>(instance->Stop());
    return 0;
  }

  const std::span<const uint8_t> bytes = parts.sample;
  penumbra::EncodedSample sample{};
  sample.track_id = 1;
  sample.key_frame = true;
  const size_t sample_size = std::min(bytes.size(), kMaxSampleBytes);
  sample.data = penumbra::SharedBytes::Copy(bytes.first(sample_size));
  const size_t first_grants = callbacks->Grants();
  const absl::Status write_status =
      instance->WriteSamples(1, std::span(&sample, 1));
  if (!write_status.ok()) {
    static_cast<void>(instance->Stop());
    return 0;
  }
  callbacks->WaitForGrantOrFinish(first_grants);
  if (callbacks->Grants() > first_grants) {
    const size_t drain_grants = callbacks->Grants();
    const absl::Status end_status = instance->EndOfStream(1);
    if (!end_status.ok()) {
      static_cast<void>(instance->Stop());
      return 0;
    }
    callbacks->WaitForGrantOrFinish(drain_grants);
  }
  static_cast<void>(instance->Stop());
  return 0;
}
