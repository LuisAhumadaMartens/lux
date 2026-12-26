#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fake_surface.h"
#include "gtest/gtest.h"
#include "model_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/present_feedback.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/video_sink.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/media_time.h"
#include "presenter_conformance.h"

namespace penumbra::desktop::test {
namespace {

PresenterCapabilities CapabilitiesWith(std::vector<SurfaceKind> imported,
                                       std::vector<PixelFormat> cpu_formats) {
  PresenterCapabilities capabilities;
  capabilities.backend = "test";
  capabilities.imported_surface_kinds = std::move(imported);
  capabilities.cpu_formats = std::move(cpu_formats);
  return capabilities;
}

constexpr SurfaceLayout kNv12Layout{.format = PixelFormat::kNv12,
                                    .size = {.width = 16, .height = 8}};

FakeSurfaceOptions SurfaceOptions(SurfaceKind kind, bool mappable) {
  return FakeSurfaceOptions{.kind = kind,
                            .format = PixelFormat::kNv12,
                            .size = {.width = 16, .height = 8},
                            .mappable = mappable,
                            .map_fails = false,
                            .mapping_contradicts_layout = false};
}

TEST(SurfacePathTest, PrefersImportThenMappingThenRefuses) {
  const PresenterCapabilities importing = CapabilitiesWith(
      {SurfaceKind::kTexturePlanes, SurfaceKind::kCoreVideoPixelBuffer},
      {PixelFormat::kNv12});
  EXPECT_EQ(ResolveSurfacePath(importing, SurfaceKind::kCoreVideoPixelBuffer,
                               kNv12Layout, true),
            SurfacePath::kImported);
  EXPECT_EQ(ResolveSurfacePath(importing, SurfaceKind::kCoreVideoPixelBuffer,
                               kNv12Layout, false),
            SurfacePath::kImported);
  const PresenterCapabilities uploading = CapabilitiesWith(
      {SurfaceKind::kTexturePlanes}, {PixelFormat::kI420, PixelFormat::kNv12});
  EXPECT_EQ(ResolveSurfacePath(uploading, SurfaceKind::kCoreVideoPixelBuffer,
                               kNv12Layout, true),
            SurfacePath::kMapped);
  EXPECT_EQ(ResolveSurfacePath(uploading, SurfaceKind::kCoreVideoPixelBuffer,
                               kNv12Layout, false),
            SurfacePath::kUnsupported);
  EXPECT_EQ(ResolveSurfacePath(uploading, SurfaceKind::kDrmPrime,
                               SurfaceLayout{.format = PixelFormat::kP010,
                                             .size = kNv12Layout.size},
                               true),
            SurfacePath::kUnsupported);
}

TEST(SurfacePathTest, OffersHardwareByDefaultOnlyWithoutACopy) {
  struct Row {
    HardwarePreference preference;
    SurfacePath path;
    bool allowed;
  };
  const std::array<Row, 9> rows = {{
      {.preference = HardwarePreference::kAuto,
       .path = SurfacePath::kImported,
       .allowed = true},
      {.preference = HardwarePreference::kAuto,
       .path = SurfacePath::kMapped,
       .allowed = false},
      {.preference = HardwarePreference::kAuto,
       .path = SurfacePath::kUnsupported,
       .allowed = false},
      {.preference = HardwarePreference::kAlways,
       .path = SurfacePath::kImported,
       .allowed = true},
      {.preference = HardwarePreference::kAlways,
       .path = SurfacePath::kMapped,
       .allowed = true},
      {.preference = HardwarePreference::kAlways,
       .path = SurfacePath::kUnsupported,
       .allowed = false},
      {.preference = HardwarePreference::kNever,
       .path = SurfacePath::kImported,
       .allowed = false},
      {.preference = HardwarePreference::kNever,
       .path = SurfacePath::kMapped,
       .allowed = false},
      {.preference = HardwarePreference::kNever,
       .path = SurfacePath::kUnsupported,
       .allowed = false},
  }};
  for (const Row& row : rows) {
    EXPECT_EQ(AllowsHardwareCandidate(row.preference, row.path), row.allowed)
        << SurfacePathName(row.path);
  }
  EXPECT_FALSE(
      AllowsHardwareCandidate(HardwarePreference::kAlways, SurfacePath::kCpu));
}

TEST(PrepareFrameTest, PassesCpuFramesThroughUntouched) {
  std::vector<uint8_t> pixels(64, 7);
  DecodedVideoFrame frame;
  frame.format = PixelFormat::kI420;
  frame.width = 8;
  frame.height = 8;
  frame.planes.at(0) = VideoPlane{.data = pixels.data(), .stride = 8};
  const absl::StatusOr<PresentableFrame> prepared =
      PrepareFrameForPresenter(frame, CapabilitiesWith({}, {}));
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  EXPECT_EQ(prepared->path, SurfacePath::kCpu);
  EXPECT_EQ(prepared->frame.planes.at(0).data, pixels.data());
  EXPECT_EQ(prepared->frame.format, PixelFormat::kI420);
}

TEST(PrepareFrameTest, LeavesImportableSurfacesOpaque) {
  auto log = std::make_shared<SurfaceLog>();
  auto surface = std::make_shared<FakeSurface>(
      SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true), log);
  const DecodedVideoFrame frame =
      MakeSurfaceFrame(surface, MediaTime::FromMilliseconds(40));
  const absl::StatusOr<PresentableFrame> prepared = PrepareFrameForPresenter(
      frame, CapabilitiesWith({SurfaceKind::kCoreVideoPixelBuffer},
                              {PixelFormat::kNv12}));
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  EXPECT_EQ(prepared->path, SurfacePath::kImported);
  EXPECT_EQ(prepared->frame.format, PixelFormat::kOpaque);
  EXPECT_EQ(prepared->frame.storage.get(), frame.storage.get());
  EXPECT_TRUE(log->Events().empty());
}

TEST(PrepareFrameTest, MapsASurfaceThePresenterCannotImport) {
  auto log = std::make_shared<SurfaceLog>();
  auto surface = std::make_shared<FakeSurface>(
      SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true), log);
  const uint8_t* const luma = surface->Luma();
  const uint8_t* const chroma = surface->Chroma();
  DecodedVideoFrame frame =
      MakeSurfaceFrame(std::move(surface), MediaTime::FromMilliseconds(40));
  frame.color.matrix = 9;
  absl::StatusOr<PresentableFrame> prepared = PrepareFrameForPresenter(
      frame,
      CapabilitiesWith({SurfaceKind::kTexturePlanes}, {PixelFormat::kNv12}));
  ASSERT_TRUE(prepared.ok()) << prepared.status();
  EXPECT_EQ(prepared->path, SurfacePath::kMapped);
  EXPECT_EQ(prepared->frame.format, PixelFormat::kNv12);
  EXPECT_EQ(prepared->frame.width, 16);
  EXPECT_EQ(prepared->frame.height, 8);
  EXPECT_EQ(prepared->frame.planes.at(0).data, luma);
  EXPECT_EQ(prepared->frame.planes.at(0).stride, 16);
  EXPECT_EQ(prepared->frame.planes.at(1).data, chroma);
  EXPECT_EQ(prepared->frame.planes.at(2).data, nullptr);
  EXPECT_EQ(prepared->frame.presentation_time, MediaTime::FromMilliseconds(40));
  EXPECT_EQ(prepared->frame.color.matrix, 9);
  frame = DecodedVideoFrame();
  EXPECT_EQ(log->Events(), (std::vector<SurfaceEvent>{SurfaceEvent::kMapped}));
  prepared = absl::CancelledError("released");
  EXPECT_EQ(log->Events(), (std::vector<SurfaceEvent>{
                               SurfaceEvent::kMapped, SurfaceEvent::kUnmapped,
                               SurfaceEvent::kReleased}));
}

