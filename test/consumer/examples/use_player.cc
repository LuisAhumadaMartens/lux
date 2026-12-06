#include <chrono>
#include <functional>
#include <iostream>
#include <utility>
#include <vector>

#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player.h"

int main() {
  std::vector<std::function<void()>> tasks;
  umbra::player::PlayerOptions options;
  options.post_task = [&tasks](std::function<void()> task,
                               std::chrono::microseconds) {
    tasks.push_back(std::move(task));
  };
  auto player = umbra::player::Player::Create(std::move(options));
  if (player == nullptr) {
    return 1;
  }

  const bool maybe = player->CanPlayType("video/mp4") ==
                     umbra::player::CanPlayTypeResult::kMaybe;
  const bool empty_track_lists =
      player->audio_tracks().empty() && player->video_tracks().empty();
  const bool unavailable_selections = !player->SelectAudioTrack("audio") &&
                                      !player->SelectVideoTrack("video") &&
                                      !player->ClearVideoTrackSelection();
  const bool starts_paused = player->paused();

  umbra::player::PlayResult result;
  bool completed = false;
  player->set_src("unsupported://example.test/video.mp4");
  player->Play([&](umbra::player::PlayResult done) {
    result = std::move(done);
    completed = true;
  });
  const bool selection_pending =
      player->network_state() == umbra::player::NetworkState::kNoSource &&
      !player->error().has_value();
  for (auto& task : std::exchange(tasks, {})) {
    task();
  }
  player->DispatchEvents();

  const auto error = player->error();
  if (!maybe || !empty_track_lists || !unavailable_selections ||
      !starts_paused || !selection_pending || !completed ||
      !error.has_value() ||
      result.code != umbra::player::PlayResultCode::kNotSupported ||
      error->code() != umbra::player::MediaErrorCode::kSrcNotSupported ||
      !error->message().starts_with("LUX-")) {
    return 1;
  }
  std::cout << error->message() << "\n";
  return 0;
}
