#ifndef LUX_CLI_PLAYBACK_LOOP_H_
#define LUX_CLI_PLAYBACK_LOOP_H_

#include <optional>
#include <ostream>
#include <string>

#include "umbra/base/error_detail.h"
#include "umbra/player/media_state.h"

namespace lux::cli {

inline void ReportErrorDetail(const umbra::base::ErrorDetail& detail,
                              const std::string& message,
                              std::ostream& errors) {
  for (const umbra::base::ErrorDetail* current = &detail; current != nullptr;
       current = current->cause.get()) {
    const auto found = current->context.find("status_message");
    if (found != current->context.end() && !found->second.empty() &&
        found->second != message) {
      errors << "  detail: " << found->second << '\n';
    }
  }
}

template <typename Player, typename Queue, typename PumpWindow>
int RunPlaybackLoop(Player& player, Queue& queue,
                    const std::optional<double>& start_seconds, bool windowed,
                    PumpWindow pump_window, std::ostream& errors) {
  bool started = false;
  const auto completion = [&]() -> std::optional<int> {
    if (const auto error = player.error()) {
      errors << error->message() << '\n';
      ReportErrorDetail(error->detail(), error->message(), errors);
      return 10 + static_cast<int>(error->code());
    }
    if (player.ended()) {
      return 0;
    }
    return std::nullopt;
  };
  for (;;) {
    if (const auto result = completion()) {
      return *result;
    }
    queue.RunReady();
    player.DispatchEvents();
    if (const auto result = completion()) {
      return *result;
    }
    const bool window_open = !windowed || pump_window();
    if (const auto result = completion()) {
      return *result;
    }
    if (!window_open) {
      return 0;
    }
    if (!started &&
        player.ready_state() >= umbra::player::ReadyState::kHaveMetadata) {
      if (start_seconds) {
        player.set_current_time(*start_seconds);
      }
      started = true;
      player.Play([](const auto&) {});
    }
    if (const auto result = completion()) {
      return *result;
    }
    if (!windowed) {
      queue.Wait();
    }
  }
}

}

#endif
