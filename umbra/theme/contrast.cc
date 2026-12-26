#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "json_access.h"
#include "resolver_internal.h"
#include "umbra/base/json.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {
namespace {

constexpr double kRemPixels = 16;
constexpr double kLargeTextPixels = 24;
constexpr double kLargeBoldTextPixels = 18.66;
constexpr double kBoldWeight = 700;
constexpr std::string_view kRouteBackground = "color.control.background";
constexpr Rgba kBlack = {.red = 0, .green = 0, .blue = 0, .alpha = 1};
constexpr Rgba kWhite = {.red = 1, .green = 1, .blue = 1, .alpha = 1};
constexpr std::string_view kMediaTextRole = "media_text";

struct Thresholds {
  double error = 0;
  std::optional<double> warning;
};

struct PairColours {
  const Candidate* foreground;
  const Candidate* background;
  const Candidate* backdrop;
  const Rgba* picture;
};

std::string Fixed(double value, int decimals) {
  const bool thousandths = decimals == 3;
  const int64_t scale = thousandths ? 1000 : 10;
  const auto scaled =
      static_cast<int64_t>(std::nearbyint(value * static_cast<double>(scale)));
  const int64_t whole = scaled / scale;
  const int64_t fraction = scaled % scale;
  if (thousandths) {
    return absl::StrCat(whole, ".", absl::Dec(fraction, absl::kZeroPad3));
  }
  return absl::StrCat(whole, ".", fraction);
}

const Candidate* Find(const std::map<std::string, Candidate>& tokens,
                      const std::string& name) {
  const auto found = tokens.find(name);
  return found == tokens.end() ? nullptr : &found->second;
}

std::optional<double> LogicalPixels(const Candidate& candidate) {
  const base::JsonValue::Object* object = AsObject(&candidate.value);
  if (object == nullptr) {
    return std::nullopt;
  }
  const std::optional<double> amount = AsNumber(Member(*object, "value"));
  const std::string* unit = AsString(Member(*object, "unit"));
  if (!amount.has_value() || unit == nullptr) {
    return std::nullopt;
  }
  return *unit == "rem" ? *amount * kRemPixels : *amount;
}

bool QualifiesAsLargeText(const ContrastPair& pair,
                          const std::map<std::string, Candidate>& tokens) {
  const Candidate* size = Find(tokens, pair.font_size);
  const Candidate* weight = Find(tokens, pair.font_weight);
  if (size == nullptr || weight == nullptr) {
    return false;
  }
  const std::optional<double> pixels = LogicalPixels(*size);
  const std::optional<double> number = AsNumber(&weight->value);
  if (!pixels.has_value() || !number.has_value()) {
    return false;
  }
  return *pixels >= kLargeTextPixels ||
         (*pixels >= kLargeBoldTextPixels && *number >= kBoldWeight);
}

std::optional<Thresholds> ThresholdsFor(
    const ContrastPair& pair, const std::map<std::string, Candidate>& tokens) {
  if (pair.role == "exempt") {
    return std::nullopt;
  }
  if (pair.role == "graphic") {
    return Thresholds{.error = 3, .warning = std::nullopt};
  }
  if (pair.role == kMediaTextRole) {
    return Thresholds{.error = 4.5, .warning = std::nullopt};
  }
  if (pair.role == "large_text" && QualifiesAsLargeText(pair, tokens)) {
    return Thresholds{.error = 3, .warning = 4.5};
  }
  return Thresholds{.error = 4.5, .warning = 7};
}

double Mix(double over, double over_alpha, double under) {
  return (over * over_alpha) + (under * (1 - over_alpha));
}

Rgba Composite(const Rgba& over, const Rgba& under) {
  return Rgba{.red = Mix(over.red, over.alpha, under.red),
              .green = Mix(over.green, over.alpha, under.green),
              .blue = Mix(over.blue, over.alpha, under.blue),
              .alpha = 1};
}

bool IsOpaque(const Rgba& colour) { return colour.alpha >= 1; }

std::optional<double> RatioIn(const PairColours& colours, Palette palette) {
  const auto index = static_cast<size_t>(palette);
  const auto extended = [&](const Candidate& candidate) {
    return ToExtendedSrgb(candidate.colours.front().at(index), palette);
  };
  Rgba background = extended(*colours.background);
  if (colours.picture != nullptr) {
    background = Composite(background, *colours.picture);
  } else if (IsOpaque(background)) {
    background = Composite(background, kBlack);
  } else {
    if (colours.backdrop == nullptr) {
      return std::nullopt;
    }
    const Rgba backdrop = extended(*colours.backdrop);
    if (!IsOpaque(backdrop)) {
      return std::nullopt;
    }
    background = Composite(background, backdrop);
  }
  const Rgba foreground = Composite(extended(*colours.foreground), background);
  return ContrastRatio(std::max(0.0, RelativeLuminance(foreground)),
                       std::max(0.0, RelativeLuminance(background)));
}

bool IsColour(const Candidate* candidate) {
  return candidate != nullptr && candidate->type == "color" &&
         candidate->colours.size() == 1;
}

bool ReportPair(const PairColours& colours, const std::string& where,
                const std::string& role, const Thresholds& thresholds,
                const std::string& selection_description,
                std::vector<Diagnostic>& diagnostics) {
  bool passed = true;
  for (const Palette palette : kPalettes) {
    const std::optional<double> ratio = RatioIn(colours, palette);
    if (!ratio.has_value()) {
      passed = false;
      Report(diagnostics, Severity::kError, "theme.contrast.backdrop", "",
             where,
             absl::StrCat(where, " in the ", PaletteName(palette),
                          " palette needs an opaque backdrop under a "
                          "translucent background; ",
                          selection_description));
    } else if (*ratio < thresholds.error) {
      passed = false;
      Report(diagnostics, Severity::kError, "theme.contrast.error", "", where,
             absl::StrCat(where, " is ", Fixed(*ratio, 3), ":1 in the ",
                          PaletteName(palette), " palette, below the ",
                          Fixed(thresholds.error, 1), ":1 a ", role,
                          " pair needs; ", selection_description));
    } else if (thresholds.warning.has_value() && *ratio < *thresholds.warning) {
      Report(diagnostics, Severity::kWarning, "theme.contrast.warning", "",
             where,
             absl::StrCat(where, " is ", Fixed(*ratio, 3), ":1 in the ",
                          PaletteName(palette), " palette, between the ",
                          Fixed(thresholds.error, 1), ":1 minimum and the ",
                          Fixed(*thresholds.warning, 1), ":1 enhanced level; ",
                          selection_description));
    }
  }
  return passed;
}

}

