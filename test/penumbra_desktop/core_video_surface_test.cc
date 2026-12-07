#include "penumbra/desktop/video/core_video_surface.h"

#include <CoreVideo/CoreVideo.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "penumbra/desktop/video/color_conversion.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::MakeColourBarFrame;
using testing::TestFrame;

constexpr int32_t kWidth = 64;
constexpr int32_t kHeight = 48;
constexpr size_t kPaddedRowAlignment = 256;

struct BufferOptions {
  PixelFormat format = PixelFormat::kNv12;
  bool full_range = false;
  int32_t width = kWidth;
  int32_t height = kHeight;
  bool io_surface = true;
  size_t row_alignment = 0;
};

OSType CoreVideoFormat(PixelFormat format, bool full_range) {
  if (format == PixelFormat::kP010) {
    return full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                      : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
  }
  return full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                    : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

class OwnedBuffer {
 public:
  OwnedBuffer() = default;
  explicit OwnedBuffer(CVPixelBufferRef buffer) : buffer_(buffer) {}
  OwnedBuffer(const OwnedBuffer&) = delete;
  OwnedBuffer& operator=(const OwnedBuffer&) = delete;
  OwnedBuffer(OwnedBuffer&& other) noexcept
      : buffer_(std::exchange(other.buffer_, nullptr)) {}
  OwnedBuffer& operator=(OwnedBuffer&& other) noexcept {
    if (this != &other) {
      Reset();
      buffer_ = std::exchange(other.buffer_, nullptr);
    }
    return *this;
  }
  ~OwnedBuffer() { Reset(); }

  [[nodiscard]] CVPixelBufferRef Get() const { return buffer_; }

 private:
  void Reset() {
    if (buffer_ != nullptr) {
      CVPixelBufferRelease(buffer_);
      buffer_ = nullptr;
    }
  }

  CVPixelBufferRef buffer_ = nullptr;
};

template <typename T>
class CfOwner {
 public:
  explicit CfOwner(T value) : value_(value) {}
  CfOwner(const CfOwner&) = delete;
  CfOwner& operator=(const CfOwner&) = delete;
  ~CfOwner() {
    if (value_ != nullptr) {
      CFRelease(value_);
    }
  }
  [[nodiscard]] T Get() const { return value_; }

 private:
  T value_;
};

CfOwner<CFNumberRef> Number(size_t value) {
  const auto number = static_cast<int64_t>(value);
  return CfOwner<CFNumberRef>(
      CFNumberCreate(nullptr, kCFNumberSInt64Type, &number));
}

OwnedBuffer CreateBuffer(const BufferOptions& options) {
  const CfOwner<CFMutableDictionaryRef> attributes(
      CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                &kCFTypeDictionaryValueCallBacks));
  const CfOwner<CFDictionaryRef> empty(CFDictionaryCreate(
      nullptr, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks));
  if (options.io_surface) {
    CFDictionarySetValue(attributes.Get(), kCVPixelBufferIOSurfacePropertiesKey,
                         empty.Get());
  }
  const CfOwner<CFNumberRef> alignment = Number(options.row_alignment);
  if (options.row_alignment != 0) {
    CFDictionarySetValue(attributes.Get(),
                         kCVPixelBufferBytesPerRowAlignmentKey,
                         alignment.Get());
  }
  CVPixelBufferRef buffer = nullptr;
  const CVReturn created =
      CVPixelBufferCreate(nullptr, static_cast<size_t>(options.width),
                          static_cast<size_t>(options.height),
                          CoreVideoFormat(options.format, options.full_range),
                          attributes.Get(), &buffer);
  EXPECT_EQ(created, kCVReturnSuccess);
  return OwnedBuffer(created == kCVReturnSuccess ? buffer : nullptr);
}

