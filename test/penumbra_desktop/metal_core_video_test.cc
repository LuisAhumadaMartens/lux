#include <CoreVideo/CoreVideo.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core_video_buffers.h"
#include "gpu_test_environment.h"
#include "penumbra/desktop/video/core_video_surface.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/metal_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/video_sink.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::BufferFor;
using testing::BufferOptions;
using testing::MakeCoreVideoFrame;
using testing::MakeUniformFrame;
using testing::OwnedBuffer;
using testing::TestFrame;

constexpr int kSolidTolerance = 3;

std::unique_ptr<MetalPresenter> CreateMetal(
    PixelSize size = testing::Size(64, 64)) {
  MetalPresenterOptions options;
  options.offscreen_logical_size = size;
  absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
      MetalPresenter::Create(options);
  if (!presenter.ok()) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A Metal device is required: " << presenter.status();
    }
    return nullptr;
  }
  return *std::move(presenter);
}

int RedAt(const RgbaImage& image, int32_t x, int32_t y) {
  const size_t offset =
      ((static_cast<size_t>(y) * static_cast<size_t>(image.size.width)) +
       static_cast<size_t>(x)) *
      4;
  return image.pixels.at(offset);
}

RgbaImage Show(MetalPresenter& presenter, const DecodedVideoFrame& frame) {
  PresentRequest request;
  request.frame = &frame;
  EXPECT_TRUE(presenter.Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
  EXPECT_TRUE(image.ok());
  return image.ok() ? *std::move(image) : RgbaImage{};
}

struct FormatCase {
  PixelFormat format;
  bool full_range;
};

class ImportedPlanesTest : public ::testing::TestWithParam<FormatCase> {};

TEST_P(ImportedPlanesTest, EveryPlaneTextureIsTheBuffersOwnSurfacePlane) {
  auto presenter = CreateMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  constexpr int32_t kWidth = 96;
  constexpr int32_t kHeight = 64;
  const TestFrame source = MakeUniformFrame(GetParam().format, kWidth, kHeight,
                                            120, GetParam().full_range);
  BufferOptions options;
  options.format = GetParam().format;
  options.full_range = GetParam().full_range;
  options.width = kWidth;
  options.height = kHeight;
  const OwnedBuffer buffer = BufferFor(source, options);
  ASSERT_NE(buffer.Get(), nullptr);
  absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
      CoreVideoSurface::Create(buffer.Get());
  ASSERT_TRUE(surface.ok());
  ASSERT_TRUE((*surface)->HasIoSurface());
  DecodedVideoFrame frame;
  frame.format = PixelFormat::kOpaque;
  frame.width = kWidth;
  frame.height = kHeight;
  frame.color = source.Frame().color;
  frame.storage = MakeOpaqueStorage(*surface);
  EXPECT_TRUE(presenter->BoundPlanes().empty());
  PresentRequest request;
  request.frame = &frame;
  ASSERT_TRUE(presenter->Present(request).ok());

  const std::vector<MetalBoundPlane> planes = presenter->BoundPlanes();
  ASSERT_EQ(planes.size(), 2U);
  const void* const surface_of_buffer =
      static_cast<const void*>(CVPixelBufferGetIOSurface(buffer.Get()));
  ASSERT_NE(surface_of_buffer, nullptr);
  for (size_t index = 0; index < planes.size(); ++index) {
    EXPECT_EQ(planes.at(index).io_surface, surface_of_buffer) << index;
    EXPECT_EQ(planes.at(index).io_surface_plane, index) << index;
  }
  EXPECT_EQ(planes.at(0).width, kWidth);
  EXPECT_EQ(planes.at(0).height, kHeight);
  EXPECT_EQ(planes.at(1).width, kWidth / 2);
  EXPECT_EQ(planes.at(1).height, kHeight / 2);
}

INSTANTIATE_TEST_SUITE_P(
    Formats, ImportedPlanesTest,
    ::testing::Values(FormatCase{PixelFormat::kNv12, false},
                      FormatCase{PixelFormat::kNv12, true},
                      FormatCase{PixelFormat::kP010, false},
                      FormatCase{PixelFormat::kP010, true}));

TEST(MetalCoreVideoTest, OffersTheCoreVideoKindAsAnImportedSurface) {
  auto presenter = CreateMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  EXPECT_EQ(presenter->Capabilities().imported_surface_kinds,
            (std::vector<SurfaceKind>{SurfaceKind::kTexturePlanes,
                                      SurfaceKind::kCoreVideoPixelBuffer}));
}

TEST(MetalCoreVideoTest, ARepeatedRefreshKeepsTheImportedFrame) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame source = MakeUniformFrame(PixelFormat::kNv12, 32, 32, 180);
  const DecodedVideoFrame frame = MakeCoreVideoFrame(source, true);
  const RgbaImage first = Show(*presenter, frame);
  EXPECT_NEAR(RedAt(first, 16, 16), 180, kSolidTolerance);
  ASSERT_TRUE(presenter->Present(PresentRequest{}).ok());
  const absl::StatusOr<RgbaImage> repeated = presenter->ReadbackTarget();
  ASSERT_TRUE(repeated.ok());
  EXPECT_EQ(repeated->pixels, first.pixels);
  EXPECT_EQ(presenter->BoundPlanes().size(), 2U);
}

