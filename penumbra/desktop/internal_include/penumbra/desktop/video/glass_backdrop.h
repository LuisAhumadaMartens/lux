#ifndef PENUMBRA_DESKTOP_VIDEO_GLASS_BACKDROP_H_
#define PENUMBRA_DESKTOP_VIDEO_GLASS_BACKDROP_H_

#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/port_types.h"

namespace penumbra::desktop {

[[nodiscard]] bool GlassMaySample(const AmbientConditions& conditions);

struct GlassLook {
  VideoFilterStack filter;
  float backdrop_opacity = 0;

  [[nodiscard]] bool Samples() const { return backdrop_opacity > 0.0F; }
};

[[nodiscard]] GlassLook PlanGlassLook(const OverlayGlass& glass,
                                      bool can_sample);

[[nodiscard]] PixelRect PlaceInGlass(const PixelRect& on_target,
                                     const PixelRect& box, PixelSize working);

[[nodiscard]] VideoPlacement PlaceGlassSample(const VideoPlacement& on_target,
                                              const PixelRect& box,
                                              PixelSize working);

}

#endif
