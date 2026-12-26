#include "umbra/player_ui/player_ui_adapter.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/port.h"
#include "umbra/pipeline/picture_info.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/ui/sizing.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::player_ui {
namespace {

constexpr double kMicrosPerSecond = 1'000'000.0;

std::vector<ui::TimeRange> ToRanges(const player::TimeRanges& ranges) {
  std::vector<ui::TimeRange> result;
  result.reserve(ranges.length());
  for (std::size_t index = 0; index < ranges.length(); ++index) {
    result.push_back({.start_us = SecondsToMicros(ranges.start(index)),
                      .end_us = SecondsToMicros(ranges.end(index))});
  }
  return result;
}

ui::AdKeyboardShortcuts ToAdShortcuts(
    settings::AdsUiKeyboardShortcutsDuringAds value) {
  switch (value) {
    case settings::AdsUiKeyboardShortcutsDuringAds::kNone:
      return ui::AdKeyboardShortcuts::kNone;
    case settings::AdsUiKeyboardShortcutsDuringAds::kMediaKeysOnly:
      return ui::AdKeyboardShortcuts::kMediaKeysOnly;
    case settings::AdsUiKeyboardShortcutsDuringAds::kAll:
      return ui::AdKeyboardShortcuts::kAll;
  }
  return ui::AdKeyboardShortcuts::kMediaKeysOnly;
}

ui::SizingConfig SizingFromSettings(const settings::Snapshot& snapshot) {
  ui::SizingConfig size;
  size.mode =
      snapshot.Get(settings::kUiSizeMode) == settings::UiSizeMode::kDynamic
          ? ui::SizeMode::kDynamic
          : ui::SizeMode::kFixed;
  size.aspect_ratio =
      ui::ParseAspectRatio(snapshot.Get(settings::kUiSizeAspectRatio))
          .value_or(ui::AspectRatio{});
  size.min_aspect_ratio = ui::ParseAspectRatio(
      snapshot.Get(settings::kUiSizeDynamicMinAspectRatio));
  size.max_aspect_ratio = ui::ParseAspectRatio(
      snapshot.Get(settings::kUiSizeDynamicMaxAspectRatio));
  size.follow_ads = snapshot.Get(settings::kUiSizeDynamicFollowAds);
  return size;
}

absl::Duration SeekStepFor(const settings::Snapshot& snapshot,
                           ui::Layout layout) {
  const bool television =
      layout == ui::Layout::kTv &&
      (snapshot.IsOverridden(settings::kUiTvSeekStepMs.Index()) ||
       !snapshot.IsOverridden(settings::kUiControlsSeekStepMs.Index()));
  return snapshot.Get(television ? settings::kUiTvSeekStepMs
                                 : settings::kUiControlsSeekStepMs);
}

ui::VideoFit ToVideoFit(settings::UiVideoFit value) {
  switch (value) {
    case settings::UiVideoFit::kContain:
      return ui::VideoFit::kContain;
    case settings::UiVideoFit::kCover:
      return ui::VideoFit::kCover;
    case settings::UiVideoFit::kStretch:
      return ui::VideoFit::kStretch;
  }
  return ui::VideoFit::kContain;
}

ui::VideoFillMode ToVideoFillMode(settings::UiVideoFillMode value) {
  return value == settings::UiVideoFillMode::kAmbient
             ? ui::VideoFillMode::kAmbient
             : ui::VideoFillMode::kSolid;
}

ui::TimeMode ToTimeMode(settings::UiTimeMode value) {
  switch (value) {
    case settings::UiTimeMode::kElapsedTotal:
      return ui::TimeMode::kElapsedTotal;
    case settings::UiTimeMode::kElapsedRemaining:
      return ui::TimeMode::kElapsedRemaining;
    case settings::UiTimeMode::kSplitTotal:
      return ui::TimeMode::kSplitTotal;
    case settings::UiTimeMode::kSplitRemaining:
      return ui::TimeMode::kSplitRemaining;
    case settings::UiTimeMode::kRemaining:
      return ui::TimeMode::kRemaining;
  }
  return ui::TimeMode::kElapsedTotal;
}

std::optional<ui::TimeMode> ParseTimeMode(std::string_view name) {
  constexpr std::array<std::pair<std::string_view, ui::TimeMode>, 5> kModes{
      {{"elapsed_total", ui::TimeMode::kElapsedTotal},
       {"elapsed_remaining", ui::TimeMode::kElapsedRemaining},
       {"split_total", ui::TimeMode::kSplitTotal},
       {"split_remaining", ui::TimeMode::kSplitRemaining},
       {"remaining", ui::TimeMode::kRemaining}}};
  for (const auto& [text, mode] : kModes) {
    if (text == name) {
      return mode;
    }
  }
  return std::nullopt;
}

std::vector<ui::TimeMode> ToTimeToggle(const std::vector<std::string>& names) {
  std::vector<ui::TimeMode> modes;
  for (const std::string& name : names) {
    if (const std::optional<ui::TimeMode> mode = ParseTimeMode(name)) {
      modes.push_back(*mode);
    }
  }
  return modes;
}

ui::ProgressRest ToProgressRest(settings::UiProgressRest value) {
  switch (value) {
    case settings::UiProgressRest::kHidden:
      return ui::ProgressRest::kHidden;
    case settings::UiProgressRest::kLine:
      return ui::ProgressRest::kLine;
    case settings::UiProgressRest::kBuffered:
      return ui::ProgressRest::kBuffered;
  }
  return ui::ProgressRest::kBuffered;
}

ui::ProgressWake ToProgressWake(settings::UiProgressWake value) {
  switch (value) {
    case settings::UiProgressWake::kAlways:
      return ui::ProgressWake::kAlways;
    case settings::UiProgressWake::kHover:
      return ui::ProgressWake::kHover;
    case settings::UiProgressWake::kProximity:
      return ui::ProgressWake::kProximity;
  }
  return ui::ProgressWake::kAlways;
}

ui::ProgressKnob ToProgressKnob(settings::UiProgressKnob value) {
  switch (value) {
    case settings::UiProgressKnob::kAlways:
      return ui::ProgressKnob::kAlways;
    case settings::UiProgressKnob::kAwake:
      return ui::ProgressKnob::kAwake;
    case settings::UiProgressKnob::kNever:
      return ui::ProgressKnob::kNever;
  }
  return ui::ProgressKnob::kAlways;
}

ui::ProgressPreview ToProgressPreview(settings::UiProgressPreview value) {
  switch (value) {
    case settings::UiProgressPreview::kNone:
      return ui::ProgressPreview::kNone;
    case settings::UiProgressPreview::kTime:
      return ui::ProgressPreview::kTime;
    case settings::UiProgressPreview::kThumbnail:
      return ui::ProgressPreview::kThumbnail;
  }
  return ui::ProgressPreview::kTime;
}

ui::MotionPreference ToMotionPreference(settings::UiMotionReduce value) {
  switch (value) {
    case settings::UiMotionReduce::kAlways:
      return ui::MotionPreference::kReduced;
    case settings::UiMotionReduce::kNever:
      return ui::MotionPreference::kFull;
    case settings::UiMotionReduce::kPlatform:
      break;
  }
  return ui::MotionPreference::kPlatform;
}

bool IsMenuTrack(const player::TextTrack& track) {
  return track.kind() == player::TextTrackKind::kSubtitles ||
         track.kind() == player::TextTrackKind::kCaptions;
}

}

