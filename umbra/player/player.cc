#include "umbra/player/player.h"

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/subtitle_charset.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/interface/url_player.h"
#include "penumbra/interface/url_player_types.h"
#include "umbra/ads/ad_clock.h"
#include "umbra/ads/ad_timeline.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/tick_clock.h"
#include "umbra/drm/clear_key.h"
#include "umbra/drm/drm.h"
#include "umbra/drm/license_exchange.h"
#include "umbra/drm/managed_clear_key.h"
#include "umbra/fetch/backoff.h"
#include "umbra/observability/category.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/observability/evidence_log.h"
#include "umbra/observability/log.h"
#include "umbra/observability/metrics.h"
#include "umbra/observability/port_sink.h"
#include "umbra/observability/statistics_model.h"
#include "umbra/observability/trace.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/event_queue.h"
#include "umbra/pipeline/live_timeline_builder.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/picture_info.h"
#include "umbra/pipeline/playback_path.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/url_player_emulation.h"
#include "umbra/pipeline/url_player_emulation_table.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/can_play_type.h"
#include "umbra/player/caption_fonts.h"
#include "umbra/player/events.h"
#include "umbra/player/linear_ad_playback.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/observability.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player_access.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/statistics.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/player/tracks.h"
#include "umbra/player/url_text_tracks.h"
#include "umbra/player/video_fill.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/setting_types.h"
#include "umbra/settings/setting_value.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/source/source_type.h"

namespace umbra::player {
namespace {

constexpr double kMicrosecondsPerSecond = 1e6;
constexpr double kMaxMicroseconds = 9.0e18;

settings::Platform CurrentPlatform() {
  return static_cast<settings::Platform>(LUX_SETTINGS_PLATFORM);
}

double ToSeconds(penumbra::MediaTime time) {
  if (time.is_unknown()) {
    return std::numeric_limits<double>::quiet_NaN();
  }
  if (time.is_infinite()) {
    return time > penumbra::MediaTime::Zero()
               ? std::numeric_limits<double>::infinity()
               : -std::numeric_limits<double>::infinity();
  }
  return static_cast<double>(time.InMicroseconds()) / kMicrosecondsPerSecond;
}

penumbra::MediaTime FromSeconds(double seconds) {
  const double micros = std::clamp(seconds * kMicrosecondsPerSecond,
                                   -kMaxMicroseconds, kMaxMicroseconds);
  return penumbra::MediaTime::FromMicroseconds(
      static_cast<int64_t>(std::llround(micros)));
}

penumbra::MediaTime FromProviderSeconds(double seconds) {
  if (std::isnan(seconds)) {
    return penumbra::MediaTime::Unknown();
  }
  if (std::isinf(seconds)) {
    return seconds > 0.0 ? penumbra::MediaTime::Infinite()
                         : penumbra::MediaTime::NegativeInfinite();
  }
  return FromSeconds(seconds);
}

class PublicTimeMapping final : public ads::ProviderTimeMapping {
 public:
  explicit PublicTimeMapping(std::shared_ptr<const AdTimeMapping> mapping)
      : mapping_(std::move(mapping)) {}

  [[nodiscard]] bool HasMapping() const override {
    return mapping_ != nullptr && mapping_->HasMapping();
  }

  [[nodiscard]] penumbra::MediaTime ContentTimeForStreamTime(
      penumbra::MediaTime stream_time) const override {
    return FromProviderSeconds(
        mapping_->ContentTimeForStreamTime(ToSeconds(stream_time)));
  }

  [[nodiscard]] penumbra::MediaTime StreamTimeForContentTime(
      penumbra::MediaTime content_time) const override {
    return FromProviderSeconds(
        mapping_->StreamTimeForContentTime(ToSeconds(content_time)));
  }

  [[nodiscard]] std::optional<ads::TimelineBreak> PreviousBreakForStreamTime(
      penumbra::MediaTime stream_time) const override {
    const std::optional<AdBreakInfo> previous =
        mapping_->PreviousBreakForStreamTime(ToSeconds(stream_time));
    if (!previous.has_value() || !std::isfinite(previous->start) ||
        !std::isfinite(previous->end) || previous->end < previous->start ||
        !std::isfinite(previous->content_start) ||
        !std::isfinite(previous->content_resume)) {
      return std::nullopt;
    }
    return ads::TimelineBreak{
        .id = previous->id,
        .stream_start = FromSeconds(previous->start),
        .stream_end = FromSeconds(previous->end),
        .content_start = FromSeconds(previous->content_start),
        .content_resume = FromSeconds(previous->content_resume)};
  }

 private:
  std::shared_ptr<const AdTimeMapping> mapping_;
};

std::optional<std::chrono::system_clock::time_point> ToPublicDate(
    std::optional<absl::Time> date) {
  using TimePoint = std::chrono::system_clock::time_point;
  if (!date.has_value() || *date < absl::FromChrono(TimePoint::min()) ||
      *date > absl::FromChrono(TimePoint::max())) {
    return std::nullopt;
  }
  return absl::ToChronoTime(*date);
}

MediaErrorCode ToPublic(pipeline::MediaErrorCode code) {
  switch (code) {
    case pipeline::MediaErrorCode::kAborted:
      return MediaErrorCode::kAborted;
    case pipeline::MediaErrorCode::kNetwork:
      return MediaErrorCode::kNetwork;
    case pipeline::MediaErrorCode::kNone:
    case pipeline::MediaErrorCode::kDecode:
      return MediaErrorCode::kDecode;
    case pipeline::MediaErrorCode::kSrcNotSupported:
      return MediaErrorCode::kSrcNotSupported;
  }
  return MediaErrorCode::kDecode;
}

penumbra::HardwarePreference ToHardwarePreference(
    settings::DecodePreferHardware preference) {
  switch (preference) {
    case settings::DecodePreferHardware::kAuto:
      return penumbra::HardwarePreference::kAuto;
    case settings::DecodePreferHardware::kAlways:
      return penumbra::HardwarePreference::kAlways;
    case settings::DecodePreferHardware::kNever:
      return penumbra::HardwarePreference::kNever;
  }
  return penumbra::HardwarePreference::kAuto;
}

penumbra::DisplayRateMatch ToDisplayRateMatch(
    settings::PlaybackDisplayRateMatch rate_match) {
  switch (rate_match) {
    case settings::PlaybackDisplayRateMatch::kOff:
      return penumbra::DisplayRateMatch::kOff;
    case settings::PlaybackDisplayRateMatch::kSeamless:
      return penumbra::DisplayRateMatch::kSeamless;
    case settings::PlaybackDisplayRateMatch::kAlways:
      return penumbra::DisplayRateMatch::kAlways;
  }
  return penumbra::DisplayRateMatch::kSeamless;
}

penumbra::HdrOutputMode ToHdrOutputMode(settings::VideoHdrMode mode) {
  switch (mode) {
    case settings::VideoHdrMode::kAuto:
      return penumbra::HdrOutputMode::kAuto;
    case settings::VideoHdrMode::kSdr:
      return penumbra::HdrOutputMode::kSdr;
  }
  return penumbra::HdrOutputMode::kAuto;
}

penumbra::ToneMappingAlgorithm ToToneMappingAlgorithm(
    settings::VideoToneMappingAlgorithm algorithm) {
  switch (algorithm) {
    case settings::VideoToneMappingAlgorithm::kBt2390:
      return penumbra::ToneMappingAlgorithm::kBt2390;
    case settings::VideoToneMappingAlgorithm::kClip:
      return penumbra::ToneMappingAlgorithm::kClip;
  }
  return penumbra::ToneMappingAlgorithm::kBt2390;
}

penumbra::VideoFit ToVideoFit(settings::UiVideoFit fit) {
  switch (fit) {
    case settings::UiVideoFit::kContain:
      return penumbra::VideoFit::kContain;
    case settings::UiVideoFit::kCover:
      return penumbra::VideoFit::kCover;
    case settings::UiVideoFit::kStretch:
      return penumbra::VideoFit::kStretch;
  }
  return penumbra::VideoFit::kContain;
}

penumbra::AudioSessionSettings ReadAudioSessionSettings(
    const settings::Snapshot& snapshot) {
  penumbra::AudioSessionSettings result;
  result.manage = snapshot.Get(settings::kAudioSessionManage);
  switch (snapshot.Get(settings::kAudioSessionCategory)) {
    case settings::AudioSessionCategory::kPlayback:
      result.category = penumbra::AudioSessionCategory::kPlayback;
      break;
    case settings::AudioSessionCategory::kAmbient:
      result.category = penumbra::AudioSessionCategory::kAmbient;
      break;
  }
  switch (snapshot.Get(settings::kAudioSessionMode)) {
    case settings::AudioSessionMode::kMoviePlayback:
      result.mode = penumbra::AudioSessionMode::kMoviePlayback;
      break;
    case settings::AudioSessionMode::kDefault:
      result.mode = penumbra::AudioSessionMode::kDefault;
      break;
    case settings::AudioSessionMode::kSpokenAudio:
      result.mode = penumbra::AudioSessionMode::kSpokenAudio;
      break;
  }
  switch (snapshot.Get(settings::kAudioSessionRouteSharingPolicy)) {
    case settings::AudioSessionRouteSharingPolicy::kDefault:
      result.route_sharing_policy = penumbra::AudioRouteSharingPolicy::kDefault;
      break;
    case settings::AudioSessionRouteSharingPolicy::kLongFormVideo:
      result.route_sharing_policy =
          penumbra::AudioRouteSharingPolicy::kLongFormVideo;
      break;
  }
  result.resume_after_interruption =
      snapshot.Get(settings::kAudioResumeAfterInterruption);
  result.pause_on_route_loss = snapshot.Get(settings::kAudioPauseOnRouteLoss);
  return result;
}

struct Listener {
  EventType type = EventType::kLoadStart;
  std::function<void(const std::any&)> callback;
  bool active = true;
};

struct Registry {
  std::vector<std::shared_ptr<Listener>> listeners;
};

struct TimedMetadataQueue {
  std::mutex mutex;
  std::uint64_t generation = 0;
  std::vector<TimedMetadata> items;
};

constexpr std::size_t kMaxRememberedEmsg = 1024;

struct EmsgKey {
  std::string scheme;
  std::string value;
  std::uint32_t id = 0;

  friend bool operator==(const EmsgKey&, const EmsgKey&) = default;
};

EmsgKey KeyOf(const TimedMetadata& metadata) {
  return {
      .scheme = metadata.scheme, .value = metadata.value, .id = metadata.id};
}

struct TimedMetadataListener {
  std::function<void(const TimedMetadata&)> callback;
  bool active = true;
};

struct TimedMetadataListeners {
  std::vector<std::shared_ptr<TimedMetadataListener>> listeners;
};

struct AdRestrictionListener {
  std::function<void(const AdRestriction&)> callback;
  bool active = true;
};

struct AdRestrictionListeners {
  std::vector<std::shared_ptr<AdRestrictionListener>> listeners;
};

struct BreakRules {
  std::optional<double> skip_control_offset;
  std::optional<double> skip_control_duration;
  bool skip = false;
  bool jump = false;
};

bool ValidSkipControl(std::optional<double> offset,
                      std::optional<double> duration) {
  if (offset.has_value() && (!std::isfinite(*offset) || *offset < 0.0)) {
    return false;
  }
  return !duration.has_value() ||
         (offset.has_value() && std::isfinite(*duration) && *duration > 0.0);
}

struct SettingsListener {
  std::function<void(std::string_view)> callback;
  bool active = true;
};

struct SettingsListeners {
  std::vector<std::shared_ptr<SettingsListener>> listeners;
};

constexpr absl::Duration kEvidenceDrainInterval = absl::Milliseconds(100);

class EvidenceStream {
 public:
  explicit EvidenceStream(std::function<void(std::string_view)> sink)
      : sink_(std::move(sink)),
        log_(std::make_shared<observability::EvidenceLog>()) {}
  EvidenceStream(const EvidenceStream&) = delete;
  EvidenceStream& operator=(const EvidenceStream&) = delete;
  ~EvidenceStream() { Drain(); }

  [[nodiscard]] const std::shared_ptr<observability::EvidenceLog>& Log() const {
    return log_;
  }

  void Drain() {
    if (!header_written_) {
      header_written_ = true;
      sink_(observability::FormatEvidenceHeader(
          {.producer = "umbra", .metadata = {}}));
    }
    records_.clear();
    log_->Drain(records_);
    for (const penumbra::EvidenceRecord& record : records_) {
      sink_(observability::FormatEvidenceRecord(record));
    }
  }

