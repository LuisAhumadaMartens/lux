#ifndef PENUMBRA_DESKTOP_VIDEO_PRESENTER_H_
#define PENUMBRA_DESKTOP_VIDEO_PRESENTER_H_

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

enum class ScalingFilter : uint8_t {
  kLinear,
  kNearest,
};

enum class SurfaceKind : uint8_t {
  kTexturePlanes,
  kCoreVideoPixelBuffer,
  kDrmPrime,
};

struct SurfaceLayout {
  PixelFormat format = PixelFormat::kUnknown;
  PixelSize size;
};

struct SurfaceMapping {
  PixelFormat format = PixelFormat::kUnknown;
  PixelSize size;
  std::array<VideoPlane, DecodedVideoFrame::kMaxPlanes> planes{};
  std::shared_ptr<const void> keep_alive;
};

class GpuSurfaceHandle {
 public:
  virtual ~GpuSurfaceHandle() = default;
  [[nodiscard]] virtual SurfaceKind Kind() const = 0;
  [[nodiscard]] virtual SurfaceLayout Layout() const = 0;
  [[nodiscard]] virtual bool Mappable() const { return false; }
  [[nodiscard]] virtual absl::StatusOr<SurfaceMapping> Map() const {
    return absl::UnimplementedError("The surface has no CPU mapping");
  }
};

inline std::shared_ptr<const void> MakeOpaqueStorage(
    std::shared_ptr<const GpuSurfaceHandle> handle) {
  return handle;
}

inline const GpuSurfaceHandle* SurfaceOf(const DecodedVideoFrame& frame) {
  if (frame.format != PixelFormat::kOpaque) {
    return nullptr;
  }
  return static_cast<const GpuSurfaceHandle*>(frame.storage.get());
}

class PublishedPixelSize {
 public:
  void Store(PixelSize size) {
    packed_.store(
        (static_cast<uint64_t>(static_cast<uint32_t>(size.width)) << 32U) |
            static_cast<uint32_t>(size.height),
        std::memory_order_relaxed);
  }

  [[nodiscard]] PixelSize Load() const {
    const uint64_t packed = packed_.load(std::memory_order_relaxed);
    return PixelSize{.width = static_cast<int32_t>(packed >> 32U),
                     .height = static_cast<int32_t>(packed & 0xFFFFFFFFU)};
  }

 private:
  std::atomic<uint64_t> packed_{0};
};

struct RefreshRate {
  Rational hertz;

  [[nodiscard]] bool is_known() const { return hertz.is_positive(); }
  [[nodiscard]] TimeDelta Interval() const {
    if (!is_known()) {
      return TimeDelta::Unknown();
    }
    return TimeDelta::FromMicroseconds(
        ((hertz.denominator() * 1'000'000) + (hertz.numerator() / 2)) /
        hertz.numerator());
  }
};

enum class PresentTimingSupport : uint8_t {
  kNone,
  kPlatform,
};

enum class RefreshDrive : uint8_t {
  kBlockingPresent,
  kDisplayLink,
};

enum class RefreshDemand : uint8_t {
  kSingle,
  kContinuous,
};

struct PresenterCapabilities {
  std::string backend;
  bool offscreen = false;
  RefreshDrive refresh_drive = RefreshDrive::kBlockingPresent;
  std::vector<SurfaceKind> imported_surface_kinds;
  PresentTimingSupport present_timing = PresentTimingSupport::kNone;
  std::string present_timing_fallback_reason;
  DisplayRateMatchPlan rate_match;
  bool rate_match_effective = false;
  bool variable_refresh = false;
  bool hdr10_output = false;
  bool extended_linear_output = false;
  OverlayGamut overlay_gamut = OverlayGamut::kSrgb;
  std::vector<PixelFormat> cpu_formats;
  FrameSampling frame_sampling = FrameSampling::kEveryFrame;
};

struct PresenterStats {
  uint64_t presented_frames = 0;
  uint64_t dropped_frames = 0;
  uint64_t picture_samples = 0;
  uint64_t repeated_refreshes = 0;
  uint64_t submitted_refreshes = 0;
  uint64_t shown_refreshes = 0;
  uint64_t discarded_refreshes = 0;
  bool refresh_link_running = false;
  int64_t last_acquire_ticks_ns = 0;
  int64_t last_submit_ticks_ns = 0;
  MediaTime last_presented_media_time = MediaTime::Unknown();
};

struct PresentRecord {
  uint64_t refresh_sequence = 0;
  bool new_frame = false;
  MediaTime media_time = MediaTime::Unknown();
  int64_t acquire_ticks_ns = 0;
  int64_t submit_ticks_ns = 0;
  std::optional<int64_t> deadline_ticks_ns;
  PixelSize target_pixels;
  PixelRect video_rect;
};

struct RefreshDeadline {
  int64_t deadline_ticks_ns = 0;
  int64_t target_present_ticks_ns = 0;
};

struct PresentFeedback {
  uint64_t refresh_sequence = 0;
  int64_t actual_present_ticks_ns = 0;
};

class PresenterObserver {
 public:
  virtual ~PresenterObserver() = default;
  virtual void OnRefreshRateChanged(const RefreshRate& rate) = 0;
  virtual void OnPresented(const PresentRecord& record) = 0;
  virtual void OnRefreshDue(const RefreshDeadline& deadline) {
    static_cast<void>(deadline);
  }
  virtual void OnPresentFeedback(const PresentFeedback& feedback) {
    static_cast<void>(feedback);
  }
};

struct PresentRequest {
  const DecodedVideoFrame* frame = nullptr;
  Rational sample_aspect_ratio = Rational::Of(1, 1);
  std::optional<PixelRect> bounds;
  HdrStaticMetadata hdr_static_metadata = {};
  HdrOutputMode hdr_output = HdrOutputMode::kAuto;
  ToneMappingAlgorithm tone_mapping = ToneMappingAlgorithm::kBt2390;
  VideoFit fit = VideoFit::kContain;
  VideoFill fill = {};
  uint64_t source = 0;
  bool protected_content = false;
};

struct RgbaImage {
  PixelSize size;
  std::vector<uint8_t> pixels;
};

class Presenter {
 public:
  virtual ~Presenter() = default;
  virtual absl::Status Present(const PresentRequest& request) = 0;
  virtual absl::Status SetScalingFilter(ScalingFilter filter) = 0;
  virtual void SetObserver(std::shared_ptr<PresenterObserver> observer) = 0;
  virtual void SetContentFrameRate(Rational frame_rate) = 0;
  virtual void SetDisplayRateMatch(DisplayRateMatch mode) = 0;
  virtual void RequestRefresh(RefreshDemand demand) = 0;
  [[nodiscard]] virtual bool CanPresent() const { return true; }
  [[nodiscard]] virtual PixelSize TargetPixels() const { return PixelSize{}; }
  virtual void SetOverlaySource(std::shared_ptr<OverlaySource> source) = 0;
  virtual void SetAmbientEffects(const AmbientEffects& effects) {
    static_cast<void>(effects);
  }
  [[nodiscard]] virtual RefreshRate CurrentRefreshRate() const = 0;
  [[nodiscard]] virtual PresenterStats Stats() const = 0;
  [[nodiscard]] virtual PresenterCapabilities Capabilities() const = 0;
};

}

#endif