ui::Micros SecondsToMicros(double seconds) {
  if (!std::isfinite(seconds)) {
    return 0;
  }
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max() - 2;
  constexpr auto kMin = std::numeric_limits<std::int64_t>::min() + 2;
  if (seconds >= static_cast<double>(kMax) / kMicrosPerSecond) {
    return kMax;
  }
  if (seconds <= static_cast<double>(kMin) / kMicrosPerSecond) {
    return kMin;
  }
  return static_cast<std::int64_t>(std::llround(seconds * kMicrosPerSecond));
}

ui::UiConfig UiConfigFromSettings(const player::Player& player,
                                  ui::Layout layout, bool rtl) {
  const settings::Snapshot snapshot =
      player::internal::SettingsAccess::Snapshot(player.settings());
  ui::UiConfig config;
  config.auto_hide_ms =
      absl::ToInt64Milliseconds(snapshot.Get(settings::kUiControlsAutoHideMs));
  config.seek_step_ms =
      absl::ToInt64Milliseconds(SeekStepFor(snapshot, layout));
  config.volume_step = snapshot.Get(settings::kUiControlsVolumeStep);
  config.spinner_delay_ms =
      absl::ToInt64Milliseconds(snapshot.Get(settings::kUiSpinnerDelayMs));
  config.layout = layout;
  config.rtl = rtl;
  config.mirror_control_bar = snapshot.Get(settings::kUiControlsRtlLayout) ==
                              settings::UiControlsRtlLayout::kMirror;
  config.hidden_controls = snapshot.Get(settings::kUiControlsHidden);
  config.control_order = snapshot.Get(settings::kUiControlsOrder);
  config.video_fit = ToVideoFit(snapshot.Get(settings::kUiVideoFit));
  config.video_fill_mode =
      ToVideoFillMode(snapshot.Get(settings::kUiVideoFillMode));
  config.video_fill_color = snapshot.Get(settings::kUiVideoFillColor);
  config.progress_rest =
      ToProgressRest(snapshot.Get(settings::kUiProgressRest));
  config.progress_wake =
      ToProgressWake(snapshot.Get(settings::kUiProgressWake));
  config.progress_proximity_px = snapshot.Get(settings::kUiProgressProximityPx);
  config.progress_knob =
      ToProgressKnob(snapshot.Get(settings::kUiProgressKnob));
  config.progress_segments = snapshot.Get(settings::kUiProgressSegments) ==
                                     settings::UiProgressSegments::kChapters
                                 ? ui::ProgressSegments::kChapters
                                 : ui::ProgressSegments::kNone;
  config.progress_preview =
      ToProgressPreview(snapshot.Get(settings::kUiProgressPreview));
  config.time_mode = ToTimeMode(snapshot.Get(settings::kUiTimeMode));
  config.time_toggle = ToTimeToggle(snapshot.Get(settings::kUiTimeToggle));
  config.controls_idle = snapshot.Get(settings::kUiControlsIdle) ==
                                 settings::UiControlsIdle::kProgress
                             ? ui::IdleMode::kProgress
                             : ui::IdleMode::kHidden;
  config.motion = ToMotionPreference(snapshot.Get(settings::kUiMotionReduce));
  config.pip_enabled = snapshot.Get(settings::kUiPipEnabled);
  config.pip_auto_enter = snapshot.Get(settings::kUiPipAutoEnter);
  config.pip_mirror_captions = snapshot.Get(settings::kUiPipMirrorCaptions);
  config.ads_show_countdown = snapshot.Get(settings::kAdsUiShowCountdown);
  config.ads_show_pod_position = snapshot.Get(settings::kAdsUiShowPodPosition);
  config.ads_keyboard_shortcuts =
      ToAdShortcuts(snapshot.Get(settings::kAdsUiKeyboardShortcutsDuringAds));
  config.size = SizingFromSettings(snapshot);
  config.default_seek_mode = snapshot.Get(settings::kPlaybackSeekDefaultMode) ==
                                     settings::PlaybackSeekDefaultMode::kFast
                                 ? ui::DefaultSeekMode::kFast
                                 : ui::DefaultSeekMode::kAccurate;
  return config;
}

