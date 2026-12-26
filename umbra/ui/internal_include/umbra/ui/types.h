#ifndef UMBRA_UI_TYPES_H_
#define UMBRA_UI_TYPES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include "umbra/theme/layout.h"

namespace umbra::ui {

using Micros = std::int64_t;

inline constexpr Micros kValueTextIntervalUs = 5'000'000;
inline constexpr Micros kPlayheadToleranceUs = 150'000;
inline constexpr Micros kLateFrameHoldUs = 2'000'000;
inline constexpr std::size_t kMaxCustomControls = 64;
inline constexpr std::size_t kMaxPendingAnimations = 32;

enum class ControlId : std::uint16_t {
  kPlayPause = 1,
  kSeekBar = 2,
  kMute = 3,
  kVolume = 4,
  kSettings = 5,
  kFullscreen = 6,
  kSkipAd = 7,
  kLive = 8,
  kAdLearnMore = 9,
  kPictureInPicture = 10,
  kFirstCustom = 64,
};

enum class Direction { kUp, kDown, kLeft, kRight };
enum class ControlKind {
  kButton,
  kToggleButton,
  kSlider,
  kMenuButton,
  kCustom
};
enum class Role {
  kButton,
  kSlider,
  kMenu,
  kMenuItem,
  kMenuItemRadio,
  kMenuItemCheckbox
};
enum class Slot { kProgress, kLeading, kTrailing };
enum class Layout { kDesktop, kMobile, kTv };
enum class VideoFit { kContain, kCover, kStretch };
enum class VideoFillMode { kSolid, kAmbient };
enum class Politeness { kPolite, kAssertive };
enum class AdInputOwner { kUi, kProvider };
enum class AdKeyboardShortcuts { kNone, kMediaKeysOnly, kAll };
enum class AdSkip { kNotSkippable, kWaiting, kAvailable };
enum class AdPhase { kLoading, kPlaying, kPaused, kBuffering };
enum class PresentationMode { kInline, kFullscreen, kPictureInPicture };
enum class DefaultSeekMode { kAccurate, kFast };
enum class ProgressRest { kHidden, kLine, kBuffered };
enum class ProgressWake { kAlways, kHover, kProximity };
enum class ProgressKnob { kAlways, kAwake, kNever };
enum class ProgressSegments { kNone, kChapters };
enum class ProgressPreview { kNone, kTime, kThumbnail };
enum class TimeMode {
  kElapsedTotal,
  kElapsedRemaining,
  kSplitTotal,
  kSplitRemaining,
  kRemaining
};
enum class IdleMode { kHidden, kProgress };
enum class TimerKind { kAutoHide, kSpinner, kValueText, kLateFrame };
enum class MenuItemKind { kSubmenu, kChoice, kToggle };
enum class SizeMode { kFixed, kDynamic };

struct AspectRatio {
  std::int64_t width = 16;
  std::int64_t height = 9;
  friend bool operator==(const AspectRatio&, const AspectRatio&) = default;
};

struct SizingConfig {
  SizeMode mode = SizeMode::kFixed;
  AspectRatio aspect_ratio;
  std::optional<AspectRatio> min_aspect_ratio;
  std::optional<AspectRatio> max_aspect_ratio;
  bool follow_ads = false;
  friend bool operator==(const SizingConfig&, const SizingConfig&) = default;
};

struct PictureGeometry {
  std::int32_t display_width = 0;
  std::int32_t display_height = 0;
  std::int32_t sar_width = 1;
  std::int32_t sar_height = 1;
  std::int32_t rotation_degrees = 0;
  std::uint64_t period = 0;
  friend bool operator==(const PictureGeometry&,
                         const PictureGeometry&) = default;
};

enum class AnimationSlot : std::uint8_t {
  kControlsShow,
  kControlsHide,
  kLoading,
  kBuffering,
  kPlayPause,
  kVolume,
  kCaptionsToggle,
  kFullscreenToggle,
  kSeek,
  kScrub,
  kError
};
enum class AnimationDirection : std::uint8_t { kForwards, kBackwards };
enum class MotionPreference : std::uint8_t { kPlatform, kReduced, kFull };

inline constexpr std::size_t kAnimationSlotCount = 11;

[[nodiscard]] constexpr std::uint16_t AnimationSlotBit(AnimationSlot slot) {
  return static_cast<std::uint16_t>(1U << static_cast<unsigned>(slot));
}

inline constexpr std::uint16_t kAllAnimationSlots =
    static_cast<std::uint16_t>((1U << kAnimationSlotCount) - 1U);

struct TimeRange {
  Micros start_us = 0;
  Micros end_us = 0;
  friend bool operator==(const TimeRange&, const TimeRange&) = default;
};

enum class AdMarkerStyle : std::uint8_t { kHighlight, kPrimary };

struct AdTimelineMarker {
  Micros start_us = 0;
  Micros duration_us = 0;
  bool range = false;
  AdMarkerStyle style = AdMarkerStyle::kHighlight;
  bool played = false;
  friend bool operator==(const AdTimelineMarker&,
                         const AdTimelineMarker&) = default;
};

struct TextArg {
  std::string name;
  std::variant<std::int64_t, double, std::string> value;
  friend bool operator==(const TextArg&, const TextArg&) = default;
};

struct MenuNode {
  std::string id;
  std::string label_key;
  MenuItemKind kind = MenuItemKind::kChoice;
  bool selected = false;
  std::vector<MenuNode> children;
  std::vector<TextArg> label_args;
  friend bool operator==(const MenuNode&, const MenuNode&) = default;
};

struct UiConfig {
  std::int64_t auto_hide_ms = 3000;
  std::int64_t seek_step_ms = 5000;
  DefaultSeekMode default_seek_mode = DefaultSeekMode::kAccurate;
  double volume_step = 0.05;
  std::int64_t spinner_delay_ms = 500;
  Layout layout = Layout::kDesktop;
  bool rtl = false;
  bool mirror_control_bar = true;
  VideoFit video_fit = VideoFit::kContain;
  VideoFillMode video_fill_mode = VideoFillMode::kSolid;
  std::string video_fill_color;
  std::vector<std::string> hidden_controls;
  std::vector<std::string> control_order;
  std::shared_ptr<const theme::ThemeLayout> theme_layout;
  ProgressRest progress_rest = ProgressRest::kBuffered;
  ProgressWake progress_wake = ProgressWake::kAlways;
  std::int64_t progress_proximity_px = 24;
  ProgressKnob progress_knob = ProgressKnob::kAlways;
  ProgressSegments progress_segments = ProgressSegments::kNone;
  ProgressPreview progress_preview = ProgressPreview::kTime;
  TimeMode time_mode = TimeMode::kElapsedTotal;
  std::vector<TimeMode> time_toggle;
  IdleMode controls_idle = IdleMode::kHidden;
  std::uint16_t animated_slots = 0;
  std::uint16_t reduced_animation_slots = 0;
  MotionPreference motion = MotionPreference::kPlatform;
  bool pip_enabled = true;
  bool pip_auto_enter = false;
  bool pip_mirror_captions = true;
  bool ads_show_countdown = true;
  bool ads_show_pod_position = true;
  AdKeyboardShortcuts ads_keyboard_shortcuts =
      AdKeyboardShortcuts::kMediaKeysOnly;
  SizingConfig size;
  [[nodiscard]] bool ControlBarRtl() const { return rtl && mirror_control_bar; }
  friend bool operator==(const UiConfig&, const UiConfig&) = default;
};

}

#endif
