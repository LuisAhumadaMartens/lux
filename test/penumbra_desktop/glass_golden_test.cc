#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "offscreen_presenter.h"
#include "overlay_quads.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace penumbra::desktop {
namespace {

using testing::AvailableBackends;
using testing::CreateOffscreenPresenter;
using testing::GlassSurface;
using testing::OffscreenOptions;
using testing::OffscreenPresenter;
using testing::PresenterBackend;
using testing::TestFrame;

constexpr int kTolerance = 6;
constexpr int32_t kWidth = 320;
constexpr int32_t kHeight = 180;
constexpr int32_t kFrameWidth = 320;
constexpr int32_t kFrameHeight = 120;
constexpr int32_t kEdge = 160;
constexpr PixelRect kDock{.x = 0, .y = 120, .width = 320, .height = 60};
constexpr int32_t kPictureRow = 130;
constexpr int32_t kLetterboxRow = 170;
constexpr int32_t kTopLetterboxRow = 10;
constexpr int32_t kAboveRow = 90;
constexpr int32_t kLeftColumn = 60;
constexpr int32_t kRightColumn = 260;
constexpr VideoColour kFill{.red = 40, .green = 80, .blue = 120, .alpha = 255};
constexpr std::array<float, 4> kFallback = {0.0F, 1.0F, 0.0F, 1.0F};
constexpr std::array<float, 4> kNoTint = {0.0F, 0.0F, 0.0F, 0.0F};
constexpr uint16_t kWhiteCode = 235;
constexpr uint16_t kBlackCode = 16;
constexpr uint16_t kNeutralChroma = 128;

struct Pixel {
  int red = 0;
  int green = 0;
  int blue = 0;
};

ColorSpace Bt709() {
  ColorSpace color;
  color.primaries = 1;
  color.transfer = 1;
  color.matrix = 1;
  return color;
}

TestFrame MakeSplitFrame(uint16_t left, uint16_t right) {
  TestFrame frame(PixelFormat::kI420, kFrameWidth, kFrameHeight, Bt709());
  for (int32_t y = 0; y < kFrameHeight; ++y) {
    for (int32_t x = 0; x < kFrameWidth; ++x) {
      frame.SetLuma(x, y, x < kEdge ? left : right);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, kNeutralChroma, kNeutralChroma);
    }
  }
  frame.Frame().presentation_time = MediaTime::FromMilliseconds(0);
  return frame;
}

VideoFilterStack Stack(float blur_percent,
                       const std::vector<VideoFilterOperation>& operations) {
  VideoFilterStack stack;
  stack.blur_percent = blur_percent;
  for (const VideoFilterOperation& operation : operations) {
    stack.operations.at(stack.operation_count) = operation;
    ++stack.operation_count;
  }
  return stack;
}

VideoFilterStack Halved() {
  return Stack(
      0.0F,
      {{.kind = VideoFilterKind::kBrightness, .amount = 0.5F, .colour = {}}});
}

GlassSurface Dock(const VideoFilterStack& filter) {
  return GlassSurface{.box = kDock,
                      .filter = filter,
                      .tint = kNoTint,
                      .fallback = kFallback,
                      .opacity = 1.0F,
                      .turned_degrees = 0.0F};
}

using GlassSource = testing::GlassOverlay;

class GlassGoldenTest : public ::testing::TestWithParam<PresenterBackend> {
 protected:
  void SetUp() override {
    OffscreenOptions options;
    options.logical_size = testing::Size(kWidth, kHeight);
    options.ambient.conditions = [this] { return conditions_; };
    options.ambient.clock_ns = [this] { return now_ns_; };
    presenter_ = CreateOffscreenPresenter(GetParam(), options);
    if (presenter_ == nullptr) {
      GTEST_SKIP() << "The presenter is unavailable";
    }
    source_ = std::make_shared<GlassSource>();
    presenter_->Get().SetOverlaySource(source_);
  }

  void Present(const TestFrame* frame,
               VideoFillMode mode = VideoFillMode::kSolid) {
    PresentFrom(1, frame, false, mode);
  }

  void PresentFrom(uint64_t source, const TestFrame* frame,
                   bool protected_content,
                   VideoFillMode mode = VideoFillMode::kSolid) {
    PresentRequest request;
    request.frame = frame == nullptr ? nullptr : &frame->Frame();
    request.fill = {.mode = mode, .colour = kFill};
    request.source = source;
    request.protected_content = protected_content;
    ASSERT_TRUE(presenter_->Get().Present(request).ok());
  }

