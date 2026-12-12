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
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/observability/evidence_log.h"
#include "umbra/observability/metrics.h"
#include "umbra/observability/statistics_model.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/event_queue.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/can_play_type.h"
#include "umbra/player/caption_fonts.h"
#include "umbra/player/events.h"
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
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/setting_types.h"
#include "umbra/settings/setting_value.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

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

struct Listener {
  EventType type = EventType::kLoadStart;
  std::function<void(const std::any&)> callback;
  bool active = true;
};

struct Registry {
  std::vector<std::shared_ptr<Listener>> listeners;
};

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
    if (change_handler_) {
      const auto found = settings::FindSetting(store_.Schema(), key);
      if (found.has_value()) {
        change_handler_(store_.Schema().settings[found->index].name,
                        store_.TakeSnapshot().GetValue(found->index));
      }
    }
    return std::nullopt;
  }

  std::function<void(std::string_view, const SettingValue&)> change_handler_;

 private:
  settings::Store store_;
};

namespace {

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
  auto& store = settings.impl_->Store();
  absl::Status status = store.SetFromString(settings::Layer::kUser, key, value);
  if (!status.ok()) {
    return status;
  }
  const auto found = settings::FindSetting(store.Schema(), key);
  if (found.has_value() && settings.impl_->change_handler_) {
    settings.impl_->change_handler_(
        store.Schema().settings[found->index].name,
        store.TakeSnapshot().GetValue(found->index));
  }
  return absl::OkStatus();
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
        resolve_source_(std::move(dependencies.resolve_source)),
        load_text_track_(std::move(dependencies.load_text_track)),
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
              if (evidence_ != nullptr) {
                config.evidence = evidence_->Log();
              }
              config.on_frames_dropped = [this](std::uint64_t count) {
                ReportMetric(observability::FramesDropped{count});
              };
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
                                            (std::uint32_t{1} << 14) - 1)),
        trace_category_mask_(
            ReadCategoryMask(settings_, "observability.trace.categories", 0)),
        log_sink_(std::move(options.log_sink)),
        trace_sink_(std::move(options.trace_sink)),
        cue_budget_kb_(options.text_cue_memory_budget_kb) {
    if (options.on_events_available) {
      machine_.Events().SetNotifyHook(std::move(options.on_events_available));
    }
    ScheduleEvidenceDrain(absl::ZeroDuration());
    settings_.SetChangeHandler([this, alive = std::weak_ptr<int>(alive_)](
                                   std::string_view key,
                                   const SettingValue& value) {
      if (key == "network.tls.post_quantum") {
        const absl::Status status = ConfigureTlsPostQuantumMode(value);
        if (!status.ok() && control_ != nullptr) {
          const std::string message = absl::StrCat(status.message());
          static_cast<void>(control_->PostTask(
              [this, alive, message] {
                if (!alive.expired()) {
                  Log(TraceCategory::kNet, LogLevel::kError,
                      absl::StrCat("cannot configure TLS post-quantum mode: ",
                                   message));
                }
              },
              absl::ZeroDuration()));
        }
        return;
      }
      if (control_ == nullptr) {
        NotifySettingsListeners(key);
        return;
      }
      static_cast<void>(control_->PostTask(
          [this, alive, owned_key = std::string(key), value] {
            if (!alive.expired()) {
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
    if (!src_set_) {
      machine_.Load(nullptr);
      return;
    }
    const auto max_mpd_bytes =
        static_cast<std::size_t>(settings.Get(settings::kDashMpdMaxBytes));
    machine_.Load(
        [this, max_mpd_bytes] { return ResolveSource(max_mpd_bytes); });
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
    ApplyCeaCaptionPreferences(snapshot);
    return resolve_source_(src_, &tracks_, TextTrackOptions(),
                           preferred_languages, prefer_descriptions, cmcd,
                           max_mpd_bytes, snapshot);
  }

  CanPlayTypeResult CanPlayType(std::string_view type) const {
    return internal::AnswerCanPlayType(type, capabilities_.get());
  }

  internal::TextTrackRoutingOptions TextTrackOptions() const {
    internal::TextTrackRoutingOptions options;
    options.caption_fonts = caption_fonts_;
    options.cue_memory_budget_bytes =
        static_cast<size_t>(cue_budget_kb_) * 1024;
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
    if (auto_discover.has_value()) {
      options.auto_discover_siblings = std::get<bool>(*auto_discover);
    }
    options.cea_selection = cea_selection_;
    return options;
  }

  void ApplyCeaCaptionPreferences(const settings::Snapshot& snapshot) {
    if (const auto selection = cea_selection_) {
      const auto channel = snapshot.Get(settings::kTextCea608DefaultChannel);
      selection->SetPreferences(
          static_cast<uint8_t>(static_cast<int>(channel) + 1),
          snapshot.Get(settings::kTextCea708PreferOver608),
          snapshot.IsExplicitlySet(settings::kTextEnabled) &&
              snapshot.Get(settings::kTextEnabled) &&
              snapshot.Get(settings::kTextAutoSelect) !=
                  settings::TextAutoSelect::kNone);
    }
  }

  bool SeekTo(double seconds, bool fast = false) {
    if (!std::isfinite(seconds)) {
      return false;
    }
    Trace(TraceCategory::kPlayer, fast ? "player.fast_seek" : "player.seek");
    if (fast) {
      if (const auto snap = settings_.Get("playback.seek.fast_mode_snap");
          snap.has_value()) {
        machine_.SetFastSeekSnap(FastSeekSnapFrom(*snap));
      }
      static_cast<void>(machine_.FastSeek(FromSeconds(seconds), seconds));
    } else {
      static_cast<void>(machine_.Seek(FromSeconds(seconds), seconds));
    }
    UpdateTracks();
    return true;
  }

  double CurrentTime() {
    UpdateTracks();
    const std::optional<double> default_start_position =
        machine_.DefaultStartPositionSeconds();
    if (default_start_position.has_value()) {
      return *default_start_position;
    }
    return ToSeconds(machine_.CurrentTime());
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
    const auto range = machine_.GetSeekableRange();
    if (range.has_value()) {
      return TimeRanges(
          {{.start = ToSeconds(range->start), .end = ToSeconds(range->end)}});
    }
    if (!machine_.GetDuration().is_finite()) {
      return {};
    }
    return TimeRanges(
        {{.start = 0.0, .end = ToSeconds(machine_.GetDuration())}});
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
    if (!machine_.ClearVideoTrackSelection()) {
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
    auto track =
        std::make_shared<TextTrack>(kind, std::move(label), std::move(language),
                                    static_cast<size_t>(cue_budget_kb_) * 1024);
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
    const std::weak_ptr<int> alive = alive_;
    load_text_track_(
        std::move(url), max_bytes,
        [this, alive, track, fallback_encoding,
         auto_detect](absl::StatusOr<std::string> result) mutable {
          if (alive.expired()) {
            return;
          }
          static_cast<void>(control_->PostTask(
              [this, alive, track, fallback_encoding, auto_detect,
               result = std::move(result)]() mutable {
                if (alive.expired()) {
                  return;
                }
                if (!result.ok() ||
                    !internal::LoadTextTrackPayload(
                        *track, *result, fallback_encoding, auto_detect)) {
                  tracks_.Remove(track->id());
                }
              },
              absl::ZeroDuration()));
        });
    return track;
  }

  void Dispatch() {
    UpdateTracks();
    RefreshTrackLists();
    const std::weak_ptr<int> alive = alive_;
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
        const auto& event = std::get<pipeline::MediaEvent>(entry);
        if (evidence_ != nullptr) {
          evidence_->Log()->Record(observability::MediaEventEvidence(
              ToEventType(event.type),
              event.state.current_time.InMicroseconds()));
        }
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
  std::shared_ptr<penumbra::Port> GetPort() const { return port_; }
  bool RunsOnControlSequence() const {
    return control_ != nullptr && control_->RunsTasksInCurrentSequence();
  }
  bool PostControlTask(std::function<void()> task, absl::Duration delay) {
    return control_ != nullptr &&
           control_->PostTask(std::move(task), delay).ok();
  }

  void Log(TraceCategory category, LogLevel level, std::string message) const {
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
               .fields = {}});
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
    if (key == "player.events.timeupdate_interval_ms") {
      static_cast<void>(machine_.SetTimeUpdateInterval(
          static_cast<int>(std::get<std::int64_t>(value))));
      return true;
    }
    return false;
  }

  void ApplySetting(std::string_view key, const SettingValue& value) {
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
        log_category_mask_.store(
            mask == 0 && std::get<std::vector<std::string>>(value).empty()
                ? (std::uint32_t{1} << 14) - 1
                : mask,
            std::memory_order_relaxed);
      } else {
        trace_category_mask_.store(mask, std::memory_order_relaxed);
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
                             .track_id = std::string(track_id)});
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
  }

  void UpdateQoeEnabled() {
    if (qoe_enabled_) {
      statistics_.SetEnabled(qoe_enabled_());
    }
  }

  std::shared_ptr<penumbra::PlayerFactory> factory_;
  std::shared_ptr<penumbra::CapabilityProvider> capabilities_;
  std::shared_ptr<penumbra::Port> port_;
  internal::SourceResolver resolve_source_;
  internal::TextTrackUrlLoader load_text_track_;
  std::function<bool()> qoe_enabled_;
  observability::StatisticsModel statistics_;
  Settings settings_;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  std::unique_ptr<EvidenceStream> evidence_;
  TextTrackList tracks_;
  pipeline::PlaybackStateMachine machine_;
  std::atomic<LogLevel> log_level_;
  std::atomic<std::uint32_t> log_category_mask_;
  std::atomic<std::uint32_t> trace_category_mask_;
  LogSink log_sink_;
  TraceSink trace_sink_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::string src_;
  bool src_set_ = false;
  std::shared_ptr<Registry> registry_ = std::make_shared<Registry>();
  std::shared_ptr<SettingsListeners> settings_listeners_ =
      std::make_shared<SettingsListeners>();
  std::shared_ptr<internal::CaptionFontResources> caption_fonts_;
  std::shared_ptr<internal::CeaCaptionSelection> cea_selection_;
  Subscription text_track_events_;
  std::vector<AudioTrack> audio_tracks_;
  std::vector<VideoTrack> video_tracks_;
  int cue_budget_kb_;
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

bool PlayerAccess::RunsOnControlSequence(Player& player) {
  return player.impl_->RunsOnControlSequence();
}

Subscription PlayerAccess::AddSettingsListener(
    Player& player, std::function<void(std::string_view)> listener) {
  return player.impl_->AddSettingsListener(std::move(listener));
}

bool PlayerAccess::PostControlTask(Player& player, std::function<void()> task,
                                   absl::Duration delay) {
  return player.impl_->PostControlTask(std::move(task), delay);
}

std::shared_ptr<penumbra::Port> GetPort(Player& player) {
  return PlayerAccess::GetPort(player);
}

bool RunsOnControlSequence(Player& player) {
  return PlayerAccess::RunsOnControlSequence(player);
}

bool PostControlTask(Player& player, std::function<void()> task,
                     absl::Duration delay) {
  return PlayerAccess::PostControlTask(player, std::move(task), delay);
}

}

Player::Player(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Player::~Player() = default;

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
  impl_->Machine().Play(std::move(done));
}

void Player::Pause() {
  impl_->Log(TraceCategory::kPlayer, LogLevel::kInfo, "pause requested");
  impl_->Trace(TraceCategory::kPlayer, "player.pause");
  impl_->Machine().Pause();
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

bool Player::set_current_time(double seconds) { return impl_->SeekTo(seconds); }

bool Player::FastSeek(double seconds) { return impl_->SeekTo(seconds, true); }

bool Player::seeking() const { return impl_->Machine().IsSeeking(); }

double Player::duration() const {
  return ToSeconds(impl_->Machine().GetDuration());
}

TimeRanges Player::buffered() const { return impl_->Buffered(); }

TimeRanges Player::seekable() const { return impl_->Seekable(); }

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
  return impl_->Machine().SetPlaybackRate(rate).ok();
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

bool Player::set_volume(double volume) {
  return impl_->Machine().SetVolume(volume).ok();
}

bool Player::muted() const { return impl_->Machine().IsMuted(); }

void Player::set_muted(bool muted) {
  static_cast<void>(impl_->Machine().SetMuted(muted));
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

void Player::DispatchEvents() { impl_->Dispatch(); }

Subscription Player::AddListener(
    EventType type, std::function<void(const std::any&)> listener) {
  return impl_->AddListener(type, std::move(listener));
}

}
