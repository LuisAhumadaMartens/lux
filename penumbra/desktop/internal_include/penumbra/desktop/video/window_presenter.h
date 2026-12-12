#ifndef PENUMBRA_DESKTOP_VIDEO_WINDOW_PRESENTER_H_
#define PENUMBRA_DESKTOP_VIDEO_WINDOW_PRESENTER_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <memory>

#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"

namespace penumbra::desktop {

class WindowPresenter : public Presenter {
 public:
  virtual bool HandleEvent(const SDL_Event& event) = 0;
  virtual void SetWindowLifetime(std::shared_ptr<void> lifetime) = 0;
  [[nodiscard]] PixelSize TargetPixels() const override = 0;
  [[nodiscard]] virtual float PixelDensity() const = 0;
  [[nodiscard]] virtual PixelRect VideoRect() const = 0;
};

[[nodiscard]] RefreshRate ReadWindowRefreshRate(SDL_Window* window);

[[nodiscard]] bool IsDisplayStateEvent(const SDL_Event& event);

[[nodiscard]] bool IsWindowOnScreen(SDL_Window* window);

}

#endif