 private:
  std::function<void(std::string_view)> sink_;
  std::shared_ptr<observability::EvidenceLog> log_;
  std::vector<penumbra::EvidenceRecord> records_;
  bool header_written_ = false;
};

EventType ToEventType(pipeline::MediaEventType type) {
  using pipeline::MediaEventType;
  switch (type) {
    case MediaEventType::kLoadStart:
      return EventType::kLoadStart;
    case MediaEventType::kProgress:
      return EventType::kProgress;
    case MediaEventType::kSuspend:
      return EventType::kSuspend;
    case MediaEventType::kAbort:
      return EventType::kAbort;
    case MediaEventType::kEmptied:
      return EventType::kEmptied;
    case MediaEventType::kLoadedMetadata:
      return EventType::kLoadedMetadata;
    case MediaEventType::kLoadedData:
      return EventType::kLoadedData;
    case MediaEventType::kCanPlay:
      return EventType::kCanPlay;
    case MediaEventType::kCanPlayThrough:
      return EventType::kCanPlayThrough;
    case MediaEventType::kPlaying:
      return EventType::kPlaying;
    case MediaEventType::kWaiting:
      return EventType::kWaiting;
    case MediaEventType::kSeeking:
      return EventType::kSeeking;
    case MediaEventType::kSeeked:
      return EventType::kSeeked;
    case MediaEventType::kEnded:
      return EventType::kEnded;
    case MediaEventType::kDurationChange:
      return EventType::kDurationChange;
    case MediaEventType::kTimeUpdate:
      return EventType::kTimeUpdate;
    case MediaEventType::kPlay:
      return EventType::kPlay;
    case MediaEventType::kPause:
      return EventType::kPause;
    case MediaEventType::kRateChange:
      return EventType::kRateChange;
    case MediaEventType::kVolumeChange:
      return EventType::kVolumeChange;
    case MediaEventType::kStalled:
      return EventType::kStalled;
    case MediaEventType::kResize:
      return EventType::kResize;
    case MediaEventType::kError:
      return EventType::kError;
    case MediaEventType::kWarning:
      return EventType::kWarning;
    case MediaEventType::kAudioTrackAdd:
      return EventType::kAudioTrackAdd;
    case MediaEventType::kAudioTrackRemove:
      return EventType::kAudioTrackRemove;
    case MediaEventType::kAudioTracksChange:
      return EventType::kAudioTracksChange;
    case MediaEventType::kVideoTrackAdd:
      return EventType::kVideoTrackAdd;
    case MediaEventType::kVideoTrackRemove:
      return EventType::kVideoTrackRemove;
    case MediaEventType::kVideoTracksChange:
      return EventType::kVideoTracksChange;
    case MediaEventType::kTextTrackAdd:
      return EventType::kTextTrackAdd;
    case MediaEventType::kTextTrackRemove:
      return EventType::kTextTrackRemove;
    case MediaEventType::kTextTracksChange:
      return EventType::kTextTracksChange;
    case MediaEventType::kLiveEdgeChange:
      return EventType::kLiveEdgeChange;
    case MediaEventType::kKeyStatusChange:
      return EventType::kKeyStatusChange;
    case MediaEventType::kDrmSessionUpdate:
      return EventType::kDrmSessionUpdate;
  }
  return EventType::kError;
}

std::unique_ptr<EvidenceStream> MakeEvidenceStream(
    std::function<void(std::string_view)> sink) {
  if (!sink) {
    return nullptr;
  }
  return std::make_unique<EvidenceStream>(std::move(sink));
}

ElementState ToElementState(const pipeline::MediaElementState& state) {
  return {.network_state = state.network,
          .ready_state = state.ready,
          .paused = state.paused,
          .seeking = state.seeking,
          .ended = state.ended,
          .current_time = ToSeconds(state.current_time),
          .duration = ToSeconds(state.duration)};
}

template <typename Event>
void Notify(const Registry& registry, const Event& event,
            const std::weak_ptr<int>& alive) {
  const std::vector<std::shared_ptr<Listener>> snapshot = registry.listeners;
  for (const std::shared_ptr<Listener>& listener : snapshot) {
    if (listener->active && listener->type == Event::kType) {
      listener->callback(std::any(event));
      if (alive.expired()) {
        return;
      }
    }
  }
}

template <typename Event>
void NotifyPlain(const Registry& registry, const pipeline::MediaEvent& event,
                 const std::weak_ptr<int>& alive) {
  Event typed;
  typed.state = ToElementState(event.state);
  Notify(registry, typed, alive);
}

KeyStatus ToPublicKeyStatus(drm::KeyStatus status) {
  switch (status) {
    case drm::KeyStatus::kUsable:
      return KeyStatus::kUsable;
    case drm::KeyStatus::kExpired:
      return KeyStatus::kExpired;
    case drm::KeyStatus::kReleased:
      return KeyStatus::kReleased;
    case drm::KeyStatus::kOutputRestricted:
      return KeyStatus::kOutputRestricted;
    case drm::KeyStatus::kOutputDownscaled:
      return KeyStatus::kOutputDownscaled;
    case drm::KeyStatus::kStatusPending:
      return KeyStatus::kStatusPending;
    case drm::KeyStatus::kInternalError:
      return KeyStatus::kInternalError;
  }
  return KeyStatus::kInternalError;
}

template <typename Event>
void NotifyDrm(const Registry& registry, const pipeline::MediaEvent& event,
               const std::weak_ptr<int>& alive) {
  Event typed;
  typed.state = ToElementState(event.state);
  if (event.drm_session.has_value()) {
    typed.session = *event.drm_session;
  }
  Notify(registry, typed, alive);
}

void Deliver(const pipeline::MediaEvent& event, const Registry& registry,
             const std::weak_ptr<int>& alive) {
  using pipeline::MediaEventType;
  switch (event.type) {
    case MediaEventType::kLoadStart:
      NotifyPlain<LoadStartEvent>(registry, event, alive);
      break;
    case MediaEventType::kProgress:
      NotifyPlain<ProgressEvent>(registry, event, alive);
      break;
    case MediaEventType::kSuspend:
      NotifyPlain<SuspendEvent>(registry, event, alive);
      break;
    case MediaEventType::kAbort:
      NotifyPlain<AbortEvent>(registry, event, alive);
      break;
    case MediaEventType::kEmptied:
      NotifyPlain<EmptiedEvent>(registry, event, alive);
      break;
    case MediaEventType::kLoadedMetadata:
      NotifyPlain<LoadedMetadataEvent>(registry, event, alive);
      break;
    case MediaEventType::kLoadedData:
      NotifyPlain<LoadedDataEvent>(registry, event, alive);
      break;
    case MediaEventType::kCanPlay:
      NotifyPlain<CanPlayEvent>(registry, event, alive);
      break;
    case MediaEventType::kCanPlayThrough:
      NotifyPlain<CanPlayThroughEvent>(registry, event, alive);
      break;
    case MediaEventType::kPlaying:
      NotifyPlain<PlayingEvent>(registry, event, alive);
      break;
    case MediaEventType::kWaiting:
      NotifyPlain<WaitingEvent>(registry, event, alive);
      break;
    case MediaEventType::kSeeking:
      NotifyPlain<SeekingEvent>(registry, event, alive);
      break;
    case MediaEventType::kSeeked:
      NotifyPlain<SeekedEvent>(registry, event, alive);
      break;
    case MediaEventType::kEnded:
      NotifyPlain<EndedEvent>(registry, event, alive);
      break;
    case MediaEventType::kDurationChange:
      NotifyPlain<DurationChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kTimeUpdate:
      NotifyPlain<TimeUpdateEvent>(registry, event, alive);
      break;
    case MediaEventType::kPlay:
      NotifyPlain<PlayEvent>(registry, event, alive);
      break;
    case MediaEventType::kPause:
      NotifyPlain<PauseEvent>(registry, event, alive);
      break;
    case MediaEventType::kRateChange:
      NotifyPlain<RateChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kVolumeChange:
      NotifyPlain<VolumeChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kStalled:
      NotifyPlain<StalledEvent>(registry, event, alive);
      break;
    case MediaEventType::kResize:
      NotifyPlain<ResizeEvent>(registry, event, alive);
      break;
    case MediaEventType::kError: {
      ErrorEvent typed;
      typed.state = ToElementState(event.state);
      typed.error = MediaError(
          ToPublic(event.state.error),
          event.detail.has_value() ? *event.detail : base::ErrorDetail());
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kWarning: {
      WarningEvent typed;
      typed.state = ToElementState(event.state);
      typed.detail =
          event.detail.has_value() ? *event.detail : base::ErrorDetail();
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kAudioTrackAdd: {
      AudioTrackAddEvent typed;
      typed.state = ToElementState(event.state);
      typed.track_id = event.track_id;
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kAudioTrackRemove: {
      AudioTrackRemoveEvent typed;
      typed.state = ToElementState(event.state);
      typed.track_id = event.track_id;
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kAudioTracksChange:
      NotifyPlain<AudioTracksChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kVideoTrackAdd: {
      VideoTrackAddEvent typed;
      typed.state = ToElementState(event.state);
      typed.track_id = event.track_id;
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kVideoTrackRemove: {
      VideoTrackRemoveEvent typed;
      typed.state = ToElementState(event.state);
      typed.track_id = event.track_id;
      Notify(registry, typed, alive);
      break;
    }
    case MediaEventType::kVideoTracksChange:
      NotifyPlain<VideoTracksChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kTextTrackAdd:
      NotifyPlain<TextTrackAddEvent>(registry, event, alive);
      break;
    case MediaEventType::kTextTrackRemove:
      NotifyPlain<TextTrackRemoveEvent>(registry, event, alive);
      break;
    case MediaEventType::kTextTracksChange:
      NotifyPlain<TextTracksChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kLiveEdgeChange:
      NotifyPlain<LiveEdgeChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kKeyStatusChange:
      NotifyDrm<KeyStatusChangeEvent>(registry, event, alive);
      break;
    case MediaEventType::kDrmSessionUpdate:
      NotifyDrm<DrmSessionUpdateEvent>(registry, event, alive);
      break;
  }
}

}

class Settings::Impl {
 public:
  explicit Impl(settings::Platform platform, bool nearest_fast_seek = false)
      : store_(settings::GetRegistry(), platform) {
    if (nearest_fast_seek) {
      const absl::Status status = store_.Set(
          settings::Layer::kPortDefault, settings::kPlaybackSeekFastModeSnap,
          settings::PlaybackSeekFastModeSnap::kNearest);
      if (!status.ok()) {
        const std::string message = absl::StrCat(
            "Cannot configure the fast seek default: ", status.ToString(),
            "\n");
        static_cast<void>(std::fputs(message.c_str(), stderr));
        std::abort();
      }
    }
    if (platform == settings::Platform::kWeb) {
      const absl::Status status =
          store_.Set(settings::Layer::kPortDefault, settings::kNetworkCmcdMode,
                     settings::NetworkCmcdMode::kQuery);
      if (!status.ok()) {
        const std::string message = absl::StrCat(
            "Cannot configure web CMCD default: ", status.ToString(), "\n");
        static_cast<void>(std::fputs(message.c_str(), stderr));
        std::abort();
      }
    }
  }

  settings::Store& Store() { return store_; }
  const settings::Store& Store() const { return store_; }

  std::optional<base::ErrorDetail> SetTyped(settings::Layer layer,
                                            std::string_view key,
                                            const SettingValue& value) {
    return FinishChange(key, store_.SetTyped(layer, key, value));
  }

  absl::Status SetFromString(settings::Layer layer, std::string_view key,
                             std::string_view value) {
    absl::Status status = store_.SetFromString(layer, key, value);
    if (!status.ok()) {
      return status;
    }
    NotifyChange(key);
    return absl::OkStatus();
  }

  absl::Status ReplaceTheme(std::string_view json) {
    const settings::Snapshot before = store_.TakeSnapshot();
    absl::Status status = store_.ReplaceThemeJson(json);
    if (status.ok()) {
      NotifyChangesSince(before);
    }
    return status;
  }

  void ClearTheme() {
    const settings::Snapshot before = store_.TakeSnapshot();
    store_.ClearTheme();
    NotifyChangesSince(before);
  }

  void NotifyChangesSince(const settings::Snapshot& before) {
    const settings::Snapshot after = store_.TakeSnapshot();
    const auto& schema = store_.Schema().settings;
    for (std::size_t index = 0; index < schema.size(); ++index) {
      if (before.GetValue(index) != after.GetValue(index)) {
        NotifyChange(schema[index].name);
      }
    }
  }

  std::optional<base::ErrorDetail> ResetUser(std::string_view key) {
    return FinishChange(key, store_.Reset(settings::Layer::kUser, key));
  }

  std::optional<base::ErrorDetail> FinishChange(std::string_view key,
                                                const absl::Status& status) {
    if (!status.ok()) {
      return base::ErrorDetail(base::ErrorCode::kSettingsInvalid,
                               base::ErrorCategory::kPlayer,
                               base::ErrorSeverity::kFatal, false,
                               {{"key", std::string(key)},
                                {"reason", std::string(status.message())}},
                               nullptr);
    }
    NotifyChange(key);
    return std::nullopt;
  }

  void NotifyChange(std::string_view key) {
    if (!change_handler_) {
      return;
    }
    const auto found = settings::FindSetting(store_.Schema(), key);
    if (found.has_value()) {
      change_handler_(store_.Schema().settings[found->index].name,
                      store_.TakeSnapshot().GetValue(found->index));
    }
  }

  std::function<void(std::string_view, const SettingValue&)> change_handler_;

 private:
  settings::Store store_;
};

namespace {

class ControlSequence final : public base::SequencedTaskRunner {
 public:
  explicit ControlSequence(std::shared_ptr<penumbra::ControlTaskRunner> control)
      : control_(std::move(control)) {}

  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return control_->RunsTasksInCurrentSequence();
  }

 protected:
  bool DoPostTask(Task task, absl::Duration delay,
                  std::source_location posted_from) override {
    static_cast<void>(posted_from);
    return control_->PostTask(std::move(task), delay).ok();
  }

 private:
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
};

std::optional<TraceCategory> ToTraceCategory(std::string_view name) {
  const std::array<std::pair<std::string_view, TraceCategory>, 14> categories{{
      {"net", TraceCategory::kNet},
      {"manifest", TraceCategory::kManifest},
      {"abr", TraceCategory::kAbr},
      {"buffer", TraceCategory::kBuffer},
      {"demux", TraceCategory::kDemux},
      {"decode", TraceCategory::kDecode},
      {"render", TraceCategory::kRender},
      {"audio", TraceCategory::kAudio},
      {"text", TraceCategory::kText},
      {"ads", TraceCategory::kAds},
      {"drm", TraceCategory::kDrm},
      {"settings", TraceCategory::kSettings},
      {"player", TraceCategory::kPlayer},
      {"port", TraceCategory::kPort},
  }};
  for (const auto& [category_name, category] : categories) {
    if (category_name == name) {
      return category;
    }
  }
  return std::nullopt;
}

std::uint32_t ReadCategoryMask(const Settings& settings, std::string_view key,
                               std::uint32_t empty_mask) {
  const auto value = settings.Get(key);
  if (!value.has_value() ||
      !std::holds_alternative<std::vector<std::string>>(*value)) {
    return empty_mask;
  }
  const auto& names = std::get<std::vector<std::string>>(*value);
  if (names.empty()) {
    return empty_mask;
  }
  std::uint32_t mask = 0;
  for (const std::string& name : names) {
    if (const auto category = ToTraceCategory(name); category.has_value()) {
      mask |= std::uint32_t{1} << static_cast<unsigned>(*category);
    }
  }
  return mask;
}

LogLevel ParseLogLevel(std::string_view name) {
  if (name == "verbose") {
    return LogLevel::kVerbose;
  }
  if (name == "debug") {
    return LogLevel::kDebug;
  }
  if (name == "warning") {
    return LogLevel::kWarning;
  }
  if (name == "error") {
    return LogLevel::kError;
  }
  return LogLevel::kInfo;
}

observability::Level ToEngineLevel(LogLevel level) {
  static_assert(static_cast<int>(LogLevel::kVerbose) ==
                static_cast<int>(observability::Level::kVerbose));
  static_assert(static_cast<int>(LogLevel::kError) ==
                static_cast<int>(observability::Level::kError));
  return static_cast<observability::Level>(level);
}

LogLevel ReadLogLevel(const Settings& settings) {
  const auto value = settings.Get("observability.log.level");
  if (!value.has_value() || !std::holds_alternative<std::string>(*value)) {
    return LogLevel::kInfo;
  }
  return ParseLogLevel(std::get<std::string>(*value));
}

}

Settings::Settings(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Settings::~Settings() = default;

std::optional<base::ErrorDetail> Settings::Set(std::string_view key,
                                               const SettingValue& value) {
  return impl_->SetTyped(settings::Layer::kIntegrator, key, value);
}

std::optional<base::ErrorDetail> Settings::SetUser(std::string_view key,
                                                   const SettingValue& value) {
  return impl_->SetTyped(settings::Layer::kUser, key, value);
}

std::optional<base::ErrorDetail> Settings::ResetUser(std::string_view key) {
  return impl_->ResetUser(key);
}

std::optional<SettingValue> Settings::Get(std::string_view key) const {
  const settings::Registry& schema = impl_->Store().Schema();
  const auto found = settings::FindSetting(schema, key);
  if (!found.has_value()) {
    return std::nullopt;
  }
  return impl_->Store().TakeSnapshot().GetValue(found->index);
}

void Settings::SetChangeHandler(
    std::function<void(std::string_view, const SettingValue&)> handler) {
  impl_->change_handler_ = std::move(handler);
}

absl::Status internal::SettingsAccess::SetUserFromString(
    Settings& settings, std::string_view key, std::string_view value) {
  return settings.impl_->SetFromString(settings::Layer::kUser, key, value);
}

absl::Status internal::SettingsAccess::SetAppFromString(
    Settings& settings, std::string_view key, std::string_view value) {
  return settings.impl_->SetFromString(settings::Layer::kIntegrator, key,
                                       value);
}

absl::Status internal::SettingsAccess::ReplaceTheme(Settings& settings,
                                                    std::string_view json) {
  return settings.impl_->ReplaceTheme(json);
}

void internal::SettingsAccess::ClearTheme(Settings& settings) {
  settings.impl_->ClearTheme();
}

settings::Snapshot internal::SettingsAccess::Snapshot(
    const Settings& settings) {
  return settings.impl_->Store().TakeSnapshot();
}

class Player::Impl {
 public:
  Impl(PlayerOptions options,
       std::shared_ptr<penumbra::ControlTaskRunner> control,
       internal::PlayerDependencies dependencies)
      : factory_(std::move(dependencies.factory)),
        capabilities_(std::move(dependencies.capabilities)),
        port_(std::move(dependencies.port)),
        charset_converter_(
            port_ != nullptr ? port_->GetSubtitleCharsetConverter() : nullptr),
        resolve_source_(std::move(dependencies.resolve_source)),
        load_text_track_(std::move(dependencies.load_text_track)),
        bandwidth_estimate_(std::move(dependencies.bandwidth_estimate)),
        qoe_enabled_(std::move(options.qoe_enabled)),
        statistics_(qoe_enabled_ ? qoe_enabled_() : true),
        settings_(std::make_unique<Settings::Impl>(
            CurrentPlatform(),
            options.fast_seek_snap == FastSeekSnap::kNearest)),
        control_(control),
        evidence_(MakeEvidenceStream(std::move(options.evidence_sink))),
        machine_(
            *factory_, std::move(control),
            [&] {
              auto config = MakeConfig(options, settings_,
                                       dependencies.fetch_batch_samples);
              config.memory_profile_signals =
                  MemoryProfileSignalsFrom(port_.get());
              if (evidence_ != nullptr) {
                config.evidence = evidence_->Log();
              }
              config.on_frames_dropped = [this](std::uint64_t count) {
                ReportMetric(observability::FramesDropped{count});
              };
              config.on_late_video = [this] { ++late_video_reports_; };
              config.on_metric =
                  [this](const observability::MetricsEvent& event) {
                    ReportMetric(event);
                  };
              config.adaptation_limits = [this] {
                const settings::Store& store = settings_.impl_->Store();
                return pipeline::AdaptationLimits{
                    .automatic = store.Get(settings::kAbrEnabled),
                    .cap_to_display = store.Get(settings::kAbrCapToViewport),
                    .output = penumbra::OutputConditions{}};
              };
              return config;
            }()),
        log_level_(ReadLogLevel(settings_)),
        log_category_mask_(ReadCategoryMask(settings_,
                                            "observability.log.categories",
                                            observability::kAllCategories)),
        trace_category_mask_(
            ReadCategoryMask(settings_, "observability.trace.categories", 0)),
        cue_budget_kb_(options.text_cue_memory_budget_kb),
        log_sink_(std::move(options.log_sink)),
        trace_sink_(std::move(options.trace_sink)) {
    if (options.on_events_available) {
      machine_.Events().SetNotifyHook(std::move(options.on_events_available));
    }
    if (const std::uint32_t mask =
            trace_category_mask_.load(std::memory_order_relaxed);
        mask != 0) {
      observability::SetTraceCategoryMask(mask);
    }
    if (port_ != nullptr) {
      log_output_.emplace(
          std::make_shared<observability::PortSink>(port_, control_),
          EngineLogFilter());
    }
    ScheduleEvidenceDrain(absl::ZeroDuration());
    settings_.SetChangeHandler(
        [this, alive = std::weak_ptr<int>(alive_)](std::string_view key,
                                                   const SettingValue& value) {
          if (key == "network.tls.post_quantum") {
            ApplyTlsPostQuantumSetting(alive, value);
            return;
          }
          if (control_ == nullptr) {
            NotifySettingsListeners(key);
            return;
          }
          static_cast<void>(control_->PostTask(
              [this, alive, owned_key = std::string(key), value] {
                if (!alive.expired()) {
                  ReportUnhonouredLiveSetting(owned_key);
                  ApplySetting(owned_key, value);
                  NotifySettingsListeners(owned_key);
                }
              },
              absl::ZeroDuration()));
        });
    text_track_events_ =
        tracks_.AddEventListener([this](TextTrackListEventType type) {
          switch (type) {
            case TextTrackListEventType::kAddTrack:
              QueueTrackEvent(pipeline::MediaEventType::kTextTrackAdd);
              break;
            case TextTrackListEventType::kRemoveTrack:
              QueueTrackEvent(pipeline::MediaEventType::kTextTrackRemove);
              break;
            case TextTrackListEventType::kChange:
              QueueTrackEvent(pipeline::MediaEventType::kTextTracksChange);
              break;
          }
        });
  }

  const std::string& src() const { return src_; }

  void SetSrc(std::string src) {
    src_ = std::move(src);
    src_set_ = true;
    Load();
  }

  void Load() {
    if (!ad_machine_) {
      LoadContent();
      return;
    }
    const std::weak_ptr<int> alive = alive_;
    const auto previous = ReleaseLinearAd();
    LoadContent();
    if (!alive.expired() && !ad_machine_) {
      machine_.AcquireOutput(previous);
    }
  }

  void LoadContent() {
    ++load_generation_;
    {
      const std::scoped_lock lock(timed_metadata_->mutex);
      timed_metadata_->generation = load_generation_;
      timed_metadata_->items.clear();
    }
    pending_metadata_.clear();
    dispatched_emsg_.clear();
    stitched_breaks_.clear();
    server_guided_breaks_.clear();
    client_side_breaks_.clear();
    playing_client_side_break_.reset();
    provider_mapping_.reset();
    stitched_restrictions_.clear();
    server_guided_restrictions_.clear();
    pending_restrictions_.clear();
    RestoreRestrictedRate();
    machine_.HoldLiveCatchUp(false);
    played_breaks_.clear();
    snapback_.reset();
    observed_break_.reset();
    caption_fonts_ = std::make_shared<internal::CaptionFontResources>();
    Log(TraceCategory::kPlayer, LogLevel::kInfo, "load requested");
    Trace(TraceCategory::kPlayer, "player.load");
    const auto settings = settings_.impl_->Store().TakeSnapshot();
    machine_.SetDecoderBlocklistOverrides(
        settings.Get(settings::kDecodeBlocklistExtraDecoders),
        settings.Get(settings::kDecodeBlocklistIgnoredEntries));
    machine_.SetDecoderPreference(
        ToHardwarePreference(settings.Get(settings::kDecodePreferHardware)),
        settings.Get(settings::kDecodeFallbackEnabled));
    machine_.SetSyncSettings(
        {.frame_drop_lateness_percent = static_cast<std::int32_t>(
             settings.Get(settings::kPlaybackSyncFrameDropLatenessPercent)),
         .audio_offset_ms = static_cast<std::int32_t>(
             settings.Get(settings::kPlaybackSyncAudioOffsetMs))});
    machine_.SetLivePolicy(pipeline::ReadLivePolicy(settings));
    machine_.SetDisplaySettings(
        {.rate_match = ToDisplayRateMatch(
             settings.Get(settings::kPlaybackDisplayRateMatch)),
         .hdr_output = ToHdrOutputMode(settings.Get(settings::kVideoHdrMode)),
         .tone_mapping = ToToneMappingAlgorithm(
             settings.Get(settings::kVideoToneMappingAlgorithm)),
         .fit = ToVideoFit(settings.Get(settings::kUiVideoFit)),
         .fill = ReadVideoFill(settings)});
    machine_.SetAudioSessionSettings(ReadAudioSessionSettings(settings));
    machine_.SetEnqueueAhead(penumbra::TimeDelta::FromMilliseconds(
        settings.Get(settings::kPlaybackEnqueueAheadMs)));
    ConfigureDecryption(settings);
    if (!src_set_) {
      ReportPlaybackPath(std::nullopt);
      machine_.Load(nullptr);
      url_text_tracks_.Clear();
      return;
    }
    if (LoadThroughUrlPlayer(settings)) {
      url_text_tracks_.Clear();
      return;
    }
    const auto max_mpd_bytes =
        static_cast<std::size_t>(settings.Get(settings::kDashMpdMaxBytes));
    machine_.Load(
        [this, max_mpd_bytes] { return ResolveSource(max_mpd_bytes); });
    url_text_tracks_.Clear();
  }

  void ConfigureDecryption(const settings::Snapshot& settings) {
    const std::uint64_t generation = ++decryption_generation_;
    std::shared_ptr<penumbra::CryptoProvider> crypto =
        port_ != nullptr ? port_->GetCryptoProvider() : nullptr;
    const std::vector<std::string> local_keys =
        settings.Get(settings::kDrmClearkeyKeys);
    drm::LicenseExchangeConfig config =
        drm::ResolveLicenseExchangeConfig(settings, drm::kClearKeySystem);
    machine_.SetSampleKeyGate({});
    if (!local_keys.empty() || config.server_url.empty() ||
        control_ == nullptr || port_ == nullptr) {
      machine_.SetSampleDecryptor(
          drm::MakeLocalClearKeyDecryptor(local_keys, std::move(crypto)));
      return;
    }
    auto transport = port_->GetHttpTransport();
    if (!transport.ok()) {
      machine_.SetSampleDecryptor(nullptr);
      return;
    }
    const std::weak_ptr<int> alive = alive_;
    drm::ManagedClearKeyDecryptor managed = drm::MakeManagedClearKeyDecryptor(
        std::move(crypto), *std::move(transport),
        std::make_shared<ControlSequence>(control_), std::move(config),
        std::make_shared<fetch::SeededJitter>(std::random_device{}()),
        {.keys_changed =
             [this, alive, generation] {
               PostDecryptionTask(alive, generation, [this] {
                 machine_.OnDecryptionKeysChanged();
               });
             },
         .failed =
             [this, alive, generation](base::ErrorDetail error) {
               PostDecryptionTask(alive, generation,
                                  [this, error = std::move(error)]() mutable {
                                    machine_.FailDecryption(std::move(error));
                                  });
             },
         .key_statuses_changed =
             [this, alive, generation](
                 std::string session_id,
                 std::vector<drm::KeyInformation> statuses) {
               QueueDrmEvent(alive, generation,
                             pipeline::MediaEventType::kKeyStatusChange,
                             std::move(session_id), std::move(statuses));
             },
         .session_updated =
             [this, alive, generation](
                 std::string session_id,
                 std::vector<drm::KeyInformation> statuses) {
               QueueDrmEvent(alive, generation,
                             pipeline::MediaEventType::kDrmSessionUpdate,
                             std::move(session_id), std::move(statuses));
             }});
    machine_.SetSampleDecryptor(std::move(managed.decrypt));
    machine_.SetSampleKeyGate(std::move(managed.ready));
  }

  void QueueDrmEvent(std::weak_ptr<int> alive, std::uint64_t generation,
                     pipeline::MediaEventType type, std::string session_id,
                     std::vector<drm::KeyInformation> statuses) {
    DrmSessionInfo session{.key_system = std::string(drm::kClearKeySystem),
                           .session_id = std::move(session_id),
                           .key_statuses = {}};
    session.key_statuses.reserve(statuses.size());
    for (drm::KeyInformation& status : statuses) {
      session.key_statuses.push_back(
          {.key_id = std::move(status.key_id),
           .status = ToPublicKeyStatus(status.status)});
    }
    PostDecryptionTask(std::move(alive), generation,
                       [this, type, session = std::move(session)]() mutable {
                         machine_.Events().Push(pipeline::MediaEvent{
                             .type = type,
                             .state = machine_.Snapshot(),
                             .detail = std::nullopt,
                             .track_id = std::string(),
                             .drm_session = std::move(session)});
                       });
  }

  void PostDecryptionTask(std::weak_ptr<int> alive, std::uint64_t generation,
                          absl::AnyInvocable<void() &&> task) {
    if (alive.expired() || control_ == nullptr) {
      return;
    }
    static_cast<void>(control_->PostTask(
        [this, alive = std::move(alive), generation,
         task = std::move(task)]() mutable {
          if (!alive.expired() && generation == decryption_generation_) {
            std::move(task)();
          }
        },
        absl::ZeroDuration()));
  }

  bool LoadThroughUrlPlayer(const settings::Snapshot& snapshot) {
    if (src_.empty()) {
      ReportPlaybackPath(std::nullopt);
      return false;
    }
    auto* provider = dynamic_cast<penumbra::UrlPlayerProvider*>(factory_.get());
    penumbra::UrlPlayerCapabilities capabilities;
    if (provider != nullptr) {
      auto reported = provider->GetUrlPlayerCapabilities();
      if (reported.ok()) {
        capabilities = *std::move(reported);
      }
    }
    const std::optional<source::SourceType> type =
        pipeline::ClassifyPlaybackSource(
            src_, snapshot.Get(settings::kSourceTypeHint));
    const pipeline::PlaybackPathResult result =
        pipeline::SelectPlaybackPath(pipeline::PlaybackPathRequest{
            .preference = snapshot.Get(settings::kPlaybackPath),
            .source_type = type.value_or(source::SourceType::kMp4),
            .capabilities = capabilities,
            .needs = pipeline::PlaybackPathNeeds{}});
    if (const auto* failure = std::get_if<base::ErrorDetail>(&result)) {
      Log(TraceCategory::kPlayer, LogLevel::kWarning,
          "playback path unavailable");
      ReportPlaybackPath(std::nullopt);
      machine_.FailLoad(*failure);
      return true;
    }
    const auto& decision = std::get<pipeline::PlaybackPathDecision>(result);
    ReportPlaybackPath(decision);
    if (decision.path != pipeline::PlaybackPathChoice::kUrlPlayer) {
      return false;
    }
    pipeline::PlaybackStateMachine::UrlSource source;
    source.url = src_;
    source.capabilities = capabilities;
    source.allow_external_playback = false;
    source.load_gaps = UrlLoadGaps(snapshot);
    machine_.LoadUrl(std::move(source));
    return true;
  }

  void ReportPlaybackPath(
      const std::optional<pipeline::PlaybackPathDecision>& decision) {
    if (!decision.has_value()) {
      ReportMetric(observability::PlaybackPathDecided{
          .decided = false,
          .path = PlaybackPathKind::kPipeline,
          .reason = PlaybackPathReason::kDefault});
      return;
    }
    ReportMetric(observability::PlaybackPathDecided{
        .decided = true,
        .path = ToPlaybackPathKind(decision->path),
        .reason = ToPlaybackPathReason(decision->reason)});
    Log(TraceCategory::kPlayer, LogLevel::kInfo, "playback path selected",
        {{"path", std::string(pipeline::PlaybackPathName(decision->path))},
         {"reason",
          std::string(pipeline::PlaybackPathReasonName(decision->reason))}});
  }

  static PlaybackPathKind ToPlaybackPathKind(
      pipeline::PlaybackPathChoice path) {
    return path == pipeline::PlaybackPathChoice::kUrlPlayer
               ? PlaybackPathKind::kUrlPlayer
               : PlaybackPathKind::kPipeline;
  }

  static PlaybackPathReason ToPlaybackPathReason(
      pipeline::PlaybackPathReason reason) {
    switch (reason) {
      case pipeline::PlaybackPathReason::kDefault:
        return PlaybackPathReason::kDefault;
      case pipeline::PlaybackPathReason::kRequested:
        return PlaybackPathReason::kRequested;
      case pipeline::PlaybackPathReason::kExternalPlayback:
        return PlaybackPathReason::kExternalPlayback;
      case pipeline::PlaybackPathReason::kInterstitials:
        return PlaybackPathReason::kInterstitials;
      case pipeline::PlaybackPathReason::kNoUrlPlayer:
        return PlaybackPathReason::kNoUrlPlayer;
      case pipeline::PlaybackPathReason::kUnsupportedSource:
        return PlaybackPathReason::kUnsupportedSource;
    }
    return PlaybackPathReason::kDefault;
  }

  std::vector<base::ErrorDetail> UrlLoadGaps(
      const settings::Snapshot& settings) const {
    std::vector<base::ErrorDetail> gaps;
    const settings::Store& store = settings_.impl_->Store();
    for (const std::size_t index : store.OverriddenIndices()) {
      if (auto gap = pipeline::CheckUrlPlayerSetting(
              store.Schema().settings[index].name)) {
        gaps.push_back(*std::move(gap));
      }
    }
    if (settings.Get(settings::kDrmClearkeyKeys).empty() &&
        !drm::ResolveLicenseExchangeConfig(settings, drm::kClearKeySystem)
             .server_url.empty()) {
      gaps.push_back(pipeline::UrlPlayerGapDetail(
          pipeline::UrlPlayerGap::kKeyStatusChange));
      gaps.push_back(pipeline::UrlPlayerGapDetail(
          pipeline::UrlPlayerGap::kDrmSessionUpdate));
    }
    return gaps;
  }

  void ReportUnhonouredLiveSetting(std::string_view key) {
    if (!machine_.IsUrlPlayback()) {
      return;
    }
    const settings::Store& store = settings_.impl_->Store();
    const auto found = settings::FindSetting(store.Schema(), key);
    if (!found.has_value() || store.Schema().settings[found->index].apply !=
                                  settings::ApplyMode::kLive) {
      return;
    }
    const std::vector<std::size_t> overridden = store.OverriddenIndices();
    if (std::ranges::find(overridden, found->index) == overridden.end()) {
      return;
    }
    if (auto gap = pipeline::CheckUrlPlayerSetting(key)) {
      machine_.ReportUrlGap(*std::move(gap));
    }
  }

  std::unique_ptr<pipeline::SampleSource> ResolveSource(
      std::size_t max_mpd_bytes) {
    if (src_.empty() || !resolve_source_) {
      cea_selection_.reset();
      return nullptr;
    }
    const auto languages = settings_.Get("tracks.audio.preferred_languages");
    const auto descriptions = settings_.Get("tracks.audio.prefer_descriptions");
    std::vector<std::string> preferred_languages;
    if (languages.has_value() &&
        std::holds_alternative<std::vector<std::string>>(*languages)) {
      preferred_languages = std::get<std::vector<std::string>>(*languages);
    }
    bool prefer_descriptions =
        descriptions.has_value() && std::holds_alternative<bool>(*descriptions)
            ? std::get<bool>(*descriptions)
            : false;
    if (port_ != nullptr &&
        (preferred_languages.empty() || !prefer_descriptions)) {
      const auto platform = port_->GetAudioPreferences();
      if (platform.ok()) {
        if (preferred_languages.empty()) {
          preferred_languages = platform->preferred_languages;
        }
        prefer_descriptions =
            prefer_descriptions || platform->prefers_audio_descriptions;
      }
    }
    const auto snapshot = settings_.impl_->Store().TakeSnapshot();
    const pipeline::CmcdOptions cmcd{
        .enabled = snapshot.Get(settings::kNetworkCmcdEnabled),
        .query = snapshot.Get(settings::kNetworkCmcdMode) ==
                 settings::NetworkCmcdMode::kQuery,
        .content_id = snapshot.Get(settings::kNetworkCmcdContentId)};
    cea_selection_ = std::make_shared<internal::CeaCaptionSelection>(tracks_);
    platform_requests_captions_ = false;
    if (port_ != nullptr &&
        snapshot.Get(settings::kTextFollowSystemPreference)) {
      const auto preferences = port_->GetCaptionPreferences();
      platform_requests_captions_ =
          preferences.ok() && preferences->enabled.value_or(false);
    }
    text_preferred_languages_ = preferred_languages;
    ApplyCeaCaptionPreferences(snapshot);
    return resolve_source_(src_, &tracks_, TextTrackOptions(),
                           preferred_languages, prefer_descriptions, cmcd,
                           max_mpd_bytes, snapshot);
  }

  CanPlayTypeResult CanPlayType(std::string_view type) const {
    return internal::AnswerCanPlayType(type, capabilities_.get());
  }

  [[nodiscard]] std::size_t CueMemoryBudgetBytes(
      const settings::Snapshot& snapshot) const {
    const std::int64_t configured =
        snapshot.Get(settings::kTextCueMemoryBudgetKb);
    const bool use_option =
        !snapshot.IsOverridden(settings::kTextCueMemoryBudgetKb.Index()) &&
        cue_budget_kb_ != PlayerOptions{}.text_cue_memory_budget_kb;
    return static_cast<std::size_t>(use_option ? cue_budget_kb_ : configured) *
           1024;
  }

  [[nodiscard]] std::size_t CueMemoryBudgetBytes() const {
    return CueMemoryBudgetBytes(internal::SettingsAccess::Snapshot(settings_));
  }

  void RefreshTextLimits(const settings::Snapshot& snapshot) const {
    text_limits_->cue_memory_budget_bytes.store(CueMemoryBudgetBytes(snapshot));
    text_limits_->webvtt_max_cue_text_bytes.store(static_cast<std::size_t>(
        snapshot.Get(settings::kTextWebvttMaxCueTextBytes)));
  }

  [[nodiscard]] internal::TextParseOptions TextParse() const {
    const settings::Snapshot snapshot =
        internal::SettingsAccess::Snapshot(settings_);
    RefreshTextLimits(snapshot);
    return {.webvtt_style_blocks =
                snapshot.Get(settings::kTextWebvttEnableStyleBlocks),
            .ttml_max_document_bytes = static_cast<std::size_t>(
                snapshot.Get(settings::kTextTtmlMaxDocumentBytes)),
            .live_limits = text_limits_};
  }

  void ApplyCueMemoryBudget() {
    const std::size_t budget = CueMemoryBudgetBytes();
    text_limits_->cue_memory_budget_bytes.store(budget);
    for (std::size_t index = 0; index < tracks_.length(); ++index) {
      if (const std::shared_ptr<TextTrack> track = tracks_.item(index)) {
        internal::TextTrackBudget::Set(*track, budget);
      }
    }
  }

  internal::TextTrackRoutingOptions TextTrackOptions() const {
    internal::TextTrackRoutingOptions options;
    options.caption_fonts = caption_fonts_;
    options.parse = TextParse();
    options.cue_memory_budget_bytes =
        text_limits_->cue_memory_budget_bytes.load();
    const auto max_bytes = settings_.Get("text.sideload.max_bytes");
    const auto fallback_encoding = settings_.Get("text.srt.fallback_encoding");
    const auto auto_detect = settings_.Get("text.charset.auto_detect");
    const auto auto_discover = settings_.Get("text.sideload.auto_discover");
    if (max_bytes.has_value()) {
      options.max_payload_bytes =
          static_cast<size_t>(std::get<std::int64_t>(*max_bytes));
    }
    if (fallback_encoding.has_value()) {
      options.fallback_encoding = std::get<std::string>(*fallback_encoding);
    }
    if (auto_detect.has_value()) {
      options.auto_detect_encoding = std::get<bool>(*auto_detect);
    }
    options.charset_converter = charset_converter_;
    if (auto_discover.has_value()) {
      options.auto_discover_siblings = std::get<bool>(*auto_discover);
    }
    options.cea_selection = cea_selection_;
    std::uint64_t generation = 0;
    {
      const std::scoped_lock lock(timed_metadata_->mutex);
      generation = timed_metadata_->generation;
    }
    options.timed_metadata =
        [queue = std::weak_ptr<TimedMetadataQueue>(timed_metadata_),
         generation](TimedMetadata metadata) {
          const std::shared_ptr<TimedMetadataQueue> locked = queue.lock();
          if (locked == nullptr) {
            return;
          }
          const std::scoped_lock lock(locked->mutex);
          if (locked->generation != generation) {
            return;
          }
          if (locked->items.size() < kMaxPendingTimedMetadata) {
            locked->items.push_back(std::move(metadata));
          }
        };
    return options;
  }

  void ApplyCeaCaptionPreferences(const settings::Snapshot& snapshot) {
    if (const auto selection = cea_selection_) {
      const auto channel = snapshot.Get(settings::kTextCea608DefaultChannel);
      const bool captions_requested =
          snapshot.IsExplicitlySet(settings::kTextEnabled)
              ? snapshot.Get(settings::kTextEnabled)
              : platform_requests_captions_;
      const auto policy = snapshot.Get(settings::kTextAutoSelect);
      selection->SetPreferences(
          static_cast<uint8_t>(static_cast<int>(channel) + 1),
          snapshot.Get(settings::kTextCea708PreferOver608),
          captions_requested && policy != settings::TextAutoSelect::kNone,
          internal::ManifestTextPreferences{
              .languages = text_preferred_languages_,
              .prefer_language =
                  policy == settings::TextAutoSelect::kPreferredLanguage});
    }
  }

  bool UserSeek(double seconds, bool fast) {
    if (!std::isfinite(seconds)) {
      return false;
    }
    const ads::AdClock clock = AdClockNow();
    const penumbra::MediaTime target =
        clock.Model() == ads::AdModel::kServerGuided
            ? clock.StreamTimeForCurrentTime(FromSeconds(seconds))
            : FromSeconds(seconds);
    return UserSeekToStreamTime(target, seconds, fast);
  }

  bool SeekToContentTime(double seconds) {
    if (!std::isfinite(seconds)) {
      return false;
    }
    const ads::AdClock clock = AdClockNow();
    const penumbra::MediaTime target =
        clock.StreamTimeForContentTime(FromSeconds(seconds));
    if (!target.is_finite()) {
      return false;
    }
    return UserSeekToStreamTime(
        target, ToSeconds(clock.CurrentTimeForStreamTime(target)), false);
  }

  bool UserSeekToStreamTime(penumbra::MediaTime target, double seconds,
                            bool fast) {
    if (ad_machine_) {
      return false;
    }
    if (const std::optional<ads::TimelineBreak> restricted =
            SkipRestrictedBreak();
        restricted.has_value() && target > machine_.CurrentTime()) {
      Restrict(AdRestrictionKind::kSeek, *restricted, seconds);
      return false;
    }
    snapback_.reset();
    RecordFinishedObservedBreak();
    std::vector<ads::TimelineBreak> crossed =
        CrossedBreaks(machine_.CurrentTime(), target);
    if (crossed.empty()) {
      return SeekTo(ToSeconds(target), fast, seconds);
    }
    const penumbra::MediaTime resume =
        std::max(target, crossed.back().stream_end);
    const double first = ToSeconds(crossed.front().stream_start);
    snapback_ = Snapback{.breaks = std::move(crossed), .resume = resume};
    Trace(TraceCategory::kPlayer, "player.ad_snapback");
    return SeekTo(first);
  }

  std::vector<ads::TimelineBreak> CrossedBreaks(penumbra::MediaTime from,
                                                penumbra::MediaTime to) {
    std::vector<ads::TimelineBreak> crossed;
    const ads::AdClock clock = AdClockNow();
    if ((clock.Model() != ads::AdModel::kStitched &&
         clock.Model() != ads::AdModel::kServerGuided) ||
        !from.is_finite() || !to.is_finite() || to <= from) {
      return crossed;
    }
    const std::optional<ads::TimelineBreak> nearest =
        clock.PreviousBreakForStreamTime(to);
    std::optional<ads::TimelineBreak> candidate = nearest;
    while (candidate.has_value() && candidate->stream_start > from) {
      if (!Played(*candidate)) {
        crossed.insert(crossed.begin(), *candidate);
      }
      const penumbra::MediaTime before =
          candidate->stream_start - penumbra::TimeDelta::FromMicroseconds(1);
      if (before < penumbra::MediaTime::Zero()) {
        break;
      }
      std::optional<ads::TimelineBreak> earlier =
          clock.PreviousBreakForStreamTime(before);
      if (earlier.has_value() &&
          earlier->stream_start >= candidate->stream_start) {
        break;
      }
      candidate = std::move(earlier);
    }
    if (clock.BreakAtStreamTime(from).has_value()) {
      std::erase_if(crossed, [this](const ads::TimelineBreak& ad_break) {
        return !RestrictionsFor(ad_break).jump;
      });
      return crossed;
    }
    const settings::AdsSeekPlaySkippedBreaks policy =
        settings_.impl_->Store().Get(settings::kAdsSeekPlaySkippedBreaks);
    if (policy == settings::AdsSeekPlaySkippedBreaks::kAll) {
      return crossed;
    }
    const bool keep_last = policy == settings::AdsSeekPlaySkippedBreaks::kLast;
    std::vector<ads::TimelineBreak> kept;
    for (std::size_t index = 0; index < crossed.size(); ++index) {
      if ((keep_last && index + 1 == crossed.size()) ||
          RestrictionsFor(crossed[index]).jump) {
        kept.push_back(std::move(crossed[index]));
      } else {
        played_breaks_.insert(crossed[index].stream_start.InMicroseconds());
      }
    }
    return kept;
  }

  BreakRules RestrictionsFor(const ads::TimelineBreak& ad_break) const {
    const bool server_guided = !server_guided_breaks_.empty();
    const std::map<std::int64_t, BreakRules>& table =
        server_guided ? server_guided_restrictions_ : stitched_restrictions_;
    const std::int64_t key = server_guided
                                 ? ad_break.content_start.InMicroseconds()
                                 : ad_break.stream_start.InMicroseconds();
    const auto found = table.find(key);
    return found == table.end() ? BreakRules{} : found->second;
  }

  std::optional<ads::TimelineBreak> SkipRestrictedBreak() {
    const penumbra::MediaTime now = machine_.CurrentTime();
    if (!now.is_finite()) {
      return std::nullopt;
    }
    const std::optional<ads::BreakPosition> position =
        AdClockNow().BreakAtStreamTime(now);
    if (!position.has_value() || !RestrictionsFor(position->ad_break).skip) {
      return std::nullopt;
    }
    return position->ad_break;
  }

  void Restrict(AdRestrictionKind kind, const ads::TimelineBreak& ad_break,
                double requested) {
    Trace(TraceCategory::kPlayer, "player.ad_restriction");
    pending_restrictions_.push_back(AdRestriction{
        .kind = kind, .break_id = ad_break.id, .requested = requested});
  }

  bool SetPlaybackRate(double rate) {
    if (const std::optional<ads::TimelineBreak> restricted =
            SkipRestrictedBreak();
        restricted.has_value() && rate > 1.0) {
      Restrict(AdRestrictionKind::kPlaybackRate, *restricted, rate);
      return false;
    }
    if (!machine_.SetPlaybackRate(rate).ok()) {
      return false;
    }
    rate_before_restriction_ = 0.0;
    return true;
  }

  void RestoreRestrictedRate() {
    if (rate_before_restriction_ <= 1.0) {
      return;
    }
    const double rate = rate_before_restriction_;
    rate_before_restriction_ = 0.0;
    static_cast<void>(machine_.SetPlaybackRate(rate));
  }

  void LimitRateDuringRestrictedBreak() {
    const bool restricted = SkipRestrictedBreak().has_value();
    machine_.HoldLiveCatchUp(restricted);
    if (restricted) {
      const double rate = machine_.GetPlaybackRate();
      if (rate > 1.0 && machine_.SetPlaybackRate(1.0).ok()) {
        rate_before_restriction_ = rate;
      }
      return;
    }
    RestoreRestrictedRate();
  }

  Subscription AddAdRestrictionListener(
      std::function<void(const AdRestriction&)> callback) {
    auto listener = std::make_shared<AdRestrictionListener>();
    listener->callback = std::move(callback);
    restriction_listeners_->listeners.push_back(listener);
    return Subscription([registry = std::weak_ptr<AdRestrictionListeners>(
                             restriction_listeners_),
                         listener = std::move(listener)] {
      listener->active = false;
      if (const std::shared_ptr<AdRestrictionListeners> locked =
              registry.lock()) {
        std::erase(locked->listeners, listener);
      }
    });
  }

  void DeliverRestrictions(const std::weak_ptr<int>& alive) {
    std::vector<AdRestriction> pending;
    pending.swap(pending_restrictions_);
    for (const AdRestriction& restriction : pending) {
      const std::vector<std::shared_ptr<AdRestrictionListener>> listeners =
          restriction_listeners_->listeners;
      for (const std::shared_ptr<AdRestrictionListener>& listener : listeners) {
        if (alive.expired()) {
          return;
        }
        if (listener->active && listener->callback) {
          listener->callback(restriction);
        }
      }
    }
  }

  bool Played(const ads::TimelineBreak& ad_break) const {
    return played_breaks_.contains(ad_break.stream_start.InMicroseconds());
  }

  void AdvanceAdBreaks() {
    if (machine_.IsSeeking()) {
      return;
    }
    const penumbra::MediaTime now = machine_.CurrentTime();
    if (!now.is_finite()) {
      return;
    }
    const ads::AdClock clock = AdClockNow();
    const std::optional<ads::BreakPosition> position =
        clock.BreakAtStreamTime(now);
    std::optional<ads::TimelineBreak> finished;
    if (observed_break_.has_value() && now >= observed_break_->stream_end &&
        (!position.has_value() ||
         position->ad_break.stream_start != observed_break_->stream_start)) {
      finished = observed_break_;
      played_breaks_.insert(observed_break_->stream_start.InMicroseconds());
    }
    if (!finished.has_value() && snapback_.has_value() &&
        !snapback_->breaks.empty() &&
        now >= snapback_->breaks.front().stream_end &&
        (!position.has_value() || position->ad_break.stream_start !=
                                      snapback_->breaks.front().stream_start)) {
      finished = snapback_->breaks.front();
      played_breaks_.insert(finished->stream_start.InMicroseconds());
    }
    observed_break_.reset();
    if (position.has_value()) {
      observed_break_ = position->ad_break;
    }
    LimitRateDuringRestrictedBreak();
    if (!finished.has_value() || !snapback_.has_value() ||
        snapback_->breaks.empty() ||
        snapback_->breaks.front().stream_start != finished->stream_start) {
      return;
    }
    snapback_->breaks.erase(snapback_->breaks.begin());
    observed_break_.reset();
    if (!snapback_->breaks.empty()) {
      static_cast<void>(
          SeekTo(ToSeconds(snapback_->breaks.front().stream_start)));
      return;
    }
    const double resume = ToSeconds(snapback_->resume);
    snapback_.reset();
    static_cast<void>(SeekTo(resume));
  }

  void RecordFinishedObservedBreak() {
    const penumbra::MediaTime now = machine_.CurrentTime();
    if (observed_break_.has_value() && now.is_finite() &&
        now >= observed_break_->stream_end) {
      played_breaks_.insert(observed_break_->stream_start.InMicroseconds());
    }
    observed_break_.reset();
  }

  bool SeekToLive() {
    if (ad_machine_ || !machine_.SeekToLive().ok()) {
      return false;
    }
    snapback_.reset();
    RecordFinishedObservedBreak();
    return true;
  }

  void ReconcileAdBreakState() {
    const ads::AdClock clock = AdClockNow();
    const auto current = [&clock](const ads::TimelineBreak& ad_break)
        -> std::optional<ads::TimelineBreak> {
      const std::optional<ads::BreakPosition> position =
          clock.BreakAtStreamTime(ad_break.stream_start);
      if (!position.has_value() ||
          position->ad_break.stream_start != ad_break.stream_start) {
        return std::nullopt;
      }
      return position->ad_break;
    };
    if (observed_break_.has_value()) {
      observed_break_ = current(*observed_break_);
    }
    if (!snapback_.has_value()) {
      return;
    }
    std::optional<penumbra::MediaTime> held;
    if (!snapback_->breaks.empty()) {
      held = snapback_->breaks.front().stream_start;
    }
    std::vector<ads::TimelineBreak> kept;
    for (const ads::TimelineBreak& ad_break : snapback_->breaks) {
      if (std::optional<ads::TimelineBreak> found = current(ad_break)) {
        kept.push_back(*std::move(found));
      }
    }
    snapback_->breaks = std::move(kept);
    if (!snapback_->breaks.empty()) {
      snapback_->resume =
          std::max(snapback_->resume, snapback_->breaks.back().stream_end);
      if (snapback_->breaks.front().stream_start != held) {
        static_cast<void>(
            SeekTo(ToSeconds(snapback_->breaks.front().stream_start)));
      }
      return;
    }
    const double resume = ToSeconds(snapback_->resume);
    snapback_.reset();
    static_cast<void>(SeekTo(resume));
  }

  bool SeekTo(double seconds, bool fast = false,
              std::optional<double> requested = std::nullopt) {
    if (!std::isfinite(seconds)) {
      return false;
    }
    const double reported = requested.value_or(seconds);
    Trace(TraceCategory::kPlayer, fast ? "player.fast_seek" : "player.seek");
    if (fast) {
      if (const auto snap = settings_.Get("playback.seek.fast_mode_snap");
          snap.has_value()) {
        machine_.SetFastSeekSnap(FastSeekSnapFrom(*snap));
      }
      static_cast<void>(machine_.FastSeek(FromSeconds(seconds), reported));
    } else {
      static_cast<void>(machine_.Seek(FromSeconds(seconds), reported));
    }
    SeekTimedMetadata(seconds);
    UpdateTracks();
    return true;
  }

  double StreamTime() {
    UpdateTracks();
    const std::optional<double> default_start_position =
        machine_.DefaultStartPositionSeconds();
    if (default_start_position.has_value()) {
      return *default_start_position;
    }
    return ToSeconds(machine_.CurrentTime());
  }

  double CurrentTime() {
    const ads::AdClock clock = AdClockNow();
    if (clock.Model() != ads::AdModel::kServerGuided ||
        machine_.DefaultStartPositionSeconds().has_value()) {
      return StreamTime();
    }
    UpdateTracks();
    return ToSeconds(clock.CurrentTimeForStreamTime(machine_.CurrentTime()));
  }

  static penumbra::MediaTime ElementTime(penumbra::MediaTime stream_time,
                                         const ads::AdClock& clock) {
    if (clock.Model() != ads::AdModel::kServerGuided ||
        !stream_time.is_finite()) {
      return stream_time;
    }
    return clock.ContentTimeForStreamTime(stream_time);
  }

  double Duration() const {
    return ToSeconds(ElementTime(machine_.GetDuration(), AdClockNow()));
  }

  bool SetStitchedAdBreaks(const std::vector<StitchedAdBreak>& breaks) {
    std::vector<ads::StreamBreak> converted;
    converted.reserve(breaks.size());
    std::map<std::int64_t, BreakRules> restrictions;
    for (const StitchedAdBreak& ad_break : breaks) {
      if (!std::isfinite(ad_break.start) || !std::isfinite(ad_break.duration) ||
          !ValidSkipControl(ad_break.skip_control_offset,
                            ad_break.skip_control_duration)) {
        return false;
      }
      converted.push_back(ads::StreamBreak{
          .id = ad_break.id,
          .stream_start = FromSeconds(ad_break.start),
          .ad_duration = penumbra::TimeDelta::FromMicroseconds(
              FromSeconds(ad_break.duration).InMicroseconds())});
      restrictions[converted.back().stream_start.InMicroseconds()] =
          BreakRules{.skip_control_offset = ad_break.skip_control_offset,
                     .skip_control_duration = ad_break.skip_control_duration,
                     .skip = ad_break.restrict_skip,
                     .jump = ad_break.restrict_jump};
    }
    if (!ads::AdTimeline::FromStreamBreaks(converted).ok()) {
      return false;
    }
    const double before = Duration();
    stitched_breaks_ = std::move(converted);
    stitched_restrictions_ = std::move(restrictions);
    if (!stitched_breaks_.empty()) {
      server_guided_breaks_.clear();
      server_guided_restrictions_.clear();
      ClearClientSideBreaks();
    }
    ReconcileAdBreakState();
    NotifyDurationChange(before);
    return true;
  }

  bool SetServerGuidedAdBreaks(const std::vector<InterstitialAdBreak>& breaks) {
    std::vector<ads::ContentBreak> converted;
    converted.reserve(breaks.size());
    std::map<std::int64_t, BreakRules> restrictions;
    for (const InterstitialAdBreak& ad_break : breaks) {
      const double advance = ad_break.resume_offset.value_or(ad_break.duration);
      if (!std::isfinite(ad_break.content_start) ||
          !std::isfinite(ad_break.duration) || !std::isfinite(advance) ||
          advance < 0.0 ||
          !ValidSkipControl(ad_break.skip_control_offset,
                            ad_break.skip_control_duration)) {
        return false;
      }
      converted.push_back(ads::ContentBreak{
          .id = ad_break.id,
          .content_start = FromSeconds(ad_break.content_start),
          .ad_duration = penumbra::TimeDelta::FromMicroseconds(
              FromSeconds(ad_break.duration).InMicroseconds()),
          .content_advance = penumbra::TimeDelta::FromMicroseconds(
              FromSeconds(advance).InMicroseconds())});
      restrictions[converted.back().content_start.InMicroseconds()] =
          BreakRules{.skip_control_offset = ad_break.skip_control_offset,
                     .skip_control_duration = ad_break.skip_control_duration,
                     .skip = ad_break.restrict_skip,
                     .jump = ad_break.restrict_jump};
    }
    if (!ads::AdTimeline::FromContentBreaks(converted).ok()) {
      return false;
    }
    const double before = Duration();
    server_guided_breaks_ = std::move(converted);
    server_guided_restrictions_ = std::move(restrictions);
    if (!server_guided_breaks_.empty()) {
      stitched_breaks_.clear();
      stitched_restrictions_.clear();
      ClearClientSideBreaks();
    }
    ReconcileAdBreakState();
    NotifyDurationChange(before);
    return true;
  }

  bool SetClientSideAdBreaks(const std::vector<ClientSideAdBreak>& breaks) {
    std::set<std::string_view> ids;
    for (const ClientSideAdBreak& ad_break : breaks) {
      if (std::isnan(ad_break.content_start) || ad_break.content_start < 0.0 ||
          !ids.insert(ad_break.id).second) {
        return false;
      }
    }
    std::vector<ClientSideAdBreak> sorted = breaks;
    std::ranges::stable_sort(sorted, {}, &ClientSideAdBreak::content_start);
    const double before = Duration();
    client_side_breaks_ = std::move(sorted);
    playing_client_side_break_.reset();
    if (!client_side_breaks_.empty()) {
      stitched_breaks_.clear();
      server_guided_breaks_.clear();
      stitched_restrictions_.clear();
      server_guided_restrictions_.clear();
    }
    NotifyDurationChange(before);
    return true;
  }

  bool ReportClientSideAdBreak(std::string_view id, double time) {
    if (!std::isfinite(time) || time < 0.0) {
      return false;
    }
    const auto found =
        std::ranges::find(client_side_breaks_, id, &ClientSideAdBreak::id);
    if (found == client_side_breaks_.end()) {
      return false;
    }
    playing_client_side_break_ = PlayingClientSideBreak{
        .index = static_cast<std::size_t>(found - client_side_breaks_.begin()),
        .time = time};
    return true;
  }

  void EndClientSideAdBreak() { playing_client_side_break_.reset(); }

  void ClearClientSideBreaks() {
    client_side_breaks_.clear();
    playing_client_side_break_.reset();
  }

  static AdBreakInfo PublicBreak(const ClientSideAdBreak& ad_break) {
    return AdBreakInfo{.id = ad_break.id,
                       .start = ad_break.content_start,
                       .end = ad_break.content_start,
                       .content_start = ad_break.content_start,
                       .content_resume = ad_break.content_start};
  }

  void NotifyDurationChange(double before) {
    const double after = Duration();
    if (machine_.GetReadyState() == ReadyState::kHaveNothing ||
        (std::isnan(before) && std::isnan(after)) || before == after) {
      return;
    }
    pipeline::MediaEvent event;
    event.type = pipeline::MediaEventType::kDurationChange;
    event.state = machine_.Snapshot();
    machine_.Events().Push(std::move(event));
  }

  std::optional<ads::AdTimeline> AdTimelineNow() const {
    if (!server_guided_breaks_.empty()) {
      auto timeline = ads::AdTimeline::FromContentBreaks(server_guided_breaks_);
      if (!timeline.ok()) {
        return std::nullopt;
      }
      return *std::move(timeline);
    }
    if (stitched_breaks_.empty()) {
      return std::nullopt;
    }
    auto timeline =
        machine_.GetDuration().is_infinite()
            ? ads::AdTimeline::FromLiveStreamBreaks(stitched_breaks_)
            : ads::AdTimeline::FromStreamBreaks(stitched_breaks_);
    if (!timeline.ok()) {
      return std::nullopt;
    }
    return *std::move(timeline);
  }

  ads::AdClock AdClockNow() const {
    std::optional<ads::AdTimeline> timeline = AdTimelineNow();
    ads::AdClock clock;
    if (timeline.has_value()) {
      clock = ads::AdClock(server_guided_breaks_.empty()
                               ? ads::AdModel::kStitched
                               : ads::AdModel::kServerGuided,
                           *std::move(timeline));
    } else if (provider_mapping_.has_value()) {
      clock = ads::AdClock(ads::AdModel::kStitched, ads::AdTimeline());
    } else if (!client_side_breaks_.empty()) {
      clock = ads::AdClock(ads::AdModel::kClientSide, ads::AdTimeline());
    }
    if (provider_mapping_.has_value()) {
      clock.SetProviderMapping(&*provider_mapping_);
    }
    return clock;
  }

  void SetAdTimeMapping(std::shared_ptr<const AdTimeMapping> mapping) {
    if (mapping == nullptr) {
      provider_mapping_.reset();
    } else {
      provider_mapping_.emplace(std::move(mapping));
    }
    ReconcileAdBreakState();
  }

  AdBreakInfo PublicBreak(const ads::TimelineBreak& ad_break) const {
    const BreakRules restrictions = RestrictionsFor(ad_break);
    return AdBreakInfo{
        .id = ad_break.id,
        .start = ToSeconds(ad_break.stream_start),
        .end = ToSeconds(ad_break.stream_end),
        .content_start = ToSeconds(ad_break.content_start),
        .content_resume = ToSeconds(ad_break.content_resume),
        .skip_control_offset = restrictions.skip_control_offset,
        .skip_control_duration = restrictions.skip_control_duration,
        .restrict_skip = restrictions.skip,
        .restrict_jump = restrictions.jump};
  }

  double ContentTime() {
    const double current = StreamTime();
    if (!std::isfinite(current)) {
      return current;
    }
    return ToSeconds(
        AdClockNow().ContentTimeForStreamTime(FromSeconds(current)));
  }

  std::vector<AdBreakInfo> AdBreaks() const {
    std::vector<AdBreakInfo> result;
    const std::optional<ads::AdTimeline> timeline = AdTimelineNow();
    if (timeline.has_value()) {
      for (const ads::TimelineBreak& ad_break : timeline->Breaks()) {
        result.push_back(PublicBreak(ad_break));
      }
    }
    for (const ClientSideAdBreak& ad_break : client_side_breaks_) {
      result.push_back(PublicBreak(ad_break));
    }
    return result;
  }

  std::optional<ads::BreakPosition> CurrentBreakPosition() {
    const double current = StreamTime();
    if (!std::isfinite(current)) {
      return std::nullopt;
    }
    return AdClockNow().BreakAtStreamTime(FromSeconds(current));
  }

  std::optional<AdBreakInfo> CurrentAdBreak() {
    if (linear_break_) {
      return PublicBreak(linear_break_->marker);
    }
    if (playing_client_side_break_.has_value()) {
      return PublicBreak(
          client_side_breaks_[playing_client_side_break_->index]);
    }
    const std::optional<ads::BreakPosition> position = CurrentBreakPosition();
    if (!position.has_value()) {
      return std::nullopt;
    }
    return PublicBreak(position->ad_break);
  }

  std::optional<ads::TimelineBreak> SkippableBreak() {
    if (linear_break_ || playing_client_side_break_.has_value()) {
      return std::nullopt;
    }
    const std::optional<ads::BreakPosition> position = CurrentBreakPosition();
    if (!position.has_value()) {
      return std::nullopt;
    }
    const BreakRules rules = RestrictionsFor(position->ad_break);
    if (!rules.skip_control_offset.has_value()) {
      return std::nullopt;
    }
    const double elapsed =
        static_cast<double>(position->offset.InMicroseconds()) /
        kMicrosecondsPerSecond;
    const double opens = *rules.skip_control_offset;
    if (elapsed < opens || (rules.skip_control_duration.has_value() &&
                            elapsed >= opens + *rules.skip_control_duration)) {
      return std::nullopt;
    }
    return position->ad_break;
  }

  bool SkipAdBreak() {
    const std::optional<ads::TimelineBreak> skippable = SkippableBreak();
    if (!skippable.has_value()) {
      return false;
    }
    played_breaks_.insert(skippable->stream_start.InMicroseconds());
    Trace(TraceCategory::kPlayer, "player.ad_skip");
    return SeekTo(ToSeconds(skippable->stream_end));
  }

  double CurrentAdBreakTime() {
    if (linear_break_) {
      return static_cast<double>(linear_break_->elapsed.InMicroseconds()) /
             kMicrosecondsPerSecond;
    }
    if (playing_client_side_break_.has_value()) {
      return playing_client_side_break_->time;
    }
    const std::optional<ads::BreakPosition> position = CurrentBreakPosition();
    if (!position.has_value()) {
      return std::numeric_limits<double>::quiet_NaN();
    }
    return static_cast<double>(position->offset.InMicroseconds()) /
           kMicrosecondsPerSecond;
  }

  void UpdateTracks() {
    const double time = ToSeconds(machine_.CurrentTime());
    for (size_t index = 0; index < tracks_.length(); ++index) {
      if (const auto track = tracks_.item(index)) {
        track->Update(time);
      }
    }
  }

  TimeRanges Buffered() const {
    const auto range = machine_.GetBufferedRange();
    if (!range.has_value()) {
      return {};
    }
    return TimeRanges(
        {{.start = ToSeconds(range->start), .end = ToSeconds(range->end)}});
  }

  TimeRanges Seekable() const {
    if (machine_.GetReadyState() == ReadyState::kHaveNothing) {
      return {};
    }
    const ads::AdClock clock = AdClockNow();
    const auto range = machine_.GetSeekableRange();
    if (range.has_value()) {
      return TimeRanges({{.start = ToSeconds(ElementTime(range->start, clock)),
                          .end = ToSeconds(ElementTime(range->end, clock))}});
    }
    if (!machine_.GetDuration().is_finite()) {
      return {};
    }
    return TimeRanges(
        {{.start = 0.0,
          .end = ToSeconds(ElementTime(machine_.GetDuration(), clock))}});
  }

  std::optional<MediaError> Error() const {
    const auto& error = machine_.GetError();
    if (!error.has_value()) {
      return std::nullopt;
    }
    return MediaError(ToPublic(error->code), error->detail);
  }

  internal::CaptionFontSnapshot CaptionFonts() const {
    return caption_fonts_ == nullptr ? nullptr : caption_fonts_->attachments;
  }

  TextTrackList& Tracks() { return tracks_; }

  std::vector<AudioTrack> AudioTracks() const { return audio_tracks_; }

  std::vector<VideoTrack> VideoTracks() const { return video_tracks_; }

  bool SelectAudioTrack(std::string_view id) {
    if (ad_machine_) {
      return false;
    }
    const auto selected = std::ranges::find(audio_tracks_, id, &AudioTrack::id);
    if (selected == audio_tracks_.end()) {
      return false;
    }
    if (selected->enabled) {
      return machine_.SelectAudioTrack(id);
    }
    if (!machine_.SelectAudioTrack(id)) {
      return false;
    }
    for (AudioTrack& track : audio_tracks_) {
      track.enabled = track.id == id;
    }
    QueueTrackEvent(pipeline::MediaEventType::kAudioTracksChange);
    return true;
  }

  bool SelectVideoTrack(std::string_view id) {
    if (ad_machine_) {
      return false;
    }
    const auto selected = std::ranges::find(video_tracks_, id, &VideoTrack::id);
    if (selected == video_tracks_.end()) {
      return false;
    }
    if (selected->selected) {
      return machine_.SelectVideoTrack(id);
    }
    if (!machine_.SelectVideoTrack(id)) {
      return false;
    }
    for (VideoTrack& track : video_tracks_) {
      track.selected = track.id == id;
    }
    QueueTrackEvent(pipeline::MediaEventType::kVideoTracksChange);
    return true;
  }

  bool ClearVideoTrackSelection() {
    if (ad_machine_ || !machine_.ClearVideoTrackSelection()) {
      return false;
    }
    const std::string automatic_id = machine_.SelectedVideoTrackId();
    if (automatic_id.empty()) {
      return true;
    }
    const auto auto_track =
        std::ranges::find(video_tracks_, automatic_id, &VideoTrack::id);
    if (auto_track == video_tracks_.end()) {
      return true;
    }
    if (auto_track->selected) {
      return true;
    }
    for (VideoTrack& track : video_tracks_) {
      track.selected = track.id == automatic_id;
    }
    QueueTrackEvent(pipeline::MediaEventType::kVideoTracksChange);
    return true;
  }

  std::shared_ptr<TextTrack> AddTextTrack(TextTrackKind kind, std::string label,
                                          std::string language) {
    auto track = std::make_shared<TextTrack>(
        kind, std::move(label), std::move(language), CueMemoryBudgetBytes());
    tracks_.Add(track);
    return track;
  }

  std::shared_ptr<TextTrack> AddTextTrackFromUrl(std::string url,
                                                 std::string label,
                                                 std::string language,
                                                 TextTrackKind kind) {
    std::shared_ptr<TextTrack> track =
        AddTextTrack(kind, std::move(label), std::move(language));
    if (!load_text_track_) {
      tracks_.Remove(track->id());
      return nullptr;
    }
    const std::optional<SettingValue> max_bytes_setting =
        settings_.Get("text.sideload.max_bytes");
    const std::optional<SettingValue> fallback_setting =
        settings_.Get("text.srt.fallback_encoding");
    const std::optional<SettingValue> auto_detect_setting =
        settings_.Get("text.charset.auto_detect");
    if (!max_bytes_setting.has_value() || !fallback_setting.has_value() ||
        !auto_detect_setting.has_value()) {
      tracks_.Remove(track->id());
      return nullptr;
    }
    const auto max_bytes =
        static_cast<size_t>(std::get<std::int64_t>(*max_bytes_setting));
    const std::string fallback_encoding =
        std::get<std::string>(*fallback_setting);
    const bool auto_detect = std::get<bool>(*auto_detect_setting);
    const internal::TextParseOptions parse = TextParse();
    const std::weak_ptr<int> alive = alive_;
    load_text_track_(
        std::move(url), max_bytes,
        [this, alive, track, fallback_encoding, auto_detect, parse,
         converter =
             charset_converter_](absl::StatusOr<std::string> result) mutable {
          if (alive.expired()) {
            return;
          }
          static_cast<void>(control_->PostTask(
              [this, alive, track, fallback_encoding, auto_detect, parse,
               converter = std::move(converter),
               result = std::move(result)]() mutable {
                if (alive.expired()) {
                  return;
                }
                internal::TextTrackWarnings warnings;
                if (!result.ok() ||
                    !internal::LoadTextTrackPayload(
                        *track, *result, fallback_encoding, auto_detect, 0.0,
                        &warnings, parse, std::move(converter))) {
                  tracks_.Remove(track->id());
                  return;
                }
                if (warnings.out_of_subset) {
                  machine_.Events().Push(pipeline::MediaEvent{
                      .type = pipeline::MediaEventType::kWarning,
                      .state = machine_.Snapshot(),
                      .detail = internal::TextFeatureUnsupportedDetail(*track),
                      .track_id = std::string(),
                      .drm_session = std::nullopt});
                }
              },
              absl::ZeroDuration()));
        });
    return track;
  }

  void ToElementClock(pipeline::MediaElementState& state) const {
    const ads::AdClock clock = AdClockNow();
    if (clock.Model() != ads::AdModel::kServerGuided) {
      return;
    }
    state.current_time = clock.CurrentTimeForStreamTime(state.current_time);
    state.duration = ElementTime(state.duration, clock);
  }

  void Dispatch() {
    AdvanceAdBreaks();
    UpdateTracks();
    RefreshTrackLists();
    const std::weak_ptr<int> alive = alive_;
    DeliverTimedMetadata(alive);
    if (alive.expired()) {
      return;
    }
    DeliverRestrictions(alive);
    if (alive.expired()) {
      return;
    }
    const std::shared_ptr<Registry> registry = registry_;
    pipeline::EventQueue& queue = machine_.Events();
    std::vector<pipeline::QueueEntry> entries = queue.Drain();
    const std::uint64_t drop_count = queue.DropCount();
    for (pipeline::QueueEntry& entry : entries) {
      if (alive.expired()) {
        return;
      }
      if (auto* completion = std::get_if<pipeline::PlayCompletion>(&entry)) {
        if (completion->callback) {
          completion->callback(std::move(completion->result));
        }
      } else if (queue.DropCount() == drop_count) {
        auto& event = std::get<pipeline::MediaEvent>(entry);
        if (evidence_ != nullptr) {
          evidence_->Log()->Record(observability::MediaEventEvidence(
              ToEventType(event.type),
              event.state.current_time.InMicroseconds()));
        }
        ToElementClock(event.state);
        Deliver(event, *registry, alive);
      }
    }
  }

  Subscription AddListener(EventType type,
                           std::function<void(const std::any&)> callback) {
    auto listener = std::make_shared<Listener>();
    listener->type = type;
    listener->callback = std::move(callback);
    registry_->listeners.push_back(listener);
    return Subscription([registry = std::weak_ptr<Registry>(registry_),
                         listener = std::move(listener)] {
      listener->active = false;
      if (const std::shared_ptr<Registry> locked = registry.lock()) {
        std::erase(locked->listeners, listener);
      }
    });
  }

  Subscription AddTimedMetadataListener(
      std::function<void(const TimedMetadata&)> callback) {
    auto listener = std::make_shared<TimedMetadataListener>();
    listener->callback = std::move(callback);
    timed_metadata_listeners_->listeners.push_back(listener);
    return Subscription([registry = std::weak_ptr<TimedMetadataListeners>(
                             timed_metadata_listeners_),
                         listener = std::move(listener)] {
      listener->active = false;
      if (const std::shared_ptr<TimedMetadataListeners> locked =
              registry.lock()) {
        std::erase(locked->listeners, listener);
      }
    });
  }

  static double TimedMetadataDue(const TimedMetadata& metadata) {
    return std::isnan(metadata.start_time)
               ? -std::numeric_limits<double>::infinity()
               : metadata.start_time;
  }

  static bool SameEmsg(const TimedMetadata& a, const TimedMetadata& b) {
    return a.kind == TimedMetadataKind::kEmsg &&
           b.kind == TimedMetadataKind::kEmsg && a.scheme == b.scheme &&
           a.value == b.value && a.id == b.id;
  }

  [[nodiscard]] bool EmsgDispatched(const TimedMetadata& metadata) const {
    return metadata.kind == TimedMetadataKind::kEmsg &&
           std::ranges::find(dispatched_emsg_, KeyOf(metadata)) !=
               dispatched_emsg_.end();
  }

  void TakeArrivedTimedMetadata() {
    std::vector<TimedMetadata> arrived;
    {
      const std::scoped_lock lock(timed_metadata_->mutex);
      arrived.swap(timed_metadata_->items);
    }
    for (TimedMetadata& metadata : arrived) {
      const bool duplicate =
          EmsgDispatched(metadata) ||
          std::ranges::any_of(pending_metadata_,
                              [&metadata](const TimedMetadata& waiting) {
                                return SameEmsg(waiting, metadata);
                              });
      if (duplicate) {
        continue;
      }
      const double due = TimedMetadataDue(metadata);
      const auto at = std::ranges::upper_bound(pending_metadata_, due, {},
                                               TimedMetadataDue);
      pending_metadata_.insert(at, std::move(metadata));
      if (pending_metadata_.size() > kMaxPendingTimedMetadata) {
        pending_metadata_.pop_back();
      }
    }
  }

  void SeekTimedMetadata(double target) {
    TakeArrivedTimedMetadata();
    dispatched_emsg_.clear();
    const auto keep = std::ranges::lower_bound(pending_metadata_, target, {},
                                               TimedMetadataDue);
    pending_metadata_.erase(pending_metadata_.begin(), keep);
  }

  void DeliverTimedMetadata(const std::weak_ptr<int>& alive) {
    TakeArrivedTimedMetadata();
    if (pending_metadata_.empty() || machine_.IsSeeking()) {
      return;
    }
    const penumbra::MediaTime now = machine_.CurrentTime();
    if (!now.is_finite()) {
      return;
    }
    const auto end = std::ranges::upper_bound(pending_metadata_, ToSeconds(now),
                                              {}, TimedMetadataDue);
    const std::vector<TimedMetadata> due(
        std::make_move_iterator(pending_metadata_.begin()),
        std::make_move_iterator(end));
    pending_metadata_.erase(pending_metadata_.begin(), end);
    const std::uint64_t generation = load_generation_;
    for (const TimedMetadata& metadata : due) {
      if (metadata.kind == TimedMetadataKind::kEmsg) {
        if (EmsgDispatched(metadata)) {
          continue;
        }
        dispatched_emsg_.push_back(KeyOf(metadata));
        if (dispatched_emsg_.size() > kMaxRememberedEmsg) {
          dispatched_emsg_.pop_front();
        }
      }
      const std::vector<std::shared_ptr<TimedMetadataListener>> listeners =
          timed_metadata_listeners_->listeners;
      for (const std::shared_ptr<TimedMetadataListener>& listener : listeners) {
        if (alive.expired() || generation != load_generation_) {
          return;
        }
        if (listener->active && listener->callback) {
          listener->callback(metadata);
        }
      }
    }
  }

  Subscription AddSettingsListener(
      std::function<void(std::string_view)> callback) {
    auto listener = std::make_shared<SettingsListener>();
    listener->callback = std::move(callback);
    settings_listeners_->listeners.push_back(listener);
    return Subscription([registry = std::weak_ptr<SettingsListeners>(
                             settings_listeners_),
                         listener = std::move(listener)] {
      listener->active = false;
      if (const std::shared_ptr<SettingsListeners> locked = registry.lock()) {
        std::erase(locked->listeners, listener);
      }
    });
  }

  void NotifySettingsListeners(std::string_view key) {
    const std::weak_ptr<int> alive = alive_;
    const std::vector<std::shared_ptr<SettingsListener>> snapshot =
        settings_listeners_->listeners;
    for (const std::shared_ptr<SettingsListener>& listener : snapshot) {
      if (listener->active) {
        listener->callback(key);
        if (alive.expired()) {
          return;
        }
      }
    }
  }

  bool StartLinearAd(std::string url, std::string_view break_id) {
    if (!resolve_source_ || url.empty() ||
        (!ad_machine_ && !machine_.PrepareOutputHandoff())) {
      return false;
    }
    const bool held =
        ad_machine_ && ad_machine_->IsPaused() && !ad_machine_->IsEnded();
    const auto previous =
        ad_machine_ ? ad_machine_->ReleaseOutput() : machine_.ReleaseOutput();
    if (break_id.empty()) {
      linear_break_.reset();
    } else if (!linear_break_ || linear_break_->marker.id != break_id) {
      linear_break_ = LinearBreak{.marker = {.id = std::string(break_id),
                                             .content_start = ContentTime()},
                                  .elapsed = penumbra::TimeDelta::Zero()};
    }
    ad_machine_ = machine_.CreateAdPipeline();
    ad_play_denied_ = false;
    ad_machine_->Load([this, url = std::move(url)] {
      const auto snapshot = settings_.impl_->Store().TakeSnapshot();
      const auto max_bytes =
          static_cast<std::size_t>(snapshot.Get(settings::kDashMpdMaxBytes));
      return resolve_source_(url, nullptr, {}, {}, false, {}, max_bytes,
                             snapshot);
    });
    ad_machine_->AcquireOutput(previous);
    if (!held) {
      ad_machine_->Play({});
    }
    return true;
  }

  std::optional<internal::LinearAdPlayback> PollLinearAd() {
    if (!ad_machine_) {
      return std::nullopt;
    }
    for (const auto& entry : ad_machine_->Events().Drain()) {
      if (const auto* play = std::get_if<pipeline::PlayCompletion>(&entry);
          play != nullptr && play->result.code == PlayResultCode::kNotAllowed) {
        ad_play_denied_ = true;
      }
    }
    int code = ad_play_denied_ ? 405 : 0;
    if (const auto& error = ad_machine_->GetError()) {
      switch (error->detail.code) {
        case base::ErrorCode::kSourceNotFound:
          code = 401;
          break;
        case base::ErrorCode::kNetworkTimeout:
          code = 402;
          break;
        case base::ErrorCode::kCodecUnsupported:
        case base::ErrorCode::kSourceTypeUnsupported:
        case base::ErrorCode::kNetworkSchemeUnsupported:
        case base::ErrorCode::kNetworkUrlInvalid:
          code = 403;
          break;
        default:
          code = 405;
          break;
      }
    }
    return internal::LinearAdPlayback{
        .position = ad_machine_->CurrentTime() - penumbra::MediaTime::Zero(),
        .paused = ad_machine_->IsPaused() && !ad_machine_->IsEnded(),
        .complete = ad_machine_->IsEnded(),
        .vast_error = code};
  }

  void SetLinearAdPaused(bool paused) {
    if (!ad_machine_ || ad_machine_->IsPaused() == paused) {
      return;
    }
    if (paused) {
      ad_machine_->Pause();
    } else {
      ad_machine_->Play({});
    }
  }

  void SetLinearAdBreakElapsed(penumbra::TimeDelta elapsed) {
    if (linear_break_ && elapsed.is_finite() &&
        elapsed >= penumbra::TimeDelta::Zero()) {
      linear_break_->elapsed = elapsed;
    }
  }

  std::weak_ptr<void> ReleaseLinearAd() {
    const auto previous = ad_machine_->ReleaseOutput();
    ad_machine_.reset();
    linear_break_.reset();
    return previous;
  }

  void EndLinearAd() {
    if (ad_machine_) {
      machine_.AcquireOutput(ReleaseLinearAd());
    }
  }

  void Play(PlayCallback done) {
    const std::weak_ptr<int> alive = alive_;
    if (machine_.Play(std::move(done)) && !alive.expired() && ad_machine_ &&
        !ad_machine_->IsEnded()) {
      ad_machine_->Play(
          {}, pipeline::PlaybackStateMachine::PlayAdmission::kAlreadyAllowed);
    }
  }

  void Pause() {
    const std::weak_ptr<int> alive = alive_;
    machine_.Pause();
    if (!alive.expired() && ad_machine_ && !ad_machine_->IsEnded()) {
      ad_machine_->Pause();
    }
  }

  bool SetVolume(double value) {
    return machine_.SetVolume(value).ok() &&
           (!ad_machine_ || ad_machine_->SetVolume(value).ok());
  }

  void SetMuted(bool value) {
    static_cast<void>(machine_.SetMuted(value));
    if (ad_machine_) {
      static_cast<void>(ad_machine_->SetMuted(value));
    }
  }

  std::uint64_t LinearAdBandwidthEstimate() const {
    return bandwidth_estimate_ ? bandwidth_estimate_() : 0;
  }

  std::shared_ptr<base::SequencedTaskRunner> LinearAdTaskRunner() const {
    return std::make_shared<ControlSequence>(control_);
  }

  std::weak_ptr<void> Lifetime() const { return alive_; }

  pipeline::PlaybackStateMachine& Machine() { return machine_; }
  const pipeline::PlaybackStateMachine& Machine() const { return machine_; }
  bool preserves_pitch() const { return machine_.PreservesPitch(); }
  void set_preserves_pitch(bool value) {
    static_cast<void>(machine_.SetPreservesPitch(value));
  }

  StatisticsSnapshot Statistics(bool include_unstable_debug) {
    UpdateQoeEnabled();
    return statistics_.GetSnapshot(include_unstable_debug);
  }

  Settings& settings() { return settings_; }
  const Settings& settings() const { return settings_; }

  penumbra::VideoFill ReadVideoFill(const settings::Snapshot& snapshot) const {
    penumbra::VideoFill fill = internal::ResolveVideoFill(
        snapshot.Get(settings::kUiVideoFillMode),
        snapshot.Get(settings::kUiVideoFillColor),
        snapshot.Get(settings::kUiVideoFillFilter), theme_paint_);
    const settings::PerfProfile profile = snapshot.Get(settings::kPerfProfile);
    const bool low_memory =
        profile == settings::PerfProfile::kLowMemory ||
        (profile == settings::PerfProfile::kAuto && machine_.IsLowMemory());
    if (decoration_reduced_ || low_memory ||
        snapshot.Get(settings::kUiMotionReduce) ==
            settings::UiMotionReduce::kAlways) {
      fill.mode = penumbra::VideoFillMode::kSolid;
      fill.filter = {};
    }
    return fill;
  }

  void RefreshVideoFill() {
    penumbra::DisplaySettings display = machine_.GetDisplaySettings();
    display.fill = ReadVideoFill(settings_.impl_->Store().TakeSnapshot());
    machine_.SetDisplaySettings(display);
  }

  void SetThemePaint(internal::ThemePaint paint) {
    if (control_ == nullptr) {
      theme_paint_ = std::move(paint);
      return;
    }
    auto shared = std::make_shared<internal::ThemePaint>(std::move(paint));
    static_cast<void>(control_->PostTask(
        [this, alive = std::weak_ptr<int>(alive_), shared] {
          if (!alive.expired()) {
            theme_paint_ = *shared;
            RefreshVideoFill();
          }
        },
        absl::ZeroDuration()));
  }

  void SetDecorationReduced(bool reduced) {
    if (control_ == nullptr) {
      decoration_reduced_ = reduced;
      return;
    }
    static_cast<void>(control_->PostTask(
        [this, alive = std::weak_ptr<int>(alive_), reduced] {
          if (!alive.expired()) {
            decoration_reduced_ = reduced;
            RefreshVideoFill();
          }
        },
        absl::ZeroDuration()));
  }

  penumbra::MediaTime PresentationTime() const {
    return ad_machine_ ? ad_machine_->PresentationTime()
                       : machine_.PresentationTime();
  }

  std::optional<pipeline::PictureInfo> Picture() {
    return ad_machine_ ? ad_machine_->Picture() : machine_.Picture();
  }

  std::shared_ptr<penumbra::Port> GetPort() const { return port_; }

  bool ShowsProtectedContent() const {
    return machine_.HoldsProtectedSamples() ||
           (ad_machine_ && ad_machine_->HoldsProtectedSamples());
  }

  internal::PlaybackPressure ReadPlaybackPressure() const {
    return {.memory_constrained = machine_.IsMemoryConstrained(),
            .late_video_reports = late_video_reports_};
  }

  VideoOutputResult SetVideoOutput(void* native_window) {
    if (port_ == nullptr) {
      return VideoOutputResult::kUnsupported;
    }
    const absl::Status status = port_->SetVideoOutput(native_window);
    video_output_attached_ = status.ok() && native_window != nullptr;
    if (status.ok()) {
      return VideoOutputResult::kAccepted;
    }
    if (absl::IsUnimplemented(status)) {
      return VideoOutputResult::kUnsupported;
    }
    Log(TraceCategory::kPlayer, LogLevel::kWarning, "video output rejected");
    return VideoOutputResult::kRejected;
  }

  [[nodiscard]] observability::LogFilter EngineLogFilter() const {
    return {.level = ToEngineLevel(log_level_.load(std::memory_order_relaxed)),
            .categories = log_category_mask_.load(std::memory_order_relaxed)};
  }
  void UpdateLogOutput() {
    if (log_output_.has_value()) {
      log_output_->SetFilter(EngineLogFilter());
    }
  }
  void DetachVideoOutput() {
    if (video_output_attached_) {
      static_cast<void>(SetVideoOutput(nullptr));
    }
  }
  bool RunsOnControlSequence() const {
    return control_ != nullptr && control_->RunsTasksInCurrentSequence();
  }
  bool PostControlTask(std::function<void()> task, absl::Duration delay) {
    return control_ != nullptr &&
           control_->PostTask(std::move(task), delay).ok();
  }

  void Log(TraceCategory category, LogLevel level, std::string message,
           std::map<std::string, std::string> fields = {}) const {
    if (!log_sink_ ||
        static_cast<unsigned>(level) <
            static_cast<unsigned>(log_level_.load(std::memory_order_relaxed)) ||
        (log_category_mask_.load(std::memory_order_relaxed) &
         (std::uint32_t{1} << static_cast<unsigned>(category))) == 0) {
      return;
    }
    log_sink_({.category = category,
               .level = level,
               .message = std::move(message),
               .fields = std::move(fields)});
  }

  void Trace(TraceCategory category, std::string name) const {
    if (trace_sink_ &&
        (trace_category_mask_.load(std::memory_order_relaxed) &
         (std::uint32_t{1} << static_cast<unsigned>(category))) != 0) {
      trace_sink_({.category = category,
                   .phase = TracePhase::kInstant,
                   .name = std::move(name),
                   .value = 0});
    }
  }

  void ReportMetric(const observability::MetricsEvent& event) {
    UpdateQoeEnabled();
    observability::ReportMetric(statistics_, event);
  }

  static pipeline::PlaybackStateMachine::Config MakeConfig(
      const PlayerOptions& options, const Settings& settings,
      std::size_t fetch_batch_samples) {
    pipeline::PlaybackStateMachine::Config config;
    config.clock = &base::GetDefaultTickClock();
    if (fetch_batch_samples != 0) {
      config.fetch_batch_samples = fetch_batch_samples;
    }
    const auto forward_goal = settings.Get("buffer.forward_goal_ms");
    const auto back_goal = settings.Get("buffer.back_goal_ms");
    if (const auto snap = settings.Get("playback.seek.fast_mode_snap");
        snap.has_value()) {
      config.fast_seek_snap = FastSeekSnapFrom(*snap);
    }
    const auto start_threshold = settings.Get("buffer.start_threshold_ms");
    const auto rebuffer_threshold =
        settings.Get("buffer.rebuffer_threshold_ms");
    const auto video_max_bytes = settings.Get("buffer.video_max_bytes");
    const auto audio_max_bytes = settings.Get("buffer.audio_max_bytes");
    const auto timeupdate_interval =
        settings.Get("player.events.timeupdate_interval_ms");
    if (!forward_goal.has_value() || !back_goal.has_value() ||
        !start_threshold.has_value() || !rebuffer_threshold.has_value() ||
        !video_max_bytes.has_value() || !audio_max_bytes.has_value() ||
        !timeupdate_interval.has_value()) {
      return config;
    }
    config.preroll_ms = options.preroll_ms;
    config.buffer.forward_goal_ms = std::get<std::int64_t>(*forward_goal);
    config.buffer.back_goal_ms = std::get<std::int64_t>(*back_goal);
    config.buffer.start_threshold_ms = std::get<std::int64_t>(*start_threshold);
    config.buffer.rebuffer_threshold_ms =
        std::get<std::int64_t>(*rebuffer_threshold);
    config.buffer.video_max_bytes =
        static_cast<std::uint64_t>(std::get<std::int64_t>(*video_max_bytes));
    config.buffer.audio_max_bytes =
        static_cast<std::uint64_t>(std::get<std::int64_t>(*audio_max_bytes));
    config.allow_playback = options.allow_playback;
    config.timeupdate_interval_ms =
        static_cast<int>(std::get<std::int64_t>(*timeupdate_interval));
    config.minimum_audible_rate = options.minimum_audible_rate;
    config.maximum_audible_rate = options.maximum_audible_rate;
    return config;
  }

  static pipeline::MemoryProfileSignals MemoryProfileSignalsFrom(
      const penumbra::Port* port) {
    if (port == nullptr) {
      return {};
    }
    const penumbra::DeviceMemorySignals signals =
        port->GetDeviceMemorySignals();
    return {.low_ram_device = signals.low_ram_device,
            .total_memory_bytes = signals.total_memory_bytes,
            .device_memory_gib = signals.device_memory_gib};
  }

  static pipeline::FastSeekSnap FastSeekSnapFrom(const SettingValue& value) {
    const auto* name = std::get_if<std::string>(&value);
    return name != nullptr && *name == "nearest"
               ? pipeline::FastSeekSnap::kNearest
               : pipeline::FastSeekSnap::kPrevious;
  }

  absl::Status ConfigureTlsPostQuantumMode(const SettingValue& value) {
    if (!std::holds_alternative<std::string>(value)) {
      return absl::InvalidArgumentError(
          "TLS post-quantum mode must be a string");
    }
    const auto& selected = std::get<std::string>(value);
    auto mode = penumbra::TlsPostQuantumMode::kPrefer;
    if (selected == "prefer") {
      mode = penumbra::TlsPostQuantumMode::kPrefer;
    } else if (selected == "off") {
      mode = penumbra::TlsPostQuantumMode::kOff;
    } else if (selected == "require") {
      mode = penumbra::TlsPostQuantumMode::kRequire;
    } else {
      return absl::InvalidArgumentError(
          absl::StrCat("unsupported TLS post-quantum mode: ", selected));
    }
    if (port_ == nullptr) {
      return absl::OkStatus();
    }
    const auto transport = port_->GetHttpTransport();
    if (!transport.ok()) {
      return transport.status();
    }
    (*transport)->SetTlsPostQuantumMode(mode);
    return absl::OkStatus();
  }

  bool ApplyPlaybackSetting(std::string_view key, const SettingValue& value) {
    if (key == "playback.seek.fast_mode_snap") {
      machine_.SetFastSeekSnap(FastSeekSnapFrom(value));
      return true;
    }
    if (key == "playback.display.rate_match") {
      penumbra::DisplaySettings display = machine_.GetDisplaySettings();
      display.rate_match = ToDisplayRateMatch(
          settings_.impl_->Store().Get(settings::kPlaybackDisplayRateMatch));
      machine_.SetDisplaySettings(display);
      return true;
    }
    if (key == "ui.video.fit") {
      penumbra::DisplaySettings display = machine_.GetDisplaySettings();
      display.fit =
          ToVideoFit(settings_.impl_->Store().Get(settings::kUiVideoFit));
      machine_.SetDisplaySettings(display);
      return true;
    }
    if (key == "ui.video.fill.mode" || key == "ui.video.fill.color" ||
        key == "ui.video.fill.filter" || key == "ui.motion.reduce") {
      RefreshVideoFill();
      return true;
    }
    if (key == "audio.resume_after_interruption" ||
        key == "audio.pause_on_route_loss") {
      penumbra::AudioSessionSettings audio = machine_.GetAudioSessionSettings();
      const auto snapshot = settings_.impl_->Store().TakeSnapshot();
      audio.resume_after_interruption =
          snapshot.Get(settings::kAudioResumeAfterInterruption);
      audio.pause_on_route_loss =
          snapshot.Get(settings::kAudioPauseOnRouteLoss);
      machine_.SetAudioSessionSettings(audio);
      return true;
    }
    if (key == "player.events.timeupdate_interval_ms") {
      static_cast<void>(machine_.SetTimeUpdateInterval(
          static_cast<int>(std::get<std::int64_t>(value))));
      return true;
    }
    return false;
  }

  void ApplyTlsPostQuantumSetting(const std::weak_ptr<int>& alive,
                                  const SettingValue& value) {
    const absl::Status status = ConfigureTlsPostQuantumMode(value);
    if (control_ == nullptr) {
      return;
    }
    static_cast<void>(control_->PostTask(
        [this, alive, status] {
          if (alive.expired()) {
            return;
          }
          ReportUnhonouredLiveSetting("network.tls.post_quantum");
          if (!status.ok()) {
            Log(TraceCategory::kNet, LogLevel::kError,
                absl::StrCat("cannot configure TLS post-quantum mode: ",
                             status.message()));
          }
        },
        absl::ZeroDuration()));
  }

  void ApplySetting(std::string_view key, const SettingValue& value) {
    if (key == "text.cue_memory_budget_kb") {
      ApplyCueMemoryBudget();
      return;
    }
    if (key == "text.webvtt.max_cue_text_bytes") {
      RefreshTextLimits(internal::SettingsAccess::Snapshot(settings_));
      return;
    }
    if (key == "text.enabled" || key == "text.auto_select" ||
        key == "text.cea608.default_channel" ||
        key == "text.cea708.prefer_over_608") {
      ApplyCeaCaptionPreferences(settings_.impl_->Store().TakeSnapshot());
      return;
    }
    if (key == "observability.log.level" &&
        std::holds_alternative<std::string>(value)) {
      log_level_.store(ParseLogLevel(std::get<std::string>(value)),
                       std::memory_order_relaxed);
      UpdateLogOutput();
      return;
    }
    if ((key == "observability.log.categories" ||
         key == "observability.trace.categories") &&
        std::holds_alternative<std::vector<std::string>>(value)) {
      std::uint32_t mask = 0;
      for (const std::string& name :
           std::get<std::vector<std::string>>(value)) {
        if (const auto category = ToTraceCategory(name); category.has_value()) {
          mask |= std::uint32_t{1} << static_cast<unsigned>(*category);
        }
      }
      if (key == "observability.log.categories") {
        const std::uint32_t admitted =
            mask == 0 && std::get<std::vector<std::string>>(value).empty()
                ? observability::kAllCategories
                : mask;
        log_category_mask_.store(admitted, std::memory_order_relaxed);
        UpdateLogOutput();
      } else {
        trace_category_mask_.store(mask, std::memory_order_relaxed);
        observability::SetTraceCategoryMask(mask);
      }
      return;
    }
    if (ApplyPlaybackSetting(key, value)) {
      return;
    }
    ApplyBufferSetting(key, value);
  }

  void ApplyBufferSetting(std::string_view key, const SettingValue& value) {
    const std::int64_t* const integer = std::get_if<std::int64_t>(&value);
    if (!key.starts_with("buffer.") || integer == nullptr) {
      return;
    }
    pipeline::BufferManager::Config config = machine_.GetBufferConfig();
    const std::int64_t number = *integer;
    if (key == "buffer.forward_goal_ms") {
      config.forward_goal_ms = number;
    } else if (key == "buffer.back_goal_ms") {
      config.back_goal_ms = number;
    } else if (key == "buffer.start_threshold_ms") {
      config.start_threshold_ms = number;
    } else if (key == "buffer.rebuffer_threshold_ms") {
      config.rebuffer_threshold_ms = number;
    } else if (key == "buffer.video_max_bytes") {
      config.video_max_bytes = static_cast<std::uint64_t>(number);
    } else if (key == "buffer.audio_max_bytes") {
      config.audio_max_bytes = static_cast<std::uint64_t>(number);
    } else {
      return;
    }
    static_cast<void>(machine_.SetBufferConfig(config));
  }

 private:
  void ScheduleEvidenceDrain(absl::Duration delay) {
    if (evidence_ == nullptr || control_ == nullptr) {
      return;
    }
    static_cast<void>(control_->PostTask(
        [this, alive = std::weak_ptr<int>(alive_)] {
          if (alive.expired()) {
            return;
          }
          evidence_->Drain();
          ScheduleEvidenceDrain(kEvidenceDrainInterval);
        },
        delay));
  }

  void QueueTrackEvent(pipeline::MediaEventType type,
                       std::string_view track_id = {}) {
    machine_.Events().Push(
        pipeline::MediaEvent{.type = type,
                             .state = machine_.Snapshot(),
                             .detail = std::nullopt,
                             .track_id = std::string(track_id),
                             .drm_session = std::nullopt});
  }

  bool MergeAudioTracks(std::vector<AudioTrack>& next_audio) {
    const std::string active_audio_id = machine_.SelectedAudioTrackId();
    const auto old_audio_selection = std::ranges::find_if(
        audio_tracks_, [](const AudioTrack& track) { return track.enabled; });
    const std::string old_audio_id = old_audio_selection == audio_tracks_.end()
                                         ? std::string{}
                                         : old_audio_selection->id;
    for (AudioTrack& track : next_audio) {
      const auto previous =
          std::ranges::find(audio_tracks_, track.id, &AudioTrack::id);
      if (previous != audio_tracks_.end()) {
        track.enabled = previous->enabled;
      } else {
        QueueTrackEvent(pipeline::MediaEventType::kAudioTrackAdd, track.id);
      }
      if (!active_audio_id.empty()) {
        track.enabled = track.id == active_audio_id;
      }
    }
    for (const AudioTrack& track : audio_tracks_) {
      if (std::ranges::find(next_audio, track.id, &AudioTrack::id) ==
          next_audio.end()) {
        QueueTrackEvent(pipeline::MediaEventType::kAudioTrackRemove, track.id);
      }
    }
    const auto selected_audio = std::ranges::find_if(
        next_audio, [](const AudioTrack& track) { return track.enabled; });
    const std::string new_audio_id =
        selected_audio == next_audio.end() ? std::string{} : selected_audio->id;
    return old_audio_id != new_audio_id;
  }

  void RefreshTrackLists() {
    const pipeline::SourceDescription& description =
        machine_.GetSourceDescription();
    std::vector<AudioTrack> next_audio = description.audio_tracks;
    std::vector<VideoTrack> next_video = description.video_tracks;
    const std::string active_video_id = machine_.SelectedVideoTrackId();
    const bool audio_selection_changed = MergeAudioTracks(next_audio);
    bool video_selection_changed = false;
    const auto old_video_selection = std::ranges::find_if(
        video_tracks_, [](const VideoTrack& track) { return track.selected; });
    const std::string old_video_id = old_video_selection == video_tracks_.end()
                                         ? std::string{}
                                         : old_video_selection->id;
    for (VideoTrack& track : next_video) {
      const auto previous =
          std::ranges::find(video_tracks_, track.id, &VideoTrack::id);
      if (previous != video_tracks_.end()) {
        track.selected = previous->selected;
      } else {
        QueueTrackEvent(pipeline::MediaEventType::kVideoTrackAdd, track.id);
      }
      if (!active_video_id.empty()) {
        track.selected = track.id == active_video_id;
      }
    }
    for (const VideoTrack& track : video_tracks_) {
      if (std::ranges::find(next_video, track.id, &VideoTrack::id) ==
          next_video.end()) {
        QueueTrackEvent(pipeline::MediaEventType::kVideoTrackRemove, track.id);
      }
    }
    const auto selected_video = std::ranges::find_if(
        next_video, [](const VideoTrack& track) { return track.selected; });
    const std::string new_video_id =
        selected_video == next_video.end() ? std::string{} : selected_video->id;
    video_selection_changed = old_video_id != new_video_id;
    audio_tracks_ = std::move(next_audio);
    video_tracks_ = std::move(next_video);
    if (audio_selection_changed) {
      QueueTrackEvent(pipeline::MediaEventType::kAudioTracksChange);
    }
    if (video_selection_changed) {
      QueueTrackEvent(pipeline::MediaEventType::kVideoTracksChange);
    }
    url_text_tracks_.Sync(machine_.UrlTextTracks(), CueMemoryBudgetBytes());
  }

  void UpdateQoeEnabled() {
    if (qoe_enabled_) {
      statistics_.SetEnabled(qoe_enabled_());
    }
  }

  std::shared_ptr<penumbra::PlayerFactory> factory_;
  std::shared_ptr<penumbra::CapabilityProvider> capabilities_;
  std::shared_ptr<penumbra::Port> port_;
  std::optional<observability::ScopedLogOutput> log_output_;
  bool video_output_attached_ = false;
  std::shared_ptr<const penumbra::SubtitleCharsetConverter> charset_converter_;
  internal::SourceResolver resolve_source_;
  internal::TextTrackUrlLoader load_text_track_;
  std::function<std::uint64_t()> bandwidth_estimate_;
  std::function<bool()> qoe_enabled_;
  observability::StatisticsModel statistics_;
  Settings settings_;
  internal::ThemePaint theme_paint_;
  bool decoration_reduced_ = false;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  std::uint64_t decryption_generation_ = 0;
  std::unique_ptr<EvidenceStream> evidence_;
  TextTrackList tracks_;
  std::uint64_t late_video_reports_ = 0;
  pipeline::PlaybackStateMachine machine_;
  internal::UrlTextTracks url_text_tracks_{
      tracks_,
      [this](std::string_view id) { return machine_.SelectTextTrack(id); }};
  std::unique_ptr<pipeline::PlaybackStateMachine> ad_machine_;
  bool ad_play_denied_ = false;
  std::atomic<LogLevel> log_level_;
  bool src_set_ = false;
  std::atomic<std::uint32_t> log_category_mask_;
  std::atomic<std::uint32_t> trace_category_mask_;
  int cue_budget_kb_;
  std::shared_ptr<internal::TextLiveLimits> text_limits_ =
      std::make_shared<internal::TextLiveLimits>();
  LogSink log_sink_;
  TraceSink trace_sink_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::string src_;
  std::vector<ads::StreamBreak> stitched_breaks_;
  std::vector<ads::ContentBreak> server_guided_breaks_;
  std::vector<ClientSideAdBreak> client_side_breaks_;
  struct PlayingClientSideBreak {
    std::size_t index = 0;
    double time = 0.0;
  };
  std::optional<PlayingClientSideBreak> playing_client_side_break_;
  struct LinearBreak {
    ClientSideAdBreak marker;
    penumbra::TimeDelta elapsed;
  };
  std::optional<LinearBreak> linear_break_;
  std::optional<PublicTimeMapping> provider_mapping_;
  struct Snapback {
    std::vector<ads::TimelineBreak> breaks;
    penumbra::MediaTime resume;
  };
  std::map<std::int64_t, BreakRules> stitched_restrictions_;
  std::map<std::int64_t, BreakRules> server_guided_restrictions_;
  std::vector<AdRestriction> pending_restrictions_;
  std::shared_ptr<AdRestrictionListeners> restriction_listeners_ =
      std::make_shared<AdRestrictionListeners>();
  double rate_before_restriction_ = 0.0;
  std::set<std::int64_t> played_breaks_;
  std::optional<Snapback> snapback_;
  std::optional<ads::TimelineBreak> observed_break_;
  std::shared_ptr<Registry> registry_ = std::make_shared<Registry>();
  std::shared_ptr<SettingsListeners> settings_listeners_ =
      std::make_shared<SettingsListeners>();
  std::shared_ptr<TimedMetadataQueue> timed_metadata_ =
      std::make_shared<TimedMetadataQueue>();
  std::shared_ptr<TimedMetadataListeners> timed_metadata_listeners_ =
      std::make_shared<TimedMetadataListeners>();
  std::uint64_t load_generation_ = 0;
  std::vector<TimedMetadata> pending_metadata_;
  std::deque<EmsgKey> dispatched_emsg_;
  std::shared_ptr<internal::CaptionFontResources> caption_fonts_;
  std::shared_ptr<internal::CeaCaptionSelection> cea_selection_;
  std::vector<std::string> text_preferred_languages_;
  bool platform_requests_captions_ = false;
  Subscription text_track_events_;
  std::vector<AudioTrack> audio_tracks_;
  std::vector<VideoTrack> video_tracks_;
};

namespace internal {

std::unique_ptr<Player> PlayerAccess::Create(
    PlayerOptions options, std::shared_ptr<penumbra::ControlTaskRunner> control,
    PlayerDependencies dependencies) {
  const Settings settings(std::make_unique<Settings::Impl>(CurrentPlatform()));
  if (control == nullptr || dependencies.factory == nullptr ||
      options.text_cue_memory_budget_kb < 64 ||
      options.text_cue_memory_budget_kb > 65536 ||
      !pipeline::PlaybackStateMachine::ValidateConfig(
           Player::Impl::MakeConfig(options, settings,
                                    dependencies.fetch_batch_samples))
           .ok()) {
    return nullptr;
  }
  return std::unique_ptr<Player>(new Player(std::make_unique<Player::Impl>(
      std::move(options), std::move(control), std::move(dependencies))));
}

void PlayerAccess::ReportMetric(Player& player,
                                const observability::MetricsEvent& event) {
  player.impl_->ReportMetric(event);
}

CaptionFontSnapshot PlayerAccess::GetCaptionFonts(Player& player) {
  return player.impl_->CaptionFonts();
}

CaptionFontSnapshot GetCaptionFonts(Player& player) {
  return PlayerAccess::GetCaptionFonts(player);
}

std::shared_ptr<penumbra::Port> PlayerAccess::GetPort(Player& player) {
  return player.impl_->GetPort();
}

std::optional<pipeline::PictureInfo> PlayerAccess::Picture(Player& player) {
  return player.impl_->Picture();
}

penumbra::MediaTime PlayerAccess::PresentationTime(Player& player) {
  return player.impl_->PresentationTime();
}

bool PlayerAccess::RunsOnControlSequence(Player& player) {
  return player.impl_->RunsOnControlSequence();
}

PlaybackPressure PlayerAccess::ReadPlaybackPressure(Player& player) {
  return player.impl_->ReadPlaybackPressure();
}

bool PlayerAccess::ShowsProtectedContent(Player& player) {
  return player.impl_->ShowsProtectedContent();
}

Subscription PlayerAccess::AddSettingsListener(
    Player& player, std::function<void(std::string_view)> listener) {
  return player.impl_->AddSettingsListener(std::move(listener));
}

bool PlayerAccess::PostControlTask(Player& player, std::function<void()> task,
                                   absl::Duration delay) {
  return player.impl_->PostControlTask(std::move(task), delay);
}

Player::Impl& PlayerAccess::Internals(Player& player) { return *player.impl_; }

bool StartLinearAd(Player& player, std::string url, std::string_view break_id) {
  return PlayerAccess::Internals(player).StartLinearAd(std::move(url),
                                                       break_id);
}

void SetLinearAdBreakElapsed(Player& player, penumbra::TimeDelta elapsed) {
  PlayerAccess::Internals(player).SetLinearAdBreakElapsed(elapsed);
}

std::optional<LinearAdPlayback> PollLinearAd(Player& player) {
  return PlayerAccess::Internals(player).PollLinearAd();
}

void SetLinearAdPaused(Player& player, bool paused) {
  PlayerAccess::Internals(player).SetLinearAdPaused(paused);
}

void EndLinearAd(Player& player) {
  PlayerAccess::Internals(player).EndLinearAd();
}

std::uint64_t LinearAdBandwidthEstimate(Player& player) {
  return PlayerAccess::Internals(player).LinearAdBandwidthEstimate();
}

std::shared_ptr<base::SequencedTaskRunner> LinearAdTaskRunner(Player& player) {
  return PlayerAccess::Internals(player).LinearAdTaskRunner();
}

std::weak_ptr<void> LinearAdPlayerLifetime(Player& player) {
  return PlayerAccess::Internals(player).Lifetime();
}

std::shared_ptr<penumbra::Port> GetPort(Player& player) {
  return PlayerAccess::GetPort(player);
}

penumbra::MediaTime PresentationTime(Player& player) {
  return PlayerAccess::PresentationTime(player);
}

bool RunsOnControlSequence(Player& player) {
  return PlayerAccess::RunsOnControlSequence(player);
}

PlaybackPressure ReadPlaybackPressure(Player& player) {
  return PlayerAccess::ReadPlaybackPressure(player);
}

bool ShowsProtectedContent(Player& player) {
  return PlayerAccess::ShowsProtectedContent(player);
}

bool PostControlTask(Player& player, std::function<void()> task,
                     absl::Duration delay) {
  return PlayerAccess::PostControlTask(player, std::move(task), delay);
}

void SetThemePaint(Player& player, ThemePaint paint) {
  PlayerAccess::Internals(player).SetThemePaint(std::move(paint));
}

void SetDecorationReduced(Player& player, bool reduced) {
  PlayerAccess::Internals(player).SetDecorationReduced(reduced);
}

}

Player::Player(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Player::~Player() {
  if (impl_ != nullptr) {
    impl_->DetachVideoOutput();
  }
}

const std::string& Player::src() const { return impl_->src(); }

void Player::set_src(std::string src) { impl_->SetSrc(std::move(src)); }

void Player::Load() { impl_->Load(); }

CanPlayTypeResult Player::CanPlayType(std::string_view type) const {
  return impl_->CanPlayType(type);
}

NetworkState Player::network_state() const {
  return impl_->Machine().GetNetworkState();
}

void Player::Play(PlayCallback done) {
  impl_->Log(TraceCategory::kPlayer, LogLevel::kInfo, "play requested");
  impl_->Trace(TraceCategory::kPlayer, "player.play");
  impl_->Play(std::move(done));
}

void Player::Pause() {
  impl_->Log(TraceCategory::kPlayer, LogLevel::kInfo, "pause requested");
  impl_->Trace(TraceCategory::kPlayer, "player.pause");
  impl_->Pause();
}

bool Player::paused() const { return impl_->Machine().IsPaused(); }

bool Player::ended() const { return impl_->Machine().IsEnded(); }

bool Player::autoplay() const { return impl_->Machine().GetAutoplay(); }

void Player::set_autoplay(bool autoplay) {
  impl_->Machine().SetAutoplay(autoplay);
}

bool Player::loop() const { return impl_->Machine().GetLoop(); }

void Player::set_loop(bool loop) { impl_->Machine().SetLoop(loop); }

double Player::current_time() const { return impl_->CurrentTime(); }

bool Player::set_current_time(double seconds) {
  return impl_->UserSeek(seconds, false);
}

bool Player::FastSeek(double seconds) { return impl_->UserSeek(seconds, true); }

bool Player::seeking() const { return impl_->Machine().IsSeeking(); }

double Player::duration() const { return impl_->Duration(); }

TimeRanges Player::buffered() const { return impl_->Buffered(); }

TimeRanges Player::seekable() const { return impl_->Seekable(); }

bool Player::SeekToLive() { return impl_->SeekToLive(); }

double Player::content_time() const { return impl_->ContentTime(); }

bool Player::SeekToContentTime(double seconds) {
  return impl_->SeekToContentTime(seconds);
}

bool Player::SetStitchedAdBreaks(const std::vector<StitchedAdBreak>& breaks) {
  return impl_->SetStitchedAdBreaks(breaks);
}

bool Player::SetServerGuidedAdBreaks(
    const std::vector<InterstitialAdBreak>& breaks) {
  return impl_->SetServerGuidedAdBreaks(breaks);
}

bool Player::SetClientSideAdBreaks(
    const std::vector<ClientSideAdBreak>& breaks) {
  return impl_->SetClientSideAdBreaks(breaks);
}

bool Player::ReportClientSideAdBreak(std::string_view id, double time) {
  return impl_->ReportClientSideAdBreak(id, time);
}

void Player::EndClientSideAdBreak() { impl_->EndClientSideAdBreak(); }

std::vector<AdBreakInfo> Player::ad_breaks() const { return impl_->AdBreaks(); }

std::optional<AdBreakInfo> Player::current_ad_break() const {
  return impl_->CurrentAdBreak();
}

double Player::current_ad_break_time() const {
  return impl_->CurrentAdBreakTime();
}

bool Player::CanSkipAdBreak() const {
  return impl_->SkippableBreak().has_value();
}

bool Player::SkipAdBreak() { return impl_->SkipAdBreak(); }

void Player::SetAdTimeMapping(std::shared_ptr<const AdTimeMapping> mapping) {
  impl_->SetAdTimeMapping(std::move(mapping));
}

bool Player::is_at_live_edge() const { return impl_->Machine().IsAtLiveEdge(); }

std::optional<double> Player::live_latency() const {
  const std::optional<penumbra::TimeDelta> latency =
      impl_->Machine().LiveLatency();
  if (!latency.has_value()) {
    return std::nullopt;
  }
  return static_cast<double>(latency->InMicroseconds()) / 1'000'000.0;
}

std::optional<double> Player::target_latency() const {
  const std::optional<penumbra::TimeDelta> latency =
      impl_->Machine().TargetLatency();
  if (!latency.has_value()) {
    return std::nullopt;
  }
  return static_cast<double>(latency->InMicroseconds()) / 1'000'000.0;
}

std::optional<std::chrono::system_clock::time_point> Player::GetStartDate()
    const {
  return ToPublicDate(impl_->Machine().TimelineStartDate());
}

std::optional<std::chrono::system_clock::time_point> Player::DateAt(
    double seconds) const {
  if (!std::isfinite(seconds) || seconds < 0.0 ||
      seconds > (kMaxMicroseconds / kMicrosecondsPerSecond)) {
    return std::nullopt;
  }
  return ToPublicDate(impl_->Machine().DateAt(FromSeconds(seconds)));
}

ReadyState Player::ready_state() const {
  return impl_->Machine().GetReadyState();
}

Preload Player::preload() const { return impl_->Machine().GetPreload(); }

void Player::set_preload(Preload preload) {
  impl_->Machine().SetPreload(preload);
}

double Player::playback_rate() const {
  return impl_->Machine().GetPlaybackRate();
}

bool Player::set_playback_rate(double rate) {
  return impl_->SetPlaybackRate(rate);
}

double Player::default_playback_rate() const {
  return impl_->Machine().GetDefaultPlaybackRate();
}

bool Player::set_default_playback_rate(double rate) {
  return impl_->Machine().SetDefaultPlaybackRate(rate).ok();
}

bool Player::preserves_pitch() const { return impl_->preserves_pitch(); }

void Player::set_preserves_pitch(bool preserves_pitch) {
  impl_->set_preserves_pitch(preserves_pitch);
}

double Player::volume() const { return impl_->Machine().GetVolume(); }

bool Player::set_volume(double volume) { return impl_->SetVolume(volume); }

bool Player::muted() const { return impl_->Machine().IsMuted(); }

void Player::set_muted(bool muted) { impl_->SetMuted(muted); }

VideoOutputResult Player::SetVideoOutput(void* native_window) {
  return impl_->SetVideoOutput(native_window);
}

std::optional<MediaError> Player::error() const { return impl_->Error(); }

std::vector<AudioTrack> Player::audio_tracks() const {
  return impl_->AudioTracks();
}

std::vector<VideoTrack> Player::video_tracks() const {
  return impl_->VideoTracks();
}

bool Player::SelectAudioTrack(std::string_view id) {
  return impl_->SelectAudioTrack(id);
}

bool Player::SelectVideoTrack(std::string_view id) {
  return impl_->SelectVideoTrack(id);
}

bool Player::ClearVideoTrackSelection() {
  return impl_->ClearVideoTrackSelection();
}

StatisticsSnapshot Player::Statistics(bool include_unstable_debug) const {
  return impl_->Statistics(include_unstable_debug);
}

Settings& Player::settings() { return impl_->settings(); }

const Settings& Player::settings() const { return impl_->settings(); }

TextTrackList& Player::text_tracks() { return impl_->Tracks(); }

std::shared_ptr<TextTrack> Player::AddTextTrack(TextTrackKind kind,
                                                std::string label,
                                                std::string language) {
  return impl_->AddTextTrack(kind, std::move(label), std::move(language));
}

std::shared_ptr<TextTrack> Player::AddTextTrackFromUrl(std::string url,
                                                       std::string label,
                                                       std::string language,
                                                       TextTrackKind kind) {
  return impl_->AddTextTrackFromUrl(std::move(url), std::move(label),
                                    std::move(language), kind);
}

Subscription Player::AddAdRestrictionListener(
    std::function<void(const AdRestriction&)> listener) {
  return impl_->AddAdRestrictionListener(std::move(listener));
}

Subscription Player::AddTimedMetadataListener(
    std::function<void(const TimedMetadata&)> listener) {
  return impl_->AddTimedMetadataListener(std::move(listener));
}

void Player::DispatchEvents() { impl_->Dispatch(); }

Subscription Player::AddListener(
    EventType type, std::function<void(const std::any&)> listener) {
  return impl_->AddListener(type, std::move(listener));
}

}