std::string UiLayoutOverride(const player::Player& player, ui::Layout layout) {
  const settings::Snapshot snapshot =
      player::internal::SettingsAccess::Snapshot(player.settings());
  switch (layout) {
    case ui::Layout::kDesktop:
      return snapshot.Get(settings::kUiLayoutDesktop);
    case ui::Layout::kMobile:
      return snapshot.Get(settings::kUiLayoutMobile);
    case ui::Layout::kTv:
      return snapshot.Get(settings::kUiLayoutTv);
  }
  return {};
}

std::optional<bool> UiReducedMotionOverride(const player::Player& player) {
  switch (player::internal::SettingsAccess::Snapshot(player.settings())
              .Get(settings::kUiMotionReduce)) {
    case settings::UiMotionReduce::kAlways:
      return true;
    case settings::UiMotionReduce::kNever:
      return false;
    case settings::UiMotionReduce::kPlatform:
      break;
  }
  return std::nullopt;
}

bool IsUiConfigSetting(std::string_view key) {
  return key.starts_with("ui.") || key.starts_with("ads.ui.") ||
         key == "playback.seek.default_mode";
}

player::Subscription WatchUiConfig(player::Player& player, ui::Layout layout,
                                   bool rtl,
                                   std::function<void(ui::UiConfig)> apply) {
  return player::internal::PlayerAccess::AddSettingsListener(
      player,
      [&player, layout, rtl, apply = std::move(apply)](std::string_view key) {
        if (IsUiConfigSetting(key)) {
          apply(UiConfigFromSettings(player, layout, rtl));
        }
      });
}

