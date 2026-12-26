#include "umbra/theme/video_filter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>

#include "penumbra/interface/port_types.h"
#include "umbra/theme/colour.h"

namespace umbra::theme {
namespace {

uint8_t ToChannel(double value) {
  constexpr double kMaxChannel = 255.0;
  return static_cast<uint8_t>(
      std::lround(std::clamp(value, 0.0, 1.0) * kMaxChannel));
}

penumbra::VideoColour ToVideoColour(const Rgba& colour) {
  return penumbra::VideoColour{.red = ToChannel(colour.red),
                               .green = ToChannel(colour.green),
                               .blue = ToChannel(colour.blue),
                               .alpha = ToChannel(colour.alpha)};
}

std::optional<penumbra::VideoFilterKind> FilterKind(std::string_view name) {
  using Kind = penumbra::VideoFilterKind;
  constexpr std::array<std::pair<std::string_view, Kind>, 7> kKinds = {
      {{"brightness", Kind::kBrightness},
       {"contrast", Kind::kContrast},
       {"saturate", Kind::kSaturate},
       {"tint", Kind::kTint},
       {"opacity", Kind::kOpacity},
       {"vignette", Kind::kVignette},
       {"noise", Kind::kNoise}}};
  for (const auto& [text, kind] : kKinds) {
    if (text == name) {
      return kind;
    }
  }
  return std::nullopt;
}

std::optional<double> Parameter(const ResolvedFilterOperation& operation,
                                const char* name) {
  const auto found = operation.parameters.find(name);
  if (found == operation.parameters.end()) {
    return std::nullopt;
  }
  return found->second;
}

void AddOperation(const ResolvedFilterOperation& operation,
                  PortFilterStack& stack) {
  if (operation.op == "blur") {
    if (const std::optional<double> radius =
            Parameter(operation, "radius_px")) {
      stack.blur_radius_px = radius;
    }
    stack.filter.blur_percent = static_cast<float>(
        Parameter(operation, "radius_percent").value_or(0.0));
    return;
  }
  const std::optional<penumbra::VideoFilterKind> kind =
      FilterKind(operation.op);
  penumbra::VideoFilterStack& filter = stack.filter;
  if (!kind.has_value() ||
      filter.operation_count >= penumbra::kMaxVideoFilterOperations) {
    return;
  }
  penumbra::VideoFilterOperation& target =
      filter.operations.at(filter.operation_count);
  target.kind = *kind;
  target.amount =
      static_cast<float>(Parameter(operation, "amount").value_or(1.0));
  if (*kind == penumbra::VideoFilterKind::kTint) {
    const auto colour = operation.colours.find("color");
    if (colour == operation.colours.end()) {
      return;
    }
    target.colour = ToVideoColour(colour->second);
  }
  ++filter.operation_count;
}

}

PortFilterStack ToVideoFilterStack(const ResolvedFilterStack& stack) {
  PortFilterStack result;
  for (const ResolvedFilterOperation& operation : stack.operations) {
    AddOperation(operation, result);
  }
  if (!stack.effect.empty() && stack.effect_parameters.size() <=
                                   penumbra::kMaxVideoFilterEffectParameters) {
    result.filter.effect.name = stack.effect;
    for (const auto& [name, value] : stack.effect_parameters) {
      result.filter.effect.parameters.push_back(
          {.name = name, .value = static_cast<float>(value)});
    }
  }
  return result;
}

}
