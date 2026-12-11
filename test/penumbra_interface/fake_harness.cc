#include "fake_harness.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_port.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::test {
namespace {

using conformance::Capability;
using conformance::PortCase;
using conformance::PortHarness;

constexpr TimeDelta kModelledTruncationGuard = TimeDelta::FromMilliseconds(100);

class FakeHarness final : public PortHarness {
 public:
  FakeHarness(std::shared_ptr<ControlTaskRunner> control, FakeFaults faults,
              bool modelled)
      : port_(std::move(control), faults, modelled),
        modelled_(modelled),
        elementary_samples_before_streams_(
            faults.elementary_samples_before_streams),
        elementary_duplicate_error_(faults.elementary_duplicate_error),
        elementary_ignore_pause_(faults.elementary_ignore_pause) {
    if (modelled) {
      port_.SetTruncationGuard(kModelledTruncationGuard);
    }
  }

  Port& UnderTest() override { return port_; }

  absl::StatusOr<conformance::DecoderVideoFixture> LoadDecoderVideoFixture()
      override {
    auto config = conformance::VideoStream();
    auto& video = std::get<VideoInfo>(config.info.format);
    video.coded_width = video.display_width = 2;
    video.coded_height = video.display_height = 2;
    return conformance::DecoderVideoFixture{
        .config = std::move(config),
        .samples = {conformance::MakeSample(conformance::kVideoTrack, 0),
                    conformance::MakeSample(conformance::kVideoTrack, 1)},
        .presentation_times = {MediaTime::Zero(),
                               MediaTime::FromMicroseconds(33333)},
        .width = 2,
        .height = 2,
        .frame_digests = {},
        .digest_frame = {}};
  }

  absl::StatusOr<conformance::DecoderAudioFixture> LoadDecoderAudioFixture()
      override {
    return conformance::DecoderAudioFixture{
        .config = conformance::AudioStream(),
        .samples = {conformance::MakeSample(conformance::kAudioTrack, 0),
                    conformance::MakeSample(conformance::kAudioTrack, 1)},
        .presentation_times = {MediaTime::Zero(),
                               MediaTime::FromMicroseconds(21333)},
        .frame_counts = {1, 1},
        .sample_rate = 48000,
        .channel_count = 2,
        .format = SampleFormat::kF32,
        .buffer_digests = {},
        .digest_buffer = {}};
  }

