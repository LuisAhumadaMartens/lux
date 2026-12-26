#include "presenter_conformance.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fake_surface.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"

namespace penumbra::desktop::conformance {

DecodedVideoFrame MakeUniformI420Frame(MediaTime presentation_time) {
  constexpr int32_t kSide = 16;
  constexpr size_t kLumaBytes = 256;
  constexpr size_t kChromaBytes = 64;
  auto pixels = std::make_shared<const std::vector<uint8_t>>(
      kLumaBytes + (2 * kChromaBytes), 0x80);
  DecodedVideoFrame frame;
  frame.presentation_time = presentation_time;
  frame.width = kSide;
  frame.height = kSide;
  frame.format = PixelFormat::kI420;
  const std::span<const uint8_t> bytes(*pixels);
  frame.planes.at(0) = VideoPlane{.data = bytes.data(), .stride = kSide};
  frame.planes.at(1) =
      VideoPlane{.data = bytes.subspan(kLumaBytes).data(), .stride = kSide / 2};
  frame.planes.at(2) =
      VideoPlane{.data = bytes.subspan(kLumaBytes + kChromaBytes).data(),
                 .stride = kSide / 2};
  frame.storage = std::move(pixels);
  return frame;
}

void PresenterConformanceTest::SetUp() {
  harness_ = GetParam().make();
  if (harness_ == nullptr) {
    GTEST_SKIP() << "The " << GetParam().name << " presenter is unavailable";
  }
}

std::string PresenterCaseName(
    const ::testing::TestParamInfo<PresenterCase>& info) {
  return info.param.name;
}

namespace {

class Recorder final : public PresenterObserver {
 public:
  void OnRefreshRateChanged(const RefreshRate& rate) override {
    static_cast<void>(rate);
    threads.push_back(std::this_thread::get_id());
  }
  void OnPresented(const PresentRecord& record) override {
    records.push_back(record);
    threads.push_back(std::this_thread::get_id());
  }
  void OnRefreshDue(const RefreshDeadline& deadline) override {
    deadlines.push_back(deadline);
    threads.push_back(std::this_thread::get_id());
  }
  void OnPresentFeedback(const PresentFeedback& value) override {
    feedback.push_back(value);
    threads.push_back(std::this_thread::get_id());
  }

  std::vector<PresentRecord> records;
  std::vector<RefreshDeadline> deadlines;
  std::vector<PresentFeedback> feedback;
  std::vector<std::thread::id> threads;
};

class CountingOverlay final : public OverlaySource {
 public:
  explicit CountingOverlay(bool valid) {
    for (uint32_t index = 0; index < kTriangleVertices; ++index) {
      vertices_.push_back(OverlayVertex{});
    }
    batches_.push_back(OverlayBatch{
        .scissor = PixelRect{.x = 0, .y = 0, .width = 1, .height = 1},
        .first_vertex = 0,
        .vertex_count = valid ? kTriangleVertices : kTriangleVertices * 2,
        .image = kNoOverlayImage});
    coverage_.assign(static_cast<std::size_t>(kAtlasSide) * kAtlasSide, 0xFF);
    for (const OverlayAtlas atlas :
         {OverlayAtlas::kGlyphs, OverlayAtlas::kIcons}) {
      updates_.push_back(OverlayAtlasUpdate{
          .atlas = atlas,
          .atlas_size = PixelSize{.width = kAtlasSide, .height = kAtlasSide},
          .region =
              PixelRect{
                  .x = 0, .y = 0, .width = kAtlasSide, .height = kAtlasSide},
          .coverage = coverage_});
    }
  }

  absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) override {
    ++calls;
    last_target = target;
    if (calls > 1) {
      updates_.clear();
    }
    return OverlayFrame{.vertices = vertices_,
                        .batches = batches_,
                        .atlas_updates = updates_,
                        .image_updates = {},
                        .released_images = {},
                        .glass = {}};
  }

  int calls = 0;
  OverlayTargetInfo last_target;

 private:
  static constexpr uint32_t kTriangleVertices = 3;
  static constexpr int32_t kAtlasSide = 4;

  std::vector<OverlayVertex> vertices_;
  std::vector<OverlayBatch> batches_;
  std::vector<uint8_t> coverage_;
  std::vector<OverlayAtlasUpdate> updates_;
};

class ImageOverlay final : public OverlaySource {
 public:
  enum class Step { kUpload, kReuse, kRelease };

