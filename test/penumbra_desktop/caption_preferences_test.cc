#include "penumbra/desktop/caption_preferences.h"

#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"

#ifdef __APPLE__
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFCGTypes.h>
#include <CoreFoundation/CFNotificationCenter.h>
#include <CoreGraphics/CGColor.h>
#include <MediaAccessibility/MACaptionAppearance.h>

#include <condition_variable>
#include <mutex>
#include <thread>

#include "penumbra/desktop/caption_preferences_mac.h"
#endif

namespace penumbra::desktop {
namespace {

struct FakeState {
  CaptionAppearance appearance;
  std::function<void()> changed;
};

class FakeSource final : public CaptionAppearanceSource {
 public:
  explicit FakeSource(std::shared_ptr<FakeState> state)
      : state_(std::move(state)) {}
  [[nodiscard]] CaptionAppearance Read() const override {
    return state_->appearance;
  }
  void Observe(std::function<void()> changed) override {
    state_->changed = std::move(changed);
  }

 private:
  std::shared_ptr<FakeState> state_;
};

class Observer final : public CaptionPreferencesObserver {
 public:
  void OnCaptionPreferencesChanged(
      const CaptionPreferences& preferences) override {
    snapshots.push_back(preferences);
    if (callback) {
      callback();
    }
  }
  std::vector<CaptionPreferences> snapshots;
  std::function<void()> callback;
};

TEST(CaptionPreferencesTest,
     MapsExplicitFieldsAndLeavesUnsupportedFieldsEmpty) {
  CaptionAppearance appearance;
  appearance.display = CaptionDisplayType::kAlwaysOn;
  appearance.size = {.use_value = true, .value = 1.5};
  appearance.foreground = {.use_value = true, .value = {1, 0.5, 0}};
  appearance.foreground_opacity = {.use_value = true, .value = 0.25};
  appearance.background = {.use_value = true, .value = {0, 0.25, 1}};
  appearance.background_opacity = {.use_value = true, .value = 0.75};
  appearance.window = {.use_value = true, .value = {0.5, 1, 0.25}};
  appearance.window_opacity = {.use_value = true, .value = 0};
  appearance.edge = {.use_value = true,
                     .value = CaptionAppearanceEdge::kRaised};
  const auto prefs = MapCaptionAppearance(appearance);
  EXPECT_EQ(prefs.enabled, true);
  EXPECT_EQ(prefs.font_size_scale, 1.5);
  ASSERT_TRUE(prefs.text_color);
  EXPECT_EQ(prefs.text_color->red, 255);
  EXPECT_EQ(prefs.text_color->green, 128);
  EXPECT_EQ(prefs.text_color->blue, 0);
  EXPECT_EQ(prefs.text_opacity, 0.25);
  ASSERT_TRUE(prefs.background_color);
  EXPECT_EQ(prefs.background_color->green, 64);
  EXPECT_EQ(prefs.background_opacity, 0.75);
  ASSERT_TRUE(prefs.window_color);
  EXPECT_EQ(prefs.window_color->red, 128);
  EXPECT_EQ(prefs.window_opacity, 0);
  EXPECT_EQ(prefs.edge_style, CaptionEdgeStyle::kRaised);
  EXPECT_FALSE(prefs.font_family);
  EXPECT_FALSE(prefs.position_offset_percent);
}

TEST(CaptionPreferencesTest, IgnoresContentPreferredAndInvalidValues) {
  CaptionAppearance appearance;
  appearance.display = CaptionDisplayType::kAutomatic;
  appearance.size = {.use_value = false, .value = 2};
  appearance.foreground = {.use_value = false, .value = {1, 1, 1}};
  appearance.foreground_opacity = {.use_value = false, .value = 1};
  appearance.background = {.use_value = true, .value = {0, -0.1, 1}};
  appearance.background_opacity = {
      .use_value = true, .value = std::numeric_limits<double>::quiet_NaN()};
  appearance.window = {.use_value = true, .value = {0, 0, 1.1}};
  appearance.window_opacity = {.use_value = true, .value = 1.1};
  appearance.edge = {.use_value = false, .value = CaptionAppearanceEdge::kNone};
  auto prefs = MapCaptionAppearance(appearance);
  EXPECT_FALSE(prefs.enabled);
  EXPECT_FALSE(prefs.font_size_scale);
  EXPECT_FALSE(prefs.text_color);
  EXPECT_FALSE(prefs.text_opacity);
  EXPECT_FALSE(prefs.background_color);
  EXPECT_FALSE(prefs.background_opacity);
  EXPECT_FALSE(prefs.window_color);
  EXPECT_FALSE(prefs.window_opacity);
  EXPECT_FALSE(prefs.edge_style);
  appearance.display = CaptionDisplayType::kForcedOnly;
  appearance.edge = {.use_value = true,
                     .value = CaptionAppearanceEdge::kUndefined};
  appearance.size = {.use_value = true, .value = 0};
  prefs = MapCaptionAppearance(appearance);
  EXPECT_FALSE(prefs.enabled);
  EXPECT_FALSE(prefs.edge_style);
  EXPECT_FALSE(prefs.font_size_scale);
}

TEST(CaptionPreferencesTest, MapsAllRecognizedEdges) {
  const std::array<std::pair<CaptionAppearanceEdge, CaptionEdgeStyle>, 5>
      cases = {
          {{CaptionAppearanceEdge::kNone, CaptionEdgeStyle::kNone},
           {CaptionAppearanceEdge::kRaised, CaptionEdgeStyle::kRaised},
           {CaptionAppearanceEdge::kDepressed, CaptionEdgeStyle::kDepressed},
           {CaptionAppearanceEdge::kUniform, CaptionEdgeStyle::kUniform},
           {CaptionAppearanceEdge::kDropShadow,
            CaptionEdgeStyle::kDropShadow}}};
  for (const auto& [input, output] : cases) {
    CaptionAppearance appearance;
    appearance.edge = {.use_value = true, .value = input};
    EXPECT_EQ(MapCaptionAppearance(appearance).edge_style, output);
  }
}

TEST(CaptionPreferencesTest, NotificationsReadFullSnapshotAndAllowReplacement) {
  auto state = std::make_shared<FakeState>();
  auto provider = std::make_unique<DesktopCaptionPreferences>(
      std::make_unique<FakeSource>(state));
  auto first = std::make_shared<Observer>();
  auto second = std::make_shared<Observer>();
  provider->SetObserver(first);
  state->appearance.size = {.use_value = true, .value = 1.2};
  state->changed();
  ASSERT_EQ(first->snapshots.size(), 1);
  EXPECT_EQ(first->snapshots[0].font_size_scale, 1.2);
  provider->SetObserver(second);
  state->appearance.foreground_opacity = {.use_value = true, .value = 0.4};
  state->changed();
  EXPECT_EQ(first->snapshots.size(), 1);
  ASSERT_EQ(second->snapshots.size(), 1);
  EXPECT_EQ(second->snapshots[0].font_size_scale, 1.2);
  EXPECT_EQ(second->snapshots[0].text_opacity, 0.4);
  EXPECT_EQ(provider->Get().text_opacity, 0.4);
  second->callback = [&] { provider->SetObserver(nullptr); };
  state->changed();
  state->changed();
  EXPECT_EQ(second->snapshots.size(), 2);
  provider.reset();
  state->changed();
  EXPECT_EQ(second->snapshots.size(), 2);
}

#ifdef __APPLE__
MACaptionAppearanceDisplayType TestDisplay(MACaptionAppearanceDomain domain) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  return kMACaptionAppearanceDisplayTypeAlwaysOn;
}

CGFloat TestUseValue(MACaptionAppearanceDomain domain,
                     MACaptionAppearanceBehavior* behavior) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  *behavior = kMACaptionAppearanceBehaviorUseValue;
  return 0.5;
}

