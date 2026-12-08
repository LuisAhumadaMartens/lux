#include "penumbra/desktop/video/metal_presenter.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::MakeColourBarFrame;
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

struct Pixel {
  int red = 0;
  int green = 0;
  int blue = 0;
};

Pixel PixelAt(const RgbaImage& image, int32_t x, int32_t y) {
  const size_t offset =
      ((static_cast<size_t>(y) * static_cast<size_t>(image.size.width)) +
       static_cast<size_t>(x)) *
      4;
  return Pixel{.red = image.pixels.at(offset),
               .green = image.pixels.at(offset + 1),
               .blue = image.pixels.at(offset + 2)};
}

TestFrame MakeSolidFrame(PixelFormat format, int32_t width, int32_t height,
                         uint16_t luma) {
  ColorSpace color;
  color.matrix = 1;
  color.full_range = true;
  TestFrame frame(format, width, height, color);
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      frame.SetLuma(x, y, luma);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, 128, 128);
    }
  }
  return frame;
}

RgbaImage Show(MetalPresenter& presenter, const DecodedVideoFrame& frame) {
  PresentRequest request;
  request.frame = &frame;
  EXPECT_TRUE(presenter.Present(request).ok());
  absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
  EXPECT_TRUE(image.ok());
  return image.ok() ? *std::move(image) : RgbaImage{};
}

class PaddedFrame {
 public:
  PaddedFrame(const TestFrame& source, int32_t padding)
      : frame_(source.Frame()) {
    for (size_t index = 0; index < source.Layout().plane_count; ++index) {
      const PlaneSpec& spec = source.Layout().planes.at(index);
      const size_t stride = spec.RowBytes() + static_cast<size_t>(padding);
      storage_.at(index).assign(stride * static_cast<size_t>(spec.height),
                                0xEE);
      const std::span<const uint8_t> input(source.Frame().planes.at(index).data,
                                           spec.ByteSize());
      const std::span<uint8_t> output(storage_.at(index));
      const auto rows = static_cast<size_t>(spec.height);
      for (size_t row = 0; row < rows; ++row) {
        std::ranges::copy(input.subspan(row * spec.RowBytes(), spec.RowBytes()),
                          output.subspan(row * stride).begin());
      }
      frame_.planes.at(index) =
          VideoPlane{.data = storage_.at(index).data(),
                     .stride = static_cast<int32_t>(stride)};
    }
  }

  [[nodiscard]] const DecodedVideoFrame& Frame() const { return frame_; }

 private:
  DecodedVideoFrame frame_;
  std::array<std::vector<uint8_t>, DecodedVideoFrame::kMaxPlanes> storage_;
};

TEST(MetalPresenterTest, DescribesItself) {
  auto presenter = CreateMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const PresenterCapabilities capabilities = presenter->Capabilities();
  EXPECT_EQ(capabilities.backend, "metal");
  EXPECT_TRUE(capabilities.offscreen);
  EXPECT_EQ(capabilities.refresh_drive, RefreshDrive::kBlockingPresent);
  EXPECT_EQ(capabilities.imported_surface_kinds,
            (std::vector<SurfaceKind>{SurfaceKind::kTexturePlanes,
                                      SurfaceKind::kCoreVideoPixelBuffer}));
  EXPECT_EQ(capabilities.present_timing, PresentTimingSupport::kNone);
  EXPECT_FALSE(capabilities.present_timing_fallback_reason.empty());
  EXPECT_EQ(capabilities.cpu_formats,
            (std::vector<PixelFormat>{PixelFormat::kI420, PixelFormat::kNv12,
                                      PixelFormat::kP010}));
  EXPECT_FALSE(presenter->DeviceName().empty());
  EXPECT_FALSE(presenter->CurrentRefreshRate().is_known());
}

