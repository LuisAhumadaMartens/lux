#ifndef TEST_PENUMBRA_DESKTOP_FAKE_SURFACE_H_
#define TEST_PENUMBRA_DESKTOP_FAKE_SURFACE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"

namespace penumbra::desktop::test {

enum class SurfaceEvent : uint8_t {
  kMapped,
  kUnmapped,
  kReleased,
};

class SurfaceLog {
 public:
  void Add(SurfaceEvent event) noexcept {
    encoded_ = (encoded_ * kRadix) + static_cast<uint64_t>(event) + 1;
  }

  [[nodiscard]] std::vector<SurfaceEvent> Events() const {
    std::vector<SurfaceEvent> events;
    for (uint64_t rest = encoded_; rest != 0; rest /= kRadix) {
      events.insert(events.begin(),
                    static_cast<SurfaceEvent>((rest % kRadix) - 1));
    }
    return events;
  }

  [[nodiscard]] size_t Count(SurfaceEvent event) const {
    size_t matches = 0;
    for (const SurfaceEvent logged : Events()) {
      if (logged == event) {
        ++matches;
      }
    }
    return matches;
  }

 private:
  static constexpr uint64_t kRadix = 4;

  uint64_t encoded_ = 0;
};

struct FakeSurfaceOptions {
  SurfaceKind kind = SurfaceKind::kCoreVideoPixelBuffer;
  PixelFormat format = PixelFormat::kNv12;
  PixelSize size{.width = 16, .height = 8};
  bool mappable = true;
  bool map_fails = false;
  bool mapping_contradicts_layout = false;
};

class FakeSurface final : public GpuSurfaceHandle {
 public:
  FakeSurface(FakeSurfaceOptions options, std::shared_ptr<SurfaceLog> log)
      : options_(options),
        log_(std::move(log)),
        luma_(static_cast<size_t>(options.size.width) *
                  static_cast<size_t>(options.size.height),
              0x51),
        chroma_(static_cast<size_t>(options.size.width) *
                    static_cast<size_t>(options.size.height / 2),
                0x80) {}
  FakeSurface(const FakeSurface&) = delete;
  FakeSurface& operator=(const FakeSurface&) = delete;
  ~FakeSurface() override { log_->Add(SurfaceEvent::kReleased); }

  [[nodiscard]] SurfaceKind Kind() const override { return options_.kind; }
  [[nodiscard]] SurfaceLayout Layout() const override {
    return SurfaceLayout{.format = options_.format, .size = options_.size};
  }
  [[nodiscard]] bool Mappable() const override { return options_.mappable; }
  [[nodiscard]] absl::StatusOr<SurfaceMapping> Map() const override {
    if (!options_.mappable) {
      return absl::UnimplementedError("The surface has no CPU mapping");
    }
    if (options_.map_fails) {
      return absl::ResourceExhaustedError("The surface could not be locked");
    }
    log_->Add(SurfaceEvent::kMapped);
    SurfaceMapping mapping;
    mapping.format = options_.format;
    mapping.size = options_.size;
    if (options_.mapping_contradicts_layout) {
      mapping.size.width += 2;
    }
    mapping.planes.at(0) =
        VideoPlane{.data = luma_.data(), .stride = options_.size.width};
    mapping.planes.at(1) =
        VideoPlane{.data = chroma_.data(), .stride = options_.size.width};
    const std::shared_ptr<SurfaceLog> log = log_;
    mapping.keep_alive = std::shared_ptr<const void>(
        luma_.data(), [log](const void* unused) noexcept {
          static_cast<void>(unused);
          log->Add(SurfaceEvent::kUnmapped);
        });
    return mapping;
  }

  [[nodiscard]] const uint8_t* Luma() const { return luma_.data(); }
  [[nodiscard]] const uint8_t* Chroma() const { return chroma_.data(); }

 private:
  FakeSurfaceOptions options_;
  std::shared_ptr<SurfaceLog> log_;
  std::vector<uint8_t> luma_;
  std::vector<uint8_t> chroma_;
};

inline DecodedVideoFrame MakeSurfaceFrame(
    std::shared_ptr<const FakeSurface> surface, MediaTime presentation_time) {
  DecodedVideoFrame frame;
  frame.presentation_time = presentation_time;
  frame.width = surface->Layout().size.width;
  frame.height = surface->Layout().size.height;
  frame.format = PixelFormat::kOpaque;
  frame.storage = MakeOpaqueStorage(std::move(surface));
  return frame;
}

}

#endif
