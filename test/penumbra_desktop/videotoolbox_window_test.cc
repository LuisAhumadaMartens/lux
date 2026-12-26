#include <CoreVideo/CVPixelBuffer.h>
#include <CoreVideo/CVPixelBufferIOSurface.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gpu_test_environment.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/decode_session.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/core_video_surface.h"
#include "penumbra/desktop/video/metal_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/videotoolbox_support.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "videotoolbox_session_observer.h"

namespace penumbra::desktop {
namespace {

constexpr uint64_t kLinkTimeoutNs = 2'000'000'000;
constexpr int32_t kPumpMilliseconds = 4;

struct WindowLifetime {
  std::unique_ptr<SdlVideoSession> session;
  std::unique_ptr<SdlWindow> window;
};

class StubObserver final : public DesktopWindowObserver {
 public:
  void PresenterAttached(WindowPresenter& presenter) override {
    presenter_ = &presenter;
  }
  void PresenterReleased() noexcept override { presenter_ = nullptr; }

  [[nodiscard]] WindowPresenter* Attached() const { return presenter_; }

 private:
  WindowPresenter* presenter_ = nullptr;
};

class LinkDriver final : public PresenterObserver {
 public:
  LinkDriver(Port* port, SDL_Window* window) : port_(port), window_(window) {}

  void OnRefreshRateChanged(const RefreshRate& /*rate*/) override {}
  void OnPresented(const PresentRecord& record) override {
    records.push_back(record);
  }
  void OnPresentFeedback(const PresentFeedback& shown) override {
    feedback.push_back(shown);
  }
  void OnRefreshDue(const RefreshDeadline& /*deadline*/) override {
    if (submit) {
      const uint64_t start = SDL_GetTicksNS();
      status =
          PresentDesktopWindowFrame(*port_, window_, MediaTime::Zero(), false);
      present_ns = SDL_GetTicksNS() - start;
    }
    ran = true;
  }

  absl::Status status;
  bool ran = false;
  bool submit = true;
  uint64_t present_ns = 0;
  std::vector<PresentRecord> records;
  std::vector<PresentFeedback> feedback;

 private:
  Port* port_;
  SDL_Window* window_;
};

class QueuedFrames final : public VideoFrameSource {
 public:
  explicit QueuedFrames(std::vector<DecodedVideoFrame> frames)
      : frames_(std::move(frames)) {}

  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime /*time*/) noexcept override {
    if (next_ >= frames_.size()) {
      return std::nullopt;
    }
    return frames_[next_++];
  }

 private:
  std::vector<DecodedVideoFrame> frames_;
  size_t next_ = 0;
};

class VideoToolboxWindowTest : public ::testing::Test {
 protected:
  void TearDown() override {
    if (observer_.Attached() != nullptr && driver_ != nullptr) {
      observer_.Attached()->SetObserver(nullptr);
    }
    sink_.reset();
    if (control_ != nullptr && lifetime_ != nullptr) {
      control_->DetachWindow(lifetime_->window->get());
    }
    lifetime_.reset();
    port_.reset();
  }