  void WarmTheOverlayRenderer() {
    constexpr int kRefreshes = 3;
    source_->surfaces = {Dock(Halved())};
    conditions_.reduced_transparency = true;
    for (int refresh = 0; refresh < kRefreshes; ++refresh) {
      Present(nullptr);
    }
    conditions_ = AmbientConditions{};
    source_->surfaces = {};
  }

  [[nodiscard]] uint64_t PictureSamples() const {
    return presenter_->Get().Stats().picture_samples;
  }

  Pixel At(int32_t x, int32_t y) {
    const absl::StatusOr<RgbaImage> image = presenter_->ReadbackTarget();
    EXPECT_TRUE(image.ok());
    if (!image.ok()) {
      return Pixel{};
    }
    const size_t offset =
        ((static_cast<size_t>(y) * static_cast<size_t>(image->size.width)) +
         static_cast<size_t>(x)) *
        4;
    return Pixel{.red = image->pixels.at(offset),
                 .green = image->pixels.at(offset + 1),
                 .blue = image->pixels.at(offset + 2)};
  }

  void ExpectPixel(int32_t x, int32_t y, int red, int green, int blue,
                   const char* what) {
    const Pixel actual = At(x, y);
    EXPECT_LE(std::abs(actual.red - red), kTolerance) << what;
    EXPECT_LE(std::abs(actual.green - green), kTolerance) << what;
    EXPECT_LE(std::abs(actual.blue - blue), kTolerance) << what;
  }

  void ExpectFallback(const char* what) {
    ExpectPixel(kLeftColumn, kPictureRow, 0, 255, 0, what);
    ExpectPixel(kRightColumn, kLetterboxRow, 0, 255, 0, what);
  }

  void ExpectDimmedGlass(const char* what) {
    ExpectPixel(kLeftColumn, kPictureRow, 128, 128, 128, what);
    ExpectPixel(kRightColumn, kPictureRow, 0, 0, 0, what);
  }

  void ExpectMirroredGlass(const char* what) {
    ExpectPixel(kLeftColumn, kPictureRow, 0, 0, 0, what);
    ExpectPixel(kRightColumn, kPictureRow, 128, 128, 128, what);
  }

  AmbientConditions conditions_;
  int64_t now_ns_ = 1'000'000'000;
  std::shared_ptr<GlassSource> source_;
  std::unique_ptr<OffscreenPresenter> presenter_;
};

TEST_P(GlassGoldenTest, FiltersThePictureAndTheFillBehindTheSurfaceOnly) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Halved())};
  Present(&frame);
  ExpectDimmedGlass("the picture under the glass");
  ExpectPixel(kEdge - 3, kPictureRow, 128, 128, 128, "left of the edge");
  ExpectPixel(kEdge + 3, kPictureRow, 0, 0, 0, "right of the edge");
  ExpectPixel(kLeftColumn, kLetterboxRow, 20, 40, 60, "the fill under it");
  ExpectPixel(kLeftColumn, kAboveRow, 255, 255, 255, "above the glass");
  ExpectPixel(kLeftColumn, kDock.y - 2, 255, 255, 255, "just above it");
}

TEST_P(GlassGoldenTest, BlursAcrossAnEdgeInThePicture) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Stack(10.0F, {}))};
  Present(&frame);
  const Pixel blurred = At(kEdge, kPictureRow);
  EXPECT_GT(blurred.red, 60);
  EXPECT_LT(blurred.red, 195);
  ExpectPixel(kEdge - 2, kAboveRow, 255, 255, 255, "sharp above, left");
  ExpectPixel(kEdge + 2, kAboveRow, 0, 0, 0, "sharp above, right");
}

TEST_P(GlassGoldenTest, DrawsTheTintOverTheFilteredPicture) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  GlassSurface glass = Dock(Halved());
  glass.tint = {1.0F, 0.0F, 0.0F, 0.5F};
  source_->surfaces = {glass};
  Present(&frame);
  ExpectPixel(kLeftColumn, kPictureRow, 192, 64, 64, "tinted white");
  ExpectPixel(kRightColumn, kPictureRow, 128, 0, 0, "tinted black");
}

TEST_P(GlassGoldenTest, AnOpacityOperationLetsThePictureThrough) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Stack(
      0.0F,
      {{.kind = VideoFilterKind::kBrightness, .amount = 0.0F, .colour = {}},
       {.kind = VideoFilterKind::kOpacity, .amount = 0.5F, .colour = {}}}))};
  Present(&frame);
  ExpectPixel(kLeftColumn, kPictureRow, 128, 128, 128, "half of the picture");
}