bool CheckContrast(const Contract& contract,
                   const std::map<std::string, Candidate>& tokens,
                   const std::string& selection_description, bool draws_media,
                   std::vector<Diagnostic>& diagnostics) {
  bool passed = true;
  for (const ContrastPair& pair : contract.contrast_pairs) {
    const std::optional<Thresholds> thresholds = ThresholdsFor(pair, tokens);
    if (!thresholds.has_value()) {
      continue;
    }
    const bool media = pair.role == kMediaTextRole;
    PairColours colours = {.foreground = Find(tokens, pair.foreground),
                           .background = Find(tokens, pair.background),
                           .backdrop = pair.backdrop.empty()
                                           ? nullptr
                                           : Find(tokens, pair.backdrop),
                           .picture = nullptr};
    if ((media && !draws_media) || !IsColour(colours.foreground) ||
        !IsColour(colours.background)) {
      continue;
    }
    const std::string where =
        pair.backdrop.empty()
            ? absl::StrCat(pair.foreground, " on ", pair.background)
            : absl::StrCat(pair.foreground, " on ", pair.background, " over ",
                           pair.backdrop);
    if (!media) {
      passed = ReportPair(colours, where, pair.role, *thresholds,
                          selection_description, diagnostics) &&
               passed;
      continue;
    }
    for (const auto& [name, picture] :
         {std::pair{"a black picture", &kBlack},
          std::pair{"a white picture", &kWhite}}) {
      colours.picture = picture;
      passed =
          ReportPair(colours, absl::StrCat(where, " over ", name), pair.role,
                     *thresholds, selection_description, diagnostics) &&
          passed;
    }
  }
  return passed;
}

bool CheckRouteContrast(const std::map<std::string, Candidate>& tokens,
                        const std::vector<RouteTint>& tints,
                        const std::string& selection_description,
                        std::vector<Diagnostic>& diagnostics) {
  const Candidate* background = Find(tokens, std::string(kRouteBackground));
  if (!IsColour(background)) {
    return true;
  }
  bool passed = true;
  for (const RouteTint& tint : tints) {
    const PairColours colours = {.foreground = &tint.colour,
                                 .background = background,
                                 .backdrop = nullptr,
                                 .picture = nullptr};
    passed =
        ReportPair(colours, absl::StrCat(tint.name, " on ", kRouteBackground),
                   "graphic", Thresholds{.error = 3, .warning = std::nullopt},
                   selection_description, diagnostics) &&
        passed;
  }
  return passed;
}

}
