#include "penumbra/desktop/video/presenter_factory.h"

#include <memory>
#include <utility>

#include "absl/status/statusor.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/window_presenter.h"

#ifdef __APPLE__
#include <string>

#include "absl/status/status.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/video/metal_presenter.h"
#endif

namespace penumbra::desktop {

DesktopPlatform CurrentDesktopPlatform() {
#ifdef __APPLE__
  return DesktopPlatform::kMacos;
#else
#ifdef _WIN32
  return DesktopPlatform::kWindows;
#else
  return DesktopPlatform::kLinux;
#endif
#endif
}

PresenterEnvironment DescribePresenterEnvironment(bool has_window) {
  PresenterEnvironment environment;
  environment.platform = CurrentDesktopPlatform();
  environment.has_window = has_window;
#ifdef __APPLE__
  const absl::Status metal = CheckMetalAvailable();
  environment.native_available = metal.ok();
  if (!metal.ok()) {
    environment.native_unavailable_reason = std::string(metal.message());
  }
#endif
  return environment;
}

namespace {

absl::StatusOr<std::unique_ptr<WindowPresenter>> CreateSdlGpu(
    const PresenterRequest& request) {
  GpuPresenterOptions options;
  options.window = request.window;
  options.offscreen_logical_size = request.offscreen_logical_size;
  options.offscreen_pixel_density = 1.0F;
  options.scaling_filter = ScalingFilter::kLinear;
  options.frames_in_flight = 1;
  options.display_rate_match = request.display_rate_match;
  options.ambient = request.ambient;
  options.debug_mode = false;
  absl::StatusOr<std::unique_ptr<GpuPresenter>> presenter =
      GpuPresenter::Create(options);
  if (!presenter.ok()) {
    return presenter.status();
  }
  return std::unique_ptr<WindowPresenter>(std::move(*presenter));
}

#ifdef __APPLE__
absl::StatusOr<std::unique_ptr<WindowPresenter>> CreateMetal(
    const PresenterRequest& request) {
  MetalPresenterOptions options;
  options.window = request.window;
  options.offscreen_logical_size = request.offscreen_logical_size;
  options.offscreen_pixel_density = 1.0F;
  options.scaling_filter = ScalingFilter::kLinear;
  options.display_rate_match = request.display_rate_match;
  options.ambient = request.ambient;
  absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
      MetalPresenter::Create(options);
  if (!presenter.ok()) {
    return presenter.status();
  }
  return std::unique_ptr<WindowPresenter>(std::move(*presenter));
}
#endif

}

absl::StatusOr<CreatedPresenter> CreateDesktopPresenter(
    const PresenterRequest& request) {
  PresenterChoice choice = SelectPresenterBackend(
      request.preference,
      DescribePresenterEnvironment(request.window != nullptr));
#ifdef __APPLE__
  if (choice.backend == PresenterBackend::kMetal) {
    absl::StatusOr<std::unique_ptr<WindowPresenter>> metal =
        CreateMetal(request);
    if (metal.ok()) {
      return CreatedPresenter{.presenter = std::move(*metal),
                              .choice = std::move(choice)};
    }
    choice = PresenterChoice{
        .backend = PresenterBackend::kSdlGpu,
        .preference_honoured = false,
        .reason = absl::StrCat("the Metal presenter could not be created: ",
                               metal.status().message())};
  }
#endif
  absl::StatusOr<std::unique_ptr<WindowPresenter>> gpu = CreateSdlGpu(request);
  if (!gpu.ok()) {
    return gpu.status();
  }
  return CreatedPresenter{.presenter = std::move(*gpu),
                          .choice = std::move(choice)};
}

}
