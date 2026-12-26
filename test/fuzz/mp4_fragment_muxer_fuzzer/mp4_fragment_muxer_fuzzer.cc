#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fuzz_target.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/mp4_fragment_muxer.h"

namespace {

using penumbra::AacFraming;
using penumbra::AudioInfo;
using penumbra::CodecId;
using penumbra::EncodedSample;
using penumbra::NalUnitFraming;
using penumbra::Rational;
using penumbra::SampleFormat;
using penumbra::SharedBytes;
using penumbra::StreamInfo;
using penumbra::VideoInfo;

const std::vector<uint8_t>& AvcC() {
  static const std::vector<uint8_t> record = {
      0x01, 0x64, 0x00, 0x28, 0xff, 0xe1, 0x00, 0x0a, 0x67,
      0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27,
      0x01, 0x00, 0x04, 0x68, 0xeb, 0xe3, 0xcb};
  return record;
}

StreamInfo MakeStream(uint8_t selector) {
  StreamInfo stream;
  stream.track_id = 1;
  if ((selector & 0x80) != 0) {
    stream.track_id = 2;
    stream.codec = CodecId::kMp3;
    stream.codec_string = "mp3";
    stream.time_base = Rational::Of(1, 44100);
    stream.format = AudioInfo{.sample_rate = 44100,
                              .channel_count = 2,
                              .channel_mask = 0,
                              .sample_format = SampleFormat::kUnknown};
    return stream;
  }
  switch (selector % 4) {
    case 0:
    case 1:
      stream.codec = CodecId::kH264;
      stream.codec_string = "avc1.640028";
      stream.codec_config = SharedBytes::Copy(AvcC());
      stream.nal_unit_framing = selector % 4 == 0
                                    ? NalUnitFraming::kAnnexB
                                    : NalUnitFraming::kLengthPrefixed;
      stream.nal_length_size = selector % 4 == 0 ? 4 : 2;
      stream.time_base = Rational::Of(1, 90000);
      stream.format = VideoInfo{.coded_width = 1920,
                                .coded_height = 1080,
                                .display_width = 1920,
                                .display_height = 1080,
                                .sample_aspect_ratio = Rational::Of(1, 1),
                                .frame_rate = Rational::Of(30, 1),
                                .color = {},
                                .hdr_static_metadata = {},
                                .dolby_vision = std::nullopt,
                                .rotation = penumbra::VideoRotation::kNone};
      break;
    default:
      stream.track_id = 2;
      stream.codec = CodecId::kAac;
      stream.codec_string = "mp4a.40.2";
      stream.codec_config = SharedBytes::Adopt({0x12, 0x10});
      stream.aac_framing =
          selector % 4 == 2 ? AacFraming::kAdts : AacFraming::kRaw;
      stream.time_base = Rational::Of(1, 44100);
      stream.format = AudioInfo{.sample_rate = 44100,
                                .channel_count = 2,
                                .channel_mask = 0,
                                .sample_format = SampleFormat::kUnknown};
      break;
  }
  return stream;
}

void Check(bool condition) {
  if (!condition) {
    std::abort();
  }
}

}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 2) {
    return 0;
  }
  const std::span<const uint8_t> input(data, size);
  const StreamInfo stream = MakeStream(input[0]);
  const size_t split = input[1] % size;
  auto created = penumbra::web::CreateMp4FragmentMuxerFactory()->Create(
      {.stream = stream, .decode_bias = penumbra::TimeDelta::FromSeconds(10)});
  Check(created.ok() && *created != nullptr);
  const std::span<const uint8_t> body = input.subspan(2);
  const size_t cut = split < body.size() ? split : body.size();
  std::vector<EncodedSample> samples;
  for (const std::span<const uint8_t> part :
       {body.first(cut), body.subspan(cut)}) {
    if (part.empty()) {
      continue;
    }
    EncodedSample sample;
    sample.track_id = stream.track_id;
    sample.data = SharedBytes::Copy(part);
    const auto index = static_cast<int64_t>(samples.size());
    sample.pts = {.value = index * 3000, .time_base = stream.time_base};
    sample.dts = {.value = index * 3000, .time_base = stream.time_base};
    sample.duration = {.value = 3000, .time_base = stream.time_base};
    sample.key_frame = index == 0;
    samples.push_back(std::move(sample));
  }
  if (samples.empty()) {
    return 0;
  }
  const absl::StatusOr<penumbra::web::MuxedSegment> media =
      (*created)->MediaSegment(samples);
  if (media.ok()) {
    Check(media->bytes.size() > 8);
    Check(media->start <= media->end);
  } else {
    Check(media.status().code() == absl::StatusCode::kInvalidArgument ||
          media.status().code() == absl::StatusCode::kUnimplemented);
  }
  Check((*created)->InitializationSegment().ok());
  return 0;
}