TEST(MetalPresenterTest, RejectsAnEmptyOffscreenTarget) {
  MetalPresenterOptions options;
  options.offscreen_logical_size = testing::Size(0, 10);
  const absl::StatusOr<std::unique_ptr<MetalPresenter>> created =
      MetalPresenter::Create(options);
  if (created.ok() ||
      created.status().code() == absl::StatusCode::kUnavailable) {
    EXPECT_FALSE(created.ok());
    return;
  }
  EXPECT_EQ(created.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(MetalPresenterTest, KeepsTheTargetWhenAResizeIsRejected) {
  auto presenter = CreateMetal(testing::Size(32, 24));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  EXPECT_EQ(presenter->ResizeOffscreen(testing::Size(32, 24), 0.0F).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(presenter->ResizeOffscreen(testing::Size(0, 24), 1.0F).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(presenter->TargetPixels(), testing::Size(32, 24));
  ASSERT_TRUE(presenter->ResizeOffscreen(testing::Size(20, 10), 2.0F).ok());
  EXPECT_EQ(presenter->TargetPixels(), testing::Size(40, 20));
  EXPECT_FLOAT_EQ(presenter->PixelDensity(), 2.0F);
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  EXPECT_EQ(image->size, testing::Size(40, 20));
  EXPECT_EQ(PixelAt(*image, 5, 5).red, 0);
}

TEST(MetalPresenterTest, RepeatedRefreshRedrawsTheBoundFrame) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame frame = MakeSolidFrame(PixelFormat::kI420, 32, 32, 200);
  const RgbaImage first = Show(*presenter, frame.Frame());
  EXPECT_NEAR(PixelAt(first, 16, 16).green, 200, kSolidTolerance);
  ASSERT_TRUE(presenter->Present(PresentRequest{}).ok());
  const absl::StatusOr<RgbaImage> repeated = presenter->ReadbackTarget();
  ASSERT_TRUE(repeated.ok());
  EXPECT_EQ(repeated->pixels, first.pixels);
  EXPECT_EQ(presenter->Stats().repeated_refreshes, 1U);
  EXPECT_EQ(presenter->VideoRect(), testing::Rect(0, 0, 32, 32));
}

TEST(MetalPresenterTest, ShowsBlackBeforeAnyFrame) {
  auto presenter = CreateMetal(testing::Size(16, 16));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  ASSERT_TRUE(presenter->Present(PresentRequest{}).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  for (size_t index = 0; index < image->pixels.size(); index += 4) {
    EXPECT_EQ(image->pixels.at(index), 0);
    EXPECT_EQ(image->pixels.at(index + 3), 255);
  }
  EXPECT_EQ(presenter->VideoRect(), testing::Rect(0, 0, 0, 0));
}

class PaddingTest : public ::testing::TestWithParam<PixelFormat> {};

TEST_P(PaddingTest, PaddedRowsRenderLikeTightRows) {
  auto presenter = CreateMetal(testing::Size(64, 48));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  ColorSpace color;
  color.matrix = 1;
  const TestFrame tight =
      MakeColourBarFrame(GetParam(), 64, 48, color, MatrixStandard::kBt709);
  const PaddedFrame padded(tight, 17);
  const RgbaImage expected = Show(*presenter, tight.Frame());
  const RgbaImage actual = Show(*presenter, padded.Frame());
  EXPECT_EQ(actual.pixels, expected.pixels);
}

INSTANTIATE_TEST_SUITE_P(Formats, PaddingTest,
                         ::testing::Values(PixelFormat::kI420,
                                           PixelFormat::kNv12,
                                           PixelFormat::kP010));

TEST(MetalPresenterTest, DropsFramesItCannotTake) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame shown = MakeSolidFrame(PixelFormat::kI420, 32, 32, 200);
  const RgbaImage before = Show(*presenter, shown.Frame());

  DecodedVideoFrame unsupported = shown.Frame();
  unsupported.format = PixelFormat::kI010;
  PresentRequest request;
  request.frame = &unsupported;
  EXPECT_EQ(presenter->Present(request).code(),
            absl::StatusCode::kInvalidArgument);

  TestFrame missing = MakeSolidFrame(PixelFormat::kNv12, 32, 32, 50);
  missing.Frame().planes[1].data = nullptr;
  request.frame = &missing.Frame();
  EXPECT_EQ(presenter->Present(request).code(),
            absl::StatusCode::kInvalidArgument);

  TestFrame narrow = MakeSolidFrame(PixelFormat::kI420, 32, 32, 50);
  narrow.Frame().planes[0].stride = 8;
  request.frame = &narrow.Frame();
  EXPECT_EQ(presenter->Present(request).code(),
            absl::StatusCode::kInvalidArgument);

  DecodedVideoFrame opaque;
  opaque.format = PixelFormat::kOpaque;
  opaque.width = 16;
  opaque.height = 16;
  request.frame = &opaque;
  EXPECT_EQ(presenter->Present(request).code(),
            absl::StatusCode::kInvalidArgument);

  EXPECT_EQ(presenter->Stats().dropped_frames, 4U);
  EXPECT_EQ(presenter->Stats().presented_frames, 1U);
  ASSERT_TRUE(presenter->Present(PresentRequest{}).ok());
  const absl::StatusOr<RgbaImage> after = presenter->ReadbackTarget();
  ASSERT_TRUE(after.ok());
  EXPECT_EQ(after->pixels, before.pixels);
}

TEST(MetalPresenterTest, ClipsBoundsThatLeaveTheTarget) {
  auto presenter = CreateMetal(testing::Size(100, 100));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame frame = MakeSolidFrame(PixelFormat::kI420, 32, 32, 200);
  PresentRequest request;
  request.frame = &frame.Frame();
  request.bounds = testing::Rect(-50, -50, 400, 400);
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  EXPECT_NEAR(PixelAt(*image, 1, 1).green, 200, kSolidTolerance);
  EXPECT_NEAR(PixelAt(*image, 98, 98).green, 200, kSolidTolerance);

  request.bounds = testing::Rect(500, 500, 40, 40);
  ASSERT_TRUE(presenter->Present(request).ok());
  const absl::StatusOr<RgbaImage> outside = presenter->ReadbackTarget();
  ASSERT_TRUE(outside.ok());
  EXPECT_EQ(PixelAt(*outside, 50, 50).green, 0);
}

TEST(MetalPresenterTest, ShowsTheLastOfABurstAndBoundsWhatIsInFlight) {
  auto presenter = CreateMetal(testing::Size(320, 180));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame white = MakeSolidFrame(PixelFormat::kNv12, 1280, 720, 235);
  const TestFrame black = MakeSolidFrame(PixelFormat::kNv12, 1280, 720, 16);
  const std::shared_ptr<MetalResourceCounters> counters = presenter->Counters();
  ASSERT_TRUE(presenter
                  ->Present(PresentRequest{.frame = &white.Frame(),
                                           .bounds = std::nullopt})
                  .ok());
  const int64_t steady = counters->Live();
  int64_t most = steady;
  for (int index = 0; index < 120; ++index) {
    const TestFrame& next = index % 2 == 0 ? black : white;
    PresentRequest request;
    request.frame = &next.Frame();
    ASSERT_TRUE(presenter->Present(request).ok());
    most = std::max(most, counters->Live());
  }
  const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
  ASSERT_TRUE(image.ok());
  EXPECT_NEAR(PixelAt(*image, 160, 90).red, 235, kSolidTolerance);
  constexpr int64_t kPlanesPerSet = 2;
  constexpr int64_t kMaxSets = 3;
  EXPECT_LE(most, steady + ((kMaxSets - 1) * kPlanesPerSet));
  EXPECT_EQ(presenter->Stats().presented_frames, 121U);
  EXPECT_EQ(presenter->Stats().dropped_frames, 0U);
}

TEST(MetalPresenterTest, RendersEachFrameOfARapidSequenceWithoutTearing) {
  auto presenter = CreateMetal(testing::Size(64, 36));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  std::vector<TestFrame> frames;
  constexpr int kLevels = 8;
  frames.reserve(kLevels);
  for (int level = 0; level < kLevels; ++level) {
    frames.push_back(MakeSolidFrame(PixelFormat::kI420, 640, 360,
                                    static_cast<uint16_t>(16 + (level * 30))));
  }
  for (int round = 0; round < 40; ++round) {
    const TestFrame& frame = frames.at(static_cast<size_t>(round % kLevels));
    PresentRequest request;
    request.frame = &frame.Frame();
    ASSERT_TRUE(presenter->Present(request).ok());
    if (round % 5 == 4) {
      const absl::StatusOr<RgbaImage> image = presenter->ReadbackTarget();
      ASSERT_TRUE(image.ok());
      const int expected = 16 + ((round % kLevels) * 30);
      for (const int32_t x : {0, 20, 63}) {
        for (const int32_t y : {0, 18, 35}) {
          EXPECT_NEAR(PixelAt(*image, x, y).red, expected, kSolidTolerance)
              << round;
        }
      }
    }
  }
}

TEST(MetalPresenterTest, ChangingTheScalingFilterBetweenPresentsIsSafe) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame frame = MakeSolidFrame(PixelFormat::kI420, 16, 16, 128);
  for (int index = 0; index < 20; ++index) {
    ASSERT_TRUE(presenter
                    ->SetScalingFilter(index % 2 == 0 ? ScalingFilter::kNearest
                                                      : ScalingFilter::kLinear)
                    .ok());
    PresentRequest request;
    request.frame = &frame.Frame();
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  EXPECT_EQ(presenter->Counters()->samplers.load(), 2);
  EXPECT_TRUE(presenter->ReadbackTarget().ok());
}

TEST(MetalPresenterTest, DestroyingTheDeviceMidBurstReleasesEverything) {
  const TestFrame frame = MakeSolidFrame(PixelFormat::kP010, 1920, 1080, 500);
  std::shared_ptr<MetalResourceCounters> counters;
  {
    auto presenter = CreateMetal(testing::Size(640, 360));
    if (presenter == nullptr) {
      GTEST_SKIP() << "No Metal device";
    }
    counters = presenter->Counters();
    for (int index = 0; index < 30; ++index) {
      PresentRequest request;
      request.frame = &frame.Frame();
      ASSERT_TRUE(presenter->Present(request).ok());
    }
  }
  EXPECT_EQ(counters->Live(), 0);
  EXPECT_EQ(counters->command_buffers.load(), 0);
}

class SurfaceFixture : public ::testing::Test {
 protected:
  static DecodedVideoFrame OpaqueFrame(
      MetalPresenter& presenter, const TestFrame& source,
      std::shared_ptr<const GpuSurfaceHandle>* surface_out = nullptr) {
    absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> surface =
        presenter.CreateTestSurface(source.Frame());
    EXPECT_TRUE(surface.ok());
    DecodedVideoFrame opaque;
    opaque.format = PixelFormat::kOpaque;
    opaque.width = source.Frame().width;
    opaque.height = source.Frame().height;
    opaque.color = source.Frame().color;
    if (surface.ok()) {
      if (surface_out != nullptr) {
        *surface_out = *surface;
      }
      opaque.storage = MakeOpaqueStorage(*std::move(surface));
    }
    return opaque;
  }
};

TEST_F(SurfaceFixture, TestSurfaceDescribesItsLayout) {
  auto presenter = CreateMetal();
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame source = MakeSolidFrame(PixelFormat::kP010, 48, 32, 300);
  std::shared_ptr<const GpuSurfaceHandle> surface;
  const DecodedVideoFrame opaque = OpaqueFrame(*presenter, source, &surface);
  ASSERT_NE(surface, nullptr);
  EXPECT_EQ(surface->Kind(), SurfaceKind::kTexturePlanes);
  EXPECT_EQ(surface->Layout().format, PixelFormat::kP010);
  EXPECT_EQ(surface->Layout().size, testing::Size(48, 32));
  EXPECT_FALSE(surface->Mappable());
  EXPECT_EQ(surface->Map().status().code(), absl::StatusCode::kUnimplemented);
}

TEST_F(SurfaceFixture, RefusesASurfaceFromAnotherPresenter) {
  auto first = CreateMetal();
  auto second = CreateMetal();
  if (first == nullptr || second == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame source = MakeSolidFrame(PixelFormat::kNv12, 32, 32, 100);
  const DecodedVideoFrame foreign = OpaqueFrame(*first, source);
  PresentRequest request;
  request.frame = &foreign;
  EXPECT_EQ(second->Present(request).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(second->Stats().dropped_frames, 1U);
  EXPECT_TRUE(first->Present(request).ok());
}

TEST_F(SurfaceFixture, SurfaceStaysAliveUntilTheGpuHasFinishedWithIt) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame white = MakeSolidFrame(PixelFormat::kNv12, 32, 32, 235);
  const TestFrame black = MakeSolidFrame(PixelFormat::kNv12, 32, 32, 16);
  std::weak_ptr<const void> first_storage;
  {
    const DecodedVideoFrame first = OpaqueFrame(*presenter, white);
    first_storage = first.storage;
    PresentRequest request;
    request.frame = &first;
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  EXPECT_FALSE(first_storage.expired());
  {
    const DecodedVideoFrame second = OpaqueFrame(*presenter, black);
    PresentRequest request;
    request.frame = &second;
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  ASSERT_TRUE(presenter->ResizeOffscreen(testing::Size(32, 32), 1.0F).ok());
  EXPECT_TRUE(first_storage.expired());
}

TEST_F(SurfaceFixture, DestroyingThePresenterReleasesTheBoundSurface) {
  std::weak_ptr<const void> storage;
  std::shared_ptr<MetalResourceCounters> counters;
  {
    auto presenter = CreateMetal(testing::Size(32, 32));
    if (presenter == nullptr) {
      GTEST_SKIP() << "No Metal device";
    }
    counters = presenter->Counters();
    const TestFrame source = MakeSolidFrame(PixelFormat::kP010, 32, 32, 400);
    const DecodedVideoFrame opaque = OpaqueFrame(*presenter, source);
    storage = opaque.storage;
    PresentRequest request;
    request.frame = &opaque;
    ASSERT_TRUE(presenter->Present(request).ok());
  }
  EXPECT_TRUE(storage.expired());
  EXPECT_EQ(counters->Live(), 0);
}

TEST_F(SurfaceFixture, OpaqueAndCpuFramesCanFollowEachOther) {
  auto presenter = CreateMetal(testing::Size(32, 32));
  if (presenter == nullptr) {
    GTEST_SKIP() << "No Metal device";
  }
  const TestFrame cpu = MakeSolidFrame(PixelFormat::kI420, 32, 32, 90);
  const TestFrame surface_source =
      MakeSolidFrame(PixelFormat::kNv12, 32, 32, 220);
  const DecodedVideoFrame opaque = OpaqueFrame(*presenter, surface_source);
  const RgbaImage first = Show(*presenter, cpu.Frame());
  const RgbaImage second = Show(*presenter, opaque);
  const RgbaImage third = Show(*presenter, cpu.Frame());
  EXPECT_NEAR(PixelAt(first, 16, 16).red, 90, kSolidTolerance);
  EXPECT_NEAR(PixelAt(second, 16, 16).red, 220, kSolidTolerance);
  EXPECT_EQ(third.pixels, first.pixels);
}

}
}