bool IsThemeSelectionSetting(std::string_view key) {
  return key == "ui.theme.id" || key == "ui.theme.options" ||
         key == "ui.theme.signature";
}

player::Subscription WatchThemeSelection(player::Player& player,
                                         std::function<void()> changed) {
  return player::internal::PlayerAccess::AddSettingsListener(
      player, [changed = std::move(changed)](std::string_view key) {
        if (IsThemeSelectionSetting(key)) {
          changed();
        }
      });
}

std::shared_ptr<penumbra::CryptoProvider> ThemeCryptoProvider(
    player::Player& player) {
  const std::shared_ptr<penumbra::Port> port =
      player::internal::PlayerAccess::GetPort(player);
  return port == nullptr ? nullptr : port->GetCryptoProvider();
}

PlayerUiAdapter::PlayerUiAdapter(player::Player& player) : player_(player) {
  Forward<player::LoadStartEvent>(ui::PlayerSignal::kLoadStart);
  Forward<player::EmptiedEvent>(ui::PlayerSignal::kEmptied);
  Forward<player::CanPlayEvent>(ui::PlayerSignal::kCanPlay);
  Forward<player::PlayingEvent>(ui::PlayerSignal::kPlaying);
  Forward<player::PauseEvent>(ui::PlayerSignal::kPause);
  Forward<player::WaitingEvent>(ui::PlayerSignal::kWaiting);
  Forward<player::SeekingEvent>(ui::PlayerSignal::kSeeking);
  Forward<player::SeekedEvent>(ui::PlayerSignal::kSeeked);
  Forward<player::TimeUpdateEvent>(ui::PlayerSignal::kTimeUpdate);
  Forward<player::DurationChangeEvent>(ui::PlayerSignal::kDurationChange);
  Forward<player::ProgressEvent>(ui::PlayerSignal::kProgress);
  Forward<player::VolumeChangeEvent>(ui::PlayerSignal::kVolumeChange);
  Forward<player::RateChangeEvent>(ui::PlayerSignal::kRateChange);
  Forward<player::LiveEdgeChangeEvent>(ui::PlayerSignal::kLiveEdgeChange);
  Forward<player::ResizeEvent>(ui::PlayerSignal::kResize);
  Forward<player::EndedEvent>(ui::PlayerSignal::kEnded);
  Forward<player::ErrorEvent>(ui::PlayerSignal::kError);
  Forward<player::AudioTrackAddEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::AudioTrackRemoveEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::AudioTracksChangeEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::VideoTrackAddEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::VideoTrackRemoveEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::VideoTracksChangeEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::TextTrackAddEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::TextTrackRemoveEvent>(ui::PlayerSignal::kTracksChanged);
  Forward<player::TextTracksChangeEvent>(ui::PlayerSignal::kTracksChanged);
}

PlayerUiAdapter::~PlayerUiAdapter() {
  alive_.reset();
  subscriptions_.clear();
}

template <typename Event>
void PlayerUiAdapter::Forward(ui::PlayerSignal signal) {
  subscriptions_.push_back(player_.AddEventListener<Event>(
      [this, signal](const Event&) { Signal(signal); }));
}

void PlayerUiAdapter::Signal(ui::PlayerSignal signal) {
  if (observer_ != nullptr) {
    observer_->OnPlayerSignal(signal);
  }
}

void PlayerUiAdapter::SetObserver(Observer* observer) { observer_ = observer; }

void PlayerUiAdapter::Play() {
  player_.Play([this, alive = std::weak_ptr<int>(alive_)](
                   const player::PlayResult& result) {
    if (alive.expired()) {
      return;
    }
    if (result.code == player::PlayResultCode::kNotAllowed ||
        result.code == player::PlayResultCode::kNotSupported) {
      Signal(ui::PlayerSignal::kPlayRejected);
    }
  });
}

void PlayerUiAdapter::Pause() { player_.Pause(); }

void PlayerUiAdapter::Seek(ui::Micros position_us, bool precise) {
  const double seconds = static_cast<double>(position_us) / kMicrosPerSecond;
  if (precise) {
    static_cast<void>(player_.set_current_time(seconds));
  } else {
    static_cast<void>(player_.FastSeek(seconds));
  }
}

void PlayerUiAdapter::SetVolume(double volume) {
  static_cast<void>(player_.set_volume(volume));
}

void PlayerUiAdapter::SetMuted(bool muted) { player_.set_muted(muted); }

bool PlayerUiAdapter::SelectAudio(std::string_view id) {
  return player_.SelectAudioTrack(id);
}

