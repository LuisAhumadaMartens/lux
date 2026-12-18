#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "penumbra/desktop/video/metal_presenter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/present_feedback.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "presenter_conformance.h"

namespace penumbra::desktop::conformance {
namespace {

constexpr double kNanosecondsPerMillisecond = 1e6;
constexpr uint64_t kLinkTimeoutNs = 2'000'000'000;
constexpr uint64_t kSteadyRunNs = 10'000'000'000;
constexpr uint64_t kQuietWindowNs = 1'000'000'000;
constexpr uint32_t kPumpMilliseconds = 4;
constexpr int kSettleRefreshes = 40;
constexpr double kMultipleToleranceNs = 1.0 * kNanosecondsPerMillisecond;

void PumpEvents() {
  SDL_Event event;
  static_cast<void>(SDL_WaitEventTimeout(&event, kPumpMilliseconds));
}

class DriveObserver final : public PresenterObserver {
 public:
  using Handler = std::function<void()>;

  void OnRefreshRateChanged(const RefreshRate& rate) override {
    static_cast<void>(rate);
  }
  void OnPresented(const PresentRecord& record) override {
    records.push_back(record);
  }
  void OnRefreshDue(const RefreshDeadline& deadline) override {
    deadlines.push_back(deadline);
    if (on_due) {
      on_due();
    }
  }
  void OnPresentFeedback(const PresentFeedback& value) override {
    feedback.push_back(value);
  }

  Handler on_due;
  std::vector<PresentRecord> records;
  std::vector<RefreshDeadline> deadlines;
  std::vector<PresentFeedback> feedback;
};

class WindowedMetal {
 public:
  static std::unique_ptr<WindowedMetal> Create() {
    auto windowed = std::unique_ptr<WindowedMetal>(new WindowedMetal());
    absl::StatusOr<std::unique_ptr<SdlVideoSession>> session =
        SdlVideoSession::Create(SessionMode::kWindowed);
    if (!session.ok()) {
      Unavailable(session.status());
      return nullptr;
    }
    windowed->session_ = *std::move(session);
    absl::StatusOr<std::unique_ptr<SdlWindow>> window =
        SdlWindow::Create(*windowed->session_, "Metal window test",
                          PixelSize{.width = 320, .height = 180});
    if (!window.ok()) {
      Unavailable(window.status());
      return nullptr;
    }
    windowed->window_ = *std::move(window);
    SDL_SetWindowAlwaysOnTop(windowed->window_->get(), true);
    SDL_RaiseWindow(windowed->window_->get());
    MetalPresenterOptions options;
    options.window = windowed->window_->get();
    absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
        MetalPresenter::Create(options);
    if (!presenter.ok()) {
      Unavailable(presenter.status());
      return nullptr;
    }
    windowed->presenter_ = *std::move(presenter);
    return windowed;
  }

  MetalPresenter& Presenter() { return *presenter_; }

  [[nodiscard]] bool Throttled() const {
    constexpr SDL_WindowFlags kHidden =
        SDL_WINDOW_OCCLUDED | SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED;
    return (SDL_GetWindowFlags(window_->get()) & kHidden) != 0;
  }

 private:
  WindowedMetal() = default;

  static void Unavailable(const absl::Status& status) {
    if (penumbra::desktop::testing::GpuRequired()) {
      ADD_FAILURE() << "A Metal window is required: " << status;
    }
  }

  std::unique_ptr<SdlVideoSession> session_;
  std::unique_ptr<SdlWindow> window_;
  std::unique_ptr<MetalPresenter> presenter_;
};

class LinkDrivenPresenter final : public penumbra::desktop::Presenter {
 public:
  explicit LinkDrivenPresenter(MetalPresenter& inner)
      : inner_(&inner), hook_(std::make_shared<Hook>(this)) {
    inner_->SetObserver(hook_);
  }

  ~LinkDrivenPresenter() override { inner_->SetObserver(nullptr); }
  LinkDrivenPresenter(const LinkDrivenPresenter&) = delete;
  LinkDrivenPresenter& operator=(const LinkDrivenPresenter&) = delete;