  static void Unavailable(const absl::Status& status) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A window is required: " << status;
      return;
    }
    GTEST_SKIP() << "No window: " << status;
  }

  bool Open(HardwarePreference preference) {
    auto session = SdlVideoSession::Create(SessionMode::kWindowed);
    if (!session.ok()) {
      Unavailable(session.status());
      return false;
    }
    auto window = SdlWindow::Create(**session, "VideoToolbox test",
                                    {.width = 320, .height = 180});
    if (!window.ok()) {
      Unavailable(window.status());
      return false;
    }
    lifetime_ = std::make_shared<WindowLifetime>(WindowLifetime{
        .session = std::move(*session), .window = std::move(*window)});
    DesktopPortOptions options;
    options.decoder_settings.prefer_hardware = preference;
    auto port = CreatePort(std::move(options));
    if (!port.ok()) {
      ADD_FAILURE() << port.status();
      return false;
    }
    port_ = std::move(*port);
    control_ = GetDesktopWindowControl(*port_);
    if (control_ == nullptr || !control_->AttachWindow(lifetime_->window->get(),
                                                       lifetime_, observer_)) {
      ADD_FAILURE() << "The window did not attach";
      return false;
    }
    auto sink = port_->CreateVideoSink(OutputMode::kTexture);
    if (!sink.ok()) {
      Unavailable(sink.status());
      return false;
    }
    sink_ = std::move(*sink);
    return true;
  }

  void Decode(std::string_view fixture, CodecId codec, std::string_view name,
              std::vector<DecodedVideoFrame>& frames) {
    const auto statistics = control_->GetPresenterStatistics();
    ASSERT_TRUE(statistics.has_value());
    ASSERT_EQ(statistics->choice.backend, PresenterBackend::kMetal);

    const auto candidates = port_->GetDecoderCandidates(StreamType::kVideo);
    ASSERT_TRUE(candidates.ok()) << candidates.status();
    const auto first_for_codec = std::ranges::find_if(
        *candidates, [codec](const DecoderCandidate& candidate) {
          return std::ranges::find(candidate.codecs, codec) !=
                 candidate.codecs.end();
        });
    ASSERT_NE(first_for_codec, candidates->end());
    ASSERT_EQ(first_for_codec->name, name);

    const auto clip = decode_test::ReadFirstStream(fixture, StreamType::kVideo);
    ASSERT_TRUE(clip.ok()) << clip.status();
    ASSERT_EQ(clip->info.codec, codec);
    auto events = std::make_shared<decode_test::EventCollector>();
    auto decoder = port_->CreateDecoder(
        *first_for_codec, decode_test::ConfigOf(*clip), 1, events);
    ASSERT_TRUE(decoder.ok()) << decoder.status();
    decode_test::DecodeOutput decoded =
        decode_test::RunDecode({.decoder = decoder->get(),
                                .events = events.get(),
                                .ticket = 1,
                                .samples = clip->samples,
                                .end_stream = true,
                                .stop_after_writes = 0});
    ASSERT_TRUE((*decoder)->Stop().ok());
    ASSERT_FALSE(decoded.timed_out);
    ASSERT_TRUE(decoded.end_of_stream);
    ASSERT_TRUE(decoded.errors.empty());
    ASSERT_FALSE(decoded.video.empty());
    frames = std::move(decoded.video);
  }

  void VerifyDecodedSurfaces(std::string_view fixture, CodecId codec,
                             std::string_view decoder,
                             std::optional<PixelFormat> expected_layout,
                             std::optional<size_t> expected_frame_count);

  absl::Status Refresh(bool submit) {
    WindowPresenter* const presenter = observer_.Attached();
    SDL_Window* const window = lifetime_->window->get();
    if (driver_ == nullptr) {
      SDL_SetWindowAlwaysOnTop(window, true);
      SDL_RaiseWindow(window);
      driver_ = std::make_shared<LinkDriver>(port_.get(), window);
      presenter->SetObserver(driver_);
    }
    driver_->submit = submit;
    driver_->ran = false;
    presenter->RequestRefresh(RefreshDemand::kSingle);
    const uint64_t deadline = SDL_GetTicksNS() + kLinkTimeoutNs;
    SDL_Event event;
    while (!driver_->ran && SDL_GetTicksNS() < deadline) {
      static_cast<void>(SDL_WaitEventTimeout(&event, kPumpMilliseconds));
    }
    if (!driver_->ran) {
      return absl::DeadlineExceededError("The display link did not fire");
    }
    return driver_->status;
  }

  std::shared_ptr<WindowLifetime> lifetime_;
  std::unique_ptr<Port> port_;
  DesktopWindowControl* control_ = nullptr;
  StubObserver observer_;
  std::unique_ptr<VideoSink> sink_;
  std::shared_ptr<LinkDriver> driver_;
};

