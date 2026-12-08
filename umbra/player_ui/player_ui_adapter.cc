#include "umbra/player_ui/player_ui_adapter.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/time/time.h"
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
      absl::ToInt64Milliseconds(snapshot.Get(settings::kUiControlsSeekStepMs));
  config.volume_step = snapshot.Get(settings::kUiControlsVolumeStep);
  config.spinner_delay_ms =
      absl::ToInt64Milliseconds(snapshot.Get(settings::kUiSpinnerDelayMs));
  config.layout = layout;
  config.rtl = rtl;
  config.hidden_controls = snapshot.Get(settings::kUiControlsHidden);
  config.control_order = snapshot.Get(settings::kUiControlsOrder);
  config.pip_auto_enter = snapshot.Get(settings::kUiPipAutoEnter);
  config.pip_mirror_captions = snapshot.Get(settings::kUiPipMirrorCaptions);
  config.ads_show_countdown = snapshot.Get(settings::kAdsUiShowCountdown);
  config.ads_show_pod_position = snapshot.Get(settings::kAdsUiShowPodPosition);
  config.ads_keyboard_shortcuts =
      ToAdShortcuts(snapshot.Get(settings::kAdsUiKeyboardShortcutsDuringAds));
  config.default_seek_mode = snapshot.Get(settings::kPlaybackSeekDefaultMode) ==
                                     settings::PlaybackSeekDefaultMode::kFast
                                 ? ui::DefaultSeekMode::kFast
                                 : ui::DefaultSeekMode::kAccurate;
  return config;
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