void Fill(const OwnedBuffer& buffer, const TestFrame& frame) {
  ASSERT_EQ(CVPixelBufferLockBaseAddress(buffer.Get(), 0), kCVReturnSuccess);
  for (size_t plane = 0; plane < frame.Layout().plane_count; ++plane) {
    const PlaneSpec& spec = frame.Layout().planes.at(plane);
    const VideoPlane& source_plane = frame.Frame().planes.at(plane);
    const size_t destination_stride =
        CVPixelBufferGetBytesPerRowOfPlane(buffer.Get(), plane);
    const auto source_stride = static_cast<size_t>(source_plane.stride);
    const auto rows = static_cast<size_t>(spec.height);
    const std::span<uint8_t> destination(
        static_cast<uint8_t*>(
            CVPixelBufferGetBaseAddressOfPlane(buffer.Get(), plane)),
        destination_stride * rows);
    const std::span<const uint8_t> source(source_plane.data,
                                          source_stride * rows);
    for (size_t row = 0; row < rows; ++row) {
      std::memcpy(destination.subspan(row * destination_stride).data(),
                  source.subspan(row * source_stride).data(), spec.RowBytes());
    }
  }
  ASSERT_EQ(CVPixelBufferUnlockBaseAddress(buffer.Get(), 0), kCVReturnSuccess);
}

OwnedBuffer BufferFor(const TestFrame& frame, const BufferOptions& options) {
  OwnedBuffer buffer = CreateBuffer(options);
  if (buffer.Get() != nullptr) {
    Fill(buffer, frame);
  }
  return buffer;
}

