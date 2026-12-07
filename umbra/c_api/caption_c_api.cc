#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <utility>

#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"
#include "umbra/player_ui/caption_frame.h"

namespace {

struct CaptionRegistry {
  std::mutex mutex;
  std::map<lux_handle, std::shared_ptr<umbra::player_ui::CaptionFrameProjector>>
      projectors;
};

CaptionRegistry& GetRegistry() {
  static CaptionRegistry registry;
  return registry;
}

std::shared_ptr<umbra::player_ui::CaptionFrameProjector> FindProjector(
    lux_handle player) {
  const std::scoped_lock lock(GetRegistry().mutex);
  const auto found = GetRegistry().projectors.find(player);
  return found == GetRegistry().projectors.end() ? nullptr : found->second;
}

constexpr std::size_t kFrameMinimumSize =
    offsetof(lux_caption_frame, cue_count) + sizeof(uint32_t);

uint32_t Saturate(std::size_t value) {
  return static_cast<uint32_t>(
      std::min<std::size_t>(value, std::numeric_limits<uint32_t>::max()));
}

}

namespace umbra::c_api::internal {

void ReleasePlayerCaptions(lux_handle player) {
  std::shared_ptr<player_ui::CaptionFrameProjector> released;
  const std::scoped_lock lock(GetRegistry().mutex);
  const auto found = GetRegistry().projectors.find(player);
  if (found != GetRegistry().projectors.end()) {
    released = std::move(found->second);
    GetRegistry().projectors.erase(found);
  }
}

}

extern "C" {

lux_status lux_player_take_caption_frame(lux_handle player,
                                         lux_caption_frame* frame) {
  umbra::c_api::internal::PlayerBridge bridge;
  if (const lux_status status =
          umbra::c_api::internal::AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  if (frame == nullptr || frame->struct_size < kFrameMinimumSize) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  if (const lux_status status = umbra::c_api::internal::PumpPlayer(player);
      status != LUX_STATUS_OK) {
    return status;
  }
  std::shared_ptr<umbra::player_ui::CaptionFrameProjector> projector =
      FindProjector(player);
  if (projector == nullptr) {
    projector = std::make_shared<umbra::player_ui::CaptionFrameProjector>(
        *bridge.player);
    const std::scoped_lock lock(GetRegistry().mutex);
    projector =
        GetRegistry().projectors.try_emplace(player, projector).first->second;
  }
  const umbra::player_ui::CaptionFrameInfo info = projector->Take();
  frame->changed = info.changed ? 1U : 0U;
  frame->version = info.version;
  frame->showing = Saturate(info.showing);
  frame->cue_count = Saturate(info.cue_count);
  return LUX_STATUS_OK;
}

lux_status lux_player_read_caption_frame(lux_handle player, char* json,
                                         size_t* json_size) {
  umbra::c_api::internal::PlayerBridge bridge;
  if (const lux_status status =
          umbra::c_api::internal::AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  if (json_size == nullptr || (json == nullptr && *json_size != 0)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::shared_ptr<umbra::player_ui::CaptionFrameProjector> projector =
      FindProjector(player);
  if (projector == nullptr || projector->Json().empty()) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::string_view text = projector->Json();
  const std::size_t capacity = *json_size;
  *json_size = text.size();
  if (json == nullptr || capacity < text.size()) {
    return LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, json);
  return LUX_STATUS_OK;
}
}