  ImageOverlay() {
    for (uint32_t index = 0; index < kTriangleVertices; ++index) {
      OverlayVertex vertex;
      vertex.kind = 3.0F;
      vertex.alpha = 1.0F;
      vertices_.push_back(vertex);
    }
    pixels_.assign(static_cast<std::size_t>(kSide) * kSide * 4, 0x80);
    coverage_.assign(static_cast<std::size_t>(kAtlasSide) * kAtlasSide, 0xFF);
  }

  absl::StatusOr<OverlayFrame> BuildOverlay(
      const OverlayTargetInfo& target) override {
    static_cast<void>(target);
    batches_.clear();
    uploads_.clear();
    released_.clear();
    atlases_.clear();
    if (step == Step::kUpload) {
      for (const OverlayAtlas atlas :
           {OverlayAtlas::kGlyphs, OverlayAtlas::kIcons}) {
        atlases_.push_back(OverlayAtlasUpdate{
            .atlas = atlas,
            .atlas_size = PixelSize{.width = kAtlasSide, .height = kAtlasSide},
            .region =
                PixelRect{
                    .x = 0, .y = 0, .width = kAtlasSide, .height = kAtlasSide},
            .coverage = coverage_});
      }
      uploads_.push_back(
          OverlayImageUpdate{.id = kImageId,
                             .size = PixelSize{.width = kSide, .height = kSide},
                             .rgba = pixels_});
    } else if (step == Step::kRelease) {
      released_.push_back(kImageId);
    }
    if (step != Step::kRelease) {
      batches_.push_back(OverlayBatch{
          .scissor = PixelRect{.x = 0, .y = 0, .width = 1, .height = 1},
          .first_vertex = 0,
          .vertex_count = kTriangleVertices,
          .image = kImageId});
    }
    return OverlayFrame{.vertices = vertices_,
                        .batches = batches_,
                        .atlas_updates = atlases_,
                        .image_updates = uploads_,
                        .released_images = released_,
                        .glass = {}};
  }

  Step step = Step::kUpload;

 private:
  static constexpr uint32_t kTriangleVertices = 3;
  static constexpr int32_t kSide = 2;
  static constexpr int32_t kAtlasSide = 4;
  static constexpr uint64_t kImageId = 7;

  std::vector<OverlayVertex> vertices_;
  std::vector<OverlayBatch> batches_;
  std::vector<OverlayImageUpdate> uploads_;
  std::vector<OverlayAtlasUpdate> atlases_;
  std::vector<uint64_t> released_;
  std::vector<uint8_t> pixels_;
  std::vector<uint8_t> coverage_;
};

PresentRequest RequestFor(const DecodedVideoFrame& frame) {
  PresentRequest request;
  request.frame = &frame;
  return request;
}

TEST_P(PresenterConformanceTest, SequencesAdvanceByOnePerPresentedRefresh) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(40));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_EQ(recorder->records.size(), 3U);
  EXPECT_EQ(recorder->records[1].refresh_sequence,
            recorder->records[0].refresh_sequence + 1);
  EXPECT_EQ(recorder->records[2].refresh_sequence,
            recorder->records[1].refresh_sequence + 1);
  EXPECT_TRUE(recorder->records[0].new_frame);
  EXPECT_EQ(recorder->records[0].media_time, MediaTime::FromMilliseconds(40));
  EXPECT_FALSE(recorder->records[1].new_frame);
  EXPECT_EQ(recorder->records[1].media_time, MediaTime::Unknown());
  EXPECT_LE(recorder->records[0].acquire_ticks_ns,
            recorder->records[0].submit_ticks_ns);
  EXPECT_LE(recorder->records[0].submit_ticks_ns,
            recorder->records[1].submit_ticks_ns);
}