CGFloat TestUseContent(MACaptionAppearanceDomain domain,
                       MACaptionAppearanceBehavior* behavior) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  *behavior = kMACaptionAppearanceBehaviorUseContentIfAvailable;
  return 0.75;
}

CGColorRef TestGray(MACaptionAppearanceDomain domain,
                    MACaptionAppearanceBehavior* behavior) CF_RETURNS_RETAINED;
CGColorRef TestGray(MACaptionAppearanceDomain domain,
                    MACaptionAppearanceBehavior* behavior) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  *behavior = kMACaptionAppearanceBehaviorUseValue;
  return CGColorCreateGenericGray(0.5, 0.2);
}

CGColorRef TestIgnoredColor(MACaptionAppearanceDomain domain,
                            MACaptionAppearanceBehavior* behavior)
    CF_RETURNS_RETAINED;
CGColorRef TestIgnoredColor(MACaptionAppearanceDomain domain,
                            MACaptionAppearanceBehavior* behavior) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  *behavior = kMACaptionAppearanceBehaviorUseContentIfAvailable;
  return CGColorCreateGenericGray(1, 1);
}

MACaptionAppearanceTextEdgeStyle TestEdge(
    MACaptionAppearanceDomain domain, MACaptionAppearanceBehavior* behavior) {
  EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
  *behavior = kMACaptionAppearanceBehaviorUseValue;
  return kMACaptionAppearanceTextEdgeStyleDropShadow;
}