TEST_F(VideoToolboxWindowTest, AutoOnTheMetalPresenterImportsHardwareFrames) {
  if (!VideoToolboxProbe().IsHardwareDecodeSupported(CodecId::kH264)) {
    GTEST_SKIP() << "VideoToolbox has no hardware H.264 decoder";
  }
  if (!Open(HardwarePreference::kAuto)) {
    return;
  }
  std::vector<DecodedVideoFrame> decoded;
  ASSERT_NO_FATAL_FAILURE(Decode("h264_high_bframes.mp4", CodecId::kH264,
                                 "videotoolbox.h264", decoded));
  const size_t frames = decoded.size();

  ASSERT_TRUE(
      sink_->Start(std::make_shared<QueuedFrames>(std::move(decoded))).ok());
  for (size_t frame = 0; frame < frames; ++frame) {
    const absl::Status presented = Refresh(true);
    ASSERT_TRUE(presented.ok()) << presented;
  }

  const auto decode = GetDesktopDecodeStatistics(*port_);
  ASSERT_TRUE(decode.has_value());
  EXPECT_EQ(decode->video_decoder, "videotoolbox.h264");
  EXPECT_EQ(decode->video_decoder_kind, DecoderKind::kHardware);
  EXPECT_EQ(decode->surface_paths.imported_frames, frames);
  EXPECT_EQ(decode->surface_paths.mapped_frames, 0U);
  EXPECT_EQ(decode->surface_paths.refused_frames, 0U);
}

void VideoToolboxWindowTest::VerifyDecodedSurfaces(
    std::string_view fixture, CodecId codec, std::string_view decoder,
    std::optional<PixelFormat> expected_layout,
    std::optional<size_t> expected_frame_count) {
  if (!VideoToolboxProbe().IsHardwareDecodeSupported(codec)) {
    GTEST_SKIP() << "Hardware decoding unavailable for " << decoder;
  }
  if (!Open(HardwarePreference::kAuto)) {
    return;
  }
  const auto* presenter =
      dynamic_cast<const MetalPresenter*>(observer_.Attached());
  ASSERT_NE(presenter, nullptr);
  std::vector<DecodedVideoFrame> frames;
  const auto before = decode_test::ObservedSessions();
  ASSERT_NO_FATAL_FAILURE(Decode(fixture, codec, decoder, frames));
  const auto after = decode_test::ObservedSessions();
  const size_t created = after.created - before.created;
  const size_t hardware = after.hardware - before.hardware;
  RecordProperty("decoder_sessions", std::to_string(created));
  RecordProperty("hardware_decoder_sessions", std::to_string(hardware));
  ASSERT_GT(created, 0U);
  EXPECT_EQ(hardware, created);
  if (expected_frame_count.has_value()) {
    ASSERT_EQ(frames.size(), *expected_frame_count);
  }
  ASSERT_TRUE(sink_->Start(std::make_shared<QueuedFrames>(frames)).ok());

  std::vector<uint64_t> present_ns;
  for (const auto& frame : frames) {
    SCOPED_TRACE(frame.presentation_time.InMicroseconds());
    const auto* surface =
        dynamic_cast<const CoreVideoSurface*>(SurfaceOf(frame));
    ASSERT_NE(surface, nullptr);
    if (expected_layout.has_value()) {
      EXPECT_EQ(surface->Layout().format, *expected_layout);
    }
    const void* const io_surface =
        static_cast<const void*>(CVPixelBufferGetIOSurface(
            static_cast<CVPixelBufferRef>(surface->PixelBuffer())));
    ASSERT_NE(io_surface, nullptr);
    const absl::Status presented = Refresh(true);
    ASSERT_TRUE(presented.ok()) << presented;
    ASSERT_EQ(driver_->records.size(), present_ns.size() + 1);
    ASSERT_TRUE(driver_->records.back().new_frame);
    ASSERT_EQ(driver_->records.back().media_time, frame.presentation_time);
    ASSERT_GT(driver_->records.back().video_rect.width, 0);
    ASSERT_GT(driver_->records.back().video_rect.height, 0);
    const auto planes = presenter->BoundPlanes();
    ASSERT_EQ(planes.size(), 2U);
    for (size_t index = 0; index < planes.size(); ++index) {
      ASSERT_EQ(planes.at(index).io_surface, io_surface);
      ASSERT_EQ(planes.at(index).io_surface_plane, index);
    }
    present_ns.push_back(driver_->present_ns);
  }
  const uint64_t deadline = SDL_GetTicksNS() + kLinkTimeoutNs;
  while (SDL_GetTicksNS() < deadline) {
    const auto counts = presenter->FeedbackCounters();
    if (counts.delivered + counts.discarded + counts.abandoned >=
        frames.size()) {
      break;
    }
    const absl::Status polled = Refresh(false);
    ASSERT_TRUE(polled.ok()) << polled;
  }
  const auto statistics = GetDesktopDecodeStatistics(*port_);
  ASSERT_TRUE(statistics.has_value());
  EXPECT_EQ(statistics->surface_paths.imported_frames, frames.size());
  EXPECT_EQ(statistics->surface_paths.mapped_frames, 0U);
  EXPECT_EQ(statistics->surface_paths.refused_frames, 0U);

  std::ranges::sort(present_ns);
  RecordProperty("width", frames.front().width);
  RecordProperty("height", frames.front().height);
  RecordProperty("imported_frames", frames.size());
  RecordProperty("displayed_frames", driver_->feedback.size());
  RecordProperty("median_present_call_ns",
                 std::midpoint(present_ns.at((present_ns.size() - 1) / 2),
                               present_ns.at(present_ns.size() / 2)));
  const auto counts = presenter->FeedbackCounters();
  if (!testing::GpuRequired() && counts.delivered == 0) {
    GTEST_SKIP() << "The display showed no presented drawable: discarded "
                 << counts.discarded << ", abandoned " << counts.abandoned;
  }
  ASSERT_FALSE(driver_->feedback.empty()) << "No decoded drawable was shown";
  for (const auto& shown : driver_->feedback) {
    ASSERT_GT(shown.actual_present_ticks_ns, 0);
    const auto record =
        std::ranges::find(driver_->records, shown.refresh_sequence,
                          &PresentRecord::refresh_sequence);
    ASSERT_NE(record, driver_->records.end());
  }
}