TEST(PrepareFrameTest, RefusesWhatCanBeNeitherImportedNorMapped) {
  auto log = std::make_shared<SurfaceLog>();
  const PresenterCapabilities capabilities =
      CapabilitiesWith({SurfaceKind::kTexturePlanes}, {PixelFormat::kNv12});
  const DecodedVideoFrame unmappable =
      MakeSurfaceFrame(std::make_shared<FakeSurface>(
                           SurfaceOptions(SurfaceKind::kDrmPrime, false), log),
                       MediaTime::FromMilliseconds(0));
  EXPECT_EQ(PrepareFrameForPresenter(unmappable, capabilities).status().code(),
            absl::StatusCode::kUnimplemented);
  DecodedVideoFrame empty;
  empty.format = PixelFormat::kOpaque;
  EXPECT_EQ(PrepareFrameForPresenter(empty, capabilities).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(log->Count(SurfaceEvent::kMapped), 0U);
}

TEST(PrepareFrameTest, ReportsAMappingThatFailsOrContradictsTheLayout) {
  auto log = std::make_shared<SurfaceLog>();
  const PresenterCapabilities capabilities =
      CapabilitiesWith({}, {PixelFormat::kNv12});
  FakeSurfaceOptions failing =
      SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true);
  failing.map_fails = true;
  EXPECT_EQ(PrepareFrameForPresenter(
                MakeSurfaceFrame(std::make_shared<FakeSurface>(failing, log),
                                 MediaTime::FromMilliseconds(0)),
                capabilities)
                .status()
                .code(),
            absl::StatusCode::kResourceExhausted);
  FakeSurfaceOptions contradicting =
      SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true);
  contradicting.mapping_contradicts_layout = true;
  EXPECT_EQ(
      PrepareFrameForPresenter(
          MakeSurfaceFrame(std::make_shared<FakeSurface>(contradicting, log),
                           MediaTime::FromMilliseconds(0)),
          capabilities)
          .status()
          .code(),
      absl::StatusCode::kInternal);
  EXPECT_EQ(log->Count(SurfaceEvent::kMapped), 1U);
  EXPECT_EQ(log->Count(SurfaceEvent::kUnmapped), 1U);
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
  [[nodiscard]] size_t Remaining() const { return frames_.size(); }

 private:
  std::vector<DecodedVideoFrame> frames_;
};

