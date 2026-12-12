#include "penumbra/reference_player/media_clock.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>

#include "absl/numeric/int128.h"

namespace penumbra {
namespace {

constexpr int64_t kMaxAudioLeadUs = 40'000;
constexpr int64_t kMaxAudioLagUs = 60'000;
constexpr double kMaxCorrectionRate = 0.0025;
constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;

int64_t Clamp(absl::int128 value) {
  return static_cast<int64_t>(
      std::clamp(value, absl::int128{kMin}, absl::int128{kMax}));
}

int64_t SaturatingDifference(int64_t a, int64_t b) {
  if (b < 0 && a > std::numeric_limits<int64_t>::max() + b) {
    return std::numeric_limits<int64_t>::max();
  }
  if (b > 0 && a < std::numeric_limits<int64_t>::min() + b) {
    return std::numeric_limits<int64_t>::min();
  }
  return a - b;
}

uint64_t Elapsed(int64_t now, int64_t then) {
  return now > then ? static_cast<uint64_t>(now) - static_cast<uint64_t>(then)
                    : 0;
}

int64_t AddCorrection(int64_t position, int64_t correction) {
  return Clamp(absl::int128{position} + correction);
}

int64_t CorrectionLimit(uint64_t elapsed, double rate) {
  if (elapsed == 0) {
    return 0;
  }
  const long double limit =
      static_cast<long double>(elapsed) * rate * kMaxCorrectionRate;
  if (limit >= 0x1p63L) {
    return std::numeric_limits<int64_t>::max();
  }
  return static_cast<int64_t>(limit);
}

int64_t Advance(int64_t position, absl::int128 wall_delta_us, double rate) {
  if (wall_delta_us == 0) {
    return position;
  }
  if (rate == 1.0) {
    return Clamp(position + wall_delta_us);
  }
  const long double amount = static_cast<long double>(wall_delta_us) * rate;
  constexpr long double kMaximumUsefulAdvance = 0x1p64L;
  if (amount >= kMaximumUsefulAdvance) {
    return kMax;
  }
  if (amount <= -kMaximumUsefulAdvance) {
    return kMin;
  }
  const auto delta = amount >= -0x1p63L && amount < 0x1p63L
                         ? absl::int128{static_cast<int64_t>(amount)}
                         : absl::int128{amount};
  return Clamp(position + delta);
}

bool SameRate(double a, double b) {
  return std::fabs(a - b) <= 1e-6 * std::max(a, b);
}

}

struct MediaClock::State {
  [[nodiscard]] absl::int128 WallCompensationAt(int64_t monotonic_us) const;
  void Observe(int64_t media_us, int64_t observed_us, double rate);
  [[nodiscard]] double LatestRate() const;
  [[nodiscard]] int64_t AudiblePosition(absl::int128 read_us) const;
  [[nodiscard]] bool OutsideResyncBounds(int64_t current, int64_t audible,
                                         absl::int128 heard_at) const;
  [[nodiscard]] int64_t AdvanceAnchor(absl::int128 wall_elapsed_us,
                                      absl::int128 compensation) const;