  absl::Status Present(const PresentRequest& request) override {
    return inner_->Present(request);
  }
  absl::Status SetScalingFilter(ScalingFilter filter) override {
    return inner_->SetScalingFilter(filter);
  }
  void SetObserver(std::shared_ptr<PresenterObserver> observer) override {
    outward_ = std::move(observer);
  }
  void SetContentFrameRate(Rational frame_rate) override {
    inner_->SetContentFrameRate(frame_rate);
  }
  void SetDisplayRateMatch(DisplayRateMatch mode) override {
    inner_->SetDisplayRateMatch(mode);
  }
  void RequestRefresh(RefreshDemand demand) override {
    demand_ = demand;
    inner_->RequestRefresh(demand);
  }
  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override {
    inner_->SetOverlaySource(std::move(source));
  }
  [[nodiscard]] RefreshRate CurrentRefreshRate() const override {
    return inner_->CurrentRefreshRate();
  }
  [[nodiscard]] PresenterStats Stats() const override {
    return inner_->Stats();
  }
  [[nodiscard]] PresenterCapabilities Capabilities() const override {
    return inner_->Capabilities();
  }
  [[nodiscard]] bool CanPresent() const override {
    return inner_->CanPresent();
  }

  absl::Status RunRefresh(std::function<absl::Status()> body) {
    pending_ = std::move(body);
    ran_ = false;
    if (demand_ != RefreshDemand::kContinuous) {
      inner_->RequestRefresh(RefreshDemand::kSingle);
    }
    const uint64_t deadline = SDL_GetTicksNS() + kLinkTimeoutNs;
    while (!ran_ && SDL_GetTicksNS() < deadline) {
      PumpEvents();
    }
    pending_ = nullptr;
    if (!ran_) {
      return absl::DeadlineExceededError("The display link did not fire");
    }
    return result_;
  }

  [[nodiscard]] uint64_t Presented() const { return presented_; }
  [[nodiscard]] uint64_t FeedbackSeen() const { return feedback_seen_; }

 private:
  class Hook final : public PresenterObserver {
   public:
    explicit Hook(LinkDrivenPresenter* owner) : owner_(owner) {}

    void OnRefreshRateChanged(const RefreshRate& rate) override {
      if (owner_->outward_ != nullptr) {
        owner_->outward_->OnRefreshRateChanged(rate);
      }
    }
    void OnPresented(const PresentRecord& record) override {
      ++owner_->presented_;
      if (owner_->outward_ != nullptr) {
        owner_->outward_->OnPresented(record);
      }
    }
    void OnRefreshDue(const RefreshDeadline& deadline) override {
      if (!owner_->pending_) {
        return;
      }
      if (owner_->outward_ != nullptr) {
        owner_->outward_->OnRefreshDue(deadline);
      }
      owner_->result_ = owner_->pending_();
      owner_->pending_ = nullptr;
      owner_->ran_ = true;
    }
    void OnPresentFeedback(const PresentFeedback& feedback) override {
      ++owner_->feedback_seen_;
      if (owner_->outward_ != nullptr) {
        owner_->outward_->OnPresentFeedback(feedback);
      }
    }

   private:
    LinkDrivenPresenter* owner_;
  };

  MetalPresenter* inner_;
  std::shared_ptr<Hook> hook_;
  std::shared_ptr<PresenterObserver> outward_;
  std::function<absl::Status()> pending_;
  absl::Status result_;
  RefreshDemand demand_ = RefreshDemand::kSingle;
  bool ran_ = false;
  uint64_t presented_ = 0;
  uint64_t feedback_seen_ = 0;
};

bool DisplayDiscardsEveryDrawable(const MetalPresenter& presenter) {
  const PresentFeedbackCounters counters = presenter.FeedbackCounters();
  return !penumbra::desktop::testing::GpuRequired() &&
         counters.delivered == 0 && counters.discarded > 0;
}

class MetalWindowHarness final : public PresenterHarness {
 public:
  explicit MetalWindowHarness(std::unique_ptr<WindowedMetal> windowed)
      : windowed_(std::move(windowed)),
        driven_(std::make_unique<LinkDrivenPresenter>(windowed_->Presenter())) {
  }

  penumbra::desktop::Presenter& GetPresenter() override { return *driven_; }

  absl::Status Refresh(const PresentRequest& request) override {
    return driven_->RunRefresh(
        [this, &request] { return windowed_->Presenter().Present(request); });
  }

  void SettleFeedback() override {
    for (int refresh = 0; refresh < kSettleRefreshes &&
                          driven_->FeedbackSeen() < driven_->Presented();
         ++refresh) {
      static_cast<void>(driven_->RunRefresh([] { return absl::OkStatus(); }));
    }
  }

  [[nodiscard]] bool ExpectsNoPresentationTimes() const override {
    return DisplayDiscardsEveryDrawable(windowed_->Presenter());
  }

  absl::Status Probe() {
    return driven_->RunRefresh([] { return absl::OkStatus(); });
  }

  DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) override {
    return MakeUniformI420Frame(presentation_time);
  }