TEST(DesktopVideoSinkSurfaceTest, UploadsAMappedSurfaceAndCountsThePath) {
  auto log = std::make_shared<SurfaceLog>();
  auto presenter = std::make_shared<ModelPresenter>();
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  auto surface = std::make_shared<FakeSurface>(
      SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true), log);
  const uint8_t* const luma = surface->Luma();
  frames->Push(
      MakeSurfaceFrame(std::move(surface), MediaTime::FromMilliseconds(40)));
  ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(40)).ok());
  ASSERT_TRUE(presenter->LastFrame().has_value());
  EXPECT_EQ(presenter->LastFrame()->format, PixelFormat::kNv12);
  EXPECT_EQ(presenter->LastFrame()->planes.at(0).data, luma);
  EXPECT_EQ(sink.SurfacePaths().mapped_frames, 1U);
  EXPECT_EQ(sink.SurfacePaths().imported_frames, 0U);
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 1U);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 0U);
  EXPECT_EQ(log->Count(SurfaceEvent::kUnmapped), 0U);
  presenter->ForgetLastFrame();
  EXPECT_EQ(log->Events(), (std::vector<SurfaceEvent>{
                               SurfaceEvent::kMapped, SurfaceEvent::kUnmapped,
                               SurfaceEvent::kReleased}));
}

