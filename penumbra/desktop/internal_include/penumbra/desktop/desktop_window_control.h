#ifndef PENUMBRA_DESKTOP_DESKTOP_WINDOW_CONTROL_H_
#define PENUMBRA_DESKTOP_DESKTOP_WINDOW_CONTROL_H_

#include <SDL3/SDL_video.h>

#include <memory>

#include "absl/status/status.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
class Port;
}

namespace penumbra::desktop {

class GpuPresenter;

class DesktopWindowObserver {
 public:
  virtual ~DesktopWindowObserver() = default;
  virtual void PresenterAttached(GpuPresenter& presenter) = 0;
  virtual void PresenterReleased() noexcept = 0;
};

class DesktopWindowControl {
 public:
  virtual ~DesktopWindowControl() = default;
  virtual bool AttachWindow(SDL_Window* window, std::shared_ptr<void> lifetime,
                            DesktopWindowObserver& observer) = 0;
  virtual void DetachWindow(SDL_Window* window) = 0;
};

[[nodiscard]] absl::Status PresentDesktopWindowFrame(Port& port,
                                                     SDL_Window* window,
                                                     MediaTime media_time);

}

#endif