 private:
  std::unique_ptr<WindowedMetal> windowed_;
  std::unique_ptr<LinkDrivenPresenter> driven_;
};

std::unique_ptr<PresenterHarness> MakeWindowHarness() {
  std::unique_ptr<WindowedMetal> windowed = WindowedMetal::Create();
  if (windowed == nullptr) {
    return nullptr;
  }
  auto harness = std::make_unique<MetalWindowHarness>(std::move(windowed));
  const absl::Status probe = harness->Probe();
  if (!probe.ok()) {
    if (penumbra::desktop::testing::GpuRequired()) {
      ADD_FAILURE() << "The display link must fire: " << probe;
    }
    return nullptr;
  }
  return harness;
}

INSTANTIATE_TEST_SUITE_P(MetalWindow, PresenterConformanceTest,
                         ::testing::Values(PresenterCase{
                             .name = "Window",
                             .make = [] { return MakeWindowHarness(); }}),
                         PresenterCaseName);

class MetalWindowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    windowed_ = WindowedMetal::Create();
    if (windowed_ == nullptr) {
      GTEST_SKIP() << "No Metal window";
    }
    observer_ = std::make_shared<DriveObserver>();
    windowed_->Presenter().SetObserver(observer_);
  }

  void TearDown() override {
    if (windowed_ != nullptr) {
      windowed_->Presenter().SetObserver(nullptr);
    }
  }

  static bool PumpUntil(const std::function<bool()>& done,
                        uint64_t timeout_ns) {
    const uint64_t deadline = SDL_GetTicksNS() + timeout_ns;
    while (!done() && SDL_GetTicksNS() < deadline) {
      PumpEvents();
    }
    return done();
  }

  static void PumpFor(uint64_t duration_ns) {
    static_cast<void>(PumpUntil([] { return false; }, duration_ns));
  }

  bool LinkFires() {
    windowed_->Presenter().RequestRefresh(RefreshDemand::kSingle);
    const bool fired = PumpUntil(
        [this] { return !observer_->deadlines.empty(); }, kLinkTimeoutNs);
    if (!fired && penumbra::desktop::testing::GpuRequired()) {
      ADD_FAILURE() << "The display link did not fire";
    }
    return fired;
  }

  std::unique_ptr<WindowedMetal> windowed_;
  std::shared_ptr<DriveObserver> observer_;
};

TEST_F(MetalWindowTest, ReportsTheDisplayLinkAndPlatformTiming) {
  const PresenterCapabilities capabilities =
      windowed_->Presenter().Capabilities();
  EXPECT_EQ(capabilities.backend, "metal");
  EXPECT_FALSE(capabilities.offscreen);
  EXPECT_EQ(capabilities.refresh_drive, RefreshDrive::kDisplayLink);
  EXPECT_EQ(capabilities.present_timing, PresentTimingSupport::kPlatform);
  EXPECT_TRUE(capabilities.present_timing_fallback_reason.empty());
}

TEST_F(MetalWindowTest, PresentOutsideAnOpenRefreshIsRefused) {
  const DecodedVideoFrame frame =
      MakeUniformI420Frame(MediaTime::FromMilliseconds(0));
  PresentRequest request;
  request.frame = &frame;
  EXPECT_FALSE(windowed_->Presenter().CanPresent());
  EXPECT_EQ(windowed_->Presenter().Present(request).code(),
            absl::StatusCode::kFailedPrecondition);
  const PresenterStats stats = windowed_->Presenter().Stats();
  EXPECT_EQ(stats.dropped_frames, 1U);
  EXPECT_EQ(stats.submitted_refreshes, 0U);
  EXPECT_TRUE(observer_->records.empty());
}

TEST_F(MetalWindowTest, AnIdlePresenterReceivesNoRefreshAtAll) {
  PumpFor(kQuietWindowNs);
  EXPECT_TRUE(observer_->deadlines.empty());
}

TEST_F(MetalWindowTest, ASingleRequestOpensExactlyOneRefresh) {
  if (!LinkFires()) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  const size_t after_first = observer_->deadlines.size();
  EXPECT_EQ(after_first, 1U);
  PumpFor(kQuietWindowNs);
  EXPECT_EQ(observer_->deadlines.size(), after_first);
  EXPECT_EQ(windowed_->Presenter().Stats().submitted_refreshes, 0U);
  EXPECT_FALSE(windowed_->Presenter().CanPresent());
}