TEST_P(PresenterConformanceTest, CountsEveryRefreshAsNewOrRepeated) {
  const DecodedVideoFrame first =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  const DecodedVideoFrame second =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(40));
  ASSERT_TRUE(harness_->Refresh(RequestFor(first)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_TRUE(harness_->Refresh(RequestFor(second)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  const PresenterStats stats = harness_->GetPresenter().Stats();
  EXPECT_EQ(stats.presented_frames, 2U);
  EXPECT_EQ(stats.repeated_refreshes, 3U);
  EXPECT_EQ(stats.submitted_refreshes, 5U);
  EXPECT_EQ(stats.dropped_frames, 0U);
  EXPECT_EQ(stats.last_presented_media_time, MediaTime::FromMilliseconds(40));
}

TEST_P(PresenterConformanceTest, RefusedSurfaceCountsOneDropAndNoRefresh) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const DecodedVideoFrame shown =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(shown)).ok());
  auto log = std::make_shared<test::SurfaceLog>();
  const DecodedVideoFrame foreign = test::MakeSurfaceFrame(
      std::make_shared<test::FakeSurface>(
          test::FakeSurfaceOptions{.kind = SurfaceKind::kDrmPrime,
                                   .format = PixelFormat::kNv12,
                                   .size = {.width = 16, .height = 8},
                                   .mappable = false,
                                   .map_fails = false,
                                   .mapping_contradicts_layout = false},
          log),
      MediaTime::FromMilliseconds(40));
  const std::vector<SurfaceKind> imported =
      harness_->GetPresenter().Capabilities().imported_surface_kinds;
  ASSERT_EQ(std::ranges::find(imported, SurfaceKind::kDrmPrime),
            imported.end());
  EXPECT_EQ(harness_->Refresh(RequestFor(foreign)).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(recorder->records.size(), 1U);
  PresenterStats stats = harness_->GetPresenter().Stats();
  EXPECT_EQ(stats.dropped_frames, 1U);
  EXPECT_EQ(stats.presented_frames, 1U);
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_EQ(recorder->records.size(), 2U);
  EXPECT_FALSE(recorder->records[1].new_frame);
  EXPECT_EQ(recorder->records[1].refresh_sequence,
            recorder->records[0].refresh_sequence + 1);
  stats = harness_->GetPresenter().Stats();
  EXPECT_EQ(stats.repeated_refreshes, 1U);
  EXPECT_EQ(stats.last_presented_media_time, MediaTime::FromMilliseconds(0));
}

TEST_P(PresenterConformanceTest, CapabilitiesStayStableWhilePresenting) {
  const PresenterCapabilities before = harness_->GetPresenter().Capabilities();
  EXPECT_FALSE(before.backend.empty());
  EXPECT_FALSE(before.cpu_formats.empty());
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  const PresenterCapabilities after = harness_->GetPresenter().Capabilities();
  EXPECT_EQ(after.backend, before.backend);
  EXPECT_EQ(after.offscreen, before.offscreen);
  EXPECT_EQ(after.refresh_drive, before.refresh_drive);
  EXPECT_EQ(after.imported_surface_kinds, before.imported_surface_kinds);
  EXPECT_EQ(after.cpu_formats, before.cpu_formats);
  EXPECT_EQ(after.present_timing, before.present_timing);
}

TEST_P(PresenterConformanceTest, TimingMatchesTheDeclaredSupport) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const PresenterCapabilities capabilities =
      harness_->GetPresenter().Capabilities();
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  for (int refresh = 0; refresh < 4; ++refresh) {
    ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  }
  harness_->SettleFeedback();
  ASSERT_EQ(recorder->records.size(), 5U);
  if (capabilities.present_timing == PresentTimingSupport::kNone) {
    EXPECT_FALSE(capabilities.present_timing_fallback_reason.empty());
    EXPECT_TRUE(recorder->feedback.empty());
    for (const PresentRecord& record : recorder->records) {
      EXPECT_FALSE(record.deadline_ticks_ns.has_value());
    }
    return;
  }
  EXPECT_TRUE(capabilities.present_timing_fallback_reason.empty());
  for (const PresentRecord& record : recorder->records) {
    EXPECT_TRUE(record.deadline_ticks_ns.has_value());
  }
  if (recorder->feedback.empty() && harness_->ExpectsNoPresentationTimes()) {
    GTEST_SKIP() << "The display discarded every presented drawable without a "
                    "presentation time";
  }
  ASSERT_FALSE(recorder->feedback.empty());
  uint64_t previous_sequence = 0;
  int64_t previous_ticks = 0;
  for (const PresentFeedback& feedback : recorder->feedback) {
    EXPECT_GT(feedback.refresh_sequence, previous_sequence);
    EXPECT_GT(feedback.actual_present_ticks_ns, previous_ticks);
    EXPECT_LE(feedback.refresh_sequence,
              recorder->records.back().refresh_sequence);
    EXPECT_GE(feedback.refresh_sequence,
              recorder->records.front().refresh_sequence);
    previous_sequence = feedback.refresh_sequence;
    previous_ticks = feedback.actual_present_ticks_ns;
  }
}