bool LocksAreBalanced(const OwnedBuffer& buffer) {
  const bool unlock_without_lock_fails =
      CVPixelBufferUnlockBaseAddress(
          buffer.Get(), kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess;
  if (CVPixelBufferLockBaseAddress(buffer.Get(), 0) != kCVReturnSuccess) {
    return false;
  }
  return CVPixelBufferUnlockBaseAddress(buffer.Get(), 0) == kCVReturnSuccess &&
         unlock_without_lock_fails;
}

ColorSpace ColorOf(bool full_range) {
  ColorSpace color;
  color.matrix = 1;
  color.full_range = full_range;
  return color;
}

TestFrame BarsFor(const BufferOptions& options) {
  return MakeColourBarFrame(options.format, options.width, options.height,
                            ColorOf(options.full_range),
                            MatrixStandard::kBt709);
}

std::shared_ptr<const CoreVideoSurface> Wrap(const OwnedBuffer& buffer) {
  absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
      CoreVideoSurface::Create(buffer.Get());
  EXPECT_TRUE(surface.ok()) << surface.status();
  return surface.ok() ? *surface : nullptr;
}

struct FormatCase {
  PixelFormat format;
  bool full_range;
};

std::string FormatCaseName(const ::testing::TestParamInfo<FormatCase>& info) {
  return std::string(info.param.format == PixelFormat::kP010 ? "P010"
                                                             : "Nv12") +
         (info.param.full_range ? "FullRange" : "VideoRange");
}

class CoreVideoSurfaceTest : public ::testing::TestWithParam<FormatCase> {
 protected:
  [[nodiscard]] static BufferOptions Options() {
    BufferOptions options;
    options.format = GetParam().format;
    options.full_range = GetParam().full_range;
    return options;
  }
};

TEST_P(CoreVideoSurfaceTest, ReportsKindLayoutAndIoSurface) {
  const BufferOptions options = Options();
  const OwnedBuffer buffer = BufferFor(BarsFor(options), options);
  ASSERT_NE(buffer.Get(), nullptr);
  const std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
  ASSERT_NE(surface, nullptr);
  EXPECT_EQ(surface->Kind(), SurfaceKind::kCoreVideoPixelBuffer);
  EXPECT_EQ(surface->Layout().format, options.format);
  EXPECT_EQ(surface->Layout().size,
            (PixelSize{.width = kWidth, .height = kHeight}));
  EXPECT_TRUE(surface->Mappable());
  EXPECT_TRUE(surface->HasIoSurface());
  EXPECT_EQ(surface->PixelBuffer(), static_cast<void*>(buffer.Get()));
}

TEST_P(CoreVideoSurfaceTest, MapsPlanesWithTheirRealStrides) {
  BufferOptions options = Options();
  options.row_alignment = kPaddedRowAlignment;
  const TestFrame bars = BarsFor(options);
  const OwnedBuffer buffer = BufferFor(bars, options);
  ASSERT_NE(buffer.Get(), nullptr);
  const std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
  ASSERT_NE(surface, nullptr);

  absl::StatusOr<SurfaceMapping> mapping = surface->Map();
  ASSERT_TRUE(mapping.ok()) << mapping.status();
  EXPECT_EQ(mapping->format, options.format);
  EXPECT_EQ(mapping->size, surface->Layout().size);
  EXPECT_NE(mapping->keep_alive, nullptr);
  for (size_t plane = 0; plane < 2; ++plane) {
    const PlaneSpec& spec = bars.Layout().planes.at(plane);
    const VideoPlane& mapped = mapping->planes.at(plane);
    ASSERT_NE(mapped.data, nullptr);
    EXPECT_GT(static_cast<size_t>(mapped.stride), spec.RowBytes());
    const auto mapped_stride = static_cast<size_t>(mapped.stride);
    const auto source_stride =
        static_cast<size_t>(bars.Frame().planes.at(plane).stride);
    const auto rows = static_cast<size_t>(spec.height);
    const std::span<const uint8_t> mapped_bytes(mapped.data,
                                                mapped_stride * rows);
    const std::span<const uint8_t> source_bytes(
        bars.Frame().planes.at(plane).data, source_stride * rows);
    for (size_t row = 0; row < rows; ++row) {
      EXPECT_EQ(std::memcmp(mapped_bytes.subspan(row * mapped_stride).data(),
                            source_bytes.subspan(row * source_stride).data(),
                            spec.RowBytes()),
                0)
          << "plane " << plane << " row " << row;
    }
  }
  EXPECT_EQ(mapping->planes.at(2).data, nullptr);
  EXPECT_EQ(mapping->planes.at(2).stride, 0);
}

TEST_P(CoreVideoSurfaceTest, MappingOutlivesTheSurface) {
  const BufferOptions options = Options();
  const TestFrame bars = BarsFor(options);
  std::optional<OwnedBuffer> buffer(BufferFor(bars, options));
  ASSERT_NE(buffer->Get(), nullptr);
  std::shared_ptr<const CoreVideoSurface> surface = Wrap(*buffer);
  ASSERT_NE(surface, nullptr);
  absl::StatusOr<SurfaceMapping> mapping = surface->Map();
  ASSERT_TRUE(mapping.ok());
  surface.reset();
  buffer.reset();
  EXPECT_EQ(
      std::memcmp(mapping->planes.at(0).data, bars.Frame().planes.at(0).data,
                  bars.Layout().planes.at(0).RowBytes()),
      0);
}

INSTANTIATE_TEST_SUITE_P(
    EightAndTenBitVideoAndFullRange, CoreVideoSurfaceTest,
    ::testing::Values(FormatCase{PixelFormat::kNv12, false},
                      FormatCase{PixelFormat::kNv12, true},
                      FormatCase{PixelFormat::kP010, false},
                      FormatCase{PixelFormat::kP010, true}),
    FormatCaseName);

TEST(CoreVideoSurfaceCreateTest, NullBufferIsRejected) {
  const absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
      CoreVideoSurface::Create(nullptr);
  ASSERT_FALSE(surface.ok());
  EXPECT_EQ(surface.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(CoreVideoSurfaceCreateTest, UnsupportedPixelFormatsRetainNothing) {
  const std::array<OSType, 4> formats = {
      kCVPixelFormatType_32BGRA, kCVPixelFormatType_420YpCbCr8Planar,
      kCVPixelFormatType_422YpCbCr8BiPlanarVideoRange,
      kCVPixelFormatType_422YpCbCr10BiPlanarVideoRange};
  for (const OSType format : formats) {
    CVPixelBufferRef raw = nullptr;
    ASSERT_EQ(
        CVPixelBufferCreate(nullptr, kWidth, kHeight, format, nullptr, &raw),
        kCVReturnSuccess)
        << format;
    const OwnedBuffer buffer(raw);
    const CFIndex before = CFGetRetainCount(buffer.Get());
    const absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
        CoreVideoSurface::Create(buffer.Get());
    ASSERT_FALSE(surface.ok()) << format;
    EXPECT_EQ(surface.status().code(), absl::StatusCode::kUnimplemented)
        << format;
    EXPECT_EQ(CFGetRetainCount(buffer.Get()), before) << format;
  }
}

TEST(CoreVideoSurfaceCreateTest, BufferWithoutIoSurfaceIsAcceptedAndReported) {
  BufferOptions options;
  options.io_surface = false;
  const OwnedBuffer buffer = BufferFor(BarsFor(options), options);
  ASSERT_NE(buffer.Get(), nullptr);
  const std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
  ASSERT_NE(surface, nullptr);
  EXPECT_FALSE(surface->HasIoSurface());
  EXPECT_TRUE(surface->Map().ok());
}

TEST(CoreVideoSurfaceCreateTest, OddSizesKeepTheirExactDimensions) {
  BufferOptions options;
  options.width = 50;
  options.height = 30;
  const OwnedBuffer buffer = CreateBuffer(options);
  ASSERT_NE(buffer.Get(), nullptr);
  const std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
  ASSERT_NE(surface, nullptr);
  EXPECT_EQ(surface->Layout().size, (PixelSize{.width = 50, .height = 30}));
}

enum class Holder : size_t {
  kSurface,
  kFirstMapping,
  kSecondMapping,
  kFrame,
};

struct Holders {
  std::shared_ptr<const CoreVideoSurface> surface;
  std::optional<SurfaceMapping> first;
  std::optional<SurfaceMapping> second;
  std::optional<DecodedVideoFrame> frame;

  void Release(Holder holder) {
    switch (holder) {
      case Holder::kSurface:
        surface.reset();
        break;
      case Holder::kFirstMapping:
        first.reset();
        break;
      case Holder::kSecondMapping:
        second.reset();
        break;
      case Holder::kFrame:
        frame.reset();
        break;
    }
  }
};

TEST(CoreVideoSurfaceLifetimeTest, RetainsAndLocksBalanceInEveryReleaseOrder) {
  const BufferOptions options;
  const OwnedBuffer buffer = BufferFor(BarsFor(options), options);
  ASSERT_NE(buffer.Get(), nullptr);
  const CFIndex initial = CFGetRetainCount(buffer.Get());

  std::array<Holder, 4> order = {Holder::kSurface, Holder::kFirstMapping,
                                 Holder::kSecondMapping, Holder::kFrame};
  size_t orders = 0;
  do {
    {
      Holders holders;
      holders.surface = Wrap(buffer);
      ASSERT_NE(holders.surface, nullptr);
      absl::StatusOr<SurfaceMapping> first = holders.surface->Map();
      absl::StatusOr<SurfaceMapping> second = holders.surface->Map();
      ASSERT_TRUE(first.ok());
      ASSERT_TRUE(second.ok());
      holders.first = *std::move(first);
      holders.second = *std::move(second);
      ASSERT_NE(holders.first->planes.at(0).data, nullptr);
      DecodedVideoFrame frame;
      frame.format = PixelFormat::kOpaque;
      frame.storage = MakeOpaqueStorage(holders.surface);
      holders.frame = std::move(frame);
      for (const Holder holder : order) {
        holders.Release(holder);
      }
    }
    EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial) << orders;
    EXPECT_TRUE(LocksAreBalanced(buffer)) << orders;
    ++orders;
  } while (std::ranges::next_permutation(order, std::ranges::less()).found);
  EXPECT_EQ(orders, 24U);
}

TEST(CoreVideoSurfaceLifetimeTest, ASurfaceHoldsOneReference) {
  const BufferOptions options;
  const OwnedBuffer buffer = BufferFor(BarsFor(options), options);
  ASSERT_NE(buffer.Get(), nullptr);
  const CFIndex initial = CFGetRetainCount(buffer.Get());
  std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
  EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial + 1);
  {
    const absl::StatusOr<SurfaceMapping> mapping = surface->Map();
    ASSERT_TRUE(mapping.ok());
    EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial + 2);
  }
  EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial + 1);
  surface.reset();
  EXPECT_EQ(CFGetRetainCount(buffer.Get()), initial);
}

