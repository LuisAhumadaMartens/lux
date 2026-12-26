#include "umbra/c_api/c_api.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/default_port.h"
#include "umbra/base/url_redactor.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/host_http_transport.h"
#include "umbra/c_api/player_bridge.h"
#include "umbra/c_api/testing.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/default_player.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/statistics.h"
#include "umbra/player/text_track.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/setting_value.h"

namespace {

struct ErrorCodeMap {
  umbra::player::MediaErrorCode player_code;
  uint32_t c_code;
};

constexpr std::array<ErrorCodeMap, 4> kErrorCodeMap{{
    {.player_code = umbra::player::MediaErrorCode::kAborted, .c_code = 1},
    {.player_code = umbra::player::MediaErrorCode::kNetwork, .c_code = 2},
    {.player_code = umbra::player::MediaErrorCode::kDecode, .c_code = 3},
    {.player_code = umbra::player::MediaErrorCode::kSrcNotSupported,
     .c_code = 4},
}};

static_assert(std::ranges::all_of(kErrorCodeMap, [](const ErrorCodeMap& entry) {
  return entry.c_code == static_cast<uint32_t>(entry.player_code);
}));

constexpr uint32_t kStatisticsBaseSize =
    static_cast<uint32_t>(offsetof(lux_statistics, display_width));
constexpr std::size_t kStitchedAdBreakBaseSize =
    offsetof(lux_stitched_ad_break, skip_control_offset);
constexpr std::size_t kServerGuidedAdBreakBaseSize =
    offsetof(lux_server_guided_ad_break, skip_control_offset);
constexpr std::size_t kAdBreakBaseSize =
    offsetof(lux_ad_break, skip_control_offset);
constexpr std::size_t kMaxPendingAdRestrictions = 64;

constexpr std::size_t kMaxMappedBreakIdSize = 256;

class CAdTimeMapping final : public umbra::player::AdTimeMapping {
 public:
  explicit CAdTimeMapping(const lux_ad_time_mapping& mapping)
      : mapping_(mapping) {}
  CAdTimeMapping(const CAdTimeMapping&) = delete;
  CAdTimeMapping& operator=(const CAdTimeMapping&) = delete;
  CAdTimeMapping(CAdTimeMapping&&) = delete;
  CAdTimeMapping& operator=(CAdTimeMapping&&) = delete;
  ~CAdTimeMapping() override {
    if (mapping_.release != nullptr) {
      mapping_.release(mapping_.user_data);
    }
  }

  [[nodiscard]] bool HasMapping() const override {
    return mapping_.has_mapping(mapping_.user_data) != 0;
  }

  [[nodiscard]] double ContentTimeForStreamTime(
      double stream_time) const override {
    return mapping_.content_time_for_stream_time(mapping_.user_data,
                                                 stream_time);
  }

  [[nodiscard]] double StreamTimeForContentTime(
      double content_time) const override {
    return mapping_.stream_time_for_content_time(mapping_.user_data,
                                                 content_time);
  }

  [[nodiscard]] std::optional<umbra::player::AdBreakInfo>
  PreviousBreakForStreamTime(double stream_time) const override {
    lux_ad_break record{};
    record.struct_size = sizeof(lux_ad_break);
    std::array<char, kMaxMappedBreakIdSize> id{};
    if (mapping_.previous_break_for_stream_time(mapping_.user_data, stream_time,
                                                &record, id.data(),
                                                id.size()) == 0 ||
        record.id_size > id.size()) {
      return std::nullopt;
    }
    return umbra::player::AdBreakInfo{
        .id = std::string(id.data(), record.id_size),
        .start = record.start,
        .end = record.end,
        .content_start = record.content_start,
        .content_resume = record.content_resume,
        .skip_control_offset = std::nullopt,
        .skip_control_duration = std::nullopt,
        .restrict_skip = false,
        .restrict_jump = false};
  }

 private:
  lux_ad_time_mapping mapping_;
};

uint32_t CapReasonValue(umbra::player::RenditionCapReason reason) {
  switch (reason) {
    case umbra::player::RenditionCapReason::kDecode:
      return LUX_RENDITION_CAP_REASON_DECODE;
    case umbra::player::RenditionCapReason::kSetting:
      return LUX_RENDITION_CAP_REASON_SETTING;
    case umbra::player::RenditionCapReason::kDisplay:
      break;
  }
  return LUX_RENDITION_CAP_REASON_DISPLAY;
}

uint32_t PlaybackPathValue(umbra::player::PlaybackPathKind path) {
  return path == umbra::player::PlaybackPathKind::kUrlPlayer
             ? LUX_PLAYBACK_PATH_URL_PLAYER
             : LUX_PLAYBACK_PATH_PIPELINE;
}

uint32_t PlaybackPathReasonValue(umbra::player::PlaybackPathReason reason) {
  switch (reason) {
    case umbra::player::PlaybackPathReason::kRequested:
      return LUX_PLAYBACK_PATH_REASON_REQUESTED;
    case umbra::player::PlaybackPathReason::kExternalPlayback:
      return LUX_PLAYBACK_PATH_REASON_EXTERNAL_PLAYBACK;
    case umbra::player::PlaybackPathReason::kInterstitials:
      return LUX_PLAYBACK_PATH_REASON_INTERSTITIALS;
    case umbra::player::PlaybackPathReason::kNoUrlPlayer:
      return LUX_PLAYBACK_PATH_REASON_NO_URL_PLAYER;
    case umbra::player::PlaybackPathReason::kUnsupportedSource:
      return LUX_PLAYBACK_PATH_REASON_UNSUPPORTED_SOURCE;
    case umbra::player::PlaybackPathReason::kDefault:
      break;
  }
  return LUX_PLAYBACK_PATH_REASON_DEFAULT;
}

uint32_t CanPlayTypeValue(umbra::player::CanPlayTypeResult result) {
  switch (result) {
    case umbra::player::CanPlayTypeResult::kMaybe:
      return LUX_CAN_PLAY_TYPE_MAYBE;
    case umbra::player::CanPlayTypeResult::kProbably:
      return LUX_CAN_PLAY_TYPE_PROBABLY;
    case umbra::player::CanPlayTypeResult::kNone:
      break;
  }
  return LUX_CAN_PLAY_TYPE_NONE;
}

uint32_t ToCErrorCode(umbra::player::MediaErrorCode code) {
  for (const ErrorCodeMap& entry : kErrorCodeMap) {
    if (entry.player_code == code) {
      return entry.c_code;
    }
  }
  return 3;
}

lux_status ToCStatus(const absl::Status& status) {
  switch (status.code()) {
    case absl::StatusCode::kOk:
      return LUX_STATUS_OK;
    case absl::StatusCode::kInvalidArgument:
    case absl::StatusCode::kOutOfRange:
      return LUX_STATUS_INVALID_ARGUMENT;
    case absl::StatusCode::kUnimplemented:
    default:
      return LUX_STATUS_UNSUPPORTED;
  }
}

class TaskQueue {
 public:
  using Task = std::function<void()>;

  TaskQueue(std::thread::id owner, void (*notify)(void*), void* user_data)
      : owner_(owner), notify_(notify), user_data_(user_data) {}

  void Post(Task task, std::chrono::microseconds delay) {
    {
      const std::scoped_lock lock(task_mutex_);
      if (closed_) {
        return;
      }
      const auto due = std::chrono::steady_clock::now() + delay;
      const auto position =
          std::ranges::upper_bound(tasks_, due, {}, &PostedTask::due);
      tasks_.insert(position, {.due = due, .task = std::move(task)});
    }
    const bool pumped_before_returning =
        owner_ == std::this_thread::get_id() && pumping_;
    if (delay <= std::chrono::microseconds::zero() &&
        !pumped_before_returning) {
      Wake();
    }
  }

  void Pump() {
    if (pumping_) {
      return;
    }
    pumping_ = true;
    for (;;) {
      PostedTask entry;
      {
        const std::scoped_lock lock(task_mutex_);
        if (tasks_.empty() ||
            tasks_.front().due > std::chrono::steady_clock::now()) {
          break;
        }
        entry = std::move(tasks_.front());
        tasks_.pop_front();
      }
      entry.task();
    }
    pumping_ = false;
  }

  void Silence() {
    const std::scoped_lock lock(wake_mutex_);
    silenced_ = true;
  }

  void Close() {
    std::deque<PostedTask> dropped;
    {
      const std::scoped_lock lock(task_mutex_);
      closed_ = true;
      dropped.swap(tasks_);
    }
  }

 private:
  struct PostedTask {
    std::chrono::steady_clock::time_point due;
    Task task;
  };

  void Wake() {
    const std::scoped_lock lock(wake_mutex_);
    if (!silenced_ && notify_ != nullptr) {
      notify_(user_data_);
    }
  }

  const std::thread::id owner_;
  void (*const notify_)(void*);
  void* const user_data_;
  std::mutex task_mutex_;
  std::deque<PostedTask> tasks_;
  bool closed_ = false;
  bool pumping_ = false;
  std::recursive_mutex wake_mutex_;
  bool silenced_ = false;
};

struct PlayerContext {
  struct QueuedEntry {
    lux_queue_entry entry;
    std::string detail;
  };