TEST_F(MetalWindowTest, ASingleRequestMadeInsideARefreshArmsTheNextOne) {
  windowed_->Presenter().RequestRefresh(RefreshDemand::kSingle);
  observer_->on_due = [this] {
    if (observer_->deadlines.size() < 3) {
      windowed_->Presenter().RequestRefresh(RefreshDemand::kSingle);
    }
  };
  if (!PumpUntil([this] { return observer_->deadlines.size() >= 3; },
                 kLinkTimeoutNs)) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  PumpFor(kQuietWindowNs);
  EXPECT_EQ(observer_->deadlines.size(), 3U);
}

TEST_F(MetalWindowTest, ContinuousDemandKeepsRefreshesComingUntilItDrops) {
  EXPECT_FALSE(windowed_->Presenter().Stats().refresh_link_running);
  windowed_->Presenter().RequestRefresh(RefreshDemand::kContinuous);
  EXPECT_TRUE(windowed_->Presenter().Stats().refresh_link_running);
  if (!PumpUntil([this] { return observer_->deadlines.size() >= 8; },
                 kLinkTimeoutNs)) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  const size_t continuous_refreshes = observer_->deadlines.size();
  windowed_->Presenter().RequestRefresh(RefreshDemand::kSingle);
  ASSERT_TRUE(PumpUntil(
      [this, continuous_refreshes] {
        return observer_->deadlines.size() > continuous_refreshes;
      },
      kLinkTimeoutNs));
  PumpFor(kQuietWindowNs);
  EXPECT_EQ(observer_->deadlines.size(), continuous_refreshes + 1);
  EXPECT_FALSE(windowed_->Presenter().Stats().refresh_link_running);
  for (const RefreshDeadline& deadline : observer_->deadlines) {
    EXPECT_LE(deadline.deadline_ticks_ns, deadline.target_present_ticks_ns);
  }
}

TEST_F(MetalWindowTest, PresentedTimesAdvanceInMultiplesOfTheRefreshInterval) {
  const DecodedVideoFrame frame =
      MakeUniformI420Frame(MediaTime::FromMilliseconds(0));
  PresentRequest request;
  request.frame = &frame;
  bool first = true;
  observer_->on_due = [this, &request, &first] {
    ASSERT_TRUE(windowed_->Presenter().Present(request).ok());
    first = false;
    request.frame = nullptr;
  };
  windowed_->Presenter().RequestRefresh(RefreshDemand::kContinuous);
  if (!PumpUntil([this] { return !observer_->deadlines.empty(); },
                 kLinkTimeoutNs)) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  PumpFor(kSteadyRunNs);
  windowed_->Presenter().RequestRefresh(RefreshDemand::kSingle);
  observer_->on_due = nullptr;
  PumpFor(kQuietWindowNs);
  EXPECT_FALSE(first);
  if (windowed_->Throttled() && observer_->records.size() < 100U) {
    GTEST_SKIP() << "The window is hidden, so the system throttles its link";
  }
  ASSERT_GT(observer_->records.size(), 100U);
  if (observer_->feedback.empty() &&
      DisplayDiscardsEveryDrawable(windowed_->Presenter())) {
    GTEST_SKIP() << "The display discarded every presented drawable without a "
                    "presentation time";
  }
  ASSERT_GT(observer_->feedback.size(), 100U);

  const RefreshRate rate = windowed_->Presenter().CurrentRefreshRate();
  ASSERT_TRUE(rate.is_known());
  const bool variable = windowed_->Presenter().Capabilities().variable_refresh;
  const double interval = (variable ? 0.5e9 : 1e9) *
                          static_cast<double>(rate.hertz.denominator()) /
                          static_cast<double>(rate.hertz.numerator());
  uint64_t missing = observer_->feedback.front().refresh_sequence - 1;
  size_t coalesced = 0;
  for (size_t index = 1; index < observer_->feedback.size(); ++index) {
    const PresentFeedback& previous = observer_->feedback[index - 1];
    const PresentFeedback& current = observer_->feedback[index];
    ASSERT_GT(current.refresh_sequence, previous.refresh_sequence);
    ASSERT_GE(current.actual_present_ticks_ns,
              previous.actual_present_ticks_ns);
    missing += current.refresh_sequence - previous.refresh_sequence - 1;
    if (current.actual_present_ticks_ns == previous.actual_present_ticks_ns) {
      ++coalesced;
      continue;
    }
    const auto step = static_cast<double>(current.actual_present_ticks_ns -
                                          previous.actual_present_ticks_ns);
    const double multiples = std::max(1.0, std::round(step / interval));
    EXPECT_NEAR(step, multiples * interval, kMultipleToleranceNs)
        << "between sequences " << previous.refresh_sequence << " and "
        << current.refresh_sequence;
  }
  EXPECT_LE(coalesced * 50, observer_->feedback.size());
  const PresentFeedbackCounters counters =
      windowed_->Presenter().FeedbackCounters();
  EXPECT_EQ(counters.abandoned, 0U);
  EXPECT_EQ(counters.unmatched, 0U);
  EXPECT_EQ(counters.delivered, observer_->feedback.size());
  EXPECT_LE(missing, counters.discarded);
  const PresenterStats stats = windowed_->Presenter().Stats();
  const uint64_t submitted = stats.submitted_refreshes;
  EXPECT_LE(counters.delivered + counters.discarded, submitted);
  EXPECT_GE(stats.shown_refreshes, counters.delivered);
  EXPECT_GE(stats.discarded_refreshes, counters.discarded);
  EXPECT_LE(stats.shown_refreshes + stats.discarded_refreshes, submitted);
  EXPECT_LE(submitted - counters.delivered - counters.discarded,
            PresentFeedbackQueue::kDefaultCapacity);
}

