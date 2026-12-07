#include "umbra/ui/player_menu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::ui {
namespace {

constexpr std::string_view kAudioPrefix = "audio:";
constexpr std::string_view kQualityPrefix = "quality:track:";
constexpr std::string_view kAutomaticItem = "quality:auto";
constexpr std::string_view kTextPrefix = "captions:track:";
constexpr std::string_view kTextOffItem = "captions:off";
constexpr double kRateTolerance = 1e-6;

struct SpeedChoice {
  std::string_view id;
  double rate;
  std::string_view label;
};

constexpr std::array<SpeedChoice, 6> kSpeeds{{
    {.id = "speed:0.5", .rate = 0.5, .label = "0.5\u00d7"},
    {.id = "speed:0.75", .rate = 0.75, .label = "0.75\u00d7"},
    {.id = "speed:1", .rate = 1.0, .label = ""},
    {.id = "speed:1.25", .rate = 1.25, .label = "1.25\u00d7"},
    {.id = "speed:1.5", .rate = 1.5, .label = "1.5\u00d7"},
    {.id = "speed:2", .rate = 2.0, .label = "2\u00d7"},
}};
constexpr std::int64_t kBitsPerKilobit = 1000;
constexpr std::int64_t kKilobitsPerMegabit = 1000;

std::vector<TextArg> Literal(std::string text) {
  return {TextArg{.name = "text", .value = std::move(text)}};
}

std::string BitrateText(std::int64_t bits_per_second) {
  const std::int64_t kilobits = bits_per_second / kBitsPerKilobit;
  if (kilobits >= kKilobitsPerMegabit) {
    const std::int64_t tenths = kilobits / (kKilobitsPerMegabit / 10);
    return absl::StrCat(tenths / 10, ".", tenths % 10, " Mbps");
  }
  return absl::StrCat(kilobits, " kbps");
}

std::string AudioLabel(const AudioOption& option) {
  if (!option.label.empty()) {
    return option.label;
  }
  if (!option.language.empty()) {
    return option.language;
  }
  return option.id;
}

std::string TextLabel(const TextOption& option) {
  if (!option.label.empty()) {
    return option.label;
  }
  if (!option.language.empty()) {
    return option.language;
  }
  return option.id;
}

std::vector<std::string> QualityLabels(
    const std::vector<QualityOption>& quality) {
  std::vector<std::string> base;
  base.reserve(quality.size());
  for (const QualityOption& option : quality) {
    base.push_back(QualityLabel(option));
  }
  std::vector<std::string> labels = base;
  for (std::size_t index = 0; index < quality.size(); ++index) {
    if (std::count(base.begin(), base.end(), base[index]) > 1 &&
        quality[index].bitrate_bps > 0) {
      labels[index] = absl::StrCat(
          base[index], " (", BitrateText(quality[index].bitrate_bps), ")");
    }
  }
  return labels;
}

MenuNode Submenu(std::string id, std::string label_key) {
  return MenuNode{.id = std::move(id),
                  .label_key = std::move(label_key),
                  .kind = MenuItemKind::kSubmenu,
                  .selected = false,
                  .children = {},
                  .label_args = {}};
}

MenuNode Choice(std::string id, std::string label_key, bool selected,
                std::vector<TextArg> label_args) {
  return MenuNode{.id = std::move(id),
                  .label_key = std::move(label_key),
                  .kind = MenuItemKind::kChoice,
                  .selected = selected,
                  .children = {},
                  .label_args = std::move(label_args)};
}

}

std::string QualityLabel(const QualityOption& option) {
  if (option.height > 0) {
    return absl::StrCat(option.height, "p");
  }
  if (option.bitrate_bps > 0) {
    return BitrateText(option.bitrate_bps);
  }
  if (!option.label.empty()) {
    return option.label;
  }
  return option.id;
}

