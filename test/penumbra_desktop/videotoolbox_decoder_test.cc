#include <CoreMedia/CMFormatDescription.h>
#include <VideoToolbox/VTDecompressionSession.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/capability_provider.h"
#include "penumbra/desktop/decode_session.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/desktop/desktop_component_factory.h"
#include "penumbra/desktop/ts_fixture_support.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/videotoolbox_support.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {
namespace {

using decode_test::ClipStream;
using decode_test::DecodeOutput;
using decode_test::Load;
using decode_test::Session;
using ::testing::IsEmpty;

constexpr int kMaxLumaDifference = 1;
constexpr double kMaxMeanDifference = 0.1;

struct Fixture {
  std::string_view file;
  std::string_view software;
  std::string_view hardware;
  CodecId codec;
};

constexpr std::array<Fixture, 2> kFixtures = {{
    {.file = "h264_high_bframes.mp4",
     .software = "ffmpeg.h264",
     .hardware = "videotoolbox.h264",
     .codec = CodecId::kH264},
    {.file = "hevc_main_bframes.mp4",
     .software = "ffmpeg.hevc",
     .hardware = "videotoolbox.hevc",
     .codec = CodecId::kHevc},
}};

DesktopDecoderOptions HardwareOptions() {
  DesktopDecoderOptions options;
  options.videotoolbox_frame_wrapper = CoreVideoFrameWrapper();
  return options;
}

struct PlaneBytes {
  std::vector<uint8_t> luma;
  std::vector<uint8_t> chroma;
  int32_t width = 0;
  int32_t height = 0;
};

std::span<const uint8_t> PlaneRows(const VideoPlane& plane, size_t rows) {
  return {plane.data, static_cast<size_t>(plane.stride) * rows};
}

void AppendRow(std::span<const uint8_t> plane, size_t stride, size_t row,
               size_t length, std::vector<uint8_t>& destination) {
  const std::span<const uint8_t> line = plane.subspan(row * stride, length);
  destination.insert(destination.end(), line.begin(), line.end());
}

PlaneBytes ReadMappedPlanes(const DecodedVideoFrame& frame) {
  PlaneBytes bytes;
  bytes.width = frame.width;
  bytes.height = frame.height;
  const auto width = static_cast<size_t>(frame.width);
  const auto height = static_cast<size_t>(frame.height);
  const std::span<const uint8_t> luma = PlaneRows(frame.planes[0], height);
  const auto luma_stride = static_cast<size_t>(frame.planes[0].stride);
  for (size_t row = 0; row < height; ++row) {
    AppendRow(luma, luma_stride, row, width, bytes.luma);
  }
  const size_t chroma_rows = height / 2;
  if (frame.format == PixelFormat::kI420) {
    const auto u_stride = static_cast<size_t>(frame.planes[1].stride);
    const auto v_stride = static_cast<size_t>(frame.planes[2].stride);
    const std::span<const uint8_t> u = PlaneRows(frame.planes[1], chroma_rows);
    const std::span<const uint8_t> v = PlaneRows(frame.planes[2], chroma_rows);
    for (size_t row = 0; row < chroma_rows; ++row) {
      for (size_t column = 0; column < width / 2; ++column) {
        bytes.chroma.push_back(u[(row * u_stride) + column]);
        bytes.chroma.push_back(v[(row * v_stride) + column]);
      }
    }
    return bytes;
  }
  const auto stride = static_cast<size_t>(frame.planes[1].stride);
  const std::span<const uint8_t> chroma =
      PlaneRows(frame.planes[1], chroma_rows);
  for (size_t row = 0; row < chroma_rows; ++row) {
    AppendRow(chroma, stride, row, width, bytes.chroma);
  }
  return bytes;
}

PlaneBytes ReadPlanes(const DecodedVideoFrame& frame) {
  if (frame.format != PixelFormat::kOpaque) {
    return ReadMappedPlanes(frame);
  }
  const GpuSurfaceHandle* surface = SurfaceOf(frame);
  EXPECT_NE(surface, nullptr);
  if (surface == nullptr) {
    return {};
  }
  auto mapping = surface->Map();
  EXPECT_TRUE(mapping.ok()) << mapping.status();
  if (!mapping.ok()) {
    return {};
  }
  DecodedVideoFrame mapped;
  mapped.format = mapping->format;
  mapped.width = mapping->size.width;
  mapped.height = mapping->size.height;
  mapped.planes = mapping->planes;
  return ReadMappedPlanes(mapped);
}

struct Difference {
  int max = 0;
  double mean = 0.0;
};

Difference Compare(const std::vector<uint8_t>& left,
                   const std::vector<uint8_t>& right) {
  Difference result;
  EXPECT_EQ(left.size(), right.size());
  if (left.size() != right.size() || left.empty()) {
    result.max = 255;
    return result;
  }
  uint64_t total = 0;
  for (size_t index = 0; index < left.size(); ++index) {
    const int difference = std::abs(int{left[index]} - int{right[index]});
    result.max = std::max(result.max, difference);
    total += static_cast<uint64_t>(difference);
  }
  result.mean = static_cast<double>(total) / static_cast<double>(left.size());
  return result;
}

class VideoToolboxDecoderTest : public ::testing::TestWithParam<Fixture> {
 protected:
  void SetUp() override {
    if (!VideoToolboxProbe().IsHardwareDecodeSupported(GetParam().codec)) {
      GTEST_SKIP() << "VideoToolbox has no hardware decoder for this codec";
    }
  }
};

TEST_P(VideoToolboxDecoderTest,
       EmitsCoreVideoSurfacesMatchingTheSoftwareDecode) {
  const Fixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const Session software(fixture.software, stream);
  ASSERT_TRUE(software.Status().ok()) << software.Status();
  const DecodeOutput expected = software.Run(stream.samples);
  ASSERT_THAT(expected.errors, IsEmpty());
  ASSERT_FALSE(expected.video.empty());

  const Session hardware(fixture.hardware, stream, HardwareOptions(), 1,
                         std::make_shared<VideoToolboxProbe>());
  ASSERT_TRUE(hardware.Status().ok()) << hardware.Status();
  const DecodeOutput actual = hardware.Run(stream.samples);
  EXPECT_FALSE(actual.timed_out);
  EXPECT_TRUE(actual.end_of_stream);
  EXPECT_THAT(actual.errors, IsEmpty());
  ASSERT_EQ(actual.video.size(), expected.video.size());
  for (size_t index = 0; index < actual.video.size(); ++index) {
    SCOPED_TRACE(index);
    const DecodedVideoFrame& frame = actual.video[index];
    EXPECT_EQ(frame.format, PixelFormat::kOpaque);
    const GpuSurfaceHandle* surface = SurfaceOf(frame);
    ASSERT_NE(surface, nullptr);
    EXPECT_EQ(surface->Kind(), SurfaceKind::kCoreVideoPixelBuffer);
    EXPECT_EQ(surface->Layout().format, PixelFormat::kNv12);
    EXPECT_EQ(frame.presentation_time, expected.video[index].presentation_time);
    EXPECT_EQ(frame.duration, expected.video[index].duration);
    EXPECT_EQ(frame.width, expected.video[index].width);
    EXPECT_EQ(frame.height, expected.video[index].height);
    const PlaneBytes hardware_planes = ReadPlanes(frame);
    const PlaneBytes software_planes = ReadPlanes(expected.video[index]);
    const Difference luma = Compare(hardware_planes.luma, software_planes.luma);
    const Difference chroma =
        Compare(hardware_planes.chroma, software_planes.chroma);
    EXPECT_LE(luma.max, kMaxLumaDifference);
    EXPECT_LE(luma.mean, kMaxMeanDifference);
    EXPECT_LE(chroma.max, kMaxLumaDifference);
    EXPECT_LE(chroma.mean, kMaxMeanDifference);
  }
}

TEST_P(VideoToolboxDecoderTest, FramesOutliveTheDecoder) {
  const Fixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  std::vector<DecodedVideoFrame> frames;
  {
    const Session hardware(fixture.hardware, stream, HardwareOptions(), 1,
                           std::make_shared<VideoToolboxProbe>());
    ASSERT_TRUE(hardware.Status().ok()) << hardware.Status();
    frames = hardware.Run(stream.samples).video;
  }
  ASSERT_FALSE(frames.empty());
  for (const DecodedVideoFrame& frame : frames) {
    const PlaneBytes planes = ReadPlanes(frame);
    EXPECT_FALSE(planes.luma.empty());
  }
}

TEST_P(VideoToolboxDecoderTest, FramesTakeTheMappedPathOnAnUploadingPresenter) {
  const Fixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const Session hardware(fixture.hardware, stream, HardwareOptions(), 1,
                         std::make_shared<VideoToolboxProbe>());
  ASSERT_TRUE(hardware.Status().ok()) << hardware.Status();
  const DecodeOutput output = hardware.Run(stream.samples);
  ASSERT_FALSE(output.video.empty());
  SurfacePathCounters counters;
  for (const DecodedVideoFrame& frame : output.video) {
    const auto prepared =
        PrepareFrameForPresenter(frame, SdlGpuSurfaceCapabilities());
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ(prepared->path, SurfacePath::kMapped);
    EXPECT_EQ(prepared->frame.format, PixelFormat::kNv12);
    EXPECT_EQ(prepared->frame.width, frame.width);
    EXPECT_EQ(prepared->frame.height, frame.height);
    EXPECT_NE(prepared->frame.planes[0].data, nullptr);
    EXPECT_NE(prepared->frame.planes[1].data, nullptr);
    ++counters.mapped_frames;
  }
  EXPECT_EQ(counters.mapped_frames, output.video.size());
}

INSTANTIATE_TEST_SUITE_P(Codecs, VideoToolboxDecoderTest,
                         ::testing::ValuesIn(kFixtures),
                         [](const ::testing::TestParamInfo<Fixture>& info) {
                           return std::string(info.param.codec == CodecId::kH264
                                                  ? "H264"
                                                  : "Hevc");
                         });

void ExpectSameFrames(const DecodeOutput& actual,
                      const DecodeOutput& expected) {
  ASSERT_EQ(actual.video.size(), expected.video.size());
  for (size_t index = 0; index < actual.video.size(); ++index) {
    SCOPED_TRACE(index);
    const DecodedVideoFrame& frame = actual.video[index];
    ASSERT_EQ(frame.format, PixelFormat::kOpaque);
    EXPECT_EQ(frame.presentation_time, expected.video[index].presentation_time);
    ASSERT_EQ(frame.width, expected.video[index].width);
    ASSERT_EQ(frame.height, expected.video[index].height);
    const PlaneBytes hardware_planes = ReadPlanes(frame);
    const PlaneBytes software_planes = ReadPlanes(expected.video[index]);
    const Difference luma = Compare(hardware_planes.luma, software_planes.luma);
    const Difference chroma =
        Compare(hardware_planes.chroma, software_planes.chroma);
    ASSERT_LE(luma.max, kMaxLumaDifference);
    ASSERT_LE(chroma.max, kMaxLumaDifference);
  }
}

TEST(VideoToolboxConfigChangeTest,
     SwitchesRenditionsInPlaceWithoutLosingAFrame) {
  if (!VideoToolboxProbe().IsHardwareDecodeSupported(CodecId::kH264)) {
    GTEST_SKIP() << "VideoToolbox has no hardware H.264 decoder";
  }
  auto low = decode_test::DemuxTsLadderRung("abr_ts_baseline_160x90");
  ASSERT_TRUE(low.ok()) << low.status();
  auto high = decode_test::DemuxTsLadderRung("abr_ts_high_320x180");
  ASSERT_TRUE(high.ok()) << high.status();
  const std::array<const decode_test::ClipStream*, 2> rungs = {&*low, &*high};
  const size_t frames =
      decode_test::kLadderSegments * decode_test::kLadderFramesPerSegment;
  ASSERT_EQ(low->samples.size(), frames);
  ASSERT_EQ(high->samples.size(), frames);

  std::vector<EncodedSample> samples;
  for (size_t index = 0; index < frames; ++index) {
    const size_t segment = index / decode_test::kLadderFramesPerSegment;
    const ClipStream& rung = *rungs.at(segment % rungs.size());
    EncodedSample sample = rung.samples.at(index);
    sample.track_id = low->info.track_id;
    sample.config_change.reset();
    if (segment > 0 && index % decode_test::kLadderFramesPerSegment == 0) {
      StreamInfo change = rung.info;
      change.track_id = low->info.track_id;
      sample.config_change = std::make_shared<StreamInfo>(std::move(change));
    }
    samples.push_back(std::move(sample));
  }

  const Session software("ffmpeg.h264", *low);
  ASSERT_TRUE(software.Status().ok()) << software.Status();
  const DecodeOutput expected = software.Run(samples);
  ASSERT_THAT(expected.errors, IsEmpty());
  ASSERT_EQ(expected.video.size(), frames);

  const Session hardware("videotoolbox.h264", *low, HardwareOptions(), 1,
                         std::make_shared<VideoToolboxProbe>());
  ASSERT_TRUE(hardware.Status().ok()) << hardware.Status();
  const DecodeOutput actual = hardware.Run(samples);
  EXPECT_FALSE(actual.timed_out);
  EXPECT_TRUE(actual.end_of_stream);
  EXPECT_THAT(actual.errors, IsEmpty());
  ExpectSameFrames(actual, expected);
}

TEST(VideoToolboxFailureTest, AFailedFirstFrameIsADecodeErrorWithNoOutput) {
  if (!VideoToolboxProbe().IsHardwareDecodeSupported(CodecId::kH264)) {
    GTEST_SKIP() << "VideoToolbox has no hardware H.264 decoder";
  }
  DesktopDecoderOptions options;
  options.videotoolbox_frame_wrapper =
      [](void*) -> absl::StatusOr<std::shared_ptr<const void>> {
    return absl::InternalError("no surface");
  };
  const ClipStream stream = Load(kFixtures[0].file, StreamType::kVideo);
  const Session hardware("videotoolbox.h264", stream, options, 1,
                         std::make_shared<VideoToolboxProbe>());
  ASSERT_TRUE(hardware.Status().ok()) << hardware.Status();
  const DecodeOutput output = hardware.Run(stream.samples, 1, false);
  EXPECT_TRUE(output.video.empty());
  ASSERT_FALSE(output.errors.empty());
  EXPECT_EQ(output.errors.front().category, PortErrorCategory::kDecode);
}

TEST(VideoToolboxFactoryTest, ListsNoHardwareCandidateWithoutAFrameWrapper) {
  const DesktopComponentFactory factory({},
                                        std::make_shared<VideoToolboxProbe>());
  const auto candidates = factory.GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(candidates.ok());
  for (const DecoderCandidate& candidate : *candidates) {
    EXPECT_NE(candidate.kind, DecoderKind::kHardware) << candidate.name;
  }
}

TEST(VideoToolboxFactoryTest, ListsHardwareCandidatesFirstForSupportedCodecs) {
  const VideoToolboxProbe probe;
  const DesktopComponentFactory factory(HardwareOptions(),
                                        std::make_shared<VideoToolboxProbe>());
  const auto candidates = factory.GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(candidates.ok());
  size_t hardware = 0;
  for (const Fixture& fixture : kFixtures) {
    if (probe.IsHardwareDecodeSupported(fixture.codec)) {
      ++hardware;
    }
  }
  ASSERT_GE(candidates->size(), hardware);
  for (size_t index = 0; index < candidates->size(); ++index) {
    const DecoderCandidate& candidate = (*candidates)[index];
    EXPECT_EQ(candidate.kind == DecoderKind::kHardware, index < hardware)
        << candidate.name;
    if (candidate.kind == DecoderKind::kHardware) {
      EXPECT_EQ(candidate.output, DecoderOutput::kGpuSurface);
      EXPECT_FALSE(candidate.secure);
      EXPECT_EQ(candidate.codecs.size(), 1U);
    }
  }
}

TEST(VideoToolboxFactoryTest, NeverListsHardwareForAudio) {
  const DesktopComponentFactory factory(HardwareOptions(),
                                        std::make_shared<VideoToolboxProbe>());
  const auto candidates = factory.GetDecoderCandidates(StreamType::kAudio);
  ASSERT_TRUE(candidates.ok());
  for (const DecoderCandidate& candidate : *candidates) {
    EXPECT_NE(candidate.kind, DecoderKind::kHardware) << candidate.name;
  }
}

TEST(VideoToolboxFactoryTest, RefusesAHardwareCandidateWithoutAFrameWrapper) {
  const DesktopComponentFactory enabled(HardwareOptions(),
                                        std::make_shared<VideoToolboxProbe>());
  const auto listed = enabled.GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(listed.ok());
  const auto found =
      std::ranges::find_if(*listed, [](const DecoderCandidate& candidate) {
        return candidate.kind == DecoderKind::kHardware;
      });
  if (found == listed->end()) {
    GTEST_SKIP() << "VideoToolbox has no hardware decoder";
  }
  DesktopComponentFactory disabled({}, std::make_shared<VideoToolboxProbe>());
  const ClipStream stream = Load(kFixtures[0].file, StreamType::kVideo);
  const auto created =
      disabled.CreateDecoder(*found, decode_test::ConfigOf(stream), 1,
                             std::make_shared<decode_test::EventCollector>());
  EXPECT_EQ(created.status().code(), absl::StatusCode::kFailedPrecondition);
}

TEST(VideoToolboxCapabilityTest,
     QueryDecodingMatchesVtIsHardwareDecodeSupported) {
  DecodeLimits limits;
  limits.hardware_decode_offered = true;
  const DesktopCapabilityProvider provider(
      limits, std::make_shared<VideoToolboxProbe>());
  struct Case {
    CodecId codec;
    const char* codec_string;
    CMVideoCodecType type;
  };
  const std::array<Case, 3> cases = {{
      {.codec = CodecId::kH264,
       .codec_string = "avc1.640033",
       .type = kCMVideoCodecType_H264},
      {.codec = CodecId::kHevc,
       .codec_string = "hvc1.1.6.L153.B0",
       .type = kCMVideoCodecType_HEVC},
      {.codec = CodecId::kHevc,
       .codec_string = "hvc1.2.4.L153.B0",
       .type = kCMVideoCodecType_HEVC},
  }};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.codec_string);
    CapabilityRequest request;
    request.stream.codec = test.codec;
    request.stream.codec_string = test.codec_string;
    VideoInfo video;
    video.coded_width = 3840;
    video.coded_height = 2160;
    video.display_width = 3840;
    video.display_height = 2160;
    video.frame_rate = Rational::Of(30, 1);
    request.stream.format = video;
    request.mime_type = "video/mp4";
    const auto capability = provider.QueryDecoding(request);
    ASSERT_TRUE(capability.ok()) << capability.status();
    EXPECT_TRUE(capability->supported);
    const bool expected = VTIsHardwareDecodeSupported(test.type) != 0;
    EXPECT_EQ(capability->power_efficient, expected);
    EXPECT_EQ(capability->smooth, expected);
  }
}

TEST(VideoToolboxSurfacePathTest, SdlGpuMapsCoreVideoSurfaces) {
  const SurfacePath path = CoreVideoPathFor(SdlGpuSurfaceCapabilities());
  EXPECT_EQ(path, SurfacePath::kMapped);
  EXPECT_FALSE(AllowsHardwareCandidate(HardwarePreference::kAuto, path));
  EXPECT_TRUE(AllowsHardwareCandidate(HardwarePreference::kAlways, path));
  EXPECT_FALSE(AllowsHardwareCandidate(HardwarePreference::kNever, path));
}

}
}
