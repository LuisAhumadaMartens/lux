#ifndef TEST_PENUMBRA_CONFORMANCE_PRESENTATION_SUPPORT_H_
#define TEST_PENUMBRA_CONFORMANCE_PRESENTATION_SUPPORT_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {

inline constexpr absl::Duration kLimit = absl::Seconds(30);

inline std::vector<PlayerState> WholePlayer(
    const std::vector<PlayerEvent>& events, SeekTicket ticket) {
  std::vector<PlayerState> states;
  for (const PlayerEvent& event : events) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    if (state != nullptr && !state->track_id.has_value() &&
        event.ticket == ticket) {
      states.push_back(state->state);
    }
  }
  return states;
}

inline size_t CountState(const std::vector<PlayerState>& states,
                         PlayerState wanted) {
  return static_cast<size_t>(std::ranges::count(states, wanted));
}

inline bool HasState(const std::vector<PlayerState>& states,
                     PlayerState wanted) {
  return CountState(states, wanted) != 0;
}

inline std::optional<size_t> IndexOf(const std::vector<PlayerState>& states,
                                     PlayerState wanted, size_t from = 0) {
  for (size_t i = from; i < states.size(); ++i) {
    if (states[i] == wanted) {
      return i;
    }
  }
  return std::nullopt;
}

inline bool TrackEnded(const std::vector<PlayerEvent>& events,
                       uint32_t track_id) {
  return std::ranges::any_of(events, [track_id](const PlayerEvent& event) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    return state != nullptr && state->state == PlayerState::kEndOfStream &&
           state->track_id == track_id;
  });
}

inline PlayerConfig ConfigFor(const PresentationFixture& fixture) {
  PlayerConfig config;
  config.streams = {fixture.video, fixture.audio};
  config.playback_rate = 0;
  config.allow_preroll = true;
  return config;
}

inline uint32_t VideoId(const PresentationFixture& fixture) {
  return fixture.video.info.track_id;
}

inline uint32_t AudioId(const PresentationFixture& fixture) {
  return fixture.audio.info.track_id;
}

}

#define LUX_PRESENTATION_FIXTURE(name)                               \
  LUX_PORT_REQUIRE(Capability::kPresentationFixture);                \
  LUX_PORT_REQUIRE_GRANTS();                                         \
  auto name##_result = Harness().LoadPresentationFixture();          \
  ASSERT_TRUE(name##_result.ok()) << name##_result.status();         \
  const PresentationFixture& name = *name##_result;                  \
  ASSERT_GT(name.video_samples.size(), name.video_preroll_samples);  \
  ASSERT_GT(name.audio_samples.size(), name.audio_preroll_samples);  \
  ASSERT_TRUE(name.steppable_clock || Has(Capability::kAsyncGrants)) \
      << "a presentation fixture without a steppable clock needs "   \
         "kAsyncGrants so waits can advance time"

#endif