TEST(MetalCoreVideoTest, ABufferWithoutAnIoSurfaceTakesTheMappedPath) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame source = MakeUniformFrame(PixelFormat::kP010, 32, 32, 600);
  const DecodedVideoFrame frame = MakeCoreVideoFrame(source, true, false);
  ASSERT_NE(frame.storage, nullptr);
  const RgbaImage image = Show(*presenter, frame);
  EXPECT_NEAR(RedAt(image, 16, 16), 600.0 * 255.0 / 1023.0, kSolidTolerance);
  const std::vector<MetalBoundPlane> planes = presenter->BoundPlanes();
  ASSERT_EQ(planes.size(), 2U);
  EXPECT_EQ(planes.at(0).io_surface, nullptr);
  EXPECT_EQ(presenter->Stats().dropped_frames, 0U);
}

TEST(MetalCoreVideoTest, ImportedAndCpuFramesCanFollowEachOther) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame cpu = MakeUniformFrame(PixelFormat::kI420, 32, 32, 90);
  const TestFrame hardware = MakeUniformFrame(PixelFormat::kNv12, 32, 32, 220);
  const DecodedVideoFrame imported = MakeCoreVideoFrame(hardware, true);
  const RgbaImage first = Show(*presenter, cpu.Frame());
  const RgbaImage second = Show(*presenter, imported);
  const RgbaImage third = Show(*presenter, cpu.Frame());
  EXPECT_NEAR(RedAt(first, 16, 16), 90, kSolidTolerance);
  EXPECT_NEAR(RedAt(second, 16, 16), 220, kSolidTolerance);
  EXPECT_EQ(third.pixels, first.pixels);
}

TEST(MetalCoreVideoTest, ReplacedFramesAreReleasedOnceTheGpuIsDone) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame white =
      MakeUniformFrame(PixelFormat::kNv12, 32, 32, 235, false);
  const TestFrame black =
      MakeUniformFrame(PixelFormat::kNv12, 32, 32, 16, false);
  std::weak_ptr<const void> first_storage;
  {
    const DecodedVideoFrame first = MakeCoreVideoFrame(white, false);
    first_storage = first.storage;
    PresentRequest request;
    request.frame = &first;
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  EXPECT_FALSE(first_storage.expired());
  {
    const DecodedVideoFrame second = MakeCoreVideoFrame(black, false);
    PresentRequest request;
    request.frame = &second;
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  ASSERT_TRUE(presenter->ResizeOffscreen(testing::Size(32, 32), 1.0F).ok());
  EXPECT_TRUE(first_storage.expired());
}

TEST(MetalCoreVideoTest,
     ThePixelBufferReturnsToItsRetainCountWhenThePresenterIsDestroyed) {
  const TestFrame source = MakeUniformFrame(PixelFormat::kNv12, 64, 48, 128);
  BufferOptions options;
  options.format = PixelFormat::kNv12;
  const OwnedBuffer buffer = BufferFor(source, options);
  ASSERT_NE(buffer.Get(), nullptr);
  const CFIndex initial = CFGetRetainCount(buffer.Get());
  std::shared_ptr<MetalResourceCounters> counters;
  {
    auto presenter = CreateMetal(testing::Size(32, 32));
    if (presenter == nullptr) {
      GTEST_SKIP() << "No Metal device";
    }
    counters = presenter->Counters();
    absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
        CoreVideoSurface::Create(buffer.Get());
    ASSERT_TRUE(surface.ok());
    DecodedVideoFrame frame;
    frame.format = PixelFormat::kOpaque;
    frame.width = 64;
    frame.height = 48;
    frame.storage = MakeOpaqueStorage(*std::move(surface));
    for (int index = 0; index < 5; ++index) {
      PresentRequest request;
      request.frame = &frame;
      ASSERT_TRUE(presenter->Present(request).ok());
    }
    EXPECT_GT(CFGetRetainCount(buffer.Get()), initial);
  }
  EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial);
  EXPECT_EQ(counters->Live(), 0);
  EXPECT_EQ(counters->command_buffers.load(), 0);
}

