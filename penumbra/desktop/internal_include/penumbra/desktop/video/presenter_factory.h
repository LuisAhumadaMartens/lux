#ifndef PENUMBRA_DESKTOP_VIDEO_PRESENTER_FACTORY_H_
#define PENUMBRA_DESKTOP_VIDEO_PRESENTER_FACTORY_H_

#include <SDL3/SDL_video.h>

#include <memory>

#include "absl/status/statusor.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"

namespace penumbra::desktop {

struct PresenterRequest {
  SDL_Window* window = nullptr;
  PresenterPreference preference = PresenterPreference::kAuto;
  DisplayRateMatch display_rate_match = DisplayRateMatch::kSeamless;
  PixelSize offscreen_logical_size{.width = 640, .height = 360};
  AmbientFillOptions ambient = {};
};

struct CreatedPresenter {
  std::unique_ptr<WindowPresenter> presenter;
  PresenterChoice choice;
};

[[nodiscard]] DesktopPlatform CurrentDesktopPlatform();

[[nodiscard]] PresenterEnvironment DescribePresenterEnvironment(
    bool has_window);

[[nodiscard]] absl::StatusOr<CreatedPresenter> CreateDesktopPresenter(
    const PresenterRequest& request);

}

#endif