TEST_P(GlassGoldenTest, FadesWithTheSurface) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  GlassSurface glass = Dock(Stack(
      0.0F,
      {{.kind = VideoFilterKind::kBrightness, .amount = 0.0F, .colour = {}}}));
  glass.opacity = 0.25F;
  source_->surfaces = {glass};
  Present(&frame);
  ExpectPixel(kLeftColumn, kPictureRow, 191, 191, 191, "a quarter shown");
}

TEST_P(GlassGoldenTest, AccessibilityAndMemoryConditionsAreSolidAtOnce) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Halved())};
  Present(&frame);
  for (const AmbientConditions& active :
       {AmbientConditions{.reduced_motion = false,
                          .reduced_transparency = true,
                          .high_contrast = false,
                          .low_memory = false,
                          .power_saving = false,
                          .thermal_pressure = false},
        AmbientConditions{.reduced_motion = false,
                          .reduced_transparency = false,
                          .high_contrast = true,
                          .low_memory = false,
                          .power_saving = false,
                          .thermal_pressure = false},
        AmbientConditions{.reduced_motion = false,
                          .reduced_transparency = false,
                          .high_contrast = false,
                          .low_memory = true,
                          .power_saving = false,
                          .thermal_pressure = false}}) {
    conditions_ = active;
    Present(nullptr);
    ExpectFallback("the next presentation");
    conditions_ = AmbientConditions{};
    Present(nullptr);
    ExpectDimmedGlass("eligible again");
  }
}

TEST_P(GlassGoldenTest, AProtectedPictureIsSolidFromItsFirstFrame) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(1, &frame, true);
  ExpectFallback("the first protected frame");
  ExpectPixel(kLeftColumn, kAboveRow, 255, 255, 255, "the picture");
  PresentFrom(1, nullptr, true);
  ExpectFallback("the repeated frame");
  EXPECT_EQ(PictureSamples(), 0U);
}

TEST_P(GlassGoldenTest, AClearLeadGivesUpItsBackdropAtTheFirstProtectedFrame) {
  WarmTheOverlayRenderer();
  const TestFrame clear = MakeSplitFrame(kWhiteCode, kBlackCode);
  const TestFrame encrypted = MakeSplitFrame(kBlackCode, kWhiteCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(1, &clear, false);
  ExpectDimmedGlass("the clear lead");
  conditions_.reduced_transparency = true;
  PresentFrom(1, nullptr, false);
  ExpectFallback("reduced transparency");
  const int64_t released = presenter_->LiveObjects()();
  conditions_ = AmbientConditions{};
  PresentFrom(1, nullptr, false);
  ExpectDimmedGlass("the clear lead again");
  EXPECT_GT(presenter_->LiveObjects()(), released);
  const uint64_t sampled = PictureSamples();
  EXPECT_GT(sampled, 0U);
  PresentFrom(1, &encrypted, true);
  ExpectFallback("the first protected frame");
  EXPECT_EQ(PictureSamples(), sampled);
  EXPECT_EQ(presenter_->LiveObjects()(), released);
}

TEST_P(GlassGoldenTest, AProtectedSourceStaysSolidWithoutTheMark) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(1, &frame, true);
  PresentFrom(1, nullptr, false);
  ExpectFallback("the same picture without the mark");
  PresentFrom(1, &frame, false);
  ExpectFallback("a later frame of the same source");
  EXPECT_EQ(PictureSamples(), 0U);
}

