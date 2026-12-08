#include <benchmark/benchmark.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "core_video_buffers.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/metal_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

constexpr size_t kPoolSize = 6;
constexpr int64_t kSyncInterval = 16;
constexpr int64_t kImported = 0;
constexpr int64_t kMapped = 1;
constexpr int64_t kP010 = 1;

PresenterCapabilities WithoutImport(PresenterCapabilities capabilities) {
  std::erase(capabilities.imported_surface_kinds,
             SurfaceKind::kCoreVideoPixelBuffer);
  return capabilities;
}

void Present(benchmark::State& state) {
  const auto width = static_cast<int32_t>(state.range(0));
  const auto height = static_cast<int32_t>(state.range(1));
  const PixelFormat format =
      state.range(2) == kP010 ? PixelFormat::kP010 : PixelFormat::kNv12;
  const bool imported = state.range(3) == kImported;

  MetalPresenterOptions options;
  options.offscreen_logical_size = testing::Size(1920, 1080);
  absl::StatusOr<std::unique_ptr<MetalPresenter>> created =
      MetalPresenter::Create(options);
  if (!created.ok()) {
    state.SkipWithError(std::string(created.status().message()));
    return;
  }
  const std::unique_ptr<MetalPresenter> presenter = *std::move(created);
  const PresenterCapabilities capabilities = presenter->Capabilities();
  const PresenterCapabilities without_import = WithoutImport(capabilities);

  ColorSpace color;
  color.matrix = 1;
  const testing::TestFrame bars = testing::MakeColourBarFrame(
      format, width, height, color, MatrixStandard::kBt709);
  std::vector<DecodedVideoFrame> pool;
  for (size_t index = 0; index < kPoolSize; ++index) {
    DecodedVideoFrame frame = testing::MakeCoreVideoFrame(bars, false);
    if (frame.storage == nullptr) {
      state.SkipWithError("The pixel buffer could not be created");
      return;
    }
    pool.push_back(std::move(frame));
  }

  size_t next = 0;
  int64_t presented = 0;
  for (auto _ : state) {
    static_cast<void>(_);
    const DecodedVideoFrame& frame = pool.at(next);
    next = (next + 1) % kPoolSize;
    PresentRequest request;
    if (imported) {
      request.frame = &frame;
      if (!presenter->Present(request).ok()) {
        state.SkipWithError("Present failed");
        return;
      }
    } else {
      absl::StatusOr<PresentableFrame> prepared =
          PrepareFrameForPresenter(frame, without_import);
      if (!prepared.ok() || prepared->path != SurfacePath::kMapped) {
        state.SkipWithError("The frame could not be mapped");
        return;
      }
      request.frame = &prepared->frame;
      if (!presenter->Present(request).ok()) {
        state.SkipWithError("Present failed");
        return;
      }
    }
    if (++presented % kSyncInterval == 0) {
      presenter->WaitIdle();
    }
  }
  presenter->WaitIdle();
  state.SetItemsProcessed(presented);
}

void Sizes(benchmark::Benchmark* registration) {
  registration->ArgNames({"width", "height", "p010", "mapped"});
  for (const std::array<int64_t, 2> size :
       {std::array<int64_t, 2>{1920, 1080},
        std::array<int64_t, 2>{3840, 2160}}) {
    for (const int64_t ten_bit : {int64_t{0}, kP010}) {
      for (const int64_t path : {kImported, kMapped}) {
        registration->Args({size.at(0), size.at(1), ten_bit, path});
      }
    }
  }
  registration->Unit(benchmark::kMicrosecond)->MinTime(2.0);
}

BENCHMARK(Present)->Apply(Sizes);

}
}

BENCHMARK_MAIN();