bool PlayerUiAdapter::SelectQuality(std::string_view id) {
  return player_.SelectVideoTrack(id);
}

bool PlayerUiAdapter::SelectAutomaticQuality() {
  return player_.ClearVideoTrackSelection();
}

bool PlayerUiAdapter::SelectText(std::string_view id) {
  const player::TextTrackList& list = player_.text_tracks();
  std::shared_ptr<player::TextTrack> chosen;
  for (std::size_t index = 0; index < list.length(); ++index) {
    std::shared_ptr<player::TextTrack> track = list.item(index);
    if (track != nullptr && IsMenuTrack(*track) && track->id() == id) {
      chosen = std::move(track);
      break;
    }
  }
  if (chosen == nullptr) {
    return false;
  }
  HideText();
  chosen->set_mode(player::TextTrackMode::kShowing);
  return true;
}

void PlayerUiAdapter::HideText() {
  const player::TextTrackList& list = player_.text_tracks();
  for (std::size_t index = 0; index < list.length(); ++index) {
    const std::shared_ptr<player::TextTrack> track = list.item(index);
    if (track != nullptr && IsMenuTrack(*track) &&
        track->mode() != player::TextTrackMode::kDisabled) {
      track->set_mode(player::TextTrackMode::kDisabled);
    }
  }
}

void PlayerUiAdapter::SetRate(double rate) {
  static_cast<void>(player_.set_playback_rate(rate));
}

bool PlayerUiAdapter::SeekToLive() { return player_.SeekToLive(); }

ui::PlayerSample PlayerUiAdapter::Sample() const {
  ui::PlayerSample sample;
  sample.has_source = !player_.src().empty();
  sample.can_play =
      player_.ready_state() >= player::ReadyState::kHaveFutureData;
  sample.paused = player_.paused();
  sample.ended = player_.ended();
  sample.seeking = player_.seeking();
  sample.position_us = SecondsToMicros(player_.current_time());
  const double duration = player_.duration();
  sample.duration_known = !std::isnan(duration);
  sample.live = std::isinf(duration);
  sample.at_live_edge = sample.live && player_.is_at_live_edge();
  sample.duration_us = SecondsToMicros(duration);
  const player::TimeRanges seekable = player_.seekable();
  if (seekable.length() > 0U) {
    sample.seekable = ui::TimeRange{
        .start_us = SecondsToMicros(seekable.start(0)),
        .end_us = SecondsToMicros(seekable.end(seekable.length() - 1U))};
  }
  sample.buffered = ToRanges(player_.buffered());
  sample.volume = player_.volume();
  sample.muted = player_.muted();
  sample.rate = player_.playback_rate();
  if (const std::optional<player::MediaError> error = player_.error()) {
    sample.error = error->detail().code;
  }
  if (const std::optional<pipeline::PictureInfo> picture =
          player::internal::PlayerAccess::Picture(player_)) {
    sample.picture =
        ui::PictureGeometry{.display_width = picture->display_width,
                            .display_height = picture->display_height,
                            .sar_width = 1,
                            .sar_height = 1,
                            .rotation_degrees = 0,
                            .period = picture->period};
  }
  return sample;
}

ui::TrackCatalogue PlayerUiAdapter::Tracks() const {
  ui::TrackCatalogue tracks;
  for (const player::AudioTrack& track : player_.audio_tracks()) {
    tracks.audio.push_back({.id = track.id,
                            .label = track.label,
                            .language = track.language,
                            .selected = track.enabled});
  }
  for (const player::VideoTrack& track : player_.video_tracks()) {
    tracks.quality.push_back({.id = track.id,
                              .label = track.label,
                              .height = track.height,
                              .bitrate_bps = track.bitrate_bps});
  }
  const player::TextTrackList& list = player_.text_tracks();
  for (std::size_t index = 0; index < list.length(); ++index) {
    const std::shared_ptr<player::TextTrack> track = list.item(index);
    if (track == nullptr || !IsMenuTrack(*track)) {
      continue;
    }
    tracks.text.push_back(
        {.id = track->id(),
         .label = track->label(),
         .language = track->language(),
         .kind = track->kind() == player::TextTrackKind::kCaptions
                     ? ui::TextOptionKind::kCaptions
                     : ui::TextOptionKind::kSubtitles,
         .showing = track->mode() == player::TextTrackMode::kShowing});
  }
  tracks.rate = player_.playback_rate();
  return tracks;
}

}
