#ifndef UMBRA_PLAYER_PLAYER_ACCESS_H_
#define UMBRA_PLAYER_PLAYER_ACCESS_H_

#include <cstddef>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/caption_fonts.h"
#include "umbra/player/player.h"
#include "umbra/player/source_router.h"

namespace umbra::player::internal {

using SourceResolver = SourceResolverCallback;

struct PlayerDependencies {
  std::shared_ptr<penumbra::PlayerFactory> factory;
  std::shared_ptr<penumbra::CapabilityProvider> capabilities;
  std::shared_ptr<penumbra::Port> port;
  SourceResolver resolve_source;
  TextTrackUrlLoader load_text_track;
  std::size_t fetch_batch_samples = 0;
};

class PlayerAccess {
 public:
  static std::unique_ptr<Player> CreateWithPort(
      PlayerOptions options, std::unique_ptr<penumbra::Port> port);
  static std::unique_ptr<Player> Create(
      PlayerOptions options,
      std::shared_ptr<penumbra::ControlTaskRunner> control,
      PlayerDependencies dependencies);
  static void ReportMetric(Player& player,
                           const observability::MetricsEvent& event);
  static CaptionFontSnapshot GetCaptionFonts(Player& player);
  static std::shared_ptr<penumbra::Port> GetPort(Player& player);
  static bool RunsOnControlSequence(Player& player);
  [[nodiscard]] static Subscription AddSettingsListener(
      Player& player, std::function<void(std::string_view)> listener);
  static bool PostControlTask(Player& player, std::function<void()> task,
                              absl::Duration delay);
};

}

#endif
