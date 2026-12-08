#ifndef LUX_CLI_SCENARIO_EVENTS_H_
#define LUX_CLI_SCENARIO_EVENTS_H_

#include <cstddef>
#include <vector>

#include "lux/cli/scenario.h"
#include "umbra/player/events.h"

namespace lux::cli {

template <typename... Events, typename Player, typename Runner>
[[nodiscard]] std::vector<umbra::player::Subscription> SubscribeEvents(
    Player& player, Runner& runner) {
  static_assert(sizeof...(Events) == kScenarioEvents.size());
  static_assert((IsScenarioEvent(Events::kName) && ...));
  std::vector<umbra::player::Subscription> subscriptions;
  (subscriptions.push_back(
       player.template AddEventListener<Events>([&runner](const Events& event) {
         runner.Notify(Events::kName, event.state.current_time);
       })),
   ...);
  return subscriptions;
}

template <typename Player, typename Runner>
[[nodiscard]] std::vector<umbra::player::Subscription> SubscribeScenarioEvents(
    Player& player, Runner& runner) {
  namespace events = umbra::player;
  return SubscribeEvents<
      events::LoadStartEvent, events::ProgressEvent, events::SuspendEvent,
      events::AbortEvent, events::ErrorEvent, events::EmptiedEvent,
      events::StalledEvent, events::LoadedMetadataEvent,
      events::LoadedDataEvent, events::CanPlayEvent,
      events::CanPlayThroughEvent, events::PlayingEvent, events::WaitingEvent,
      events::SeekingEvent, events::SeekedEvent, events::EndedEvent,
      events::DurationChangeEvent, events::TimeUpdateEvent, events::PlayEvent,
      events::PauseEvent, events::RateChangeEvent, events::ResizeEvent,
      events::VolumeChangeEvent>(player, runner);
}

}

#endif