  absl::StatusOr<conformance::PresentationFixture> LoadPresentationFixture()
      override {
    if (!modelled_) {
      return absl::UnimplementedError("the scripted fake port has no model");
    }
    conformance::PresentationFixture fixture;
    fixture.video = conformance::VideoStream();
    fixture.audio = conformance::AudioStream();
    for (int64_t index = 0; index < 20; ++index) {
      fixture.video_samples.push_back(
          conformance::MakeSample(conformance::kVideoTrack, index));
    }
    for (int64_t index = 0; index < 30; ++index) {
      fixture.audio_samples.push_back(
          conformance::MakeSample(conformance::kAudioTrack, index));
    }
    for (const size_t index : {0, 5, 10, 15}) {
      fixture.video_samples[index].key_frame = true;
      fixture.video_access_points.push_back(index);
    }
    fixture.video_preroll_samples = 2;
    fixture.audio_preroll_samples = 10;
    fixture.video_end = MediaTime::FromMicroseconds(666'000);
    fixture.audio_end = MediaTime::FromMicroseconds(639'000);
    fixture.steppable_clock = true;
    return fixture;
  }

  absl::Status RequestData(Player& player, uint32_t track_id,
                           size_t max_samples) override {
    auto* fake = dynamic_cast<FakePlayer*>(&player);
    return fake == nullptr ? NotFake()
                           : fake->RequestData(track_id, max_samples);
  }

  absl::Status RequestDecoderData(Decoder& decoder, size_t count) override {
    auto* fake = dynamic_cast<FakeDecoder*>(&decoder);
    return fake == nullptr ? NotFake() : fake->RequestData(count);
  }

  absl::Status InjectError(Player& player, const PortError& error) override {
    auto* fake = dynamic_cast<FakePlayer*>(&player);
    return fake == nullptr ? NotFake() : fake->ReportError(error);
  }

  absl::Status AdvancePlayback(Player& player,
                               absl::Duration elapsed) override {
    auto* fake = dynamic_cast<FakePlayer*>(&player);
    return fake == nullptr ? NotFake() : fake->Advance(elapsed);
  }

  std::optional<DecodedVideoFrame> DriveVsync(VideoSink& sink,
                                              MediaTime time) override {
    auto* fake = dynamic_cast<FakeVideoSink*>(&sink);
    return fake == nullptr ? std::nullopt : fake->Vsync(time);
  }

  std::optional<MediaTime> DriveVideoOutput(
      Player& player, MediaTime time, conformance::FrameFate fate) override {
    auto* fake = dynamic_cast<FakePlayer*>(&player);
    return fake == nullptr
               ? std::nullopt
               : fake->TakeFrame(time, fate == conformance::FrameFate::kRefuse);
  }

  size_t DriveAudioRender(AudioSink& sink,
                          std::span<uint8_t> destination) override {
    auto* fake = dynamic_cast<FakeAudioSink*>(&sink);
    return fake == nullptr ? 0 : fake->Render(destination);
  }

  absl::StatusOr<std::string> ServeHttp(
      const conformance::HttpFixture& fixture) override {
    HttpScript script;
    script.status = fixture.unreachable ? 0 : fixture.status;
    script.request_start = absl::Milliseconds(1);
    script.response_start = absl::Milliseconds(2);
    absl::Duration arrival = absl::Milliseconds(3);
    for (const std::string& chunk : fixture.chunks) {
      script.chunks.push_back(
          {.data = SharedBytes::Adopt({chunk.begin(), chunk.end()}),
           .arrival_time = arrival});
      arrival += absl::Milliseconds(1);
    }
    script.completion = arrival;
    if (fixture.unreachable) {
      script.failure = absl::UnavailableError("connection refused");
    }
    absl::Status status = port_.Http().SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    return std::string("https://conformance.invalid/fixture");
  }

  size_t StepTransport(size_t max_events) override {
    return port_.Http().Pump(max_events);
  }

  absl::StatusOr<conformance::ByteStreamFixture> LoadByteStreamFixture()
      override {
    conformance::ByteStreamFixture fixture{.url = "fake://conformance/fixture",
                                           .bytes = {0, 1, 2, 127, 128, 255},
                                           .seekable = true};
    ByteStreamScript script;
    script.info.seekable = fixture.seekable;
    script.info.size = fixture.bytes.size();
    script.info.final_url = fixture.url;
    script.chunks.push_back({.data = SharedBytes::Adopt({0, 1, 2}),
                             .arrival_time = absl::Milliseconds(1)});
    script.chunks.push_back({.data = SharedBytes::Adopt({127, 128, 255}),
                             .arrival_time = absl::Milliseconds(2)});
    port_.ByteStreams().SetScript(std::move(script));
    return fixture;
  }

  absl::StatusOr<conformance::ByteStreamFixture> LoadByteStreamRangeFixture()
      override {
    return LoadByteStreamFixture();
  }

  size_t StepByteStream(size_t max_events) override {
    return port_.ByteStreams().Pump(max_events);
  }

  absl::StatusOr<std::string> LoadByteStreamErrorFixture() override {
    ByteStreamScript script;
    script.failure = absl::NotFoundError("fixture not found");
    port_.ByteStreams().SetScript(std::move(script));
    return std::string("fake://conformance/missing");
  }

  absl::StatusOr<conformance::ElementaryStreamFixture>
  LoadElementaryStreamFixture() override {
    conformance::ElementaryStreamFixture fixture;
    fixture.url = "fakeelem://conformance/fixture";
    fixture.streams = {conformance::VideoStream().info,
                       conformance::AudioStream().info};
    auto video_first = conformance::MakeSample(conformance::kVideoTrack, 0);
    video_first.data = SharedBytes::Adopt({0x11, 0x12});
    auto audio = conformance::MakeSample(conformance::kAudioTrack, 0);
    audio.data = SharedBytes::Adopt({0x21, 0x22, 0x23});
    auto video_second = conformance::MakeSample(conformance::kVideoTrack, 1);
    video_second.data = SharedBytes::Adopt({0x31, 0x32, 0x33, 0x34});
    fixture.samples = {video_first, audio, video_second};
    ElementaryStreamScript script;
    script.streams = fixture.streams;
    script.samples = fixture.samples;
    script.samples_before_streams = elementary_samples_before_streams_;
    script.ignore_pause = elementary_ignore_pause_;
    port_.ElementaryStreams().SetScript(std::move(script));
    return fixture;
  }

  absl::StatusOr<std::string> LoadElementaryStreamErrorFixture() override {
    ElementaryStreamScript script;
    script.failure = absl::NotFoundError("elementary fixture not found");
    script.error_before_streams = true;
    script.duplicate_error = elementary_duplicate_error_;
    port_.ElementaryStreams().SetScript(std::move(script));
    return std::string("fakeelem://conformance/missing");
  }

  size_t StepElementaryStream(size_t max_events) override {
    return port_.ElementaryStreams().Pump(max_events);
  }

 private:
  static absl::Status NotFake() {
    return absl::InternalError("object was not created by the fake port");
  }

  FakePort port_;
  bool modelled_;
  bool elementary_samples_before_streams_;
  bool elementary_duplicate_error_;
  bool elementary_ignore_pause_;
};

PortCase MakeCase(std::string name, FakeFaults faults, bool modelled = false) {
  PortCase port_case = {
      .name = std::move(name),
      .factory =
          [faults, modelled](std::shared_ptr<ControlTaskRunner> control) {
            return std::make_unique<FakeHarness>(std::move(control), faults,
                                                 modelled);
          },
      .capabilities =
          {Capability::kDataRequestHook, Capability::kErrorInjection,
           Capability::kFragmentInput, Capability::kPunchOutOutput,
           Capability::kTextureOutput, Capability::kComponents,
           Capability::kDecoderVideoFixture, Capability::kDecoderAudioFixture,
           Capability::kVsyncDrive, Capability::kAudioRenderDrive,
           Capability::kHttpFixture, Capability::kTransportStep,
           Capability::kByteStreamFixture, Capability::kByteStreamRangeFixture,
           Capability::kByteStreamStep, Capability::kByteStreamErrorFixture,
           Capability::kElementaryStreamFixture,
           Capability::kElementaryStreamStep,
           Capability::kElementaryStreamErrorFixture},
      .capability_query_budget = absl::Milliseconds(1)};
  if (modelled) {
    port_case.capabilities.insert(Capability::kPresentationFixture);
    port_case.capabilities.insert(Capability::kEvidence);
    port_case.capabilities.insert(Capability::kVideoOutputDrive);
  } else {
    port_case.capabilities.insert(Capability::kClockAdvance);
  }
  return port_case;
}

}

std::vector<PortCase> FakePortCases() {
  std::vector<PortCase> cases;
  cases.push_back(MakeCase("fake", {}));
  cases.push_back(MakeCase("fake_modelled", {}, true));
  return cases;
}

std::vector<PortCase> BrokenFakePortCases() {
  std::vector<PortCase> cases;
  cases.push_back(MakeCase("broken_reentrant_callback",
                           {.deliver_outside_callback_scope = true}));
  cases.push_back(
      MakeCase("broken_ignored_seek_ticket", {.ignore_seek_ticket = true}));
  cases.push_back(MakeCase("broken_non_monotonic_audio_position",
                           {.regress_media_time = true}));
  cases.push_back(MakeCase("broken_decoder_flush_retains_grant",
                           {.retain_decoder_grant_on_flush = true}));
  cases.push_back(MakeCase("broken_decoder_audio_timestamps",
                           {.shift_decoder_audio_timestamps = true}));
  cases.push_back(MakeCase("broken_decoder_flush_leaks_output",
                           {.leak_stale_output_after_flush = true}));
  cases.push_back(MakeCase("broken_transport_callback_after_stop",
                           {.transport_callback_after_stop = true}));
  cases.push_back(MakeCase("broken_transport_arrival_regresses",
                           {.transport_arrival_regresses = true}));
  cases.push_back(MakeCase("broken_fallback_retains_recipients",
                           {.fallback_retains_recipients = true}));
  cases.push_back(MakeCase("broken_elementary_samples_before_streams",
                           {.elementary_samples_before_streams = true}));
  cases.push_back(MakeCase("broken_elementary_duplicate_error",
                           {.elementary_duplicate_error = true}));
  cases.push_back(MakeCase("broken_elementary_ignores_pause",
                           {.elementary_ignore_pause = true}));
  cases.push_back(MakeCase("broken_ready_before_preroll",
                           {.ready_before_preroll = true}, true));
  cases.push_back(MakeCase("broken_presenting_without_ready",
                           {.presenting_without_ready = true}, true));
  cases.push_back(MakeCase("broken_end_before_last_output",
                           {.end_before_last_output = true}, true));
  cases.push_back(MakeCase("broken_truncation_keeps_grant",
                           {.truncation_keeps_grant = true}, true));
  cases.push_back(MakeCase("broken_truncation_reports_state",
                           {.truncation_reports_state = true}, true));
  cases.push_back(MakeCase("broken_truncation_discards_other_track",
                           {.truncation_discards_other_track = true}, true));
  cases.push_back(
      MakeCase("broken_half_known_display", {.half_known_display = true}));
  cases.push_back(MakeCase("broken_evidence_no_attach",
                           {.evidence_no_attach = true}, true));
  cases.push_back(MakeCase("broken_evidence_frame_twice",
                           {.evidence_frame_twice = true}, true));
  cases.push_back(MakeCase("broken_evidence_audio_gap",
                           {.evidence_audio_gap = true}, true));
  cases.push_back(MakeCase("broken_evidence_silence_while_held",
                           {.evidence_silence_while_held = true}, true));
  cases.push_back(MakeCase("broken_evidence_clock_unrecorded",
                           {.evidence_clock_unrecorded = true}, true));
  cases.push_back(MakeCase("broken_evidence_state_unrecorded",
                           {.evidence_state_unrecorded = true}, true));
  cases.push_back(MakeCase("broken_evidence_stale_ticket",
                           {.evidence_stale_ticket = true}, true));
  cases.push_back(MakeCase("broken_evidence_take_unrecorded",
                           {.evidence_take_unrecorded = true}, true));
  cases.push_back(MakeCase("broken_evidence_refusal_unpaired",
                           {.evidence_refusal_unpaired = true}, true));
  return cases;
}

}
