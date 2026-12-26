#ifndef UMBRA_UI_INPUT_H_
#define UMBRA_UI_INPUT_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "umbra/base/error_catalogue.h"
#include "umbra/ui/types.h"

namespace umbra::ui {

struct TogglePlay {};
struct Play {};
struct Pause {};
struct SeekSteps {
  int steps = 0;
};
struct SeekToFraction {
  double fraction = 0;
};
struct ScrubBegin {
  double fraction = 0;
};
struct ScrubMove {
  double fraction = 0;
};
struct ScrubEnd {};
struct ScrubCancel {};
struct SetVolume {
  double volume = 0;
};
struct VolumeSteps {
  int steps = 0;
};
struct ToggleMute {};
struct ToggleFullscreen {};
struct ShowControls {};
struct HideControls {};
struct ToggleControls {};
struct PointerActivity {};
struct PointerEntered {};
struct PointerLeft {};
struct PointerTrackDistance {
  double distance_px = 0;
};
struct CycleTimeMode {};
struct Navigate {
  Direction direction = Direction::kLeft;
};
struct Back {};
struct ActivateFocused {};
struct Activate {
  ControlId id = ControlId::kPlayPause;
};
struct FocusControl {
  ControlId id = ControlId::kPlayPause;
};
struct FocusTraverse {
  bool backward = false;
};
struct FocusChrome {};
struct MoveFocus {
  Direction direction = Direction::kLeft;
};
struct OpenMenu {};
struct MenuNavigate {
  Direction direction = Direction::kDown;
};
struct MenuBack {};
struct MenuActivate {};
struct MenuPick {
  std::uint32_t index = 0;
};
struct SkipAd {};
struct OpenAdClickThrough {};
struct ActivateCustom {
  ControlId id = ControlId::kFirstCustom;
};
struct PassBack {};
struct EnterPip {};
struct ExitPip {};
struct TogglePip {};
struct CancelPip {};
struct AppBackgrounded {};
struct AppForegrounded {};
struct ToggleCaptions {};
struct SeekToLive {};

using Intent = std::variant<
    TogglePlay, Play, Pause, SeekSteps, SeekToFraction, ScrubBegin, ScrubMove,
    ScrubEnd, ScrubCancel, SetVolume, VolumeSteps, ToggleMute, ToggleFullscreen,
    ShowControls, HideControls, ToggleControls, PointerActivity, PointerEntered,
    PointerLeft, Navigate, Back, ActivateFocused, Activate, FocusControl,
    FocusTraverse, FocusChrome, MoveFocus, OpenMenu, MenuNavigate, MenuBack,
    MenuActivate, MenuPick, SkipAd, ActivateCustom, PassBack, EnterPip, ExitPip,
    TogglePip, CancelPip, AppBackgrounded, AppForegrounded, ToggleCaptions,
    SeekToLive, OpenAdClickThrough, PointerTrackDistance, CycleTimeMode>;

struct KeyboardInput {
  Intent intent;
};

struct LoadStarted {
  bool paused = true;
};
struct SourceCleared {
  bool paused = true;
};
struct CanPlay {};
struct PlaybackStarted {};
struct PlaybackPaused {};
struct Waiting {};
struct Seeking {};
struct Seeked {
  Micros position_us = 0;
};
struct TimeUpdate {
  Micros position_us = 0;
  Micros anchor_us = 0;
};
struct DurationChanged {
  Micros duration_us = 0;
  bool live = false;
};
struct SeekableChanged {
  Micros start_us = 0;
  Micros end_us = 0;
};
struct BufferedChanged {
  std::vector<TimeRange> ranges;
};
struct VolumeChanged {
  double volume = 1;
  bool muted = false;
};
struct RateChanged {
  double rate = 1;
  double resample_ratio = 1;
};
struct LiveEdgeChanged {
  bool at_live_edge = false;
};
struct PlaybackEnded {};
struct PlaybackFailed {
  base::ErrorCode code = base::ErrorCode::kPlayerInternal;
};
struct PlayRejected {};
struct PresentationChanged {
  PresentationMode mode = PresentationMode::kInline;
};
struct PresentationAvailabilityChanged {
  PresentationMode mode = PresentationMode::kInline;
  bool available = false;
};
struct AdBreakStarted {
  AdInputOwner owner = AdInputOwner::kUi;
  bool skippable = false;
  bool provider_owns_skip = false;
  std::int64_t countdown_seconds = 0;
  std::uint32_t pod_index = 0;
  std::uint32_t pod_size = 0;
  bool click_through = false;
};
struct AdPlaybackStarted {};
struct AdPlaybackPaused {};
struct AdPlaybackResumed {};
struct AdBufferingStarted {};
struct AdBufferingEnded {};
struct AdCountdownChanged {
  std::int64_t remaining_seconds = 0;
};
struct AdSkipAvailable {};
struct AdBreakEnded {};
struct AdMarkersChanged {
  std::vector<AdTimelineMarker> markers;
};
struct PictureChanged {
  PictureGeometry geometry;
  bool new_period = false;
};

struct CaptionsChanged {
  bool showing = false;
  bool animate = false;
};
struct FrameLate {};
struct SystemMotionChanged {
  bool reduced = false;
};
struct AnimationEnvironmentChanged {
  bool low_memory = false;
  bool power_saving = false;
  bool thermal = false;
  bool visible = true;
};

using EngineEvent = std::variant<
    LoadStarted, SourceCleared, CanPlay, PlaybackStarted, PlaybackPaused,
    Waiting, Seeking, Seeked, TimeUpdate, DurationChanged, SeekableChanged,
    BufferedChanged, VolumeChanged, RateChanged, PlaybackEnded, PlaybackFailed,
    PlayRejected, PresentationChanged, AdBreakStarted, AdPlaybackStarted,
    AdPlaybackPaused, AdPlaybackResumed, AdBufferingStarted, AdBufferingEnded,
    AdCountdownChanged, AdSkipAvailable, AdBreakEnded, LiveEdgeChanged,
    AdMarkersChanged, PictureChanged, CaptionsChanged, FrameLate,
    AnimationEnvironmentChanged, SystemMotionChanged,
    PresentationAvailabilityChanged>;

struct RegisterControl {
  std::string name;
  std::string label_key;
  std::string icon_token;
  Slot slot = Slot::kTrailing;
};
struct UpdateControl {
  std::string name;
  std::optional<bool> visible;
  std::optional<bool> enabled;
  std::optional<bool> pressed;
};
struct SetMenu {
  std::shared_ptr<const MenuNode> root;
};

using CatalogChange = std::variant<RegisterControl, UpdateControl, SetMenu>;

struct TimerFired {
  TimerKind kind = TimerKind::kAutoHide;
  std::uint64_t generation = 0;
};

using Input =
    std::variant<Intent, KeyboardInput, EngineEvent, CatalogChange, TimerFired>;

}

#endif