TEST(DesktopVideoSinkSurfaceTest, HandsAnImportableSurfaceOverUnmapped) {
  auto log = std::make_shared<SurfaceLog>();
  auto presenter = std::make_shared<ModelPresenter>(ModelPresenterOptions{
      .drive = RefreshDrive::kBlockingPresent,
      .platform_timing = false,
      .imported_surface_kinds = {SurfaceKind::kCoreVideoPixelBuffer},
      .cpu_formats = {PixelFormat::kNv12}});
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  frames->Push(MakeSurfaceFrame(
      std::make_shared<FakeSurface>(
          SurfaceOptions(SurfaceKind::kCoreVideoPixelBuffer, true), log),
      MediaTime::FromMilliseconds(0)));
  ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(0)).ok());
  ASSERT_TRUE(presenter->LastFrame().has_value());
  EXPECT_EQ(presenter->LastFrame()->format, PixelFormat::kOpaque);
  EXPECT_EQ(sink.SurfacePaths().imported_frames, 1U);
  EXPECT_EQ(sink.SurfacePaths().mapped_frames, 0U);
  EXPECT_TRUE(log->Events().empty());
}

TEST(DesktopVideoSinkSurfaceTest, RefusedSurfaceRepeatsTheRefreshAndIsADrop) {
  auto log = std::make_shared<SurfaceLog>();
  auto presenter = std::make_shared<ModelPresenter>();
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  frames->Push(
      MakeSurfaceFrame(std::make_shared<FakeSurface>(
                           SurfaceOptions(SurfaceKind::kDrmPrime, false), log),
                       MediaTime::FromMilliseconds(0)));
  EXPECT_EQ(sink.RunFrame(MediaTime::FromMilliseconds(0)).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(sink.SurfacePaths().refused_frames, 1U);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 1U);
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 0U);
  EXPECT_EQ(presenter->Stats().repeated_refreshes, 1U);
  EXPECT_EQ(log->Events(),
            (std::vector<SurfaceEvent>{SurfaceEvent::kReleased}));
  ASSERT_TRUE(sink.RunFrame(MediaTime::FromMilliseconds(40)).ok());
  EXPECT_EQ(presenter->Stats().repeated_refreshes, 2U);
}

TEST(DesktopVideoSinkSurfaceTest, ADisplayLinkSinkTakesNoFrameOutsideARefresh) {
  auto presenter = std::make_shared<ModelPresenter>(ModelPresenterOptions{
      .drive = RefreshDrive::kDisplayLink,
      .platform_timing = true,
      .imported_surface_kinds = {SurfaceKind::kTexturePlanes},
      .cpu_formats = {PixelFormat::kI420}});
  DesktopVideoSink sink(presenter);
  auto frames = std::make_shared<QueuedFrames>();
  ASSERT_TRUE(sink.Start(frames).ok());
  frames->Push(
      conformance::MakeUniformI420Frame(MediaTime::FromMilliseconds(0)));
  EXPECT_EQ(sink.RunFrame(MediaTime::FromMilliseconds(0)).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(sink.PlaybackQuality().dropped_frames, 0U);
  EXPECT_EQ(frames->Remaining(), 1U);
  EXPECT_TRUE(presenter
                  ->RunRefresh([&] {
                    return sink.RunFrame(MediaTime::FromMilliseconds(0));
                  })
                  .ok());
  EXPECT_EQ(sink.PlaybackQuality().presented_frames, 1U);
  EXPECT_EQ(frames->Remaining(), 0U);
}

TEST(PresentFeedbackQueueTest, DeliversInSubmissionOrder) {
  PresentFeedbackQueue queue;
  ASSERT_TRUE(queue.Submitted(1).ok());
  ASSERT_TRUE(queue.Submitted(2).ok());
  ASSERT_TRUE(queue.Submitted(3).ok());
  queue.Presented(2, 2000);
  queue.Presented(3, 3000);
  EXPECT_TRUE(queue.TakeReady().empty());
  EXPECT_EQ(queue.Pending(), 3U);
  queue.Presented(1, 1000);
  const std::vector<PresentFeedback> ready = queue.TakeReady();
  ASSERT_EQ(ready.size(), 3U);
  EXPECT_EQ(ready[0].refresh_sequence, 1U);
  EXPECT_EQ(ready[0].actual_present_ticks_ns, 1000);
  EXPECT_EQ(ready[1].refresh_sequence, 2U);
  EXPECT_EQ(ready[2].refresh_sequence, 3U);
  EXPECT_EQ(queue.Pending(), 0U);
  EXPECT_TRUE(queue.TakeReady().empty());
  EXPECT_EQ(queue.Counters().delivered, 3U);
}

TEST(PresentFeedbackQueueTest, SkipsRefreshesThatNeverReachedTheDisplay) {
  PresentFeedbackQueue queue;
  ASSERT_TRUE(queue.Submitted(10).ok());
  ASSERT_TRUE(queue.Submitted(11).ok());
  ASSERT_TRUE(queue.Submitted(12).ok());
  queue.Discarded(10);
  queue.Presented(11, 0);
  queue.Presented(12, 5000);
  const std::vector<PresentFeedback> ready = queue.TakeReady();
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].refresh_sequence, 12U);
  const PresentFeedbackCounters counters = queue.Counters();
  EXPECT_EQ(counters.delivered, 1U);
  EXPECT_EQ(counters.discarded, 2U);
  EXPECT_EQ(counters.abandoned, 0U);
}