TEST_F(MetalWindowTest, ADisplayWithoutAMatchingRateSaysWhy) {
  windowed_->Presenter().SetContentFrameRate(Rational::Of(24, 1));
  const PresenterCapabilities capabilities =
      windowed_->Presenter().Capabilities();
  const DisplayRateMatchPlan& plan = capabilities.rate_match;
  if (plan.requested_rate.has_value()) {
    ASSERT_TRUE(plan.status == DisplayRateMatchStatus::kRequestPending ||
                plan.status == DisplayRateMatchStatus::kAlreadyMatched);
    const double hertz =
        static_cast<double>(plan.requested_rate->numerator()) /
        static_cast<double>(plan.requested_rate->denominator());
    EXPECT_GE(hertz, 48.0);
    EXPECT_NEAR(std::fmod(hertz, 24.0), 0.0, 0.001);
    return;
  }
  EXPECT_FALSE(plan.reason.empty());
  EXPECT_FALSE(capabilities.rate_match_effective);
}

TEST_F(MetalWindowTest, TurningRateMatchingOffWithdrawsTheRequest) {
  windowed_->Presenter().SetContentFrameRate(Rational::Of(24, 1));
  const DisplayRateMatchPlan matched =
      windowed_->Presenter().Capabilities().rate_match;
  windowed_->Presenter().SetDisplayRateMatch(DisplayRateMatch::kOff);
  const PresenterCapabilities off = windowed_->Presenter().Capabilities();
  EXPECT_EQ(off.rate_match.status, DisplayRateMatchStatus::kOff);
  EXPECT_FALSE(off.rate_match.requested_rate.has_value());
  EXPECT_FALSE(off.rate_match_effective);
  windowed_->Presenter().SetDisplayRateMatch(DisplayRateMatch::kSeamless);
  const DisplayRateMatchPlan again =
      windowed_->Presenter().Capabilities().rate_match;
  EXPECT_EQ(again.status, matched.status);
  EXPECT_EQ(again.requested_rate, matched.requested_rate);
}

TEST_F(MetalWindowTest, ARateMatchRequestIsReportedOnceTheLinkRunsAtIt) {
  windowed_->Presenter().SetContentFrameRate(Rational::Of(24, 1));
  const DisplayRateMatchPlan plan =
      windowed_->Presenter().Capabilities().rate_match;
  if (!plan.requested_rate.has_value()) {
    GTEST_SKIP() << "This display offers no matching rate: " << plan.reason;
  }
  windowed_->Presenter().RequestRefresh(RefreshDemand::kContinuous);
  if (!PumpUntil([this] { return observer_->deadlines.size() >= 4; },
                 kLinkTimeoutNs)) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  PumpFor(kQuietWindowNs);
  const PresenterCapabilities capabilities =
      windowed_->Presenter().Capabilities();
  RecordProperty("rate_match_effective",
                 capabilities.rate_match_effective ? "true" : "false");
  if (capabilities.rate_match_effective) {
    ASSERT_GE(observer_->deadlines.size(), 9U);
    const int64_t span = observer_->deadlines.back().target_present_ticks_ns -
                         observer_->deadlines.front().target_present_ticks_ns;
    const double measured =
        static_cast<double>(span) /
        static_cast<double>(observer_->deadlines.size() - 1);
    const double hertz =
        static_cast<double>(plan.requested_rate->numerator()) /
        static_cast<double>(plan.requested_rate->denominator());
    EXPECT_NEAR(measured, 1e9 / hertz, 1e9 / hertz * 0.05);
  }
}

}
}