TEST_P(GlassGoldenTest, ALoadAfterAProtectedOneNeverShowsItsPicture) {
  const TestFrame clear = MakeSplitFrame(kWhiteCode, kBlackCode);
  const TestFrame encrypted = MakeSplitFrame(kBlackCode, kWhiteCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(1, &clear, false);
  ExpectDimmedGlass("the first clear load");
  const uint64_t first = PictureSamples();
  EXPECT_GT(first, 0U);

  PresentFrom(2, &encrypted, true);
  ExpectFallback("the protected load");
  PresentFrom(2, nullptr, true);
  ExpectFallback("the protected load, repeated");
  EXPECT_EQ(PictureSamples(), first);

  PresentFrom(3, nullptr, false);
  ExpectFallback("the next load before its first frame");
  EXPECT_EQ(PictureSamples(), first);

  PresentFrom(3, &clear, false);
  ExpectDimmedGlass("the next clear load");
  EXPECT_GT(PictureSamples(), first);
}

TEST_P(GlassGoldenTest, AStaleProtectedSinkIsNotSampledAfterTheNextLoadBegins) {
  const TestFrame encrypted = MakeSplitFrame(kBlackCode, kWhiteCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(2, &encrypted, true);
  ExpectFallback("the protected load");
  for (int refresh = 0; refresh < 3; ++refresh) {
    PresentFrom(2, nullptr, false);
    ExpectFallback("the old sink after the pipeline forgot the load");
  }
  EXPECT_EQ(PictureSamples(), 0U);
  const TestFrame clear = MakeSplitFrame(kBlackCode, kWhiteCode);
  PresentFrom(3, &clear, false);
  ExpectMirroredGlass("the next clear load");
}

TEST_P(GlassGoldenTest, AProtectedPictureGetsNoAmbientFill) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kWhiteCode);
  source_->surfaces = {Dock(Halved())};
  PresentFrom(1, &frame, true, VideoFillMode::kAmbient);
  for (int refresh = 0; refresh < 3; ++refresh) {
    now_ns_ += kAmbientFadeInNs;
    PresentFrom(1, nullptr, refresh == 0, VideoFillMode::kAmbient);
    ExpectPixel(kLeftColumn, kAboveRow, 255, 255, 255, "the picture");
    ExpectPixel(kLeftColumn, kTopLetterboxRow, kFill.red, kFill.green,
                kFill.blue, "the solid fill");
    ExpectFallback("the glass");
  }
  EXPECT_EQ(PictureSamples(), 0U);

  PresentFrom(2, &frame, false, VideoFillMode::kAmbient);
  now_ns_ += kAmbientFadeInNs;
  PresentFrom(2, nullptr, false, VideoFillMode::kAmbient);
  ExpectPixel(kLeftColumn, kTopLetterboxRow, 255, 255, 255,
              "the ambient fill of the next clear load");
  EXPECT_GT(PictureSamples(), 0U);
}

TEST_P(GlassGoldenTest, ShowsTheAmbientFillThroughTheGlass) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kWhiteCode);
  source_->surfaces = {Dock(Halved())};
  Present(&frame, VideoFillMode::kAmbient);
  now_ns_ += kAmbientFadeInNs;
  Present(nullptr, VideoFillMode::kAmbient);
  ExpectPixel(kLeftColumn, kAboveRow, 255, 255, 255, "the picture");
  ExpectPixel(kLeftColumn, kLetterboxRow, 128, 128, 128,
              "the ambient fill behind the glass");
}

TEST_P(GlassGoldenTest, DrawsNothingExtraOnceTheSurfaceIsGone) {
  WarmTheOverlayRenderer();
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  Present(&frame);
  const int64_t without = presenter_->LiveObjects()();
  source_->surfaces = {Dock(Halved())};
  Present(nullptr);
  ExpectDimmedGlass("drawn");
  const int64_t with_backdrop = presenter_->LiveObjects()();
  source_->surfaces = {};
  Present(nullptr);
  ExpectPixel(kLeftColumn, kPictureRow, 255, 255, 255, "removed");
  const int64_t after = presenter_->LiveObjects()();
  EXPECT_LT(after, with_backdrop);
  source_->surfaces = {Dock(Halved())};
  Present(nullptr);
  source_->surfaces = {};
  Present(nullptr);
  EXPECT_EQ(presenter_->LiveObjects()(), after);
  EXPECT_GE(after, without);
}

TEST_P(GlassGoldenTest, ATurnedSurfaceCoversItsOwnShapeAsGlassAndAsFallback) {
  constexpr int32_t kCentreX = 160;
  constexpr int32_t kCentreY = 90;
  constexpr int32_t kTipRow = 40;
  constexpr int32_t kBoundsCornerX = 108;
  constexpr int32_t kBoundsCornerY = 38;
  constexpr int32_t kUnturnedCornerX = 124;
  constexpr int32_t kUnturnedCornerY = 54;
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kWhiteCode);
  GlassSurface glass = Dock(Halved());
  glass.box = PixelRect{.x = 120, .y = 50, .width = 80, .height = 80};
  glass.turned_degrees = 45.0F;
  source_->surfaces = {glass};

  PresentFrom(1, &frame, false);
  ExpectPixel(kCentreX, kCentreY, 128, 128, 128, "glass at the centre");
  ExpectPixel(kCentreX, kTipRow, 128, 128, 128, "glass in the turned tip");
  ExpectPixel(kBoundsCornerX, kBoundsCornerY, 255, 255, 255,
              "the picture in the corner of the bounds");
  ExpectPixel(kUnturnedCornerX, kUnturnedCornerY, 255, 255, 255,
              "the picture where the surface was before it turned");

  conditions_.reduced_transparency = true;
  PresentFrom(1, nullptr, false);
  ExpectPixel(kCentreX, kCentreY, 0, 255, 0, "fallback at the centre");
  ExpectPixel(kCentreX, kTipRow, 0, 255, 0, "fallback in the turned tip");
  ExpectPixel(kBoundsCornerX, kBoundsCornerY, 255, 255, 255,
              "the picture in the corner of the bounds");
  ExpectPixel(kUnturnedCornerX, kUnturnedCornerY, 255, 255, 255,
              "the picture where the surface was before it turned");
}

