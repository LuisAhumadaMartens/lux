#ifndef TEST_PENUMBRA_CONFORMANCE_PORT_HARNESS_H_
#define TEST_PENUMBRA_CONFORMANCE_PORT_HARNESS_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::conformance {

enum class Capability {
  kDataRequestHook,
  kAsyncGrants,
  kErrorInjection,
  kClockAdvance,
  kFragmentInput,
  kPunchOutOutput,
  kTextureOutput,
  kComponents,
  kDecoderVideoFixture,
  kDecoderAudioFixture,
  kVsyncDrive,
  kAudioRenderDrive,
  kHttpFixture,
  kTransportStep,
  kCoarseHttpTiming,
  kFallbackDemuxer,
  kByteStreamFixture,
  kByteStreamStep,
  kByteStreamErrorFixture,
  kByteStreamRangeFixture,
  kByteStreamHttpRangeFixture,
  kElementaryStreamFixture,
  kElementaryStreamStep,
  kElementaryStreamErrorFixture,
  kPresentationFixture,
  kEvidence,
  kVideoOutputDrive,
};

enum class FrameFate { kPresent, kRefuse };

struct HttpFixture {
  int status = 200;
  std::vector<std::string> chunks;
  bool unreachable = false;
};

struct FallbackClip {
  std::vector<uint8_t> bytes;
  std::string name_hint;
};

struct ByteStreamFixture {
  std::string url;
  std::vector<uint8_t> bytes;
  bool seekable = false;
};

struct ElementaryStreamFixture {
  std::string url;
  std::vector<StreamInfo> streams;
  std::vector<EncodedSample> samples;
};

struct DecoderVideoFixture {
  StreamConfig config;
  std::vector<EncodedSample> samples;
  std::vector<MediaTime> presentation_times;
  int32_t width = 0;
  int32_t height = 0;
  std::vector<std::string> frame_digests;
  std::function<std::string(const DecodedVideoFrame&)> digest_frame;
};

struct DecoderAudioFixture {
  StreamConfig config;
  std::vector<EncodedSample> samples;
  std::vector<MediaTime> presentation_times;
  std::vector<int32_t> frame_counts;
  int32_t sample_rate = 0;
  int32_t channel_count = 0;
  SampleFormat format = SampleFormat::kUnknown;
  std::vector<std::string> buffer_digests;
  std::function<std::string(const DecodedAudioBuffer&)> digest_buffer;
};

struct PresentationFixture {
  StreamConfig video;
  StreamConfig audio;
  std::vector<EncodedSample> video_samples;
  std::vector<EncodedSample> audio_samples;
  size_t video_preroll_samples = 0;
  size_t audio_preroll_samples = 0;
  std::vector<size_t> video_access_points;
  MediaTime video_end = MediaTime::Zero();
  MediaTime audio_end = MediaTime::Zero();
  bool steppable_clock = false;
};

std::string CapabilityName(Capability capability);

class PortHarness {
 public:
  virtual ~PortHarness() = default;
  virtual Port& UnderTest() = 0;
  virtual absl::Status RequestData(Player& player, uint32_t track_id,
                                   size_t max_samples);
  virtual absl::Status RequestDecoderData(Decoder& decoder, size_t count);
  virtual absl::StatusOr<DecoderVideoFixture> LoadDecoderVideoFixture();
  virtual absl::StatusOr<DecoderAudioFixture> LoadDecoderAudioFixture();
  virtual absl::Status InjectError(Player& player, const PortError& error);
  virtual absl::Status AdvancePlayback(Player& player, absl::Duration elapsed);
  virtual std::optional<DecodedVideoFrame> DriveVsync(VideoSink& sink,
                                                      MediaTime time);
  virtual std::optional<MediaTime> DriveVideoOutput(Player& player,
                                                    MediaTime time,
                                                    FrameFate fate);
  virtual size_t DriveAudioRender(AudioSink& sink,
                                  std::span<uint8_t> destination);
  virtual absl::StatusOr<std::string> ServeHttp(const HttpFixture& fixture);
  virtual size_t StepTransport(size_t max_events);
  virtual absl::StatusOr<FallbackClip> LoadFallbackClip();
  virtual absl::StatusOr<ByteStreamFixture> LoadByteStreamFixture();
  virtual absl::StatusOr<ByteStreamFixture> LoadByteStreamRangeFixture();
  virtual absl::StatusOr<ByteStreamFixture> LoadByteStreamHttpRangeFixture();
  virtual absl::StatusOr<std::string> LoadByteStreamErrorFixture();
  virtual size_t StepByteStream(size_t max_events);
  virtual absl::StatusOr<ElementaryStreamFixture> LoadElementaryStreamFixture();
  virtual absl::StatusOr<std::string> LoadElementaryStreamErrorFixture();
  virtual size_t StepElementaryStream(size_t max_events);
  virtual absl::StatusOr<PresentationFixture> LoadPresentationFixture();
};

using PortFactory = std::function<std::unique_ptr<PortHarness>(
    std::shared_ptr<ControlTaskRunner> control)>;

struct PortCase {
  std::string name;
  PortFactory factory;
  std::set<Capability> capabilities;
  absl::Duration capability_query_budget = absl::Milliseconds(1);
};

void PrintTo(const PortCase& port_case, std::ostream* out);

std::string PortCaseName(const ::testing::TestParamInfo<PortCase>& info);

}

#endif
