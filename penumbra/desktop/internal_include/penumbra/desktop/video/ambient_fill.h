#ifndef PENUMBRA_DESKTOP_VIDEO_AMBIENT_FILL_H_
#define PENUMBRA_DESKTOP_VIDEO_AMBIENT_FILL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>

#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {

inline constexpr int32_t kAmbientMaxEdge = 256;
inline constexpr int64_t kAmbientSampleIntervalNs = 100'000'000;
inline constexpr int64_t kAmbientCrossFadeNs = 100'000'000;
inline constexpr int64_t kAmbientFadeInNs = 200'000'000;
inline constexpr size_t kAmbientSlotCount = 2;
inline constexpr size_t kAmbientQuadVertexCount = 6;

[[nodiscard]] PixelSize AmbientWorkingSize(PixelSize box);

[[nodiscard]] bool LeavesFillExposed(const PixelRect& picture,
                                     const PixelRect& box);

[[nodiscard]] std::array<OverlayVertex, kAmbientQuadVertexCount> AmbientQuad();

[[nodiscard]] VideoPlacement PlaceAmbientSample(PixelSize frame,
                                                Rational sample_aspect_ratio,
                                                PixelSize box,
                                                PixelSize working);

struct AmbientBox {
  PixelRect box;
  PixelSize exposed;
};

[[nodiscard]] AmbientBox FindAmbientBox(PixelSize frame,
                                        Rational sample_aspect_ratio,
                                        PixelSize target,
                                        const std::optional<PixelRect>& bounds,
                                        VideoFit fit);

struct AmbientConditions {
  bool reduced_motion = false;
  bool reduced_transparency = false;
  bool high_contrast = false;
  bool low_memory = false;
  bool power_saving = false;
  bool thermal_pressure = false;

  [[nodiscard]] bool Any() const {
    return reduced_motion || reduced_transparency || high_contrast ||
           low_memory || power_saving || thermal_pressure;
  }
};

[[nodiscard]] AmbientConditions ReadSystemAmbientConditions();

[[nodiscard]] bool PlatformProfileSavesPower(
    const std::filesystem::path& profile);

struct AmbientFillOptions {
  std::function<AmbientConditions()> conditions;
  std::function<int64_t()> clock_ns;
};

inline AmbientFillOptions WithSystemAmbientConditions(
    AmbientFillOptions options) {
  if (!options.conditions) {
    options.conditions = ReadSystemAmbientConditions;
  }
  return options;
}

struct AmbientPresentation {
  bool requested = false;
  uint64_t source = 0;
  bool protected_content = false;
  bool new_frame = false;
  MediaTime media_time = MediaTime::Unknown();
  Rational content_frame_rate;
  PixelSize box;
  VideoFilterStack filter = {};
  VideoColour colour = {};
};

struct AmbientPlan {
  PixelSize working;
  std::optional<size_t> sample;
  std::optional<size_t> under;
  std::optional<size_t> over;
  float over_opacity = 0;
  bool pending = false;

  [[nodiscard]] bool Draws() const {
    return under.has_value() || (over.has_value() && over_opacity > 0.0F);
  }
};

class AmbientFill {
 public:
  explicit AmbientFill(AmbientFillOptions options = {});

  [[nodiscard]] AmbientPlan Advance(const AmbientPresentation& presentation);
  [[nodiscard]] AmbientConditions Conditions() const;
  [[nodiscard]] bool SourceProtected() const { return protected_; }
  void Disable();
  void Restyle();

 private:
  [[nodiscard]] bool MissedFrame(const AmbientPresentation& presentation) const;
  void Discard();

  AmbientFillOptions options_;
  uint64_t source_ = 0;
  bool disabled_ = false;
  bool protected_ = false;
  bool stale_ = false;
  PixelSize working_;
  std::optional<size_t> older_;
  std::optional<size_t> newest_;
  int64_t sampled_ns_ = 0;
  int64_t fade_ns_ = 0;
  VideoFilterStack filter_;
  VideoColour colour_;
  MediaTime media_time_ = MediaTime::Unknown();
};

}

#endif
