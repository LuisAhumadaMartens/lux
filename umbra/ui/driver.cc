#include "umbra/ui/driver.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/error_catalogue.h"
#include "umbra/base/tick_clock.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/keyboard_map.h"
#include "umbra/ui/player_menu.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {

bool IsHostEffect(const Effect& effect) {
  return std::holds_alternative<RequestPresentation>(effect) ||
         std::holds_alternative<BackToApp>(effect) ||
         std::holds_alternative<CustomAction>(effect) ||
         std::holds_alternative<MenuChoice>(effect) ||
         std::holds_alternative<SkipAdRequested>(effect) ||
         std::holds_alternative<AdClickThroughRequested>(effect) ||
         std::holds_alternative<AdPauseRequested>(effect) ||
         std::holds_alternative<AdResumeRequested>(effect) ||
         std::holds_alternative<SetCaptionMirroring>(effect);
}

UiDriver::UiDriver(const base::TickClock& clock, UiPlayer& player,
                   Options options)
    : player_(player),
      machine_(clock, std::move(options.config)),
      post_delayed_task_(std::move(options.post_delayed_task)),
      host_effect_capacity_(
          std::max<std::size_t>(options.host_effect_capacity, 1)) {
  assert(post_delayed_task_);
  machine_.SetFrameRequestHook(std::move(options.request_frame));
  player_.SetObserver(this);
  Attach();
}

UiDriver::~UiDriver() {
  alive_.reset();
  player_.SetObserver(nullptr);
}

void UiDriver::Dispatch(Input input) {
  pending_.push_back(std::move(input));
  Drain();
}

bool UiDriver::DispatchKey(std::string_view key) {
  const std::optional<Intent> intent = KeyToIntent(key);
  if (!intent) {
    return false;
  }
  Dispatch(KeyboardInput{.intent = *intent});
  return true;
}

void UiDriver::NotifyPresentation(PresentationMode mode) {
  Dispatch(EngineEvent{PresentationChanged{.mode = mode}});
}

void UiDriver::NotifyPresentationAvailable(PresentationMode mode,
                                           bool available) {
  Dispatch(EngineEvent{
      PresentationAvailabilityChanged{.mode = mode, .available = available}});
}

void UiDriver::SetDefaultSeekMode(DefaultSeekMode mode) {
  machine_.SetDefaultSeekMode(mode);
}

void UiDriver::SetConfig(UiConfig config) {
  machine_.SetConfig(std::move(config));
}

std::shared_ptr<const ViewModel> UiDriver::TakeSnapshot() {
  return machine_.TakeSnapshot();
}

const SequencedEffect* UiDriver::PeekHostEffect() const {
  return host_effects_.empty() ? nullptr : &host_effects_.front();
}

void UiDriver::PopHostEffect() {
  if (!host_effects_.empty()) {
    host_effects_.pop_front();
  }
}

void UiDriver::OnPlayerSignal(PlayerSignal signal) {
  switch (signal) {
    case PlayerSignal::kLoadStart:
      manual_quality_id_.clear();
      last_text_id_.clear();
      captions_sent_ = false;
      has_sent_ = false;
      Dispatch(EngineEvent{LoadStarted{.paused = player_.Sample().paused}});
      SyncMedia(player_.Sample());
      RefreshMenu();
      break;
    case PlayerSignal::kEmptied:
      manual_quality_id_.clear();
      last_text_id_.clear();
      captions_sent_ = false;
      has_sent_ = false;
      Dispatch(EngineEvent{SourceCleared{.paused = player_.Sample().paused}});
      RefreshMenu();
      break;
    case PlayerSignal::kCanPlay:
      SyncMedia(player_.Sample());
      Dispatch(EngineEvent{CanPlay{}});
      break;
    case PlayerSignal::kPlaying:
      Dispatch(EngineEvent{PlaybackStarted{}});
      break;
    case PlayerSignal::kPause:
      Dispatch(EngineEvent{PlaybackPaused{}});
      break;
    case PlayerSignal::kWaiting:
      Dispatch(EngineEvent{Waiting{}});
      break;
    case PlayerSignal::kSeeking:
      Dispatch(EngineEvent{Seeking{}});
      break;
    case PlayerSignal::kSeeked:
      Dispatch(
          EngineEvent{Seeked{.position_us = player_.Sample().position_us}});
      break;
    case PlayerSignal::kTimeUpdate: {
      const PlayerSample sample = player_.Sample();
      SyncRanges(sample);
      SyncPicture(sample);
      Dispatch(EngineEvent{TimeUpdate{.position_us = sample.position_us,
                                      .anchor_us = machine_.NowMicros()}});
      break;
    }
    case PlayerSignal::kDurationChange:
    case PlayerSignal::kResize:
    case PlayerSignal::kLiveEdgeChange:
    case PlayerSignal::kVolumeChange:
      SyncMedia(player_.Sample());
      break;
    case PlayerSignal::kRateChange:
      SyncMedia(player_.Sample());
      RefreshMenu();
      break;
    case PlayerSignal::kProgress:
      SyncRanges(player_.Sample());
      break;
    case PlayerSignal::kEnded:
      Dispatch(EngineEvent{PlaybackEnded{}});
      break;
    case PlayerSignal::kError:
      Dispatch(
          EngineEvent{PlaybackFailed{.code = player_.Sample().error.value_or(
                                         base::ErrorCode::kPlayerInternal)}});
      break;
    case PlayerSignal::kTracksChanged:
      RefreshMenu();
      break;
    case PlayerSignal::kPlayRejected:
      Dispatch(EngineEvent{PlayRejected{}});
      break;
  }
}