  PlayerContext() = default;
  PlayerContext(const PlayerContext&) = delete;
  PlayerContext& operator=(const PlayerContext&) = delete;
  ~PlayerContext() {
    if (queue != nullptr) {
      queue->Close();
    }
  }

  std::unique_ptr<umbra::player::Player> player;
  std::function<void(std::function<void()>, std::chrono::microseconds)>
      post_task;
  std::vector<umbra::player::Subscription> subscriptions;
  umbra::player::Subscription timed_metadata_subscription;
  umbra::player::Subscription ad_restriction_subscription;
  std::mutex event_mutex;
  std::deque<QueuedEntry> events;
  std::deque<umbra::player::TimedMetadata> timed_metadata;
  std::deque<umbra::player::AdRestriction> ad_restrictions;
  std::thread::id owner = std::this_thread::get_id();
  void (*notify)(void*) = nullptr;
  void* user_data = nullptr;
  uint64_t next_sequence = 1;
  std::shared_ptr<TaskQueue> queue;
  bool dispatching = false;
};

std::size_t ValidUtf8Length(std::string_view input, std::size_t offset) {
  const auto ch = static_cast<unsigned char>(input[offset]);
  std::size_t length = 0;
  if (ch >= 0xc2 && ch <= 0xdf) {
    length = 2;
  } else if (ch >= 0xe0 && ch <= 0xef) {
    length = 3;
  } else if (ch >= 0xf0 && ch <= 0xf4) {
    length = 4;
  }
  if (length == 0 || length > input.size() - offset) {
    return 0;
  }
  for (std::size_t j = 1; j < length; ++j) {
    const auto next = static_cast<unsigned char>(input[offset + j]);
    if (next < 0x80 || next > 0xbf ||
        (j == 1 &&
         ((ch == 0xe0 && next < 0xa0) || (ch == 0xed && next >= 0xa0) ||
          (ch == 0xf0 && next < 0x90) || (ch == 0xf4 && next >= 0x90)))) {
      return 0;
    }
  }
  return length;
}

void AppendJsonString(std::string_view input, std::string& output) {
  constexpr std::string_view kHex = "0123456789abcdef";
  output.push_back('"');
  for (std::size_t i = 0; i < input.size();) {
    const auto ch = static_cast<unsigned char>(input[i]);
    if (ch == '"' || ch == '\\') {
      output.push_back('\\');
      output.push_back(static_cast<char>(ch));
      ++i;
    } else if (ch < 32) {
      output += "\\u00";
      output.push_back(kHex[(ch >> 4U) & 15U]);
      output.push_back(kHex[ch & 15U]);
      ++i;
    } else if (ch < 128) {
      output.push_back(static_cast<char>(ch));
      ++i;
    } else {
      const std::size_t length = ValidUtf8Length(input, i);
      if (length != 0) {
        output.append(input.substr(i, length));
        i += length;
      } else {
        output += "\\ufffd";
        ++i;
      }
    }
  }
  output.push_back('"');
}

std::string SerializePlayDetail(const umbra::player::PlayResult& result) {
  if (!result.detail.has_value()) {
    return {};
  }
  const auto media_code = umbra::player::MediaErrorCodeFor(*result.detail);
  const umbra::player::MediaError media_error(media_code, *result.detail);
  const umbra::base::UrlRedactor redactor;
  std::string output =
      "{\"mediaCode\":" + std::to_string(ToCErrorCode(media_code)) +
      ",\"message\":";
  AppendJsonString(media_error.message(), output);
  output += ",\"detail\":";
  const umbra::base::ErrorDetail* detail = &*result.detail;
  std::size_t depth = 0;
  while (detail != nullptr && depth < 32) {
    output +=
        "{\"code\":" + std::to_string(static_cast<uint32_t>(detail->code)) +
        ",\"category\":" + std::to_string(static_cast<int>(detail->category)) +
        ",\"severity\":" + std::to_string(static_cast<int>(detail->severity)) +
        ",\"retryable\":" + (detail->retryable ? "true" : "false") +
        ",\"context\":[";
    bool first = true;
    for (const auto& [key, value] : detail->context) {
      if (!first) {
        output.push_back(',');
      }
      first = false;
      output.push_back('[');
      AppendJsonString(redactor.RedactText(key), output);
      output.push_back(',');
      AppendJsonString(redactor.RedactField(key, value), output);
      output.push_back(']');
    }
    output += "],\"cause\":";
    detail = detail->cause.get();
    ++depth;
  }
  output += detail == nullptr ? "null" : "{\"truncated\":true}";
  output.append(depth, '}');
  output.push_back('}');
  return output;
}

struct PlayerSlot {
  uint32_t generation = 1;
  std::shared_ptr<PlayerContext> context;
};

struct TrackSlot {
  uint32_t generation = 1;
  std::weak_ptr<PlayerContext> context;
  std::shared_ptr<umbra::player::TextTrack> track;
};

struct ApiState {
  std::mutex slots_mutex;
  std::vector<PlayerSlot> slots;
  std::mutex tracks_mutex;
  std::vector<TrackSlot> tracks;
  std::mutex creator_mutex;
  umbra::c_api::testing::PlayerCreator player_creator;
};

ApiState& GetApiState() {
  static ApiState state;
  return state;
}

lux_handle MakeHandle(std::size_t index, uint32_t generation) {
  return (static_cast<uint64_t>(generation) << 32U) |
         static_cast<uint64_t>(index + 1U);
}

std::shared_ptr<PlayerContext> FindPlayer(lux_handle handle) {
  if (handle == 0) {
    return nullptr;
  }
  const auto slot_id = static_cast<uint32_t>(handle);
  const auto generation = static_cast<uint32_t>(handle >> 32U);
  if (slot_id == 0 || generation == 0) {
    return nullptr;
  }
  const std::scoped_lock lock(GetApiState().slots_mutex);
  const auto index = static_cast<std::size_t>(slot_id - 1U);
  if (index >= GetApiState().slots.size() ||
      GetApiState().slots[index].generation != generation) {
    return nullptr;
  }
  return GetApiState().slots[index].context;
}

struct TrackReference {
  std::shared_ptr<PlayerContext> context;
  std::shared_ptr<umbra::player::TextTrack> track;
};

lux_track_handle StoreTrack(const std::shared_ptr<PlayerContext>& context,
                            std::shared_ptr<umbra::player::TextTrack> track) {
  const std::scoped_lock lock(GetApiState().tracks_mutex);
  for (std::size_t index = 0; index < GetApiState().tracks.size(); ++index) {
    TrackSlot& slot = GetApiState().tracks[index];
    if (slot.track == nullptr) {
      slot.context = context;
      slot.track = std::move(track);
      return MakeHandle(index, slot.generation);
    }
  }
  GetApiState().tracks.push_back(
      {.generation = 1, .context = context, .track = std::move(track)});
  return MakeHandle(GetApiState().tracks.size() - 1U, 1);
}

TrackReference FindTrack(lux_track_handle handle) {
  if (handle == 0) {
    return {};
  }
  const auto slot_id = static_cast<uint32_t>(handle);
  const auto generation = static_cast<uint32_t>(handle >> 32U);
  if (slot_id == 0 || generation == 0) {
    return {};
  }
  const std::scoped_lock lock(GetApiState().tracks_mutex);
  const auto index = static_cast<std::size_t>(slot_id - 1U);
  if (index >= GetApiState().tracks.size()) {
    return {};
  }
  const TrackSlot& slot = GetApiState().tracks[index];
  if (slot.generation != generation || slot.track == nullptr) {
    return {};
  }
  return {.context = slot.context.lock(), .track = slot.track};
}

lux_status CheckOwner(const std::shared_ptr<PlayerContext>& context) {
  return context->owner == std::this_thread::get_id() ? LUX_STATUS_OK
                                                      : LUX_STATUS_WRONG_THREAD;
}

void DropBufferedEvents(const std::shared_ptr<PlayerContext>& context) {
  const std::scoped_lock lock(context->event_mutex);
  std::erase_if(context->events, [](const PlayerContext::QueuedEntry& entry) {
    return entry.entry.kind == LUX_QUEUE_EVENT;
  });
}

void PumpTasks(const std::shared_ptr<PlayerContext>& context) {
  context->queue->Pump();
}

constexpr uint32_t AbiEventType(umbra::player::EventType type) {
  if (type == umbra::player::EventType::kLiveEdgeChange) {
    return LUX_EVENT_LIVEEDGECHANGE;
  }
  const auto value = static_cast<uint32_t>(type);
  if (value >
      static_cast<uint32_t>(umbra::player::EventType::kLiveEdgeChange)) {
    return value;
  }
  return value >=
                 static_cast<uint32_t>(umbra::player::EventType::kAudioTrackAdd)
             ? value + 1U
             : value;
}

static_assert(AbiEventType(umbra::player::EventType::kWarning) ==
              LUX_EVENT_WARNING);
static_assert(AbiEventType(umbra::player::EventType::kAudioTrackAdd) ==
              LUX_EVENT_AUDIOTRACKADD);
static_assert(AbiEventType(umbra::player::EventType::kVideoTracksChange) ==
              LUX_EVENT_VIDEOTRACKSCHANGE);
static_assert(AbiEventType(umbra::player::EventType::kTextTracksChange) ==
              LUX_EVENT_TEXTTRACKSCHANGE);
static_assert(AbiEventType(umbra::player::EventType::kKeyStatusChange) ==
              LUX_EVENT_KEYSTATUSCHANGE);
static_assert(AbiEventType(umbra::player::EventType::kDrmSessionUpdate) ==
              LUX_EVENT_DRMSESSIONUPDATE);

std::string DrmSessionJson(const umbra::player::DrmSessionInfo& session) {
  constexpr std::string_view kHex = "0123456789abcdef";
  std::string output = "{\"keySystem\":";
  AppendJsonString(session.key_system, output);
  output += ",\"sessionId\":";
  AppendJsonString(session.session_id, output);
  output += ",\"keyStatuses\":[";
  bool first = true;
  for (const umbra::player::KeyStatusEntry& entry : session.key_statuses) {
    if (!first) {
      output.push_back(',');
    }
    first = false;
    output += R"({"keyId":")";
    for (const uint8_t byte : entry.key_id) {
      output.push_back(kHex[byte >> 4U]);
      output.push_back(kHex[byte & 0x0FU]);
    }
    output += R"(","status":)";
    AppendJsonString(umbra::player::KeyStatusName(entry.status), output);
    output.push_back('}');
  }
  output += "]}";
  return output;
}