TEST(CaptionPreferencesTest, MacReadsUserDomainAndHonorsNativeBehaviors) {
  CaptionAppearanceMacApi api;
  api.display = TestDisplay;
  api.size = TestUseValue;
  api.foreground = TestGray;
  api.foreground_opacity = TestUseContent;
  api.background = TestIgnoredColor;
  api.background_opacity = TestUseValue;
  api.window = TestGray;
  api.window_opacity = TestUseContent;
  api.edge = TestEdge;
  const DesktopCaptionPreferences provider(CreateCaptionAppearanceSource(api));
  const auto prefs = provider.Get();
  EXPECT_EQ(prefs.enabled, true);
  EXPECT_EQ(prefs.font_size_scale, 0.5);
  ASSERT_TRUE(prefs.text_color);
  EXPECT_EQ(prefs.text_color->red, prefs.text_color->green);
  EXPECT_EQ(prefs.text_color->green, prefs.text_color->blue);
  EXPECT_FALSE(prefs.text_opacity);
  EXPECT_FALSE(prefs.background_color);
  EXPECT_EQ(prefs.background_opacity, 0.5);
  EXPECT_TRUE(prefs.window_color);
  EXPECT_FALSE(prefs.window_opacity);
  EXPECT_EQ(prefs.edge_style, CaptionEdgeStyle::kDropShadow);
}

TEST(CaptionPreferencesTest, MacLocalNotificationPublishesSnapshot) {
  DesktopCaptionPreferences provider(CreateCaptionAppearanceSource());
  auto observer = std::make_shared<Observer>();
  provider.SetObserver(observer);
  CFNotificationCenterPostNotification(
      CFNotificationCenterGetLocalCenter(),
      kMACaptionAppearanceSettingsChangedNotification, nullptr, nullptr, 1);
  ASSERT_EQ(observer->snapshots.size(), 1);
  const auto current = provider.Get();
  EXPECT_EQ(observer->snapshots[0].enabled, current.enabled);
  EXPECT_EQ(observer->snapshots[0].font_size_scale, current.font_size_scale);
  EXPECT_EQ(observer->snapshots[0].text_opacity, current.text_opacity);
  EXPECT_EQ(observer->snapshots[0].edge_style, current.edge_style);
  provider.SetObserver(nullptr);
  CFNotificationCenterPostNotification(
      CFNotificationCenterGetLocalCenter(),
      kMACaptionAppearanceSettingsChangedNotification, nullptr, nullptr, 1);
  EXPECT_EQ(observer->snapshots.size(), 1);
}

class BlockingObserver final : public CaptionPreferencesObserver {
 public:
  void OnCaptionPreferencesChanged(
      const CaptionPreferences& preferences) override {
    static_cast<void>(preferences);
    std::unique_lock lock(mutex);
    ++calls;
    entered = true;
    condition.notify_all();
    condition.wait(lock, [&] { return released; });
  }

  std::mutex mutex;
  std::condition_variable condition;
  bool entered = false;
  bool released = false;
  int calls = 0;
};

TEST(CaptionPreferencesTest, MacNotificationSurvivesConcurrentDestruction) {
  auto provider = std::make_unique<DesktopCaptionPreferences>(
      CreateCaptionAppearanceSource());
  auto observer = std::make_shared<BlockingObserver>();
  provider->SetObserver(observer);
  std::thread posting([] {
    CFNotificationCenterPostNotification(
        CFNotificationCenterGetLocalCenter(),
        kMACaptionAppearanceSettingsChangedNotification, nullptr, nullptr, 1);
  });
  {
    std::unique_lock lock(observer->mutex);
    observer->condition.wait(lock, [&] { return observer->entered; });
  }
  provider.reset();
  {
    const std::scoped_lock lock(observer->mutex);
    observer->released = true;
  }
  observer->condition.notify_all();
  posting.join();
  CFNotificationCenterPostNotification(
      CFNotificationCenterGetLocalCenter(),
      kMACaptionAppearanceSettingsChangedNotification, nullptr, nullptr, 1);
  EXPECT_EQ(observer->calls, 1);
}
#endif

}
}