std::shared_ptr<const MenuNode> BuildPlayerMenu(
    const TrackCatalogue& tracks, std::string_view manual_quality_id) {
  MenuNode root;
  if (tracks.audio.size() > 1) {
    MenuNode submenu = Submenu("audio", "menu.audio");
    for (const AudioOption& option : tracks.audio) {
      submenu.children.push_back(Choice(absl::StrCat(kAudioPrefix, option.id),
                                        "menu.literal", option.selected,
                                        Literal(AudioLabel(option))));
    }
    root.children.push_back(std::move(submenu));
  }
  if (tracks.quality.size() > 1) {
    const bool manual = std::ranges::any_of(
        tracks.quality, [manual_quality_id](const QualityOption& option) {
          return option.id == manual_quality_id;
        });
    MenuNode submenu = Submenu("quality", "menu.quality");
    submenu.children.push_back(
        Choice(std::string(kAutomaticItem), "menu.quality.auto", !manual, {}));
    const std::vector<std::string> labels = QualityLabels(tracks.quality);
    for (std::size_t index = 0; index < tracks.quality.size(); ++index) {
      const QualityOption& option = tracks.quality[index];
      submenu.children.push_back(Choice(
          absl::StrCat(kQualityPrefix, option.id), "menu.literal",
          manual && option.id == manual_quality_id, Literal(labels[index])));
    }
    root.children.push_back(std::move(submenu));
  }
  if (!tracks.text.empty()) {
    const bool showing = std::ranges::any_of(
        tracks.text, [](const TextOption& option) { return option.showing; });
    MenuNode submenu = Submenu("captions", "menu.captions");
    submenu.children.push_back(
        Choice(std::string(kTextOffItem), "menu.captions.off", !showing, {}));
    for (const TextOption& option : tracks.text) {
      submenu.children.push_back(Choice(absl::StrCat(kTextPrefix, option.id),
                                        "menu.literal", option.showing,
                                        Literal(TextLabel(option))));
    }
    root.children.push_back(std::move(submenu));
  }
  MenuNode speed = Submenu("speed", "menu.speed");
  for (const SpeedChoice& choice : kSpeeds) {
    const bool selected = std::abs(tracks.rate - choice.rate) < kRateTolerance;
    if (choice.label.empty()) {
      speed.children.push_back(
          Choice(std::string(choice.id), "menu.speed.normal", selected, {}));
    } else {
      speed.children.push_back(Choice(std::string(choice.id), "menu.literal",
                                      selected,
                                      Literal(std::string(choice.label))));
    }
  }
  root.children.push_back(std::move(speed));
  return std::make_shared<const MenuNode>(std::move(root));
}

PlayerMenuChoice ParsePlayerMenuChoice(std::string_view item_id) {
  if (item_id == kAutomaticItem) {
    return PlayerMenuChoice{.action = PlayerMenuAction::kAutomaticQuality,
                            .track_id = {},
                            .rate = 0};
  }
  if (item_id == kTextOffItem) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kHideText, .track_id = {}, .rate = 0};
  }
  if (item_id.starts_with(kTextPrefix) && item_id.size() > kTextPrefix.size()) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kSelectText,
        .track_id = std::string(item_id.substr(kTextPrefix.size())),
        .rate = 0};
  }
  for (const SpeedChoice& choice : kSpeeds) {
    if (item_id == choice.id) {
      return PlayerMenuChoice{.action = PlayerMenuAction::kSetRate,
                              .track_id = {},
                              .rate = choice.rate};
    }
  }
  if (item_id.starts_with(kAudioPrefix) &&
      item_id.size() > kAudioPrefix.size()) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kSelectAudio,
        .track_id = std::string(item_id.substr(kAudioPrefix.size())),
        .rate = 0};
  }
  if (item_id.starts_with(kQualityPrefix) &&
      item_id.size() > kQualityPrefix.size()) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kSelectQuality,
        .track_id = std::string(item_id.substr(kQualityPrefix.size())),
        .rate = 0};
  }
  return PlayerMenuChoice{
      .action = PlayerMenuAction::kNone, .track_id = {}, .rate = 0};
}

}