template <typename Event>
void PushEvent(const std::weak_ptr<PlayerContext>& weak, const Event& event) {
  const std::shared_ptr<PlayerContext> context = weak.lock();
  if (context == nullptr) {
    return;
  }
  lux_event output{};
  output.struct_size = sizeof(lux_event);
  output.type = AbiEventType(Event::kType);
  output.current_time = event.state.current_time;
  output.duration = event.state.duration;
  if constexpr (Event::kType == umbra::player::EventType::kError) {
    output.error_code = ToCErrorCode(event.error.code());
  } else if constexpr (Event::kType == umbra::player::EventType::kWarning) {
    output.error_code =
        ToCErrorCode(umbra::player::MediaErrorCodeFor(event.detail));
  }
  std::string detail;
  if constexpr (requires { event.track_id; }) {
    detail = event.track_id;
  } else if constexpr (requires { event.session; }) {
    detail = DrmSessionJson(event.session);
  }
  {
    const std::scoped_lock lock(context->event_mutex);
    output.sequence = context->next_sequence++;
    lux_queue_entry entry{};
    entry.struct_size = sizeof(entry);
    entry.kind = LUX_QUEUE_EVENT;
    entry.event = output;
    context->events.push_back({.entry = entry, .detail = std::move(detail)});
  }
}

template <typename Event>
void AddSubscription(const std::shared_ptr<PlayerContext>& context) {
  context->subscriptions.push_back(context->player->AddEventListener<Event>(
      [weak = std::weak_ptr<PlayerContext>(context)](const Event& event) {
        PushEvent(weak, event);
      }));
}

void SubscribeAll(const std::shared_ptr<PlayerContext>& context) {
  AddSubscription<umbra::player::LoadStartEvent>(context);
  AddSubscription<umbra::player::ProgressEvent>(context);
  AddSubscription<umbra::player::SuspendEvent>(context);
  AddSubscription<umbra::player::AbortEvent>(context);
  AddSubscription<umbra::player::ErrorEvent>(context);
  AddSubscription<umbra::player::EmptiedEvent>(context);
  AddSubscription<umbra::player::StalledEvent>(context);
  AddSubscription<umbra::player::LoadedMetadataEvent>(context);
  AddSubscription<umbra::player::LoadedDataEvent>(context);
  AddSubscription<umbra::player::CanPlayEvent>(context);
  AddSubscription<umbra::player::CanPlayThroughEvent>(context);
  AddSubscription<umbra::player::PlayingEvent>(context);
  AddSubscription<umbra::player::WaitingEvent>(context);
  AddSubscription<umbra::player::SeekingEvent>(context);
  AddSubscription<umbra::player::SeekedEvent>(context);
  AddSubscription<umbra::player::EndedEvent>(context);
  AddSubscription<umbra::player::DurationChangeEvent>(context);
  AddSubscription<umbra::player::TimeUpdateEvent>(context);
  AddSubscription<umbra::player::PlayEvent>(context);
  AddSubscription<umbra::player::PauseEvent>(context);
  AddSubscription<umbra::player::RateChangeEvent>(context);
  AddSubscription<umbra::player::ResizeEvent>(context);
  AddSubscription<umbra::player::VolumeChangeEvent>(context);
  AddSubscription<umbra::player::WarningEvent>(context);
  AddSubscription<umbra::player::LiveEdgeChangeEvent>(context);
  AddSubscription<umbra::player::AudioTrackAddEvent>(context);
  AddSubscription<umbra::player::AudioTrackRemoveEvent>(context);
  AddSubscription<umbra::player::AudioTracksChangeEvent>(context);
  AddSubscription<umbra::player::VideoTrackAddEvent>(context);
  AddSubscription<umbra::player::VideoTrackRemoveEvent>(context);
  AddSubscription<umbra::player::VideoTracksChangeEvent>(context);
  AddSubscription<umbra::player::TextTrackAddEvent>(context);
  AddSubscription<umbra::player::TextTrackRemoveEvent>(context);
  AddSubscription<umbra::player::TextTracksChangeEvent>(context);
  AddSubscription<umbra::player::KeyStatusChangeEvent>(context);
  AddSubscription<umbra::player::DrmSessionUpdateEvent>(context);
}

