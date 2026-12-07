#include "lux/desktop_ui/player_menu.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "umbra/player/tracks.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui {
namespace {

using umbra::player::AudioTrack;
using umbra::player::VideoTrack;
using umbra::ui::MenuItemKind;
using umbra::ui::MenuNode;
using umbra::ui::TextArg;

constexpr std::string_view kAudioPrefix = "audio:";
constexpr std::string_view kQualityPrefix = "quality:track:";
constexpr std::string_view kAutoItem = "quality:auto";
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

std::string AudioLabel(const AudioTrack& track) {
  if (!track.label.empty()) {
    return track.label;
  }
  if (!track.language.empty()) {
    return track.language;
  }
  return track.id;
}

MenuNode AudioItem(const AudioTrack& track) {
  return MenuNode{.id = absl::StrCat(kAudioPrefix, track.id),
                  .label_key = "menu.literal",
                  .kind = MenuItemKind::kChoice,
                  .selected = track.enabled,
                  .children = {},
                  .label_args = Literal(AudioLabel(track))};
}

std::vector<std::string> QualityLabels(const std::vector<VideoTrack>& video) {
  std::vector<std::string> base;
  base.reserve(video.size());
  for (const VideoTrack& track : video) {
    base.push_back(QualityLabel(track));
  }
  std::vector<std::string> labels = base;
  for (std::size_t index = 0; index < video.size(); ++index) {
    if (std::count(base.begin(), base.end(), base[index]) > 1 &&
        video[index].bitrate_bps > 0) {
      labels[index] = absl::StrCat(base[index], " (",
                                   BitrateText(video[index].bitrate_bps), ")");
    }
  }
  return labels;
}

bool Contains(const std::vector<VideoTrack>& video, std::string_view id) {
  return std::ranges::any_of(
      video, [id](const VideoTrack& track) { return track.id == id; });
}

}

std::string QualityLabel(const VideoTrack& track) {
  if (track.height > 0) {
    return absl::StrCat(track.height, "p");
  }
  if (track.bitrate_bps > 0) {
    return BitrateText(track.bitrate_bps);
  }
  if (!track.label.empty()) {
    return track.label;
  }
  return track.id;
}

std::shared_ptr<const MenuNode> BuildPlayerMenu(
    const std::vector<AudioTrack>& audio, const std::vector<VideoTrack>& video,
    std::string_view manual_quality_id) {
  MenuNode root;
  if (audio.size() > 1) {
    MenuNode submenu{.id = "audio",
                     .label_key = "menu.audio",
                     .kind = MenuItemKind::kSubmenu,
                     .selected = false,
                     .children = {},
                     .label_args = {}};
    for (const AudioTrack& track : audio) {
      submenu.children.push_back(AudioItem(track));
    }
    root.children.push_back(std::move(submenu));
  }
  if (video.size() > 1) {
    const bool manual = Contains(video, manual_quality_id);
    MenuNode submenu{.id = "quality",
                     .label_key = "menu.quality",
                     .kind = MenuItemKind::kSubmenu,
                     .selected = false,
                     .children = {},
                     .label_args = {}};
    submenu.children.push_back(MenuNode{.id = std::string(kAutoItem),
                                        .label_key = "menu.quality.auto",
                                        .kind = MenuItemKind::kChoice,
                                        .selected = !manual,
                                        .children = {},
                                        .label_args = {}});
    const std::vector<std::string> labels = QualityLabels(video);
    for (std::size_t index = 0; index < video.size(); ++index) {
      submenu.children.push_back(
          MenuNode{.id = absl::StrCat(kQualityPrefix, video[index].id),
                   .label_key = "menu.literal",
                   .kind = MenuItemKind::kChoice,
                   .selected = manual && video[index].id == manual_quality_id,
                   .children = {},
                   .label_args = Literal(labels[index])});
    }
    root.children.push_back(std::move(submenu));
  }
  return std::make_shared<const MenuNode>(std::move(root));
}

PlayerMenuChoice ParsePlayerMenuChoice(std::string_view item_id) {
  if (item_id == kAutoItem) {
    return PlayerMenuChoice{.action = PlayerMenuAction::kAutoQuality,
                            .track_id = {}};
  }
  if (item_id.starts_with(kAudioPrefix) &&
      item_id.size() > kAudioPrefix.size()) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kSelectAudio,
        .track_id = std::string(item_id.substr(kAudioPrefix.size()))};
  }
  if (item_id.starts_with(kQualityPrefix) &&
      item_id.size() > kQualityPrefix.size()) {
    return PlayerMenuChoice{
        .action = PlayerMenuAction::kSelectQuality,
        .track_id = std::string(item_id.substr(kQualityPrefix.size()))};
  }
  return PlayerMenuChoice{.action = PlayerMenuAction::kNone, .track_id = {}};
}

}
