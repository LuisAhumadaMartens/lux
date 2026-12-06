#include "penumbra/desktop/caption_preferences_mac.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <MediaAccessibility/MediaAccessibility.h>

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <utility>

namespace penumbra::desktop {
namespace {

constexpr auto kDomain = kMACaptionAppearanceDomainUser;

using ScalarGetter = CGFloat (*)(MACaptionAppearanceDomain, MACaptionAppearanceBehavior*);
using ColorGetter = CGColorRef (*)(MACaptionAppearanceDomain, MACaptionAppearanceBehavior*);

CaptionAppearanceValue<double> ReadScalar(ScalarGetter getter) {
  MACaptionAppearanceBehavior behavior = kMACaptionAppearanceBehaviorUseContentIfAvailable;
  const double value = getter(kDomain, &behavior);
  return {.use_value = behavior == kMACaptionAppearanceBehaviorUseValue, .value = value};
}

CaptionAppearanceValue<std::array<double, 3>> ReadColor(ColorGetter getter) {
  MACaptionAppearanceBehavior behavior = kMACaptionAppearanceBehaviorUseContentIfAvailable;
  CGColorRef color = getter(kDomain, &behavior);
  CaptionAppearanceValue<std::array<double, 3>> result;
  if (color != nullptr && behavior == kMACaptionAppearanceBehaviorUseValue) {
    CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGColorRef converted = space == nullptr ? nullptr
                                            : CGColorCreateCopyByMatchingToColorSpace(
                                                  space, kCGRenderingIntentDefault, color, nullptr);
    if (converted != nullptr && CGColorGetNumberOfComponents(converted) >= 4) {
      const std::span<const CGFloat> components(CGColorGetComponents(converted),
                                                CGColorGetNumberOfComponents(converted));
      result = {.use_value = true, .value = {components[0], components[1], components[2]}};
    }
    if (converted != nullptr) {
      CGColorRelease(converted);
    }
    if (space != nullptr) {
      CGColorSpaceRelease(space);
    }
  }
  if (color != nullptr) {
    CGColorRelease(color);
  }
  return result;
}

CaptionAppearanceEdge ReadEdge(MACaptionAppearanceTextEdgeStyle edge) {
  switch (edge) {
    case kMACaptionAppearanceTextEdgeStyleNone:
      return CaptionAppearanceEdge::kNone;
    case kMACaptionAppearanceTextEdgeStyleRaised:
      return CaptionAppearanceEdge::kRaised;
    case kMACaptionAppearanceTextEdgeStyleDepressed:
      return CaptionAppearanceEdge::kDepressed;
    case kMACaptionAppearanceTextEdgeStyleUniform:
      return CaptionAppearanceEdge::kUniform;
    case kMACaptionAppearanceTextEdgeStyleDropShadow:
      return CaptionAppearanceEdge::kDropShadow;
    default:
      return CaptionAppearanceEdge::kUndefined;
  }
}

class MacCaptionAppearanceSource final : public CaptionAppearanceSource {
 public:
  explicit MacCaptionAppearanceSource(CaptionAppearanceMacApi api) : api_(api) {}
  MacCaptionAppearanceSource(const MacCaptionAppearanceSource&) = delete;
  MacCaptionAppearanceSource& operator=(const MacCaptionAppearanceSource&) = delete;

  ~MacCaptionAppearanceSource() override {
    if (token_ != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:token_];
    }
  }

  [[nodiscard]] CaptionAppearance Read() const override {
    CaptionAppearance result;
    switch (api_.display(kDomain)) {
      case kMACaptionAppearanceDisplayTypeAlwaysOn:
        result.display = CaptionDisplayType::kAlwaysOn;
        break;
      case kMACaptionAppearanceDisplayTypeAutomatic:
        result.display = CaptionDisplayType::kAutomatic;
        break;
      case kMACaptionAppearanceDisplayTypeForcedOnly:
        result.display = CaptionDisplayType::kForcedOnly;
        break;
      default:
        break;
    }
    result.size = ReadScalar(api_.size);
    result.foreground = ReadColor(api_.foreground);
    result.foreground_opacity = ReadScalar(api_.foreground_opacity);
    result.background = ReadColor(api_.background);
    result.background_opacity = ReadScalar(api_.background_opacity);
    result.window = ReadColor(api_.window);
    result.window_opacity = ReadScalar(api_.window_opacity);
    MACaptionAppearanceBehavior behavior = kMACaptionAppearanceBehaviorUseContentIfAvailable;
    const auto edge = api_.edge(kDomain, &behavior);
    result.edge = {.use_value = behavior == kMACaptionAppearanceBehaviorUseValue,
                   .value = ReadEdge(edge)};
    return result;
  }

  void Observe(std::function<void()> changed) override {
    if (token_ != nil) {
      [[NSNotificationCenter defaultCenter] removeObserver:token_];
    }
    token_ = [[NSNotificationCenter defaultCenter]
        addObserverForName:(__bridge NSString*)kMACaptionAppearanceSettingsChangedNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification*) {
                  changed();
                }];
    static_cast<void>(Read());
  }

 private:
  CaptionAppearanceMacApi api_;
  id token_ = nil;
};

}

std::unique_ptr<CaptionAppearanceSource> CreateCaptionAppearanceSource() {
  return CreateCaptionAppearanceSource(CaptionAppearanceMacApi{});
}

std::unique_ptr<CaptionAppearanceSource> CreateCaptionAppearanceSource(
    CaptionAppearanceMacApi api) {
  return std::make_unique<MacCaptionAppearanceSource>(api);
}

}
