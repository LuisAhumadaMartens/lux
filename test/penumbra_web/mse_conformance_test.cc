#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_media_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/media_source_driver.h"
#include "penumbra/web/port/web_port.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::web::test {
namespace {

class SteppableMediaOutput final
    : public MediaOutput,
      public std::enable_shared_from_this<SteppableMediaOutput> {
 public:
  explicit SteppableMediaOutput(std::shared_ptr<ControlTaskRunner> control)
      : control_(std::move(control)) {}

  bool IsTypeSupported(std::string_view mime_type) const override {
    return mime_type.starts_with("video/mp4") ||
           mime_type.starts_with("audio/mp4");
  }

  bool SupportsChangeType() const override { return true; }

  std::unique_ptr<MediaSourceDriver> CreateDriver() override {
    return source_.CreateDriver();
  }

  absl::Duration Now() const { return now_; }

  void Advance(absl::Duration elapsed) {
    source_.Play(elapsed);
    source_.Notify();
  }

  void ExpectNoDriverViolations() const {
    EXPECT_TRUE(source_.Violations().empty());
  }

 private:
  void ScheduleUpdate() {
    if (update_pending_) {
      return;
    }
    update_pending_ = true;
    const absl::Status posted = control_->PostTask(
        [weak = weak_from_this()] {
          if (const auto output = weak.lock()) {
            output->update_pending_ = false;
            output->source_.Settle();
            output->source_.Notify();
          }
        },
        absl::ZeroDuration());
    EXPECT_TRUE(posted.ok()) << posted;
  }

  std::shared_ptr<ControlTaskRunner> control_;
  absl::Duration now_ = absl::ZeroDuration();
  bool update_pending_ = false;
  FakeMediaSource source_{&now_, [this] { ScheduleUpdate(); }};
};

std::vector<EncodedSample> Samples(uint32_t track_id) {
  std::vector<EncodedSample> samples;
  const SharedBytes bytes = SharedBytes::Adopt({0});
  for (int64_t second = 0; second < 4; ++second) {
    EncodedSample sample;
    sample.track_id = track_id;
    sample.data = bytes;
    sample.pts = {.value = second, .time_base = Rational::Of(1, 1)};
    sample.dts = sample.pts;
    sample.duration = {.value = 1, .time_base = sample.pts.time_base};
    sample.key_frame = true;
    samples.push_back(std::move(sample));
  }
  return samples;
}

class WebMseHarness final : public conformance::PortHarness {
 public:
  WebMseHarness(std::shared_ptr<SteppableMediaOutput> output,
                std::unique_ptr<Port> port)
      : output_(std::move(output)), port_(std::move(port)) {}

  WebMseHarness(const WebMseHarness&) = delete;
  WebMseHarness& operator=(const WebMseHarness&) = delete;
  ~WebMseHarness() override { output_->ExpectNoDriverViolations(); }

  Port& UnderTest() override { return *port_; }

  absl::Status AdvancePlayback([[maybe_unused]] Player& player,
                               absl::Duration elapsed) override {
    output_->Advance(elapsed);
    return absl::OkStatus();
  }

  absl::StatusOr<conformance::PresentationFixture> LoadPresentationFixture()
      override {
    conformance::PresentationFixture fixture;
    fixture.video.info.track_id = 1;
    fixture.video.info.codec = CodecId::kH264;
    fixture.video.info.codec_string = "avc1.64001f";
    fixture.video.info.format = VideoInfo{};
    fixture.video.output_mode = OutputMode::kPunchOut;
    fixture.audio.info.track_id = 2;
    fixture.audio.info.codec = CodecId::kAac;
    fixture.audio.info.codec_string = "mp4a.40.2";
    fixture.audio.info.format = AudioInfo{};
    fixture.video_samples = Samples(fixture.video.info.track_id);
    fixture.audio_samples = Samples(fixture.audio.info.track_id);
    fixture.video_preroll_samples = 1;
    fixture.audio_preroll_samples = 1;
    fixture.video_access_points = {0, 1, 2, 3};
    fixture.video_end = MediaTime::FromSeconds(4);
    fixture.audio_end = fixture.video_end;
    fixture.steppable_clock = true;
    return fixture;
  }

 private:
  std::shared_ptr<SteppableMediaOutput> output_;
  std::unique_ptr<Port> port_;
};

std::unique_ptr<conformance::PortHarness> CreateHarness(
    const std::shared_ptr<ControlTaskRunner>& control) {
  auto output = std::make_shared<SteppableMediaOutput>(control);
  WebPortOptions options;
  options.output = output;
  options.now = [output] { return output->Now(); };
  options.mse.video_samples_per_grant = 1;
  options.mse.audio_samples_per_grant = 1;
  options.muxers = std::make_shared<FakeFragmentMuxerFactory>();
  auto port = CreateWebPort(std::move(options));
  if (!port.ok()) {
    ADD_FAILURE() << port.status();
    return nullptr;
  }
  const absl::Status bound = (*port)->SetControlTaskRunner(control);
  if (!bound.ok()) {
    ADD_FAILURE() << bound;
    return nullptr;
  }
  return std::make_unique<WebMseHarness>(std::move(output), *std::move(port));
}

const std::vector<conformance::PortCase>& Cases() {
  using conformance::Capability;
  static const std::vector<conformance::PortCase> cases = {
      {.name = "WebMse",
       .factory = CreateHarness,
       .capabilities = {Capability::kAsyncGrants, Capability::kPunchOutOutput,
                        Capability::kPresentationFixture}}};
  return cases;
}

LUX_PORT_CONFORMANCE_INSTANTIATE_ONE(OutputConformance, WebMseConformance,
                                     Cases());
LUX_PORT_CONFORMANCE_INSTANTIATE_ONE(TruncationConformance, WebMseConformance,
                                     Cases());

}
}