class CoreVideoPresenterTest
    : public testing::GpuTest,
      public ::testing::WithParamInterface<FormatCase> {
 protected:
  static std::unique_ptr<GpuPresenter> CreateSized(PixelSize size) {
    GpuPresenterOptions options;
    options.offscreen_logical_size = size;
    return CreatePresenter(options);
  }

  static RgbaImage Render(GpuPresenter& presenter,
                          const DecodedVideoFrame& frame) {
    PresentRequest request;
    request.frame = &frame;
    EXPECT_TRUE(presenter.Present(request).ok());
    absl::StatusOr<RgbaImage> image = presenter.ReadbackTarget();
    EXPECT_TRUE(image.ok());
    return image.ok() ? *std::move(image) : RgbaImage{};
  }

  void ExpectSurfaceMatchesPlanes(size_t row_alignment) {
    if (!available_) {
      return;
    }
    BufferOptions options;
    options.format = GetParam().format;
    options.full_range = GetParam().full_range;
    options.row_alignment = row_alignment;
    auto presenter = CreateSized(PixelSize{.width = kWidth, .height = kHeight});
    if (presenter == nullptr) {
      return;
    }
    const TestFrame bars = BarsFor(options);
    const RgbaImage expected = Render(*presenter, bars.Frame());

    const OwnedBuffer buffer = BufferFor(bars, options);
    ASSERT_NE(buffer.Get(), nullptr);
    if (row_alignment != 0) {
      ASSERT_GT(CVPixelBufferGetBytesPerRowOfPlane(buffer.Get(), 0),
                static_cast<size_t>(kWidth));
    }
    const std::shared_ptr<const CoreVideoSurface> surface = Wrap(buffer);
    ASSERT_NE(surface, nullptr);
    DecodedVideoFrame opaque;
    opaque.format = PixelFormat::kOpaque;
    opaque.width = kWidth;
    opaque.height = kHeight;
    opaque.color = bars.Frame().color;
    opaque.storage = MakeOpaqueStorage(surface);

    const absl::StatusOr<PresentableFrame> prepared =
        PrepareFrameForPresenter(opaque, presenter->Capabilities());
    ASSERT_TRUE(prepared.ok()) << prepared.status();
    EXPECT_EQ(prepared->path, SurfacePath::kMapped);
    const RgbaImage actual = Render(*presenter, prepared->frame);
    ASSERT_EQ(actual.size, expected.size);
    EXPECT_EQ(actual.pixels, expected.pixels);
  }
};

TEST_P(CoreVideoPresenterTest, MappedSurfaceRendersLikeTheCpuFrame) {
  ExpectSurfaceMatchesPlanes(0);
}

TEST_P(CoreVideoPresenterTest, PaddedRowsRenderLikeTheCpuFrame) {
  ExpectSurfaceMatchesPlanes(kPaddedRowAlignment);
}

INSTANTIATE_TEST_SUITE_P(
    EightAndTenBitVideoAndFullRange, CoreVideoPresenterTest,
    ::testing::Values(FormatCase{PixelFormat::kNv12, false},
                      FormatCase{PixelFormat::kNv12, true},
                      FormatCase{PixelFormat::kP010, false},
                      FormatCase{PixelFormat::kP010, true}),
    FormatCaseName);

}
}