void UiDriver::Attach() {
  const PlayerSample sample = player_.Sample();
  if (sample.has_source) {
    Dispatch(EngineEvent{LoadStarted{.paused = sample.paused}});
  }
  SyncMedia(sample);
  RefreshMenu();
  if (!sample.has_source) {
    return;
  }
  if (sample.error) {
    Dispatch(EngineEvent{PlaybackFailed{.code = *sample.error}});
    return;
  }
  if (sample.can_play) {
    Dispatch(EngineEvent{CanPlay{}});
  }
  if (sample.can_play && !sample.paused) {
    Dispatch(EngineEvent{PlaybackStarted{}});
  }
  if (sample.seeking) {
    Dispatch(EngineEvent{Seeking{}});
  } else {
    Dispatch(EngineEvent{Seeked{.position_us = sample.position_us}});
  }
  if (sample.ended) {
    Dispatch(EngineEvent{PlaybackEnded{}});
  }
}

void UiDriver::Drain() {
  if (draining_) {
    return;
  }
  draining_ = true;
  while (!pending_.empty()) {
    const Input input = std::move(pending_.front());
    pending_.pop_front();
    std::vector<SequencedEffect> effects = machine_.Dispatch(input);
    for (SequencedEffect& effect : effects) {
      Apply(std::move(effect));
    }
  }
  draining_ = false;
}

void UiDriver::Apply(SequencedEffect sequenced) {
  if (std::holds_alternative<PlayerPlay>(sequenced.effect)) {
    player_.Play();
  } else if (std::holds_alternative<PlayerPause>(sequenced.effect)) {
    player_.Pause();
  } else if (const auto* seek = std::get_if<PlayerSeek>(&sequenced.effect)) {
    player_.Seek(seek->position_us, seek->precise);
  } else if (const auto* volume =
                 std::get_if<PlayerSetVolume>(&sequenced.effect)) {
    player_.SetVolume(volume->volume);
  } else if (const auto* muted =
                 std::get_if<PlayerSetMuted>(&sequenced.effect)) {
    player_.SetMuted(muted->muted);
  } else if (const auto* timer = std::get_if<StartTimer>(&sequenced.effect)) {
    ArmTimer(*timer);
  } else if (std::holds_alternative<PlayerSeekToLive>(sequenced.effect)) {
    static_cast<void>(player_.SeekToLive());
  } else if (std::holds_alternative<PlayerToggleCaptions>(sequenced.effect)) {
    ToggleCaptions();
  } else if (std::holds_alternative<MenuChoice>(sequenced.effect)) {
    ApplyMenuChoice(std::move(sequenced));
  } else {
    QueueHostEffect(std::move(sequenced));
  }
}

void UiDriver::ApplyMenuChoice(SequencedEffect sequenced) {
  const PlayerMenuChoice choice =
      ParsePlayerMenuChoice(std::get<MenuChoice>(sequenced.effect).item_id);
  switch (choice.action) {
    case PlayerMenuAction::kSelectAudio:
      static_cast<void>(player_.SelectAudio(choice.track_id));
      break;
    case PlayerMenuAction::kSelectQuality:
      if (player_.SelectQuality(choice.track_id)) {
        manual_quality_id_ = choice.track_id;
      }
      break;
    case PlayerMenuAction::kAutomaticQuality:
      if (player_.SelectAutomaticQuality()) {
        manual_quality_id_.clear();
      }
      break;
    case PlayerMenuAction::kSelectText:
      static_cast<void>(player_.SelectText(choice.track_id));
      break;
    case PlayerMenuAction::kHideText:
      player_.HideText();
      break;
    case PlayerMenuAction::kSetRate:
      player_.SetRate(choice.rate);
      break;
    case PlayerMenuAction::kNone:
      QueueHostEffect(std::move(sequenced));
      return;
  }
  RefreshMenu(true);
}

void UiDriver::QueueHostEffect(SequencedEffect sequenced) {
  if (host_effects_.size() >= host_effect_capacity_) {
    host_effects_.pop_front();
    ++dropped_host_effects_;
  }
  host_effects_.push_back(std::move(sequenced));
}

