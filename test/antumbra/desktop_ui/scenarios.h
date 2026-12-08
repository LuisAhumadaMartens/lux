#ifndef TEST_ANTUMBRA_DESKTOP_UI_SCENARIOS_H_
#define TEST_ANTUMBRA_DESKTOP_UI_SCENARIOS_H_

#include <memory>
#include <string>
#include <utility>

#include "umbra/base/error_catalogue.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui::testing {

template <typename Harness>
inline void Start(Harness& harness) {
  harness.Prepare(true);
  harness.Send(
      umbra::ui::SeekableChanged{.start_us = 0, .end_us = 600'000'000});
  harness.Send(umbra::ui::BufferedChanged{
      .ranges = {umbra::ui::TimeRange{.start_us = 0, .end_us = 330'000'000}}});
  harness.Send(umbra::ui::VolumeChanged{.volume = 0.7, .muted = false});
  harness.Send(umbra::ui::TimeUpdate{.position_us = 228'000'000,
                                     .anchor_us = harness.NowMicros()});
}

template <typename Harness>
inline void Playing(Harness& harness) {
  Start(harness);
}

template <typename Harness>
inline void Paused(Harness& harness) {
  Start(harness);
  harness.Send(umbra::ui::TogglePlay{});
  harness.Send(umbra::ui::PlaybackPaused{});
}

template <typename Harness>
inline void Buffering(Harness& harness) {
  Start(harness);
  harness.Send(umbra::ui::Waiting{});
  harness.AdvanceMillis(600);
}

template <typename Harness>
inline void Failed(Harness& harness) {
  Start(harness);
  harness.Send(umbra::ui::PlaybackFailed{
      .code = umbra::base::ErrorCode::kNetworkTimeout});
}

template <typename Harness>
inline void FailedOther(Harness& harness) {
  Start(harness);
  harness.Send(umbra::ui::PlaybackFailed{
      .code = umbra::base::ErrorCode::kManifestInvalid});
}

template <typename Harness>
inline void ControlsHidden(Harness& harness) {
  Start(harness);
  harness.AdvanceMillis(3500);
}

template <typename Harness>
inline void Focused(Harness& harness) {
  Paused(harness);
  harness.Send(umbra::ui::FocusChrome{});
}

template <typename Harness>
inline void FocusedVolume(Harness& harness) {
  Paused(harness);
  harness.Send(umbra::ui::FocusControl{.id = umbra::ui::ControlId::kVolume});
}

inline umbra::ui::MenuNode MenuChoiceNode(std::string id, std::string text,
                                          bool selected) {
  return umbra::ui::MenuNode{.id = std::move(id),
                             .label_key = "menu.literal",
                             .kind = umbra::ui::MenuItemKind::kChoice,
                             .selected = selected,
                             .children = {},
                             .label_args = {umbra::ui::TextArg{
                                 .name = "text", .value = std::move(text)}}};
}

inline std::shared_ptr<const umbra::ui::MenuNode> PlayerMenuTree() {
  umbra::ui::MenuNode audio{.id = "audio",
                            .label_key = "menu.audio",
                            .kind = umbra::ui::MenuItemKind::kSubmenu,
                            .selected = false,
                            .children = {},
                            .label_args = {}};
  audio.children.push_back(MenuChoiceNode("audio:en", "English", true));
  audio.children.push_back(MenuChoiceNode("audio:es", "Español", false));
  umbra::ui::MenuNode quality{.id = "quality",
                              .label_key = "menu.quality",
                              .kind = umbra::ui::MenuItemKind::kSubmenu,
                              .selected = false,
                              .children = {},
                              .label_args = {}};
  quality.children.push_back(
      umbra::ui::MenuNode{.id = "quality:auto",
                          .label_key = "menu.quality.auto",
                          .kind = umbra::ui::MenuItemKind::kChoice,
                          .selected = false,
                          .children = {},
                          .label_args = {}});
  quality.children.push_back(MenuChoiceNode("quality:track:0", "360p", false));
  quality.children.push_back(MenuChoiceNode("quality:track:1", "720p", true));
  umbra::ui::MenuNode root;
  root.children.push_back(std::move(audio));
  root.children.push_back(std::move(quality));
  return std::make_shared<const umbra::ui::MenuNode>(std::move(root));
}

template <typename Harness>
inline void MenuOpened(Harness& harness) {
  Playing(harness);
  harness.Send(umbra::ui::SetMenu{.root = PlayerMenuTree()});
  harness.Send(umbra::ui::Activate{.id = umbra::ui::ControlId::kSettings});
}

template <typename Harness>
inline void MenuQuality(Harness& harness) {
  MenuOpened(harness);
  harness.Send(umbra::ui::MenuPick{.index = 1});
  harness.Send(
      umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
  harness.Send(
      umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
}

}

#endif
