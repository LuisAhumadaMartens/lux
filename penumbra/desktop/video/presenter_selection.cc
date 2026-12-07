#include "penumbra/desktop/video/presenter_selection.h"

#include <string>
#include <utility>

namespace penumbra::desktop {
namespace {

PresenterChoice NativeFor(const PresenterEnvironment& environment,
                          bool requested, std::string reason) {
  if (environment.platform != DesktopPlatform::kMacos) {
    return PresenterChoice{.backend = PresenterBackend::kSdlGpu,
                           .preference_honoured = !requested,
                           .reason = "this platform has no native presenter"};
  }
  if (!environment.native_available) {
    return PresenterChoice{
        .backend = PresenterBackend::kSdlGpu,
        .preference_honoured = !requested,
        .reason = environment.native_unavailable_reason.empty()
                      ? std::string("the Metal presenter is unavailable")
                      : environment.native_unavailable_reason};
  }
  return PresenterChoice{.backend = PresenterBackend::kMetal,
                         .preference_honoured = true,
                         .reason = std::move(reason)};
}

}

PresenterChoice SelectPresenterBackend(
    PresenterPreference preference, const PresenterEnvironment& environment) {
  switch (preference) {
    case PresenterPreference::kSdlGpu:
      return PresenterChoice{.backend = PresenterBackend::kSdlGpu,
                             .preference_honoured = true,
                             .reason = "SDL_GPU was requested"};
    case PresenterPreference::kNative:
      return NativeFor(environment, true, "the native presenter was requested");
    case PresenterPreference::kAuto:
      break;
  }
  if (!environment.has_window) {
    return PresenterChoice{
        .backend = PresenterBackend::kSdlGpu,
        .preference_honoured = true,
        .reason =
            "offscreen targets use the presenter that every platform "
            "shares"};
  }
  return NativeFor(environment, false,
                   "windows on macOS use the presenter that imports hardware "
                   "frames and reports present times");
}

}