void UiDriver::ArmTimer(const StartTimer& timer) {
  post_delayed_task_(
      [this, alive = std::weak_ptr<int>(alive_), kind = timer.kind,
       generation = timer.generation] {
        if (alive.expired()) {
          return;
        }
        Dispatch(TimerFired{.kind = kind, .generation = generation});
      },
      timer.delay_us);
}

void UiDriver::SyncMedia(const PlayerSample& sample) {
  const bool first = !has_sent_;
  if (first) {
    sent_ = PlayerSample{};
    has_sent_ = true;
  }
  if (sample.duration_known &&
      (!sent_.duration_known || sent_.duration_us != sample.duration_us ||
       sent_.live != sample.live)) {
    sent_.duration_known = true;
    sent_.duration_us = sample.duration_us;
    sent_.live = sample.live;
    Dispatch(EngineEvent{DurationChanged{.duration_us = sample.duration_us,
                                         .live = sample.live}});
  }
  if (sample.live && (first || sent_.at_live_edge != sample.at_live_edge)) {
    sent_.at_live_edge = sample.at_live_edge;
    Dispatch(EngineEvent{LiveEdgeChanged{.at_live_edge = sample.at_live_edge}});
  }
  if (first || sent_.volume != sample.volume || sent_.muted != sample.muted) {
    sent_.volume = sample.volume;
    sent_.muted = sample.muted;
    Dispatch(EngineEvent{
        VolumeChanged{.volume = sample.volume, .muted = sample.muted}});
  }
  if (first || sent_.rate != sample.rate ||
      sent_.resample_ratio != sample.resample_ratio) {
    sent_.rate = sample.rate;
    sent_.resample_ratio = sample.resample_ratio;
    Dispatch(EngineEvent{RateChanged{.rate = sample.rate,
                                     .resample_ratio = sample.resample_ratio}});
  }
  SyncPicture(sample);
  SyncRanges(sample);
}

void UiDriver::SyncPicture(const PlayerSample& sample) {
  const bool in_break = InAdBreak(machine_.State());
  const bool left_break = sent_picture_in_break_ && !in_break;
  const Picture& latched = machine_.State().picture;
  const bool ad_latch_wanted = in_break && (!latched.ad || latched.ad_stale);
  if (!sample.picture ||
      (sent_.picture == sample.picture && !left_break && !ad_latch_wanted)) {
    return;
  }
  const std::uint64_t period = sample.picture->period;
  const bool new_period =
      in_break ? !sent_.picture || sent_.picture->period != period
               : sent_content_period_ != period;
  if (!in_break) {
    sent_content_period_ = period;
  }
  sent_.picture = sample.picture;
  sent_picture_in_break_ = in_break;
  Dispatch(EngineEvent{
      PictureChanged{.geometry = *sample.picture, .new_period = new_period}});
}

void UiDriver::RefreshPicture() { SyncPicture(player_.Sample()); }

void UiDriver::SyncRanges(const PlayerSample& sample) {
  if (!has_sent_) {
    SyncMedia(sample);
    return;
  }
  if (sample.seekable && sent_.seekable != sample.seekable) {
    sent_.seekable = sample.seekable;
    Dispatch(EngineEvent{SeekableChanged{.start_us = sample.seekable->start_us,
                                         .end_us = sample.seekable->end_us}});
  }
  if (sent_.buffered != sample.buffered) {
    sent_.buffered = sample.buffered;
    Dispatch(EngineEvent{BufferedChanged{.ranges = sample.buffered}});
  }
}

void UiDriver::ToggleCaptions() {
  const TrackCatalogue tracks = player_.Tracks();
  if (tracks.text.empty()) {
    return;
  }
  const auto showing = std::ranges::find_if(
      tracks.text, [](const TextOption& option) { return option.showing; });
  if (showing != tracks.text.end()) {
    last_text_id_ = showing->id;
    player_.HideText();
  } else {
    const auto last =
        std::ranges::find_if(tracks.text, [this](const TextOption& option) {
          return option.id == last_text_id_;
        });
    const TextOption& target =
        last != tracks.text.end() ? *last : tracks.text.front();
    static_cast<void>(player_.SelectText(target.id));
  }
  RefreshMenu(true);
}

void UiDriver::RefreshMenu(bool animate_captions) {
  const TrackCatalogue tracks = player_.Tracks();
  bool captions = false;
  for (const TextOption& option : tracks.text) {
    if (option.showing) {
      last_text_id_ = option.id;
      captions = true;
    }
  }
  if (captions != captions_sent_) {
    captions_sent_ = captions;
    Dispatch(EngineEvent{
        CaptionsChanged{.showing = captions, .animate = animate_captions}});
  }
  std::shared_ptr<const MenuNode> menu =
      BuildPlayerMenu(tracks, manual_quality_id_);
  if (menu_ != nullptr && *menu_ == *menu) {
    return;
  }
  menu_ = menu;
  Dispatch(CatalogChange{SetMenu{.root = std::move(menu)}});
}

}
