#include "penumbra/desktop/video/window_presenter.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <optional>

#include "penumbra/desktop/video/presenter.h"
#ifdef __APPLE__
#include "penumbra/desktop/video/metal_presenter.h"
#endif
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {

RefreshRate ReadWindowRefreshRate(SDL_Window* window) {
  RefreshRate rate;
  if (window == nullptr) {
    return rate;
  }
  const SDL_DisplayID display = SDL_GetDisplayForWindow(window);
  if (display == 0) {
    return rate;
  }
  const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(display);
  if (mode == nullptr || mode->refresh_rate_numerator <= 0 ||
      mode->refresh_rate_denominator <= 0) {
    return rate;
  }
  const std::optional<Rational> hertz = Rational::Create(
      mode->refresh_rate_numerator, mode->refresh_rate_denominator);
  if (hertz.has_value()) {
    rate.hertz = *hertz;
  }
  return rate;
}

bool IsWindowOnScreen(SDL_Window* window) {
  constexpr SDL_WindowFlags kOffScreenFlags =
      SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED;
  const bool visible =
      window != nullptr && (SDL_GetWindowFlags(window) & kOffScreenFlags) == 0;
#ifdef __APPLE__
  return visible && IsCocoaWindowVisible(window);
#else
  return visible;
#endif
}

bool IsDisplayStateEvent(const SDL_Event& event) {
  switch (event.type) {
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
      return true;
    default:
      return false;
  }
}

}