TEST_P(GlassGoldenTest, TheFallbackIsThePixelTheOverlayPaintsItself) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  GlassSurface glass = Dock(Halved());
  glass.fallback = {0.2F, 0.6F, 1.0F, 0.5F};
  glass.opacity = 0.75F;
  glass.turned_degrees = 10.0F;
  source_->surfaces = {glass};
  conditions_.reduced_transparency = true;
  Present(&frame);
  const absl::StatusOr<RgbaImage> by_presenter = presenter_->ReadbackTarget();
  ASSERT_TRUE(by_presenter.ok()) << by_presenter.status();

  source_->paints_the_fallback_itself = true;
  Present(nullptr);
  const absl::StatusOr<RgbaImage> by_overlay = presenter_->ReadbackTarget();
  ASSERT_TRUE(by_overlay.ok()) << by_overlay.status();
  ASSERT_EQ(by_presenter->pixels.size(), by_overlay->pixels.size());
  EXPECT_EQ(by_presenter->pixels, by_overlay->pixels);
  const Pixel inside = At(kLeftColumn, 150);
  EXPECT_LT(inside.red, 255);
  EXPECT_GT(inside.blue, inside.red);
}

TEST_P(GlassGoldenTest, RefusesASurfaceOutsideTheTarget) {
  const TestFrame frame = MakeSplitFrame(kWhiteCode, kBlackCode);
  GlassSurface glass = Dock(Halved());
  glass.box = PixelRect{.x = 0, .y = 150, .width = 320, .height = 60};
  source_->surfaces = {glass};
  PresentRequest request;
  request.frame = &frame.Frame();
  EXPECT_FALSE(presenter_->Get().Present(request).ok());
}

TEST(GlassFrameValidation, ASurfaceDrawsWholeTrianglesOfTheOverlay) {
  const OverlayTargetInfo target{
      .pixels = PixelSize{.width = kWidth, .height = kHeight},
      .pixel_density = 1.0F,
      .gamut = OverlayGamut::kSrgb};
  testing::GlassLayers layers;
  const std::array<GlassSurface, 1> surfaces = {Dock(Halved())};
  layers.Set(surfaces, target.pixels);
  std::vector<OverlayGlass> glass(layers.Glass().begin(), layers.Glass().end());
  const auto validate = [&] {
    return ValidateOverlayFrame(OverlayFrame{.vertices = layers.Vertices(),
                                             .batches = {},
                                             .atlas_updates = {},
                                             .image_updates = {},
                                             .released_images = {},
                                             .glass = glass},
                                target);
  };
  EXPECT_TRUE(validate().ok());

  glass.front().backdrop.vertex_count = 0;
  EXPECT_FALSE(validate().ok());
  glass.front() = layers.Glass().front();
  glass.front().fallback.vertex_count = 4;
  EXPECT_FALSE(validate().ok());
  glass.front() = layers.Glass().front();
  glass.front().fallback.first_vertex =
      static_cast<uint32_t>(layers.Vertices().size());
  EXPECT_FALSE(validate().ok());
  glass.front() = layers.Glass().front();
  glass.front().scissor.width = kWidth + 1;
  EXPECT_FALSE(validate().ok());
  glass.front() = layers.Glass().front();
  glass.front().tint = OverlayVertexRange{};
  EXPECT_TRUE(validate().ok());
}

INSTANTIATE_TEST_SUITE_P(Backends, GlassGoldenTest,
                         ::testing::ValuesIn(AvailableBackends()),
                         [](const auto& info) {
                           return testing::BackendName(info.param);
                         });

}
}
