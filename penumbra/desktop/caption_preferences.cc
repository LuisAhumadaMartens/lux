#include "penumbra/desktop/caption_preferences.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"

namespace penumbra::desktop {
namespace {

std::optional<double> Fraction(const CaptionAppearanceValue<double>& value) {
  if (!value.use_value || !std::isfinite(value.value) || value.value < 0 ||
      value.value > 1) {
    return std::nullopt;
  }
  return value.value;
}

std::optional<CaptionColor> Color(
    const CaptionAppearanceValue<std::array<double, 3>>& value) {
  if (!value.use_value) {
    return std::nullopt;
  }
  for (const double component : value.value) {
    if (!std::isfinite(component) || component < 0 || component > 1) {
      return std::nullopt;
    }
  }
  return CaptionColor{
      .red = static_cast<std::uint8_t>(std::lround(value.value[0] * 255)),
      .green = static_cast<std::uint8_t>(std::lround(value.value[1] * 255)),
      .blue = static_cast<std::uint8_t>(std::lround(value.value[2] * 255))};
}

}

CaptionPreferences MapCaptionAppearance(const CaptionAppearance& appearance) {
  CaptionPreferences result;
  if (appearance.display == CaptionDisplayType::kAlwaysOn) {
    result.enabled = true;
  }
  if (appearance.size.use_value && std::isfinite(appearance.size.value) &&
      appearance.size.value > 0) {
    result.font_size_scale = appearance.size.value;
  }
  result.text_color = Color(appearance.foreground);
  result.text_opacity = Fraction(appearance.foreground_opacity);
  result.background_color = Color(appearance.background);
  result.background_opacity = Fraction(appearance.background_opacity);
  result.window_color = Color(appearance.window);
  result.window_opacity = Fraction(appearance.window_opacity);
  if (appearance.edge.use_value) {
    switch (appearance.edge.value) {
      case CaptionAppearanceEdge::kNone:
        result.edge_style = CaptionEdgeStyle::kNone;
        break;
      case CaptionAppearanceEdge::kRaised:
        result.edge_style = CaptionEdgeStyle::kRaised;
        break;
      case CaptionAppearanceEdge::kDepressed:
        result.edge_style = CaptionEdgeStyle::kDepressed;
        break;
      case CaptionAppearanceEdge::kUniform:
        result.edge_style = CaptionEdgeStyle::kUniform;
        break;
      case CaptionAppearanceEdge::kDropShadow:
        result.edge_style = CaptionEdgeStyle::kDropShadow;
        break;
      case CaptionAppearanceEdge::kUndefined:
        break;
    }
  }
  return result;
}

struct DesktopCaptionPreferences::State {
  std::mutex mutex;
  std::shared_ptr<CaptionPreferencesObserver> observer;
};

DesktopCaptionPreferences::DesktopCaptionPreferences(
    std::unique_ptr<CaptionAppearanceSource> source)
    : state_(std::make_shared<State>()), source_(std::move(source)) {
  const std::weak_ptr<State> weak_state = state_;
  const std::weak_ptr<CaptionAppearanceSource> weak_source = source_;
  source_->Observe([weak_state, weak_source] {
    const auto state = weak_state.lock();
    const auto source = weak_source.lock();
    if (!state || !source) {
      return;
    }
    std::shared_ptr<CaptionPreferencesObserver> observer;
    {
      const std::scoped_lock lock(state->mutex);
      observer = state->observer;
    }
    if (observer) {
      observer->OnCaptionPreferencesChanged(
          MapCaptionAppearance(source->Read()));
    }
  });
}

DesktopCaptionPreferences::~DesktopCaptionPreferences() = default;

CaptionPreferences DesktopCaptionPreferences::Get() const {
  return MapCaptionAppearance(source_->Read());
}

void DesktopCaptionPreferences::SetObserver(
    std::shared_ptr<CaptionPreferencesObserver> observer) {
  std::shared_ptr<CaptionPreferencesObserver> previous;
  {
    const std::scoped_lock lock(state_->mutex);
    previous = std::move(state_->observer);
    state_->observer = std::move(observer);
  }
}

#ifndef __APPLE__
namespace {
class EmptyCaptionAppearanceSource final : public CaptionAppearanceSource {
 public:
  [[nodiscard]] CaptionAppearance Read() const override { return {}; }
  void Observe(std::function<void()> changed) override {
    static_cast<void>(changed);
  }
};
}

std::unique_ptr<CaptionAppearanceSource> CreateCaptionAppearanceSource() {
  return std::make_unique<EmptyCaptionAppearanceSource>();
}
#endif

}