TEST(PresentFeedbackQueueTest, AbandonsTheOldestWhenFeedbackNeverArrives) {
  PresentFeedbackQueue queue(2);
  ASSERT_TRUE(queue.Submitted(1).ok());
  ASSERT_TRUE(queue.Submitted(2).ok());
  ASSERT_TRUE(queue.Submitted(3).ok());
  queue.Presented(1, 1000);
  queue.Presented(2, 2000);
  queue.Presented(3, 3000);
  const std::vector<PresentFeedback> ready = queue.TakeReady();
  ASSERT_EQ(ready.size(), 2U);
  EXPECT_EQ(ready[0].refresh_sequence, 2U);
  EXPECT_EQ(ready[1].refresh_sequence, 3U);
  const PresentFeedbackCounters counters = queue.Counters();
  EXPECT_EQ(counters.abandoned, 1U);
  EXPECT_EQ(counters.unmatched, 1U);
  EXPECT_EQ(counters.delivered + counters.discarded + counters.abandoned +
                queue.Pending(),
            3U);
}

TEST(PresentFeedbackQueueTest, RejectsSequencesThatDoNotIncrease) {
  PresentFeedbackQueue queue;
  ASSERT_TRUE(queue.Submitted(5).ok());
  EXPECT_EQ(queue.Submitted(5).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(queue.Submitted(4).code(), absl::StatusCode::kInvalidArgument);
  queue.Presented(5, 100);
  queue.Presented(5, 200);
  queue.Presented(99, 300);
  const std::vector<PresentFeedback> ready = queue.TakeReady();
  ASSERT_EQ(ready.size(), 1U);
  EXPECT_EQ(ready[0].actual_present_ticks_ns, 100);
  EXPECT_EQ(queue.Counters().unmatched, 2U);
}

TEST(PresentFeedbackQueueTest, AcceptsCompletionsFromAnotherThread) {
  PresentFeedbackQueue queue(64);
  for (uint64_t sequence = 1; sequence <= 32; ++sequence) {
    ASSERT_TRUE(queue.Submitted(sequence).ok());
  }
  std::thread odd([&queue] {
    for (uint64_t sequence = 1; sequence <= 32; sequence += 2) {
      queue.Presented(sequence, static_cast<int64_t>(sequence) * 1000);
    }
  });
  std::thread even([&queue] {
    for (uint64_t sequence = 32; sequence >= 2; sequence -= 2) {
      queue.Presented(sequence, static_cast<int64_t>(sequence) * 1000);
    }
  });
  odd.join();
  even.join();
  const std::vector<PresentFeedback> ready = queue.TakeReady();
  ASSERT_EQ(ready.size(), 32U);
  for (size_t index = 0; index < ready.size(); ++index) {
    EXPECT_EQ(ready[index].refresh_sequence, index + 1);
  }
}

TEST(HostTimeBridgeTest, MovesHostTimesOntoThePortClock) {
  const HostTimeBridge bridge{.host_ns_at_sample = 5'000'000'000,
                              .ticks_ns_at_sample = 120'000};
  EXPECT_EQ(bridge.ToTicks(5'000'000'000), 120'000);
  EXPECT_EQ(bridge.ToTicks(5'016'666'667), 16'786'667);
  EXPECT_EQ(bridge.ToTicks(4'999'999'000), 119'000);
}

struct OverlayFixture {
  std::vector<OverlayVertex> vertices = std::vector<OverlayVertex>(12);
  std::vector<OverlayBatch> batches = {
      OverlayBatch{.scissor = {.x = 0, .y = 0, .width = 64, .height = 32},
                   .first_vertex = 0,
                   .vertex_count = 6,
                   .image = kNoOverlayImage},
      OverlayBatch{.scissor = {.x = 8, .y = 8, .width = 56, .height = 24},
                   .first_vertex = 6,
                   .vertex_count = 6,
                   .image = kNoOverlayImage}};
  std::vector<uint8_t> coverage = std::vector<uint8_t>(12, 255);
  std::vector<OverlayAtlasUpdate> updates = {
      OverlayAtlasUpdate{.atlas = OverlayAtlas::kGlyphs,
                         .atlas_size = {.width = 256, .height = 256},
                         .region = {.x = 4, .y = 250, .width = 6, .height = 2},
                         .coverage = {}}};
  OverlayTargetInfo target{.pixels = {.width = 64, .height = 32},
                           .pixel_density = 2.0F};

  [[nodiscard]] OverlayFrame Frame() {
    updates.front().coverage = coverage;
    return OverlayFrame{.vertices = vertices,
                        .batches = batches,
                        .atlas_updates = updates,
                        .image_updates = {},
                        .released_images = {},
                        .glass = {}};
  }
};

TEST(OverlayFrameTest, AcceptsBatchesAndAtlasUpdatesInsideTheirBounds) {
  OverlayFixture fixture;
  EXPECT_TRUE(ValidateOverlayFrame(fixture.Frame(), fixture.target).ok());
  EXPECT_TRUE(ValidateOverlayFrame(OverlayFrame{}, fixture.target).ok());
}

TEST(OverlayFrameTest, ValidatesImageUpdatesAndReleases) {
  OverlayFixture fixture;
  const std::vector<uint8_t> pixels(static_cast<size_t>(2) * 3 * 4, 255);
  const auto validate = [&fixture](std::vector<OverlayImageUpdate> images,
                                   std::vector<uint64_t> released) {
    OverlayFrame frame = fixture.Frame();
    frame.image_updates = images;
    frame.released_images = released;
    return ValidateOverlayFrame(frame, fixture.target);
  };
  EXPECT_TRUE(
      validate({OverlayImageUpdate{
                   .id = 5, .size = {.width = 2, .height = 3}, .rgba = pixels}},
               {9})
          .ok());
  EXPECT_FALSE(validate({OverlayImageUpdate{.id = kNoOverlayImage,
                                            .size = {.width = 2, .height = 3},
                                            .rgba = pixels}},
                        {})
                   .ok());
  EXPECT_FALSE(
      validate({OverlayImageUpdate{
                   .id = 5, .size = {.width = 3, .height = 3}, .rgba = pixels}},
               {})
          .ok());
  EXPECT_FALSE(
      validate({OverlayImageUpdate{
                   .id = 5, .size = {.width = 0, .height = 3}, .rgba = {}}},
               {})
          .ok());
  EXPECT_FALSE(validate({OverlayImageUpdate{
                            .id = 5,
                            .size = {.width = kMaxOverlayImageDimension + 1,
                                     .height = 1},
                            .rgba = pixels}},
                        {})
                   .ok());
  EXPECT_FALSE(validate({}, {kNoOverlayImage}).ok());
}

TEST(OverlayFrameTest, RejectsGeometryABackendCouldNotDrawSafely) {
  const auto code = [](OverlayFixture& fixture) {
    return ValidateOverlayFrame(fixture.Frame(), fixture.target).code();
  };
  {
    OverlayFixture fixture;
    fixture.batches[1].vertex_count = 9;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.batches[1].vertex_count = 4;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.batches[1].first_vertex = 3;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.batches[0].vertex_count = 0;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.batches[1].scissor.width = 57;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.batches[0].scissor.x = -1;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.vertices[5].y = std::numeric_limits<float>::quiet_NaN();
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.updates[0].region.height = 7;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.coverage.pop_back();
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.updates[0].atlas_size = PixelSize{.width = 0, .height = 256};
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
  {
    OverlayFixture fixture;
    fixture.target.pixels.height = 0;
    EXPECT_EQ(code(fixture), absl::StatusCode::kInvalidArgument);
  }
}

PresenterEnvironment Environment(DesktopPlatform platform, bool has_window,
                                 bool native_available) {
  return PresenterEnvironment{
      .platform = platform,
      .has_window = has_window,
      .native_available = native_available,
      .native_unavailable_reason =
          native_available ? "" : "macOS 13 has no CAMetalDisplayLink"};
}

TEST(PresenterSelectionTest, UsesMetalForWindowsOnMacosWhenItIsAvailable) {
  const PresenterChoice choice =
      SelectPresenterBackend(PresenterPreference::kAuto,
                             Environment(DesktopPlatform::kMacos, true, true));
  EXPECT_EQ(choice.backend, PresenterBackend::kMetal);
  EXPECT_TRUE(choice.preference_honoured);
  EXPECT_FALSE(choice.reason.empty());
  EXPECT_EQ(PresenterBackendName(choice.backend), "metal");
}

TEST(PresenterSelectionTest, KeepsSdlGpuWhereNoNativePresenterApplies) {
  const PresenterChoice old_macos =
      SelectPresenterBackend(PresenterPreference::kAuto,
                             Environment(DesktopPlatform::kMacos, true, false));
  EXPECT_EQ(old_macos.backend, PresenterBackend::kSdlGpu);
  EXPECT_TRUE(old_macos.preference_honoured);
  EXPECT_EQ(old_macos.reason, "macOS 13 has no CAMetalDisplayLink");
  const PresenterChoice offscreen =
      SelectPresenterBackend(PresenterPreference::kAuto,
                             Environment(DesktopPlatform::kMacos, false, true));
  EXPECT_EQ(offscreen.backend, PresenterBackend::kSdlGpu);
  for (const DesktopPlatform platform :
       {DesktopPlatform::kLinux, DesktopPlatform::kWindows}) {
    const PresenterChoice choice = SelectPresenterBackend(
        PresenterPreference::kAuto, Environment(platform, true, true));
    EXPECT_EQ(choice.backend, PresenterBackend::kSdlGpu);
    EXPECT_TRUE(choice.preference_honoured);
    EXPECT_FALSE(choice.reason.empty());
  }
}

TEST(PresenterSelectionTest, ReportsAPreferenceItCannotHonour) {
  const PresenterChoice forced =
      SelectPresenterBackend(PresenterPreference::kSdlGpu,
                             Environment(DesktopPlatform::kMacos, true, true));
  EXPECT_EQ(forced.backend, PresenterBackend::kSdlGpu);
  EXPECT_TRUE(forced.preference_honoured);
  const PresenterChoice native_offscreen =
      SelectPresenterBackend(PresenterPreference::kNative,
                             Environment(DesktopPlatform::kMacos, false, true));
  EXPECT_EQ(native_offscreen.backend, PresenterBackend::kMetal);
  EXPECT_TRUE(native_offscreen.preference_honoured);
  const PresenterChoice unavailable =
      SelectPresenterBackend(PresenterPreference::kNative,
                             Environment(DesktopPlatform::kMacos, true, false));
  EXPECT_EQ(unavailable.backend, PresenterBackend::kSdlGpu);
  EXPECT_FALSE(unavailable.preference_honoured);
  const PresenterChoice linux_native =
      SelectPresenterBackend(PresenterPreference::kNative,
                             Environment(DesktopPlatform::kLinux, true, true));
  EXPECT_EQ(linux_native.backend, PresenterBackend::kSdlGpu);
  EXPECT_FALSE(linux_native.preference_honoured);
  EXPECT_EQ(PresenterBackendName(linux_native.backend), "sdl_gpu");
}

class ModelHarness final : public conformance::PresenterHarness {
 public:
  explicit ModelHarness(ModelPresenterOptions options)
      : drive_(options.drive), presenter_(std::move(options)) {}

  Presenter& GetPresenter() override { return presenter_; }

  absl::Status Refresh(const PresentRequest& request) override {
    if (drive_ == RefreshDrive::kBlockingPresent) {
      return presenter_.Present(request);
    }
    const std::optional<int64_t> late_deadline =
        presenter_.LastSequence() == 1 ? std::optional{presenter_.LastTicks()}
                                       : std::nullopt;
    return presenter_.RunRefresh(
        [this, &request] { return presenter_.Present(request); },
        late_deadline);
  }

  void SettleFeedback() override {
    const uint64_t last = presenter_.LastSequence();
    const int64_t base = presenter_.LastTicks();
    std::thread display([this, last, base] {
      for (uint64_t sequence = settled_ + 1; sequence <= last; ++sequence) {
        presenter_.CompleteFeedback(sequence,
                                    base + static_cast<int64_t>(sequence));
      }
    });
    display.join();
    settled_ = last;
    presenter_.DeliverFeedback();
    presenter_.ForgetLastFrame();
  }

  DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) override {
    auto pixels = std::make_shared<const std::vector<uint8_t>>(96, 0x40);
    DecodedVideoFrame frame;
    frame.presentation_time = presentation_time;
    frame.width = 8;
    frame.height = 8;
    frame.format = PixelFormat::kI420;
    const std::span<const uint8_t> bytes(*pixels);
    frame.planes.at(0) = VideoPlane{.data = bytes.data(), .stride = 8};
    frame.planes.at(1) =
        VideoPlane{.data = bytes.subspan(64).data(), .stride = 4};
    frame.planes.at(2) =
        VideoPlane{.data = bytes.subspan(80).data(), .stride = 4};
    frame.storage = std::move(pixels);
    return frame;
  }

 private:
  RefreshDrive drive_;
  ModelPresenter presenter_;
  uint64_t settled_ = 0;
};

conformance::PresenterCase ModelCase(std::string name, RefreshDrive drive,
                                     bool platform_timing) {
  return conformance::PresenterCase{
      .name = std::move(name),
      .make = [drive, platform_timing]()
          -> std::unique_ptr<conformance::PresenterHarness> {
        return std::make_unique<ModelHarness>(ModelPresenterOptions{
            .drive = drive,
            .platform_timing = platform_timing,
            .imported_surface_kinds = {SurfaceKind::kTexturePlanes},
            .cpu_formats = {PixelFormat::kI420, PixelFormat::kNv12}});
      }};
}

}
}

namespace penumbra::desktop::conformance {
namespace {

INSTANTIATE_TEST_SUITE_P(
    Model, PresenterConformanceTest,
    ::testing::Values(
        test::ModelCase("Blocking", RefreshDrive::kBlockingPresent, false),
        test::ModelCase("DisplayLink", RefreshDrive::kDisplayLink, true)),
    PresenterCaseName);

}
}
