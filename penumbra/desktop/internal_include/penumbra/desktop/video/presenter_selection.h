#ifndef PENUMBRA_DESKTOP_VIDEO_PRESENTER_SELECTION_H_
#define PENUMBRA_DESKTOP_VIDEO_PRESENTER_SELECTION_H_

#include <cstdint>
#include <string>
#include <string_view>

namespace penumbra::desktop {

enum class PresenterBackend : uint8_t {
  kSdlGpu,
  kMetal,
};

enum class PresenterPreference : uint8_t {
  kAuto,
  kSdlGpu,
  kNative,
};

enum class DesktopPlatform : uint8_t {
  kMacos,
  kLinux,
  kWindows,
};

struct PresenterEnvironment {
  DesktopPlatform platform = DesktopPlatform::kLinux;
  bool has_window = false;
  bool native_available = false;
  std::string native_unavailable_reason;
};

struct PresenterChoice {
  PresenterBackend backend = PresenterBackend::kSdlGpu;
  bool preference_honoured = true;
  std::string reason;
};

constexpr std::string_view PresenterBackendName(PresenterBackend backend) {
  switch (backend) {
    case PresenterBackend::kSdlGpu:
      return "sdl_gpu";
    case PresenterBackend::kMetal:
      return "metal";
  }
  return "unknown";
}

[[nodiscard]] PresenterChoice SelectPresenterBackend(
    PresenterPreference preference, const PresenterEnvironment& environment);

}

#endif