TEST(MetalCoreVideoTest, ABurstOfPooledBuffersStaysBounded) {
  auto presenter = CreateMetal(testing::Size(64, 36));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  constexpr size_t kPoolSize = 4;
  std::vector<DecodedVideoFrame> pool;
  for (size_t index = 0; index < kPoolSize; ++index) {
    const auto luma = static_cast<uint16_t>(16 + (index * 60));
    pool.push_back(MakeCoreVideoFrame(
        MakeUniformFrame(PixelFormat::kNv12, 640, 360, luma, true), true));
  }
  const std::shared_ptr<MetalResourceCounters> counters = presenter->Counters();
  const int64_t baseline = counters->Live();
  int64_t most = baseline;
  for (size_t round = 0; round < 80; ++round) {
    PresentRequest request;
    request.frame = &pool.at(round % kPoolSize);
    ASSERT_TRUE(presenter->Present(request).ok());
    most = std::max(most, counters->Live());
  }
  constexpr int64_t kPlanes = 2;
  constexpr int64_t kMostFramesHeld = 4;
  EXPECT_LE(most, baseline + (kPlanes * kMostFramesHeld));
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  EXPECT_NEAR(RedAt(*image, 32, 18), 16 + ((79 % kPoolSize) * 60),
              kSolidTolerance);
  EXPECT_EQ(presenter->Stats().dropped_frames, 0U);
}

class QueuedFrames final : public VideoFrameSource {
 public:
  std::optional<DecodedVideoFrame> TakeDueFrame(
      MediaTime time) noexcept override {
    static_cast<void>(time);
    if (frames_.empty()) {
      return std::nullopt;
    }
    DecodedVideoFrame frame = std::move(frames_.front());
    frames_.erase(frames_.begin());
    return frame;
  }

  void Push(DecodedVideoFrame frame) { frames_.push_back(std::move(frame)); }

 private:
  std::vector<DecodedVideoFrame> frames_;
};

TEST(MetalCoreVideoSinkTest, TheSinkCountsCoreVideoFramesAsImportedOnMetal) {
  const std::shared_ptr<MetalPresenter> presenter =
      CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  const TestFrame source = MakeUniformFrame(PixelFormat::kNv12, 32, 32, 200);
  constexpr int kFrames = 3;
  for (int index = 0; index < kFrames; ++index) {
    frames->Push(MakeCoreVideoFrame(source, true));
    ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(
                                  static_cast<int64_t>(index) * 40))
                    .ok());
  }
  EXPECT_EQ(sink.SurfacePaths().imported_frames, 3U);
  EXPECT_EQ(sink.SurfacePaths().mapped_frames, 0U);
  EXPECT_EQ(sink.SurfacePaths().refused_frames, 0U);
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 3U);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 0U);
  EXPECT_EQ(presenter->BoundPlanes().size(), 2U);
}

class SdlGpuSinkTest : public testing::GpuTest {};

TEST_F(SdlGpuSinkTest, TheSinkCountsCoreVideoFramesAsMappedOnSdlGpu) {
  GpuPresenterOptions options;
  options.offscreen_logical_size = testing::Size(32, 32);
  const std::shared_ptr<GpuPresenter> presenter = CreatePresenter(options);
  if (presenter == nullptr) {
    return;
  }
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  const TestFrame source = MakeUniformFrame(PixelFormat::kNv12, 32, 32, 200);
  constexpr int kFrames = 3;
  for (int index = 0; index < kFrames; ++index) {
    frames->Push(MakeCoreVideoFrame(source, true));
    ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(
                                  static_cast<int64_t>(index) * 40))
                    .ok());
  }
  EXPECT_EQ(sink.SurfacePaths().mapped_frames, 3U);
  EXPECT_EQ(sink.SurfacePaths().imported_frames, 0U);
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 3U);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 0U);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  EXPECT_NEAR(RedAt(*image, 16, 16), 200, kSolidTolerance);
}

}
}