TEST_P(PresenterConformanceTest, DisplayLinkDriveAnnouncesEveryRefresh) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const PresenterCapabilities capabilities =
      harness_->GetPresenter().Capabilities();
  harness_->GetPresenter().RequestRefresh(RefreshDemand::kContinuous);
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  if (capabilities.refresh_drive == RefreshDrive::kBlockingPresent) {
    EXPECT_TRUE(recorder->deadlines.empty());
    return;
  }
  ASSERT_EQ(recorder->deadlines.size(), 2U);
  ASSERT_EQ(recorder->records.size(), recorder->deadlines.size());
  for (size_t index = 0; index < recorder->records.size(); ++index) {
    const RefreshDeadline& deadline = recorder->deadlines[index];
    EXPECT_LE(deadline.deadline_ticks_ns, deadline.target_present_ticks_ns);
    EXPECT_EQ(recorder->records[index].deadline_ticks_ns,
              deadline.deadline_ticks_ns);
  }
  const PresenterStats before = harness_->GetPresenter().Stats();
  EXPECT_EQ(harness_->GetPresenter().Present(RequestFor(frame)).code(),
            absl::StatusCode::kFailedPrecondition);
  const PresenterStats after = harness_->GetPresenter().Stats();
  EXPECT_EQ(after.dropped_frames, before.dropped_frames + 1);
  EXPECT_EQ(after.submitted_refreshes, before.submitted_refreshes);
  EXPECT_EQ(recorder->records.size(), 2U);
}

TEST_P(PresenterConformanceTest, ReleasesAFrameOnceItIsReplaced) {
  std::weak_ptr<const void> first_storage;
  {
    const DecodedVideoFrame first =
        harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
    first_storage = first.storage;
    ASSERT_FALSE(first_storage.expired());
    ASSERT_TRUE(harness_->Refresh(RequestFor(first)).ok());
  }
  for (int64_t index = 1; index <= 3; ++index) {
    const DecodedVideoFrame next =
        harness_->MakeCpuFrame(MediaTime::FromMilliseconds(index * 40));
    ASSERT_TRUE(harness_->Refresh(RequestFor(next)).ok());
  }
  harness_->SettleFeedback();
  EXPECT_TRUE(first_storage.expired());
}

TEST_P(PresenterConformanceTest, ReleasesEveryFrameWhenDestroyed) {
  std::weak_ptr<const void> storage;
  {
    const DecodedVideoFrame frame =
        harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
    storage = frame.storage;
    ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  }
  harness_.reset();
  EXPECT_TRUE(storage.expired());
}

TEST_P(PresenterConformanceTest, AsksTheOverlaySourceOncePerPresentedRefresh) {
  auto overlay = std::make_shared<CountingOverlay>(true);
  harness_->GetPresenter().SetOverlaySource(overlay);
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  EXPECT_EQ(overlay->calls, 1);
  EXPECT_GT(overlay->last_target.pixels.width, 0);
  EXPECT_GT(overlay->last_target.pixels.height, 0);
  EXPECT_GT(overlay->last_target.pixel_density, 0.0F);
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  EXPECT_EQ(overlay->calls, 3);
  harness_->GetPresenter().SetOverlaySource(nullptr);
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  EXPECT_EQ(overlay->calls, 3);
}

TEST_P(PresenterConformanceTest, DrawsKeepsAndReleasesAnOverlayImage) {
  auto overlay = std::make_shared<ImageOverlay>();
  harness_->GetPresenter().SetOverlaySource(overlay);
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  overlay->step = ImageOverlay::Step::kReuse;
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  overlay->step = ImageOverlay::Step::kRelease;
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  harness_->GetPresenter().SetOverlaySource(nullptr);
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
}

TEST_P(PresenterConformanceTest, InvalidOverlayFailsThePresent) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const DecodedVideoFrame shown =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(shown)).ok());
  auto overlay = std::make_shared<CountingOverlay>(false);
  harness_->GetPresenter().SetOverlaySource(overlay);
  const DecodedVideoFrame next =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(40));
  EXPECT_EQ(harness_->Refresh(RequestFor(next)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(recorder->records.size(), 1U);
  EXPECT_EQ(harness_->GetPresenter().Stats().dropped_frames, 1U);
  EXPECT_EQ(harness_->Refresh(PresentRequest{}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(harness_->GetPresenter().Stats().dropped_frames, 1U);
  EXPECT_EQ(recorder->records.size(), 1U);
  harness_->GetPresenter().SetOverlaySource(nullptr);
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  EXPECT_EQ(recorder->records.size(), 2U);
}

TEST_P(PresenterConformanceTest, CallsTheObserverOnThePresentingThread) {
  auto recorder = std::make_shared<Recorder>();
  harness_->GetPresenter().SetObserver(recorder);
  const DecodedVideoFrame frame =
      harness_->MakeCpuFrame(MediaTime::FromMilliseconds(0));
  ASSERT_TRUE(harness_->Refresh(RequestFor(frame)).ok());
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  harness_->SettleFeedback();
  ASSERT_TRUE(harness_->Refresh(PresentRequest{}).ok());
  ASSERT_FALSE(recorder->threads.empty());
  for (const std::thread::id& thread : recorder->threads) {
    EXPECT_EQ(thread, std::this_thread::get_id());
  }
}

}

}