lux_status ValidateBytes(const char* bytes, size_t size) {
  return bytes != nullptr || size == 0 ? LUX_STATUS_OK
                                       : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status CopyString(const std::string& text, char* output,
                      size_t* output_size) {
  if (output_size == nullptr || ValidateBytes(output, *output_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::size_t capacity = *output_size;
  *output_size = text.size();
  if (output == nullptr || capacity < text.size()) {
    return text.empty() ? LUX_STATUS_OK : LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, output);
  return LUX_STATUS_OK;
}

lux_status CopyStrings(std::initializer_list<std::string_view> parts,
                       char* output, size_t* output_size) {
  if (output_size == nullptr || ValidateBytes(output, *output_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  size_t required = 0;
  for (const std::string_view part : parts) {
    if (part.size() > std::numeric_limits<uint32_t>::max() ||
        part.size() > std::numeric_limits<size_t>::max() - required) {
      return LUX_STATUS_UNSUPPORTED;
    }
    required += part.size();
  }
  const std::size_t capacity = *output_size;
  *output_size = required;
  if (required == 0) {
    return LUX_STATUS_OK;
  }
  if (output == nullptr || capacity < required) {
    return LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::span<char> remaining(output, required);
  for (const std::string_view part : parts) {
    std::ranges::copy(part, remaining.begin());
    remaining = remaining.subspan(part.size());
  }
  return LUX_STATUS_OK;
}

std::string_view BorrowBytes(const char* bytes, size_t size) {
  return bytes == nullptr ? std::string_view() : std::string_view(bytes, size);
}

lux_status WriteDate(
    const std::optional<std::chrono::system_clock::time_point>& date,
    int64_t* unix_milliseconds, uint8_t* available) {
  *unix_milliseconds = 0;
  *available = 0;
  if (!date.has_value()) {
    return LUX_STATUS_OK;
  }
  const auto milliseconds =
      std::chrono::floor<std::chrono::milliseconds>(date->time_since_epoch());
  *unix_milliseconds = static_cast<int64_t>(milliseconds.count());
  *available = 1;
  return LUX_STATUS_OK;
}

template <typename Record>
lux_status ReadAdBreakRecords(const Record* records, size_t count,
                              std::size_t base_size,
                              std::vector<Record>* output) {
  output->clear();
  if (count == 0) {
    return LUX_STATUS_OK;
  }
  const std::size_t declared = records->struct_size;
  if (declared < base_size) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::size_t stride =
      (declared + alignof(Record) - 1) / alignof(Record) * alignof(Record);
  if (count > std::numeric_limits<std::size_t>::max() / stride) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::span<const std::byte> bytes(
      reinterpret_cast<const std::byte*>(records), count * stride);
  output->reserve(count);
  for (size_t index = 0; index < count; ++index) {
    Record record{};
    std::memcpy(&record, bytes.subspan(index * stride).data(),
                std::min(declared, sizeof(Record)));
    if (record.struct_size != declared || record.has_skip_control_offset > 1 ||
        record.has_skip_control_duration > 1 || record.restrict_skip > 1 ||
        record.restrict_jump > 1) {
      return LUX_STATUS_INVALID_ARGUMENT;
    }
    output->push_back(record);
  }
  return LUX_STATUS_OK;
}

std::optional<double> OptionalSeconds(uint8_t present, double seconds) {
  return present != 0 ? std::optional<double>(seconds) : std::nullopt;
}

lux_status WriteAdBreak(const umbra::player::AdBreakInfo& value,
                        lux_ad_break* ad_break, char* id, size_t* id_size) {
  if (value.id.size() > std::numeric_limits<uint32_t>::max()) {
    return LUX_STATUS_UNSUPPORTED;
  }
  lux_ad_break output{};
  output.id_size = static_cast<uint32_t>(value.id.size());
  output.start = value.start;
  output.end = value.end;
  output.content_start = value.content_start;
  output.content_resume = value.content_resume;
  output.skip_control_offset = value.skip_control_offset.value_or(0.0);
  output.skip_control_duration = value.skip_control_duration.value_or(0.0);
  output.has_skip_control_offset =
      value.skip_control_offset.has_value() ? 1 : 0;
  output.has_skip_control_duration =
      value.skip_control_duration.has_value() ? 1 : 0;
  output.restrict_skip = value.restrict_skip ? 1 : 0;
  output.restrict_jump = value.restrict_jump ? 1 : 0;
  const uint32_t struct_size = ad_break->struct_size;
  std::memcpy(ad_break, &output,
              std::min<std::size_t>(struct_size, sizeof(output)));
  ad_break->struct_size = struct_size;
  return CopyString(value.id, id, id_size);
}

lux_status WriteLatency(const std::optional<double>& seconds_value,
                        double* seconds, uint8_t* available) {
  *seconds = 0.0;
  *available = 0;
  if (seconds_value.has_value()) {
    *seconds = *seconds_value;
    *available = 1;
  }
  return LUX_STATUS_OK;
}
}

namespace umbra::c_api::testing {

void SetPlayerCreator(PlayerCreator creator) {
  const std::scoped_lock lock(GetApiState().creator_mutex);
  GetApiState().player_creator = std::move(creator);
}

}

namespace umbra::c_api::internal {

lux_status AcquirePlayer(lux_handle player, PlayerBridge* bridge) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  bridge->player = context->player.get();
  bridge->post_task = context->post_task;
  bridge->notify = [weak = std::weak_ptr<PlayerContext>(context)] {
    if (const auto locked = weak.lock();
        locked != nullptr && locked->notify != nullptr) {
      locked->notify(locked->user_data);
    }
  };
  return LUX_STATUS_OK;
}

lux_status AcquireTextTrack(lux_track_handle track,
                            std::shared_ptr<player::TextTrack>* text_track) {
  auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  *text_track = std::move(reference.track);
  return LUX_STATUS_OK;
}

void PumpPlayerTasks(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context != nullptr && CheckOwner(context) == LUX_STATUS_OK) {
    PumpTasks(context);
  }
}

lux_status PumpPlayer(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  return LUX_STATUS_OK;
}

}

extern "C" {

uint32_t lux_c_api_version(void) { return LUX_C_API_VERSION; }

lux_status lux_negotiate_version(lux_version_info* info) {
  if (info == nullptr || info->struct_size < sizeof(lux_version_info)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  info->supported_version = LUX_C_API_VERSION;
  return info->requested_version == LUX_C_API_VERSION ? LUX_STATUS_OK
                                                      : LUX_STATUS_UNSUPPORTED;
}

lux_status lux_player_create(const lux_player_config* config,
                             lux_handle* player) {
  if (config == nullptr || player == nullptr ||
      config->struct_size < offsetof(lux_player_config, headless)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  *player = 0;
  const bool has_headless =
      config->struct_size >=
      offsetof(lux_player_config, headless) + sizeof(config->headless);
  if (has_headless && config->headless > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const lux_http_transport* http_transport =
      config->struct_size >=
              offsetof(lux_player_config, http_transport) + sizeof(void*)
          ? config->http_transport
          : nullptr;
  if (http_transport != nullptr &&
      !umbra::c_api::internal::IsValidHostHttpTransport(*http_transport)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  auto context = std::make_shared<PlayerContext>();
  context->notify = config->notify;
  context->user_data = config->user_data;
  umbra::player::PlayerOptions options;
  options.headless = has_headless && config->headless != 0;
  context->queue = std::make_shared<TaskQueue>(context->owner, context->notify,
                                               context->user_data);
  options.post_task = [weak = std::weak_ptr<TaskQueue>(context->queue)](
                          std::function<void()> task,
                          std::chrono::microseconds delay) {
    if (const auto queue = weak.lock(); queue != nullptr) {
      queue->Post(std::move(task), delay);
    }
  };
  context->post_task = options.post_task;
  options.runs_on_sequence = [owner = context->owner] {
    return owner == std::this_thread::get_id();
  };
  options.on_events_available = [weak = std::weak_ptr<PlayerContext>(context)] {
    if (const auto locked = weak.lock();
        locked != nullptr && locked->notify != nullptr) {
      locked->notify(locked->user_data);
    }
  };
  umbra::c_api::testing::PlayerCreator creator;
  {
    const std::scoped_lock lock(GetApiState().creator_mutex);
    creator = GetApiState().player_creator;
  }
  std::shared_ptr<umbra::c_api::internal::HostHttpTransport> transport;
  if (http_transport != nullptr) {
    transport = std::make_shared<umbra::c_api::internal::HostHttpTransport>(
        *http_transport, options.post_task);
  }
  context->player =
      creator ? creator(std::move(options))
              : umbra::player::internal::CreateDefaultPlayer(
                    std::move(options),
                    penumbra::PortServices{.http_transport = transport});
  if (context->player == nullptr) {
    return LUX_STATUS_UNSUPPORTED;
  }
  if (transport != nullptr) {
    transport->AdoptUserData();
  }
  SubscribeAll(context);
  const std::scoped_lock lock(GetApiState().slots_mutex);
  for (std::size_t index = 0; index < GetApiState().slots.size(); ++index) {
    if (GetApiState().slots[index].context == nullptr) {
      GetApiState().slots[index].context = std::move(context);
      *player = MakeHandle(index, GetApiState().slots[index].generation);
      return LUX_STATUS_OK;
    }
  }
  GetApiState().slots.push_back(
      {.generation = 1, .context = std::move(context)});
  *player = MakeHandle(GetApiState().slots.size() - 1U, 1);
  return LUX_STATUS_OK;
}

lux_status lux_player_destroy(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->queue->Silence();
  umbra::c_api::internal::ReleasePlayerUi(player);
  umbra::c_api::internal::ReleasePlayerCaptions(player);
  static_cast<void>(context->player->SetVideoOutput(nullptr));
  const auto slot_id = static_cast<uint32_t>(player);
  const std::scoped_lock lock(GetApiState().slots_mutex);
  PlayerSlot& slot =
      GetApiState().slots[static_cast<std::size_t>(slot_id - 1U)];
  if (slot.context != context) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  {
    const std::scoped_lock tracks_lock(GetApiState().tracks_mutex);
    for (TrackSlot& track : GetApiState().tracks) {
      if (track.context.lock() == context) {
        track.track.reset();
        track.context.reset();
        ++track.generation;
        if (track.generation == 0) {
          track.generation = 1;
        }
      }
    }
  }
  slot.context.reset();
  ++slot.generation;
  if (slot.generation == 0) {
    slot.generation = 1;
  }
  return LUX_STATUS_OK;
}

lux_status lux_player_get_source(lux_handle player, char* source,
                                 size_t* source_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (source_size == nullptr || ValidateBytes(source, *source_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::string& text = context->player->src();
  const std::size_t capacity = *source_size;
  *source_size = text.size();
  if (source == nullptr || capacity < text.size()) {
    return text.empty() ? LUX_STATUS_OK : LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, source);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_source(lux_handle player, const char* source,
                                 size_t source_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (ValidateBytes(source, source_size) != LUX_STATUS_OK) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  DropBufferedEvents(context);
  context->player->set_src(source_size == 0 ? std::string()
                                            : std::string(source, source_size));
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_load(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  DropBufferedEvents(context);
  context->player->Load();
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_play(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->Play([](const umbra::player::PlayResult&) {});
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_play_with_id(lux_handle player, uint64_t request_id) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->Play([weak = std::weak_ptr<PlayerContext>(context),
                         request_id](const umbra::player::PlayResult& result) {
    const auto locked = weak.lock();
    if (locked == nullptr) {
      return;
    }
    lux_queue_entry entry{};
    entry.struct_size = sizeof(entry);
    entry.kind = LUX_QUEUE_PLAY_RESULT;
    entry.request_id = request_id;
    entry.play_result = UINT32_MAX;
    switch (result.code) {
      case umbra::player::PlayResultCode::kOk:
        entry.play_result = LUX_PLAY_OK;
        break;
      case umbra::player::PlayResultCode::kNotAllowed:
        entry.play_result = LUX_PLAY_NOT_ALLOWED;
        break;
      case umbra::player::PlayResultCode::kNotSupported:
        entry.play_result = LUX_PLAY_NOT_SUPPORTED;
        break;
      case umbra::player::PlayResultCode::kAbort:
        entry.play_result = LUX_PLAY_ABORT;
        break;
    }
    std::string detail = SerializePlayDetail(result);
    const std::scoped_lock lock(locked->event_mutex);
    locked->events.push_back({.entry = entry, .detail = std::move(detail)});
  });
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_pause(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->Pause();
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_fast_seek(lux_handle player, double seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (!std::isfinite(seconds)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const bool accepted = context->player->FastSeek(seconds);
  PumpTasks(context);
  return accepted ? LUX_STATUS_OK : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_can_play_type(lux_handle player, const char* type,
                                    size_t type_size, uint32_t* result) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (type == nullptr || result == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *result = CanPlayTypeValue(
      context->player->CanPlayType(std::string_view(type, type_size)));
  return LUX_STATUS_OK;
}

lux_status lux_player_get_paused(lux_handle player, uint8_t* paused) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (paused == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *paused = context->player->paused() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_get_ended(lux_handle player, uint8_t* ended) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (ended == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *ended = context->player->ended() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_get_autoplay(lux_handle player, uint8_t* autoplay) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (autoplay == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *autoplay = context->player->autoplay() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_set_autoplay(lux_handle player, uint8_t autoplay) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (autoplay > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->set_autoplay(autoplay != 0);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_loop(lux_handle player, uint8_t* loop) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (loop == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *loop = context->player->loop() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_set_loop(lux_handle player, uint8_t loop) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (loop > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->set_loop(loop != 0);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_duration(lux_handle player, double* seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seconds = context->player->duration();
  return LUX_STATUS_OK;
}

lux_status lux_player_get_preload(lux_handle player, uint32_t* preload) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (preload == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *preload = static_cast<uint32_t>(context->player->preload());
  return LUX_STATUS_OK;
}

lux_status lux_player_set_preload(lux_handle player, uint32_t preload) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (preload > LUX_PRELOAD_AUTO) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->set_preload(static_cast<umbra::player::Preload>(preload));
  return LUX_STATUS_OK;
}

lux_status lux_player_get_default_playback_rate(lux_handle player,
                                                double* rate) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (rate == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *rate = context->player->default_playback_rate();
  return LUX_STATUS_OK;
}

lux_status lux_player_set_default_playback_rate(lux_handle player,
                                                double rate) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (!std::isfinite(rate)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  return context->player->set_default_playback_rate(rate)
             ? LUX_STATUS_OK
             : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_get_preserves_pitch(lux_handle player,
                                          uint8_t* preserves_pitch) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (preserves_pitch == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *preserves_pitch = context->player->preserves_pitch() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_set_preserves_pitch(lux_handle player,
                                          uint8_t preserves_pitch) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (preserves_pitch > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->set_preserves_pitch(preserves_pitch != 0);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_time_ranges(lux_handle player, uint32_t kind,
                                      size_t* count) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (kind > LUX_TIME_RANGES_SEEKABLE || count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const auto ranges = kind == LUX_TIME_RANGES_BUFFERED
                          ? context->player->buffered()
                          : context->player->seekable();
  *count = ranges.length();
  return LUX_STATUS_OK;
}

lux_status lux_player_get_time_range(lux_handle player, uint32_t kind,
                                     size_t index, double* start, double* end) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (kind > LUX_TIME_RANGES_SEEKABLE || start == nullptr || end == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const auto ranges = kind == LUX_TIME_RANGES_BUFFERED
                          ? context->player->buffered()
                          : context->player->seekable();
  if (index >= ranges.length()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  *start = ranges.start(index);
  *end = ranges.end(index);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_start_date(lux_handle player,
                                     int64_t* unix_milliseconds,
                                     uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (unix_milliseconds == nullptr || available == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  return WriteDate(context->player->GetStartDate(), unix_milliseconds,
                   available);
}

lux_status lux_player_date_at(lux_handle player, double seconds,
                              int64_t* unix_milliseconds, uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (unix_milliseconds == nullptr || available == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  return WriteDate(context->player->DateAt(seconds), unix_milliseconds,
                   available);
}

lux_status lux_player_seek_to_live(lux_handle player, uint8_t* seeked) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seeked == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seeked = context->player->SeekToLive() ? 1 : 0;
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_is_at_live_edge(lux_handle player,
                                      uint8_t* at_live_edge) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (at_live_edge == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *at_live_edge = context->player->is_at_live_edge() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_get_live_latency(lux_handle player, double* seconds,
                                       uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr || available == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  return WriteLatency(context->player->live_latency(), seconds, available);
}

lux_status lux_player_get_target_latency(lux_handle player, double* seconds,
                                         uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr || available == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  return WriteLatency(context->player->target_latency(), seconds, available);
}

lux_status lux_player_get_content_time(lux_handle player, double* seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seconds = context->player->content_time();
  return LUX_STATUS_OK;
}

lux_status lux_player_seek_to_content_time(lux_handle player, double seconds,
                                           uint8_t* seeked) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seeked == nullptr || !std::isfinite(seconds)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seeked = context->player->SeekToContentTime(seconds) ? 1 : 0;
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_stitched_ad_breaks(
    lux_handle player, const lux_stitched_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (accepted == nullptr || (breaks == nullptr && count != 0) ||
      ValidateBytes(ids, ids_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  std::vector<lux_stitched_ad_break> records;
  if (const lux_status status =
          ReadAdBreakRecords(breaks, count, kStitchedAdBreakBaseSize, &records);
      status != 0) {
    return status;
  }
  std::vector<umbra::player::StitchedAdBreak> converted;
  converted.reserve(count);
  size_t offset = 0;
  for (const lux_stitched_ad_break& record : records) {
    if (record.id_size > ids_size - offset) {
      return LUX_STATUS_INVALID_ARGUMENT;
    }
    converted.push_back(umbra::player::StitchedAdBreak{
        .id = std::string(
            std::string_view(ids, ids_size).substr(offset, record.id_size)),
        .start = record.start,
        .duration = record.duration,
        .skip_control_offset = OptionalSeconds(record.has_skip_control_offset,
                                               record.skip_control_offset),
        .skip_control_duration = OptionalSeconds(
            record.has_skip_control_duration, record.skip_control_duration),
        .restrict_skip = record.restrict_skip != 0,
        .restrict_jump = record.restrict_jump != 0});
    offset += record.id_size;
  }
  if (offset != ids_size) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *accepted = context->player->SetStitchedAdBreaks(converted) ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_set_server_guided_ad_breaks(
    lux_handle player, const lux_server_guided_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (accepted == nullptr || (breaks == nullptr && count != 0) ||
      ValidateBytes(ids, ids_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  std::vector<lux_server_guided_ad_break> records;
  if (const lux_status status = ReadAdBreakRecords(
          breaks, count, kServerGuidedAdBreakBaseSize, &records);
      status != 0) {
    return status;
  }
  std::vector<umbra::player::ServerGuidedAdBreak> converted;
  converted.reserve(count);
  size_t offset = 0;
  for (const lux_server_guided_ad_break& record : records) {
    if (record.id_size > ids_size - offset || record.has_resume_offset > 1) {
      return LUX_STATUS_INVALID_ARGUMENT;
    }
    converted.push_back(umbra::player::ServerGuidedAdBreak{
        .id = std::string(
            std::string_view(ids, ids_size).substr(offset, record.id_size)),
        .content_start = record.content_start,
        .duration = record.duration,
        .resume_offset =
            OptionalSeconds(record.has_resume_offset, record.resume_offset),
        .skip_control_offset = OptionalSeconds(record.has_skip_control_offset,
                                               record.skip_control_offset),
        .skip_control_duration = OptionalSeconds(
            record.has_skip_control_duration, record.skip_control_duration),
        .restrict_skip = record.restrict_skip != 0,
        .restrict_jump = record.restrict_jump != 0});
    offset += record.id_size;
  }
  if (offset != ids_size) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *accepted = context->player->SetServerGuidedAdBreaks(converted) ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_set_client_side_ad_breaks(
    lux_handle player, const lux_client_side_ad_break* breaks, size_t count,
    const char* ids, size_t ids_size, uint8_t* accepted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (accepted == nullptr || (breaks == nullptr && count != 0) ||
      ValidateBytes(ids, ids_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::span<const lux_client_side_ad_break> records(breaks, count);
  std::vector<umbra::player::ClientSideAdBreak> converted;
  converted.reserve(count);
  size_t offset = 0;
  for (const lux_client_side_ad_break& record : records) {
    if (record.struct_size < sizeof(lux_client_side_ad_break) ||
        record.id_size > ids_size - offset) {
      return LUX_STATUS_INVALID_ARGUMENT;
    }
    converted.push_back(umbra::player::ClientSideAdBreak{
        .id = std::string(
            std::string_view(ids, ids_size).substr(offset, record.id_size)),
        .content_start = record.content_start});
    offset += record.id_size;
  }
  if (offset != ids_size) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *accepted = context->player->SetClientSideAdBreaks(converted) ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_report_client_side_ad_break(lux_handle player,
                                                  const char* id,
                                                  size_t id_size, double time,
                                                  uint8_t* accepted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (accepted == nullptr || ValidateBytes(id, id_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *accepted =
      context->player->ReportClientSideAdBreak(
          id_size == 0 ? std::string_view() : std::string_view(id, id_size),
          time)
          ? 1
          : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_end_client_side_ad_break(lux_handle player) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->EndClientSideAdBreak();
  return LUX_STATUS_OK;
}

lux_status lux_player_set_ad_time_mapping(lux_handle player,
                                          const lux_ad_time_mapping* mapping) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (mapping != nullptr &&
      (mapping->struct_size < sizeof(lux_ad_time_mapping) ||
       mapping->has_mapping == nullptr ||
       mapping->content_time_for_stream_time == nullptr ||
       mapping->stream_time_for_content_time == nullptr ||
       mapping->previous_break_for_stream_time == nullptr)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->SetAdTimeMapping(
      mapping == nullptr ? nullptr
                         : std::make_shared<CAdTimeMapping>(*mapping));
  return LUX_STATUS_OK;
}

lux_status lux_player_ad_break_count(lux_handle player, size_t* count) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *count = context->player->ad_breaks().size();
  return LUX_STATUS_OK;
}

lux_status lux_player_ad_break_at(lux_handle player, size_t index,
                                  lux_ad_break* ad_break, char* id,
                                  size_t* id_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (ad_break == nullptr || ad_break->struct_size < kAdBreakBaseSize ||
      id_size == nullptr || ValidateBytes(id, *id_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::vector<umbra::player::AdBreakInfo> breaks =
      context->player->ad_breaks();
  if (index >= breaks.size()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  return WriteAdBreak(breaks[index], ad_break, id, id_size);
}

lux_status lux_player_get_current_ad_break(lux_handle player,
                                           lux_ad_break* ad_break, char* id,
                                           size_t* id_size,
                                           uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (ad_break == nullptr || ad_break->struct_size < kAdBreakBaseSize ||
      id_size == nullptr || ValidateBytes(id, *id_size) != 0 ||
      available == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::optional<umbra::player::AdBreakInfo> current =
      context->player->current_ad_break();
  *available = current.has_value() ? 1 : 0;
  if (!current.has_value()) {
    *id_size = 0;
    return LUX_STATUS_OK;
  }
  return WriteAdBreak(*current, ad_break, id, id_size);
}

lux_status lux_player_get_current_ad_break_time(lux_handle player,
                                                double* seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seconds = context->player->current_ad_break_time();
  return LUX_STATUS_OK;
}

lux_status lux_player_can_skip_ad_break(lux_handle player, uint8_t* can_skip) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (can_skip == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *can_skip = context->player->CanSkipAdBreak() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_skip_ad_break(lux_handle player, uint8_t* skipped) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (skipped == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *skipped = context->player->SkipAdBreak() ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_get_current_time(lux_handle player, double* seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seconds == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seconds = context->player->current_time();
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_current_time(lux_handle player, double seconds) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (!std::isfinite(seconds)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const bool accepted = context->player->set_current_time(seconds);
  PumpTasks(context);
  return accepted ? LUX_STATUS_OK : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_get_seeking(lux_handle player, uint8_t* seeking) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (seeking == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *seeking = context->player->seeking() ? 1 : 0;
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_volume(lux_handle player, double* volume) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (volume == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *volume = context->player->volume();
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_volume(lux_handle player, double volume) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (!std::isfinite(volume)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const bool changed = context->player->set_volume(volume);
  PumpTasks(context);
  return changed ? LUX_STATUS_OK : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_get_muted(lux_handle player, uint8_t* muted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (muted == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *muted = context->player->muted() ? 1 : 0;
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_muted(lux_handle player, uint8_t muted) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (muted > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  context->player->set_muted(muted != 0);
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_video_output(lux_handle player, void* native_window) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const umbra::player::VideoOutputResult result =
      context->player->SetVideoOutput(native_window);
  PumpTasks(context);
  switch (result) {
    case umbra::player::VideoOutputResult::kAccepted:
      return LUX_STATUS_OK;
    case umbra::player::VideoOutputResult::kUnsupported:
      return LUX_STATUS_UNSUPPORTED;
    case umbra::player::VideoOutputResult::kRejected:
      break;
  }
  return LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_get_playback_rate(lux_handle player, double* rate) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (rate == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *rate = context->player->playback_rate();
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_set_playback_rate(lux_handle player, double rate) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (!std::isfinite(rate)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const bool changed = context->player->set_playback_rate(rate);
  PumpTasks(context);
  return changed ? LUX_STATUS_OK : LUX_STATUS_INVALID_ARGUMENT;
}

lux_status lux_player_get_ready_state(lux_handle player, uint32_t* state) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (state == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *state = static_cast<uint32_t>(context->player->ready_state());
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_network_state(lux_handle player, uint32_t* state) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (state == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  *state = static_cast<uint32_t>(context->player->network_state());
  PumpTasks(context);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_statistics(lux_handle player,
                                     lux_statistics* statistics) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (statistics == nullptr || statistics->struct_size < kStatisticsBaseSize) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const auto snapshot = context->player->Statistics(true);
  lux_statistics result{};
  result.struct_size = sizeof(lux_statistics);
  const auto set_double = [&result](uint32_t index, const auto& value,
                                    double& target) {
    if (value.has_value()) {
      result.present_mask |= uint64_t{1} << index;
      target = *value;
    }
  };
  const auto set_integer = [&result](uint32_t index, const auto& value,
                                     uint64_t& target) {
    if (value.has_value()) {
      result.present_mask |= uint64_t{1} << index;
      target = *value;
    }
  };
  set_double(LUX_STATISTIC_AVERAGE_INITIAL_STARTUP_TIME,
             snapshot.average_initial_startup_time_s.value,
             result.average_initial_startup_time_s);
  set_integer(LUX_STATISTIC_STARTUP_FAILURES, snapshot.startup_failures.value,
              result.startup_failures);
  set_double(LUX_STATISTIC_PLAYBACK_FAILURE_PERCENTAGE,
             snapshot.playback_failure_percentage.value,
             result.playback_failure_percentage);
  set_double(LUX_STATISTIC_AVERAGE_PLAYBACK_STALLED_COUNT,
             snapshot.average_playback_stalled_count.value,
             result.average_playback_stalled_count);
  set_double(LUX_STATISTIC_AVERAGE_STALLED_TIME_PERCENTAGE,
             snapshot.average_stalled_time_percentage.value,
             result.average_stalled_time_percentage);
  set_double(LUX_STATISTIC_AVERAGE_PLAYBACK_BITRATE,
             snapshot.average_playback_bitrate_kbps.value,
             result.average_playback_bitrate_kbps);
  set_double(LUX_STATISTIC_AVERAGE_SEGMENT_BITRATE,
             snapshot.average_segment_bitrate_bps.value,
             result.average_segment_bitrate_bps);
  set_integer(LUX_STATISTIC_RENDITION_SWITCH_COUNT,
              snapshot.rendition_switch_count.value,
              result.rendition_switch_count);
  set_integer(LUX_STATISTIC_DROPPED_FRAMES, snapshot.dropped_frames.value,
              result.dropped_frames);
  set_double(LUX_STATISTIC_LIVE_LATENCY, snapshot.live_latency_ms.value,
             result.live_latency_ms);
  if (snapshot.unstable_debug.has_value()) {
    const auto& debug = *snapshot.unstable_debug;
    const auto set_unsigned = [&result](uint32_t index, const auto& value,
                                        uint32_t& target) {
      if (value.has_value()) {
        result.present_mask |= uint64_t{1} << index;
        target = static_cast<uint32_t>(*value);
      }
    };
    set_unsigned(LUX_STATISTIC_DISPLAY_WIDTH, debug.display_width.value,
                 result.display_width);
    set_unsigned(LUX_STATISTIC_DISPLAY_HEIGHT, debug.display_height.value,
                 result.display_height);
    set_unsigned(LUX_STATISTIC_OVERLOAD_HEIGHT, debug.overload_height.value,
                 result.overload_height);
    set_unsigned(LUX_STATISTIC_RENDITION_CAP_HEIGHT,
                 debug.rendition_cap_height.value, result.rendition_cap_height);
    if (debug.rendition_cap_reason.value.has_value()) {
      result.present_mask |= uint64_t{1} << LUX_STATISTIC_RENDITION_CAP_REASON;
      result.rendition_cap_reason =
          CapReasonValue(*debug.rendition_cap_reason.value);
    }
    if (debug.playback_path.value.has_value()) {
      result.present_mask |= uint64_t{1} << LUX_STATISTIC_PLAYBACK_PATH;
      result.playback_path = PlaybackPathValue(*debug.playback_path.value);
    }
    if (debug.playback_path_reason.value.has_value()) {
      result.present_mask |= uint64_t{1} << LUX_STATISTIC_PLAYBACK_PATH_REASON;
      result.playback_path_reason =
          PlaybackPathReasonValue(*debug.playback_path_reason.value);
    }
  }
  const uint32_t written = std::min<uint32_t>(
      statistics->struct_size, static_cast<uint32_t>(sizeof(lux_statistics)));
  result.struct_size = written;
  std::memcpy(statistics, &result, written);
  return LUX_STATUS_OK;
}

lux_status lux_player_get_error(lux_handle player, lux_error_info* error,
                                char* message, size_t* message_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (error == nullptr || error->struct_size < sizeof(lux_error_info) ||
      message_size == nullptr || ValidateBytes(message, *message_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::size_t capacity = *message_size;
  PumpTasks(context);
  const auto current = context->player->error();
  if (!current.has_value()) {
    error->code = 0;
    error->message_size = 0;
    *message_size = 0;
    return LUX_STATUS_OK;
  }
  const std::string& text = current->message();
  error->code = ToCErrorCode(current->code());
  error->message_size = static_cast<uint32_t>(text.size());
  *message_size = text.size();
  if (message == nullptr || capacity < text.size()) {
    return text.empty() ? LUX_STATUS_OK : LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, message);
  return LUX_STATUS_OK;
}

lux_status lux_player_poll_event(lux_handle player, lux_event* event,
                                 uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (event == nullptr || available == nullptr ||
      event->struct_size <
          offsetof(lux_event, error_code) + sizeof(event->error_code)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  const std::scoped_lock lock(context->event_mutex);
  const auto found =
      std::find_if(context->events.begin(), context->events.end(),
                   [](const PlayerContext::QueuedEntry& entry) {
                     return entry.entry.kind == LUX_QUEUE_EVENT;
                   });
  if (found == context->events.end()) {
    *available = 0;
    return LUX_STATUS_OK;
  }
  const uint32_t struct_size = event->struct_size;
  const lux_event output = found->entry.event;
  std::memcpy(event, &output,
              std::min<std::size_t>(struct_size, sizeof(output)));
  event->struct_size = struct_size;
  context->events.erase(found);
  *available = 1;
  return LUX_STATUS_OK;
}

lux_status lux_player_poll_entry(lux_handle player, lux_queue_entry* entry,
                                 uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (entry == nullptr || available == nullptr ||
      entry->struct_size < sizeof(lux_queue_entry)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  const std::scoped_lock lock(context->event_mutex);
  if (context->events.empty()) {
    *available = 0;
    return LUX_STATUS_OK;
  }
  const uint32_t size = entry->struct_size;
  *entry = context->events.front().entry;
  entry->struct_size = size;
  context->events.pop_front();
  *available = 1;
  return LUX_STATUS_OK;
}

lux_status lux_player_poll_entry_with_detail(lux_handle player,
                                             lux_queue_entry* entry,
                                             char* detail, size_t* detail_size,
                                             uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (entry == nullptr || entry->struct_size < sizeof(lux_queue_entry) ||
      detail_size == nullptr || available == nullptr ||
      ValidateBytes(detail, *detail_size) != LUX_STATUS_OK) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  const std::scoped_lock lock(context->event_mutex);
  if (context->events.empty()) {
    *available = 0;
    *detail_size = 0;
    return LUX_STATUS_OK;
  }
  const auto& front = context->events.front();
  const size_t capacity = *detail_size;
  *detail_size = front.detail.size();
  *available = 1;
  if (capacity < front.detail.size()) {
    return LUX_STATUS_BUFFER_TOO_SMALL;
  }
  const uint32_t size = entry->struct_size;
  *entry = front.entry;
  entry->struct_size = size;
  if (!front.detail.empty()) {
    std::ranges::copy(front.detail, detail);
  }
  context->events.pop_front();
  return LUX_STATUS_OK;
}

lux_status lux_player_set_timed_metadata_enabled(lux_handle player,
                                                 uint8_t enabled) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  if (enabled == 0) {
    context->timed_metadata_subscription.Cancel();
    const std::scoped_lock lock(context->event_mutex);
    context->timed_metadata.clear();
    return LUX_STATUS_OK;
  }
  if (context->timed_metadata_subscription.active()) {
    return LUX_STATUS_OK;
  }
  context->timed_metadata_subscription =
      context->player->AddTimedMetadataListener(
          [weak = std::weak_ptr<PlayerContext>(context)](
              const umbra::player::TimedMetadata& metadata) {
            const std::shared_ptr<PlayerContext> locked = weak.lock();
            if (locked == nullptr) {
              return;
            }
            const std::scoped_lock lock(locked->event_mutex);
            if (locked->timed_metadata.size() >=
                umbra::player::kMaxPendingTimedMetadata) {
              locked->timed_metadata.pop_front();
            }
            locked->timed_metadata.push_back(metadata);
          });
  return LUX_STATUS_OK;
}

lux_status lux_player_poll_timed_metadata(lux_handle player,
                                          lux_timed_metadata* metadata,
                                          uint8_t* data, size_t* data_size,
                                          uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (metadata == nullptr ||
      metadata->struct_size < sizeof(lux_timed_metadata) ||
      data_size == nullptr || available == nullptr ||
      (data == nullptr && *data_size != 0)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  const std::scoped_lock lock(context->event_mutex);
  if (context->timed_metadata.empty()) {
    *available = 0;
    *data_size = 0;
    return LUX_STATUS_OK;
  }
  const umbra::player::TimedMetadata& front = context->timed_metadata.front();
  const size_t needed =
      front.scheme.size() + front.value.size() + front.payload.size();
  const size_t capacity = *data_size;
  *data_size = needed;
  *available = 1;
  if (capacity < needed) {
    return LUX_STATUS_BUFFER_TOO_SMALL;
  }
  const uint32_t size = metadata->struct_size;
  *metadata = lux_timed_metadata{};
  metadata->struct_size = size;
  metadata->kind = front.kind == umbra::player::TimedMetadataKind::kId3
                       ? LUX_TIMED_METADATA_ID3
                       : LUX_TIMED_METADATA_EMSG;
  metadata->id = front.id;
  metadata->scheme_size = static_cast<uint32_t>(front.scheme.size());
  metadata->value_size = static_cast<uint32_t>(front.value.size());
  metadata->payload_size = static_cast<uint32_t>(front.payload.size());
  metadata->start_time = front.start_time;
  metadata->duration = front.duration;
  if (needed != 0) {
    uint8_t* out = data;
    out = std::ranges::copy(front.scheme, out).out;
    out = std::ranges::copy(front.value, out).out;
    std::ranges::copy(front.payload, out);
  }
  context->timed_metadata.pop_front();
  return LUX_STATUS_OK;
}

lux_status lux_player_set_ad_restrictions_enabled(lux_handle player,
                                                  uint8_t enabled) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  if (enabled == 0) {
    context->ad_restriction_subscription.Cancel();
    const std::scoped_lock lock(context->event_mutex);
    context->ad_restrictions.clear();
    return LUX_STATUS_OK;
  }
  if (context->ad_restriction_subscription.active()) {
    return LUX_STATUS_OK;
  }
  context->ad_restriction_subscription =
      context->player->AddAdRestrictionListener(
          [weak = std::weak_ptr<PlayerContext>(context)](
              const umbra::player::AdRestriction& restriction) {
            const std::shared_ptr<PlayerContext> locked = weak.lock();
            if (locked == nullptr) {
              return;
            }
            const std::scoped_lock lock(locked->event_mutex);
            if (locked->ad_restrictions.size() >= kMaxPendingAdRestrictions) {
              locked->ad_restrictions.pop_front();
            }
            locked->ad_restrictions.push_back(restriction);
          });
  return LUX_STATUS_OK;
}

lux_status lux_player_poll_ad_restriction(lux_handle player,
                                          lux_ad_restriction* restriction,
                                          char* break_id, size_t* break_id_size,
                                          uint8_t* available) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (restriction == nullptr ||
      restriction->struct_size < sizeof(lux_ad_restriction) ||
      break_id_size == nullptr || available == nullptr ||
      ValidateBytes(break_id, *break_id_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  if (!context->dispatching) {
    context->dispatching = true;
    context->player->DispatchEvents();
    context->dispatching = false;
  }
  const std::scoped_lock lock(context->event_mutex);
  if (context->ad_restrictions.empty()) {
    *available = 0;
    *break_id_size = 0;
    return LUX_STATUS_OK;
  }
  const umbra::player::AdRestriction& front = context->ad_restrictions.front();
  if (front.break_id.size() > std::numeric_limits<uint32_t>::max()) {
    return LUX_STATUS_UNSUPPORTED;
  }
  *available = 1;
  if (const lux_status status =
          CopyString(front.break_id, break_id, break_id_size);
      status != 0) {
    return status;
  }
  const uint32_t size = restriction->struct_size;
  *restriction = lux_ad_restriction{};
  restriction->struct_size = size;
  restriction->kind =
      front.kind == umbra::player::AdRestrictionKind::kPlaybackRate
          ? LUX_AD_RESTRICTION_PLAYBACK_RATE
          : LUX_AD_RESTRICTION_SEEK;
  restriction->break_id_size = static_cast<uint32_t>(front.break_id.size());
  restriction->requested = front.requested;
  context->ad_restrictions.pop_front();
  return LUX_STATUS_OK;
}

lux_status lux_settings_get(lux_handle player, const char* key, size_t key_size,
                            char* value, size_t* value_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (key == nullptr || key_size == 0 || value_size == nullptr ||
      ValidateBytes(value, *value_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::string_view key_view(key, key_size);
  const auto setting = context->player->settings().Get(key_view);
  if (!setting.has_value()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::string text = umbra::settings::FormatValue(*setting);
  const std::size_t capacity = *value_size;
  *value_size = text.size();
  if (value == nullptr || capacity < text.size()) {
    return text.empty() ? LUX_STATUS_OK : LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, value);
  return LUX_STATUS_OK;
}

lux_status lux_settings_set(lux_handle player, const char* key, size_t key_size,
                            const char* value, size_t value_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (key == nullptr || key_size == 0 ||
      ValidateBytes(value, value_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const lux_status status =
      ToCStatus(umbra::player::internal::SettingsAccess::SetUserFromString(
          context->player->settings(), std::string_view(key, key_size),
          std::string_view(value == nullptr ? "" : value, value_size)));
  PumpTasks(context);
  return status;
}

lux_status lux_settings_set_app(lux_handle player, const char* key,
                                size_t key_size, const char* value,
                                size_t value_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (key == nullptr || key_size == 0 ||
      ValidateBytes(value, value_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const lux_status status =
      ToCStatus(umbra::player::internal::SettingsAccess::SetAppFromString(
          context->player->settings(), std::string_view(key, key_size),
          std::string_view(value == nullptr ? "" : value, value_size)));
  PumpTasks(context);
  return status;
}

lux_status lux_settings_reset_user(lux_handle player, const char* key,
                                   size_t key_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (key == nullptr || key_size == 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const bool rejected = context->player->settings()
                            .ResetUser(std::string_view(key, key_size))
                            .has_value();
  PumpTasks(context);
  return rejected ? LUX_STATUS_INVALID_ARGUMENT : LUX_STATUS_OK;
}

lux_status lux_player_text_track_count(lux_handle player, size_t* count) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *count = context->player->text_tracks().length();
  return LUX_STATUS_OK;
}

lux_status lux_player_text_track_at(lux_handle player, size_t index,
                                    lux_track_handle* track) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (track == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const auto value = context->player->text_tracks().item(index);
  if (value == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  *track = StoreTrack(context, value);
  return LUX_STATUS_OK;
}

lux_status lux_player_add_text_track(lux_handle player, uint32_t kind,
                                     const char* label, size_t label_size,
                                     const char* language, size_t language_size,
                                     lux_track_handle* track) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (kind > LUX_TEXT_TRACK_METADATA || track == nullptr || label == nullptr ||
      language == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  auto value = context->player->AddTextTrack(
      static_cast<umbra::player::TextTrackKind>(kind),
      std::string(label, label_size), std::string(language, language_size));
  if (value == nullptr) {
    return LUX_STATUS_UNSUPPORTED;
  }
  *track = StoreTrack(context, std::move(value));
  return LUX_STATUS_OK;
}

lux_status lux_player_add_text_track_from_url(
    lux_handle player, uint32_t kind, const char* url, size_t url_size,
    const char* label, size_t label_size, const char* language,
    size_t language_size, lux_track_handle* track) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (kind > LUX_TEXT_TRACK_METADATA || track == nullptr || url == nullptr ||
      url_size == 0 || label == nullptr || language == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  auto value = context->player->AddTextTrackFromUrl(
      std::string(url, url_size), std::string(label, label_size),
      std::string(language, language_size),
      static_cast<umbra::player::TextTrackKind>(kind));
  if (value == nullptr) {
    return LUX_STATUS_UNSUPPORTED;
  }
  *track = StoreTrack(context, std::move(value));
  return LUX_STATUS_OK;
}

lux_status lux_text_track_release(lux_track_handle track) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  const auto slot_id = static_cast<uint32_t>(track);
  const std::scoped_lock lock(GetApiState().tracks_mutex);
  TrackSlot& slot =
      GetApiState().tracks[static_cast<std::size_t>(slot_id - 1U)];
  if (slot.generation != static_cast<uint32_t>(track >> 32U) ||
      slot.track != reference.track) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  slot.track.reset();
  slot.context.reset();
  ++slot.generation;
  if (slot.generation == 0) {
    slot.generation = 1;
  }
  return LUX_STATUS_OK;
}

lux_status lux_text_track_get_kind(lux_track_handle track, uint32_t* kind) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (kind == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  *kind = static_cast<uint32_t>(reference.track->kind());
  return LUX_STATUS_OK;
}

lux_status lux_text_track_get_mode(lux_track_handle track, uint32_t* mode) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (mode == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  *mode = static_cast<uint32_t>(reference.track->mode());
  return LUX_STATUS_OK;
}

lux_status lux_text_track_set_mode(lux_track_handle track, uint32_t mode) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (mode > LUX_TEXT_TRACK_SHOWING) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  reference.track->set_mode(static_cast<umbra::player::TextTrackMode>(mode));
  return LUX_STATUS_OK;
}

lux_status lux_text_track_get_id(lux_track_handle track, char* id,
                                 size_t* id_size) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  return CopyString(reference.track->id(), id, id_size);
}

lux_status lux_text_track_get_label(lux_track_handle track, char* label,
                                    size_t* label_size) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  return CopyString(reference.track->label(), label, label_size);
}

lux_status lux_text_track_get_language(lux_track_handle track, char* language,
                                       size_t* language_size) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  return CopyString(reference.track->language(), language, language_size);
}

lux_status lux_text_track_active_cue_count(lux_track_handle track,
                                           size_t* count) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  *count = reference.track->ActiveCueCount();
  return LUX_STATUS_OK;
}

lux_status lux_text_track_active_cue_at(lux_track_handle track, size_t index,
                                        lux_text_cue* cue, char* text,
                                        size_t* text_size) {
  const auto reference = FindTrack(track);
  if (reference.context == nullptr || reference.track == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (cue == nullptr || cue->struct_size < sizeof(lux_text_cue) ||
      text_size == nullptr || ValidateBytes(text, *text_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(reference.context); status != 0) {
    return status;
  }
  const auto* value = reference.track->ActiveCueAt(index);
  if (value == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  size_t required = 0;
  for (const auto& run : value->runs) {
    if (run.text.size() > std::numeric_limits<size_t>::max() - required) {
      return LUX_STATUS_UNSUPPORTED;
    }
    required += run.text.size();
  }
  const size_t capacity = *text_size;
  *text_size = required;
  cue->reserved = 0;
  cue->id = value->id;
  cue->start_time = value->start_time;
  cue->end_time = value->end_time;
  if (required != 0 && (text == nullptr || capacity < required)) {
    return LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::span<char> remaining(text, required);
  for (const auto& run : value->runs) {
    if (!run.text.empty()) {
      std::memcpy(remaining.data(), run.text.data(), run.text.size());
      remaining = remaining.subspan(run.text.size());
    }
  }
  return LUX_STATUS_OK;
}

lux_status lux_player_audio_track_count(lux_handle player, size_t* count) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *count = context->player->audio_tracks().size();
  return LUX_STATUS_OK;
}

lux_status lux_player_audio_track_at(lux_handle player, size_t index,
                                     lux_audio_track* track, char* strings,
                                     size_t* strings_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (track == nullptr || track->struct_size < sizeof(lux_audio_track) ||
      strings_size == nullptr || ValidateBytes(strings, *strings_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::vector<umbra::player::AudioTrack> tracks =
      context->player->audio_tracks();
  if (index >= tracks.size()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const umbra::player::AudioTrack& value = tracks[index];
  const lux_status status = CopyStrings({value.id, value.label, value.language},
                                        strings, strings_size);
  if (status == LUX_STATUS_UNSUPPORTED) {
    return status;
  }
  track->kind = static_cast<uint32_t>(value.kind);
  track->enabled = value.enabled ? 1U : 0U;
  track->id_size = static_cast<uint32_t>(value.id.size());
  track->label_size = static_cast<uint32_t>(value.label.size());
  track->language_size = static_cast<uint32_t>(value.language.size());
  return status;
}

lux_status lux_player_select_audio_track(lux_handle player, const char* id,
                                         size_t id_size, uint8_t* selected) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (selected == nullptr || ValidateBytes(id, id_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *selected =
      context->player->SelectAudioTrack(BorrowBytes(id, id_size)) ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_video_track_count(lux_handle player, size_t* count) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (count == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *count = context->player->video_tracks().size();
  return LUX_STATUS_OK;
}

lux_status lux_player_video_track_at(lux_handle player, size_t index,
                                     lux_video_track* track, char* strings,
                                     size_t* strings_size) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (track == nullptr || track->struct_size < sizeof(lux_video_track) ||
      strings_size == nullptr || ValidateBytes(strings, *strings_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  const std::vector<umbra::player::VideoTrack> tracks =
      context->player->video_tracks();
  if (index >= tracks.size()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const umbra::player::VideoTrack& value = tracks[index];
  const lux_status status =
      CopyStrings({value.id, value.label, value.language, value.codec}, strings,
                  strings_size);
  if (status == LUX_STATUS_UNSUPPORTED) {
    return status;
  }
  track->kind = static_cast<uint32_t>(value.kind);
  track->selected = value.selected ? 1U : 0U;
  track->height = value.height;
  track->bitrate_bps = value.bitrate_bps;
  track->id_size = static_cast<uint32_t>(value.id.size());
  track->label_size = static_cast<uint32_t>(value.label.size());
  track->language_size = static_cast<uint32_t>(value.language.size());
  track->codec_size = static_cast<uint32_t>(value.codec.size());
  return status;
}

lux_status lux_player_select_video_track(lux_handle player, const char* id,
                                         size_t id_size, uint8_t* selected) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (selected == nullptr || ValidateBytes(id, id_size) != 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *selected =
      context->player->SelectVideoTrack(BorrowBytes(id, id_size)) ? 1 : 0;
  return LUX_STATUS_OK;
}

lux_status lux_player_clear_video_track_selection(lux_handle player,
                                                  uint8_t* cleared) {
  const auto context = FindPlayer(player);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  if (cleared == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  PumpTasks(context);
  *cleared = context->player->ClearVideoTrackSelection() ? 1 : 0;
  return LUX_STATUS_OK;
}
}
