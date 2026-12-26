#ifndef PENUMBRA_DESKTOP_DESKTOP_WINDOW_CONTROL_H_
#define PENUMBRA_DESKTOP_DESKTOP_WINDOW_CONTROL_H_

#include <SDL3/SDL_video.h>

#include <memory>
#include <optional>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
class Port;
}

namespace penumbra::desktop {

class WindowPresenter;

struct DesktopPresenterStatistics {
  PresenterChoice choice;
  PresenterCapabilities capabilities;
  PresenterStats stats;
  PixelSize target_pixels;
  PixelRect video_rect;
  float pixel_density = 1.0F;
};

class DesktopWindowObserver {
 public:
  virtual ~DesktopWindowObserver() = default;
  virtual void PresenterAttached(WindowPresenter& presenter) = 0;
  virtual void PresenterReleased() noexcept = 0;
};

class DesktopWindowControl {
 public:
  virtual ~DesktopWindowControl() = default;
  virtual bool AttachWindow(SDL_Window* window, std::shared_ptr<void> lifetime,
                            DesktopWindowObserver& observer) = 0;
  virtual void DetachWindow(SDL_Window* window) = 0;
  [[nodiscard]] virtual std::optional<DesktopPresenterStatistics>
  GetPresenterStatistics() const {
    return std::nullopt;
  }
};

[[nodiscard]] absl::Status PresentDesktopWindowFrame(Port& port,
                                                     SDL_Window* window,
                                                     MediaTime media_time,
                                                     bool protected_content);

}

#endif