TEST_F(VideoToolboxWindowTest, DecodedSurfacesReachTheDisplay) {
  const char* fixture = SDL_getenv("LUX_DECODE_SPIKE_FIXTURE");
  VerifyDecodedSurfaces(fixture != nullptr ? fixture : "h264_high_bframes.mp4",
                        CodecId::kH264, "videotoolbox.h264", std::nullopt,
                        std::nullopt);
}

TEST_F(VideoToolboxWindowTest, HevcMainSurfacesReachTheDisplay) {
  VerifyDecodedSurfaces("hevc_main_bframes.mp4", CodecId::kHevc,
                        "videotoolbox.hevc", PixelFormat::kNv12, 24U);
}

TEST_F(VideoToolboxWindowTest, HevcMain10SurfacesReachTheDisplay) {
  VerifyDecodedSurfaces("hevc_main10_bframes.mp4", CodecId::kHevc,
                        "videotoolbox.hevc", PixelFormat::kP010, 24U);
}

TEST_F(VideoToolboxWindowTest, Av1MainSurfacesReachTheDisplay) {
  VerifyDecodedSurfaces("av1_main.mp4", CodecId::kAv1, "videotoolbox.av1",
                        PixelFormat::kNv12, 24U);
}

TEST_F(VideoToolboxWindowTest, Av1Main10SurfacesReachTheDisplay) {
  VerifyDecodedSurfaces("av1_main10.mp4", CodecId::kAv1, "videotoolbox.av1",
                        PixelFormat::kP010, 24U);
}

TEST_F(VideoToolboxWindowTest, NeverOnTheMetalPresenterOffersNoHardware) {
  if (!Open(HardwarePreference::kNever)) {
    return;
  }
  const auto candidates = port_->GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(candidates.ok()) << candidates.status();
  EXPECT_TRUE(
      std::ranges::none_of(*candidates, [](const DecoderCandidate& candidate) {
        return candidate.kind == DecoderKind::kHardware;
      }));
}

}
}
