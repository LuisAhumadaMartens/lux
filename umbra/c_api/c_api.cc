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
#include "umbra/base/url_redactor.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/player_bridge.h"
#include "umbra/c_api/testing.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/statistics.h"
#include "umbra/player/text_track.h"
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

constexpr uint32_t kStatisticsBaseSize =
    static_cast<uint32_t>(offsetof(lux_statistics, display_width));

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

struct PlayerContext {
  struct PostedTask {
    std::chrono::steady_clock::time_point due;
    std::function<void()> task;
  };

  struct QueuedEntry {
    lux_queue_entry entry;
    std::string detail;
  };

  std::unique_ptr<umbra::player::Player> player;
  std::function<void(std::function<void()>, std::chrono::microseconds)>
      post_task;
  std::vector<umbra::player::Subscription> subscriptions;
  std::mutex event_mutex;
  std::deque<QueuedEntry> events;
  std::thread::id owner = std::this_thread::get_id();
  void (*notify)(void*) = nullptr;
  void* user_data = nullptr;
  uint64_t next_sequence = 1;
  std::mutex task_mutex;
  std::deque<PostedTask> tasks;
  bool pumping_tasks = false;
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
  if (context->pumping_tasks) {
    return;
  }
  context->pumping_tasks = true;
  for (;;) {
    PlayerContext::PostedTask entry;
    {
      const std::scoped_lock lock(context->task_mutex);
      if (context->tasks.empty() ||
          context->tasks.front().due > std::chrono::steady_clock::now()) {
        break;
      }
      entry = std::move(context->tasks.front());
      context->tasks.pop_front();
    }
    entry.task();
  }
  context->pumping_tasks = false;
}

template <typename Event>
void PushEvent(const std::weak_ptr<PlayerContext>& weak, const Event& event) {
  const std::shared_ptr<PlayerContext> context = weak.lock();
  if (context == nullptr) {
    return;
  }
  lux_event output{};
  output.struct_size = sizeof(lux_event);
  output.type = static_cast<uint32_t>(Event::kType);
  output.current_time = event.state.current_time;
  output.duration = event.state.duration;
  if constexpr (Event::kType == umbra::player::EventType::kError) {
    output.error_code = ToCErrorCode(event.error.code());
  } else if constexpr (Event::kType == umbra::player::EventType::kWarning) {
    output.error_code =
        ToCErrorCode(umbra::player::MediaErrorCodeFor(event.detail));
  }
  {
    const std::scoped_lock lock(context->event_mutex);
    output.sequence = context->next_sequence++;
    lux_queue_entry entry{};
    entry.struct_size = sizeof(entry);
    entry.kind = LUX_QUEUE_EVENT;
    entry.event = output;
    context->events.push_back({.entry = entry, .detail = {}});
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
  auto context = std::make_shared<PlayerContext>();
  context->notify = config->notify;
  context->user_data = config->user_data;
  umbra::player::PlayerOptions options;
  options.headless = has_headless && config->headless != 0;
  options.post_task = [weak = std::weak_ptr<PlayerContext>(context)](
                          std::function<void()> task,
                          std::chrono::microseconds delay) {
    if (const auto locked = weak.lock(); locked != nullptr) {
      const std::scoped_lock lock(locked->task_mutex);
      const auto due = std::chrono::steady_clock::now() + delay;
      const auto position =
          std::upper_bound(locked->tasks.begin(), locked->tasks.end(), due,
                           [](std::chrono::steady_clock::time_point time,
                              const PlayerContext::PostedTask& entry) {
                             return time < entry.due;
                           });
      locked->tasks.insert(position, {.due = due, .task = std::move(task)});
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
  context->player = creator ? creator(std::move(options))
                            : umbra::player::Player::Create(std::move(options));
  if (context->player == nullptr) {
    return LUX_STATUS_UNSUPPORTED;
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
  umbra::c_api::internal::ReleasePlayerUi(player);
  umbra::c_api::internal::ReleasePlayerCaptions(player);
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
  if (source == nullptr || source_size == 0) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = CheckOwner(context); status != 0) {
    return status;
  }
  DropBufferedEvents(context);
  context->player->set_src(std::string(source, source_size));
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
  *result = static_cast<uint32_t>(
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
}