  int64_t anchor_monotonic_us = 0;
  int64_t anchor_media_us = 0;
  int64_t last_media_us = 0;
  int64_t audio_media_us = 0;
  int64_t audio_observed_us = 0;
  double audio_rate = 0.0;
  int64_t prior_media_us = 0;
  int64_t prior_observed_us = 0;
  double prior_rate = 0.0;
  int64_t boundary_us = 0;
  int64_t latency_us = 0;
  int64_t offset_us = 0;
  int64_t slew_start_us = 0;
  int64_t slew_duration_us = 0;
  absl::int128 slew_from_us = 0;
  double playback_rate = 0.0;
  double resample_ratio = 1.0;
  bool audio_active = false;
  bool holding_for_audio = false;
  bool paused = true;
};

MediaClock::MediaClock() = default;

void MediaClock::State::Observe(int64_t media_us, int64_t observed_us,
                                double rate) {
  if (rate <= 0.0 || audio_rate <= 0.0) {
    prior_rate = 0.0;
  } else if (!SameRate(audio_rate, rate)) {
    prior_media_us = audio_media_us;
    prior_observed_us = audio_observed_us;
    prior_rate = audio_rate;
    boundary_us = observed_us;
  }
  audio_rate = rate;
  audio_media_us = media_us;
  audio_observed_us = observed_us;
}

double MediaClock::State::LatestRate() const {
  return audio_rate > 0.0 ? audio_rate : playback_rate * resample_ratio;
}

int64_t MediaClock::State::AudiblePosition(absl::int128 read_us) const {
  if (prior_rate > 0.0 && read_us < boundary_us) {
    return Advance(prior_media_us, read_us - prior_observed_us, prior_rate);
  }
  return Advance(audio_media_us, read_us - audio_observed_us, LatestRate());
}

bool MediaClock::State::OutsideResyncBounds(int64_t current, int64_t audible,
                                            absl::int128 heard_at) const {
  if (current < audible) {
    return current < AudiblePosition(heard_at - kMaxAudioLeadUs);
  }
  return current > audible &&
         current > AudiblePosition(heard_at + kMaxAudioLagUs);
}

int64_t MediaClock::State::AdvanceAnchor(absl::int128 wall_elapsed_us,
                                         absl::int128 compensation) const {
  const bool audible_rate = audio_active && !paused && playback_rate > 0.0 &&
                            audio_rate > 0.0 && prior_rate > 0.0;
  if (!audible_rate || wall_elapsed_us <= 0) {
    return Advance(anchor_media_us, wall_elapsed_us, LatestRate());
  }
  const absl::int128 switch_at = absl::int128{boundary_us} + compensation;
  const absl::int128 before_switch = std::clamp(
      switch_at - anchor_monotonic_us, absl::int128{0}, wall_elapsed_us);
  const int64_t at_prior_rate =
      Advance(anchor_media_us, before_switch, prior_rate);
  return Advance(at_prior_rate, wall_elapsed_us - before_switch, audio_rate);
}

absl::int128 MediaClock::State::WallCompensationAt(int64_t monotonic_us) const {
  const auto target = absl::int128{latency_us} + offset_us;
  if (slew_duration_us <= 0) {
    return target;
  }
  const uint64_t elapsed = Elapsed(monotonic_us, slew_start_us);
  const auto duration = static_cast<uint64_t>(slew_duration_us);
  if (elapsed >= duration) {
    return target;
  }
  const auto difference = target - slew_from_us;
  const auto distance =
      static_cast<absl::uint128>(difference < 0 ? -difference : difference);
  const auto step = static_cast<absl::int128>(distance * elapsed / duration);
  return slew_from_us + (difference < 0 ? -step : step);
}

MediaClock::State MediaClock::ReadState() const {
  State state;
  for (;;) {
    const uint64_t before = sequence_.load(std::memory_order_acquire);
    if ((before & 1U) != 0U) {
      continue;
    }
    state.anchor_monotonic_us =
        anchor_monotonic_us_.load(std::memory_order_relaxed);
    state.anchor_media_us = anchor_media_us_.load(std::memory_order_relaxed);
    state.last_media_us = last_media_us_.load(std::memory_order_relaxed);
    state.audio_media_us = audio_media_us_.load(std::memory_order_relaxed);
    state.audio_observed_us =
        audio_observed_us_.load(std::memory_order_relaxed);
    state.audio_rate = audio_rate_.load(std::memory_order_relaxed);
    state.prior_media_us = prior_media_us_.load(std::memory_order_relaxed);
    state.prior_observed_us =
        prior_observed_us_.load(std::memory_order_relaxed);
    state.prior_rate = prior_rate_.load(std::memory_order_relaxed);
    state.boundary_us = boundary_us_.load(std::memory_order_relaxed);
    state.latency_us = latency_us_.load(std::memory_order_relaxed);
    state.offset_us = offset_us_.load(std::memory_order_relaxed);
    state.slew_start_us = slew_start_us_.load(std::memory_order_relaxed);
    state.slew_duration_us = slew_duration_us_.load(std::memory_order_relaxed);
    state.slew_from_us =
        absl::MakeInt128(slew_from_high_.load(std::memory_order_relaxed),
                         slew_from_low_.load(std::memory_order_relaxed));
    state.playback_rate = playback_rate_.load(std::memory_order_relaxed);
    state.resample_ratio = resample_ratio_.load(std::memory_order_relaxed);
    state.audio_active = audio_active_.load(std::memory_order_relaxed);
    state.holding_for_audio =
        holding_for_audio_.load(std::memory_order_relaxed);
    state.paused = paused_.load(std::memory_order_relaxed);
    if (before == sequence_.load(std::memory_order_acquire)) {
      return state;
    }
  }
}

void MediaClock::WriteState(const State& state) {
  sequence_.fetch_add(1, std::memory_order_acq_rel);
  anchor_monotonic_us_.store(state.anchor_monotonic_us,
                             std::memory_order_relaxed);
  anchor_media_us_.store(state.anchor_media_us, std::memory_order_relaxed);
  last_media_us_.store(std::max(last_media_us_.load(std::memory_order_relaxed),
                                state.last_media_us),
                       std::memory_order_relaxed);
  audio_media_us_.store(state.audio_media_us, std::memory_order_relaxed);
  audio_observed_us_.store(state.audio_observed_us, std::memory_order_relaxed);
  audio_rate_.store(state.audio_rate, std::memory_order_relaxed);
  prior_media_us_.store(state.prior_media_us, std::memory_order_relaxed);
  prior_observed_us_.store(state.prior_observed_us, std::memory_order_relaxed);
  prior_rate_.store(state.prior_rate, std::memory_order_relaxed);
  boundary_us_.store(state.boundary_us, std::memory_order_relaxed);
  latency_us_.store(state.latency_us, std::memory_order_relaxed);
  offset_us_.store(state.offset_us, std::memory_order_relaxed);
  slew_start_us_.store(state.slew_start_us, std::memory_order_relaxed);
  slew_duration_us_.store(state.slew_duration_us, std::memory_order_relaxed);
  slew_from_high_.store(absl::Int128High64(state.slew_from_us),
                        std::memory_order_relaxed);
  slew_from_low_.store(absl::Int128Low64(state.slew_from_us),
                       std::memory_order_relaxed);
  playback_rate_.store(state.playback_rate, std::memory_order_relaxed);
  resample_ratio_.store(state.resample_ratio, std::memory_order_relaxed);
  audio_active_.store(state.audio_active, std::memory_order_relaxed);
  holding_for_audio_.store(state.holding_for_audio, std::memory_order_relaxed);
  paused_.store(state.paused, std::memory_order_relaxed);
  sequence_.fetch_add(1, std::memory_order_release);
}

void MediaClock::Reanchor(State& state, int64_t monotonic_us,
                          int64_t media_us) const {
  const int64_t current = Now(monotonic_us).InMicroseconds();
  if (state.audio_active && monotonic_us >= state.audio_observed_us) {
    if (!state.paused) {
      state.audio_media_us = Advance(
          state.audio_media_us, Elapsed(monotonic_us, state.audio_observed_us),
          state.LatestRate());
    }
    state.audio_observed_us = monotonic_us;
  }
  state.anchor_monotonic_us = monotonic_us;
  state.anchor_media_us = std::max(current, media_us);
  state.last_media_us = state.anchor_media_us;
}

void MediaClock::Reset(MediaTime position, int64_t monotonic_us) {
  const int64_t media_us = position.is_finite() ? position.InMicroseconds() : 0;
  State state = ReadState();
  state.anchor_monotonic_us = monotonic_us;
  state.anchor_media_us = media_us;
  state.last_media_us = media_us;
  state.audio_media_us = media_us;
  state.audio_observed_us = monotonic_us;
  state.audio_rate = 0.0;
  state.prior_rate = 0.0;
  state.latency_us = 0;
  state.offset_us = 0;
  state.slew_start_us = 0;
  state.slew_duration_us = 0;
  state.slew_from_us = 0;
  state.audio_active = false;
  state.holding_for_audio = false;
  state.paused = true;
  WriteState(state);
  last_media_us_.store(media_us, std::memory_order_relaxed);
}

void MediaClock::SetRate(double rate, int64_t monotonic_us) {
  if (!std::isfinite(rate) || rate < 0.0) {
    return;
  }
  State state = ReadState();
  Reanchor(state, monotonic_us, Now(monotonic_us).InMicroseconds());
  state.playback_rate = rate;
  WriteState(state);
}

void MediaClock::SetResampleRatio(double ratio, int64_t monotonic_us) {
  if (!std::isfinite(ratio) || ratio <= 0.0) {
    return;
  }
  State state = ReadState();
  Reanchor(state, monotonic_us, Now(monotonic_us).InMicroseconds());
  state.resample_ratio = ratio;
  WriteState(state);
}

void MediaClock::SetPaused(bool paused, int64_t monotonic_us) {
  State state = ReadState();
  Reanchor(state, monotonic_us, Now(monotonic_us).InMicroseconds());
  state.paused = paused;
  WriteState(state);
}

void MediaClock::SetAudioActive(bool active, int64_t monotonic_us) {
  State state = ReadState();
  Reanchor(state, monotonic_us, Now(monotonic_us).InMicroseconds());
  state.audio_active = active;
  state.audio_rate = 0.0;
  state.prior_rate = 0.0;
  if (!active) {
    state.holding_for_audio = false;
    state.slew_start_us = 0;
    state.slew_duration_us = 0;
  }
  WriteState(state);
}

bool MediaClock::UpdateAudio(const AudioClockUpdate& update,
                             int64_t monotonic_us, double media_rate) {
  if (!update.media_time.is_finite()) {
    return false;
  }
  State state = ReadState();
  if (update.observed_at_us < state.audio_observed_us) {
    return false;
  }
  const int64_t latency = update.output_latency.is_finite()
                              ? update.output_latency.InMicroseconds()
                              : state.latency_us;
  const int64_t offset = update.audio_offset.is_finite()
                             ? update.audio_offset.InMicroseconds()
                             : state.offset_us;
  state.Observe(
      update.media_time.InMicroseconds(), update.observed_at_us,
      std::isfinite(media_rate) && media_rate > 0.0 ? media_rate : 0.0);
  const int64_t reference_us =
      state.paused ? update.observed_at_us
                   : std::max(monotonic_us, update.observed_at_us);
  const bool has_slew = state.slew_duration_us > 0;
  const auto duration = static_cast<uint64_t>(state.slew_duration_us);
  const bool slewing =
      has_slew && Elapsed(monotonic_us, state.slew_start_us) < duration;
  const bool stale_slew_update =
      has_slew &&
      Elapsed(update.observed_at_us, state.slew_start_us) < duration;
  const auto compensation = (slewing || stale_slew_update)
                                ? state.WallCompensationAt(monotonic_us)
                                : absl::int128{latency} + offset;
  const absl::int128 heard_at = absl::int128{reference_us} - compensation;
  const int64_t raw = state.AudiblePosition(heard_at);
  const int64_t current = Now(monotonic_us).InMicroseconds();
  const uint64_t elapsed = Elapsed(monotonic_us, state.anchor_monotonic_us);
  const int64_t difference = SaturatingDifference(raw, current);
  if (!slewing && !stale_slew_update && has_slew) {
    state.anchor_media_us = current;
    state.anchor_monotonic_us = monotonic_us;
    state.slew_start_us = 0;
    state.slew_duration_us = 0;
  }
  bool jumped = false;
  if (state.holding_for_audio && difference < 0) {
    state.anchor_media_us = current;
    state.anchor_monotonic_us = monotonic_us;
  } else if (!state.paused && state.playback_rate > 0.0 && !slewing &&
             state.OutsideResyncBounds(current, raw, heard_at)) {
    jumped = true;
    if (difference > 0) {
      state.anchor_media_us = raw;
      state.holding_for_audio = false;
    } else {
      state.anchor_media_us = current;
      state.holding_for_audio = true;
    }
    state.anchor_monotonic_us = monotonic_us;
  } else if (!state.paused && state.playback_rate > 0.0) {
    state.holding_for_audio = false;
    const int64_t correction_limit =
        CorrectionLimit(elapsed, state.playback_rate);
    const int64_t correction =
        std::clamp(difference, -correction_limit, correction_limit);
    state.anchor_media_us = AddCorrection(current, correction);
    state.anchor_monotonic_us = monotonic_us;
  }
  if (!slewing && !stale_slew_update) {
    state.latency_us = latency;
    state.offset_us = offset;
  }
  state.audio_active = true;
  state.last_media_us = std::max(state.last_media_us, current);
  WriteState(state);
  return jumped;
}

void MediaClock::SlewAudioLatency(TimeDelta latency, TimeDelta audio_offset,
                                  int64_t monotonic_us, TimeDelta duration) {
  if (!latency.is_finite() || !audio_offset.is_finite() ||
      !duration.is_finite() || duration <= TimeDelta::Zero()) {
    return;
  }
  State state = ReadState();
  const int64_t now_us = Now(monotonic_us).InMicroseconds();
  const auto compensation = state.WallCompensationAt(monotonic_us);
  if (state.audio_active && !state.paused &&
      monotonic_us >= state.audio_observed_us) {
    const absl::int128 heard_at = absl::int128{monotonic_us} - compensation;
    if (now_us > state.AudiblePosition(heard_at + kMaxAudioLagUs)) {
      state.holding_for_audio = true;
    }
  }
  state.slew_start_us = monotonic_us;
  state.slew_duration_us = duration.InMicroseconds();
  state.slew_from_us = compensation;
  state.latency_us = latency.InMicroseconds();
  state.offset_us = audio_offset.InMicroseconds();
  state.anchor_monotonic_us = monotonic_us;
  state.anchor_media_us = now_us;
  WriteState(state);
}

MediaTime MediaClock::Now(int64_t monotonic_us) const {
  const State state = ReadState();
  const uint64_t elapsed =
      state.paused ? 0 : Elapsed(monotonic_us, state.anchor_monotonic_us);
  auto clock_elapsed = absl::int128{elapsed};
  const auto compensation = state.WallCompensationAt(monotonic_us);
  if (state.audio_active && !state.paused && state.playback_rate > 0.0 &&
      state.slew_duration_us > 0) {
    clock_elapsed +=
        state.WallCompensationAt(state.anchor_monotonic_us) - compensation;
  }
  const int64_t clock_us = state.AdvanceAnchor(clock_elapsed, compensation);
  int64_t result = clock_us;
  if (state.audio_active && !state.paused &&
      monotonic_us < state.audio_observed_us && state.holding_for_audio) {
    result = state.anchor_media_us;
  } else if (state.audio_active && !state.paused &&
             monotonic_us >= state.audio_observed_us) {
    const int64_t audible =
        state.AudiblePosition(absl::int128{monotonic_us} - compensation);
    if (state.holding_for_audio) {
      result = std::min(clock_us, std::max(state.anchor_media_us, audible));
    } else {
      const int64_t difference = SaturatingDifference(audible, clock_us);
      const int64_t correction_limit =
          CorrectionLimit(elapsed, state.playback_rate);
      result = AddCorrection(clock_us, std::clamp(difference, -correction_limit,
                                                  correction_limit));
    }
  }
  result = std::max(result, state.last_media_us);
  int64_t previous = last_media_us_.load(std::memory_order_relaxed);
  while (result > previous &&
         !last_media_us_.compare_exchange_weak(previous, result,
                                               std::memory_order_relaxed)) {
  }
  return MediaTime::FromMicroseconds(std::max(result, previous));
}

double MediaClock::Rate() const {
  const State state = ReadState();
  return state.playback_rate * state.resample_ratio;
}

}
