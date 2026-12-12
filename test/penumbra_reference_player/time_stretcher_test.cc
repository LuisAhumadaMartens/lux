#include "penumbra/reference_player/time_stretcher.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

constexpr int32_t kSampleRate = 48000;
constexpr double kPi = std::numbers::pi;
constexpr size_t kSettledBlocks = 12;

std::vector<float> Tone(size_t frames, size_t channels, double frequency,
                        size_t first_frame = 0) {
  std::vector<float> samples(frames * channels);
  for (size_t frame = 0; frame < frames; ++frame) {
    const auto value = static_cast<float>(
        0.5 * std::sin(2.0 * kPi * frequency *
                       static_cast<double>(first_frame + frame) /
                       static_cast<double>(kSampleRate)));
    for (size_t channel = 0; channel < channels; ++channel) {
      samples[(frame * channels) + channel] = value;
    }
  }
  return samples;
}

double EstimateFrequency(const std::vector<float>& samples, size_t channels,
                         size_t skip_frames, size_t trim_frames) {
  const size_t frames = samples.size() / channels;
  size_t crossings = 0;
  size_t first = 0;
  size_t last = 0;
  for (size_t frame = skip_frames + 1; frame + trim_frames < frames; ++frame) {
    const float before = samples[(frame - 1) * channels];
    const float after = samples[frame * channels];
    if (before < 0.0F && after >= 0.0F) {
      if (crossings == 0) {
        first = frame;
      }
      last = frame;
      ++crossings;
    }
  }
  if (crossings < 2) {
    return 0.0;
  }
  return static_cast<double>(crossings - 1) * kSampleRate /
         static_cast<double>(last - first);
}

struct Stretched {
  std::vector<float> samples;
  std::vector<StretchedBlock> blocks;
};

Stretched StretchChunks(double rate, size_t chunk_frames, size_t total_frames,
                        size_t channels = 2, double frequency = 1000.0,
                        bool finish = true) {
  TimeStretcher stretcher(kSampleRate, static_cast<int32_t>(channels));
  stretcher.SetRate(rate);
  const std::vector<float> input = Tone(total_frames, channels, frequency);
  Stretched run;
  for (size_t frame = 0; frame < total_frames; frame += chunk_frames) {
    const size_t count = std::min(chunk_frames, total_frames - frame);
    stretcher.Push(
        std::span<const float>(input).subspan(frame * channels,
                                              count * channels),
        MediaTime::FromMicroseconds(static_cast<int64_t>(
            std::llround(static_cast<double>(frame) * 1e6 / kSampleRate))));
    StretchedBlock block = stretcher.Pull();
    run.samples.insert(run.samples.end(), block.samples.begin(),
                       block.samples.end());
    run.blocks.push_back(std::move(block));
  }
  if (finish) {
    StretchedBlock block = stretcher.Finish(StretchFinish::kZeroPad);
    run.samples.insert(run.samples.end(), block.samples.begin(),
                       block.samples.end());
    run.blocks.push_back(std::move(block));
  }
  return run;
}

TEST(TimeStretcherTest, OutputDurationFollowsTheRateAcrossSmallBuffers) {
  for (const double rate : {0.25, 0.5, 0.75, 1.25, 1.5, 2.0, 4.0}) {
    const Stretched run = StretchChunks(rate, 1024, 96000);
    const int32_t overlap = TimeStretcher(kSampleRate, 1).WindowFrames() / 2;
    const double expected =
        (96000.0 + (std::max(rate - 1.0, 0.0) * overlap)) / rate;
    EXPECT_NEAR(static_cast<double>(run.samples.size()) / 2.0, expected, 2.0)
        << rate;
  }
}

TEST(TimeStretcherTest, ShortFastClipDoesNotEmitAFullHopBeforeDrain) {
  const Stretched run = StretchChunks(4.0, 1024, 1024, 1);
  ASSERT_EQ(run.blocks.size(), 2U);
  EXPECT_TRUE(run.blocks.front().samples.empty());
  EXPECT_EQ(run.samples.size(), 256U);
}

TEST(TimeStretcherTest, WideRateChangesKeepContentSpansAdjacent) {
  TimeStretcher stretcher(kSampleRate, 1);
  MediaTime expected = MediaTime::Zero();
  size_t frames = 0;
  for (const double rate : {0.5, 2.0, 0.5}) {
    stretcher.SetRate(rate);
    stretcher.Push(
        Tone(4800, 1, 440.0, frames),
        MediaTime::FromMilliseconds(static_cast<int64_t>(frames / 48)));
    frames += 4800;
    const StretchedBlock block = stretcher.Pull();
    ASSERT_FALSE(block.samples.empty());
    EXPECT_EQ(block.content_start, expected);
    expected = block.content_start + block.content_duration;
  }
}

TEST(TimeStretcherTest, PreservesPitchWhenBuffersAreSmallerThanTheWindow) {
  for (const double rate : {0.5, 1.5, 2.0}) {
    for (const size_t chunk : {size_t{1024}, size_t{512}}) {
      const Stretched run = StretchChunks(rate, chunk, 96000);
      EXPECT_NEAR(EstimateFrequency(run.samples, 2, 2000, 2000), 1000.0, 15.0)
          << rate << " " << chunk;
    }
  }
}

TEST(TimeStretcherTest, OutputDoesNotDependOnHowTheInputWasChunked) {
  const Stretched small = StretchChunks(0.5, 256, 24000);
  const Stretched medium = StretchChunks(0.5, 1024, 24000);
  const Stretched whole = StretchChunks(0.5, 24000, 24000);
  EXPECT_EQ(small.samples, whole.samples);
  EXPECT_EQ(medium.samples, whole.samples);
}

TEST(TimeStretcherTest, HoldsBackNoMoreThanOneLookaheadOfInput) {
  for (const double rate : {0.5, 2.0}) {
    TimeStretcher stretcher(kSampleRate, 1);
    stretcher.SetRate(rate);
    const std::vector<float> input = Tone(48000, 1, 440.0);
    stretcher.Push(input, MediaTime::Zero());
    const StretchedBlock block = stretcher.Pull();
    const int64_t lookahead =
        (int64_t{2} * (stretcher.WindowFrames() + stretcher.SearchFrames()));
    EXPECT_GE(static_cast<double>(block.samples.size()) * rate,
              48000.0 - static_cast<double>(lookahead))
        << rate;
  }
}

TEST(TimeStretcherTest, BlocksCoverContiguousContentTime) {
  for (const double rate : {0.5, 2.0}) {
    const Stretched run = StretchChunks(rate, 1024, 48000, 2, 1000.0, false);
    ASSERT_GT(run.blocks.size(), 10U);
    EXPECT_EQ(run.blocks.front().content_start, MediaTime::Zero()) << rate;
    MediaTime expected = MediaTime::Unknown();
    int64_t total = 0;
    size_t steady_frames = 0;
    size_t empty = 0;
    size_t index = 0;
    for (const StretchedBlock& block : run.blocks) {
      ++index;
      if (block.samples.empty()) {
        ++empty;
        continue;
      }
      ASSERT_TRUE(block.content_start.is_finite());
      if (expected.is_finite()) {
        EXPECT_NEAR(static_cast<double>(
                        (block.content_start - expected).InMicroseconds()),
                    0.0, 2.0)
            << rate;
      }
      expected = block.content_start + block.content_duration;
      if (index > kSettledBlocks) {
        total += block.content_duration.InMicroseconds();
        steady_frames += block.samples.size() / 2U;
      }
    }
    EXPECT_LE(empty, 2U) << rate;
    const double per_frame =
        static_cast<double>(total) / static_cast<double>(steady_frames);
    EXPECT_NEAR(per_frame, rate * 1e6 / kSampleRate, 0.05) << rate;
  }
}

TEST(TimeStretcherTest, ContentTimeLocatesAFeatureAtItsSourceTime) {
  for (const double rate : {0.25, 0.5, 1.5, 2.0, 4.0}) {
    TimeStretcher stretcher(kSampleRate, 1);
    stretcher.SetRate(rate);
    std::vector<float> input(static_cast<size_t>(kSampleRate) * 4U, 0.0F);
    for (size_t frame = 96000; frame < 96000 + 4800; ++frame) {
      input[frame] =
          0.5F *
          static_cast<float>(std::sin(
              2.0 * kPi * 1000.0 * static_cast<double>(frame) / kSampleRate));
    }
    double weighted_time_us = 0.0;
    double weight = 0.0;
    for (size_t frame = 0; frame < input.size(); frame += 1024) {
      const size_t count = std::min<size_t>(1024, input.size() - frame);
      stretcher.Push(
          std::span<const float>(input).subspan(frame, count),
          MediaTime::FromMicroseconds(static_cast<int64_t>(
              std::llround(static_cast<double>(frame) * 1e6 / kSampleRate))));
      const StretchedBlock block = stretcher.Pull();
      if (block.samples.empty()) {
        continue;
      }
      const double per_frame =
          static_cast<double>(block.content_duration.InMicroseconds()) /
          static_cast<double>(block.samples.size());
      for (size_t index = 0; index < block.samples.size(); ++index) {
        const double sample = block.samples[index];
        const double energy = sample * sample;
        weighted_time_us +=
            energy *
            (static_cast<double>(block.content_start.InMicroseconds()) +
             (static_cast<double>(index) + 0.5) * per_frame);
        weight += energy;
      }
    }
    ASSERT_GT(weight, 0.0) << rate;
    EXPECT_NEAR(weighted_time_us / weight / 1e6, 2.05, 0.01) << rate;
  }
}

TEST(TimeStretcherTest, FinishedStreamEndsAtTheInputEndWithinTheCrossfadeLag) {
  for (const double rate : {0.25, 0.5, 1.5, 2.0, 4.0}) {
    const Stretched run = StretchChunks(rate, 1024, 48000, 1);
    int64_t covered = 0;
    for (const StretchedBlock& block : run.blocks) {
      covered += block.content_duration.InMicroseconds();
    }
    const double lag_us = std::max(0.0, rate - 1.0) *
                          (TimeStretcher(kSampleRate, 1).WindowFrames() / 2.0) *
                          1e6 / kSampleRate;
    EXPECT_LE(static_cast<double>(covered), 1e6 + 100.0) << rate;
    EXPECT_GE(static_cast<double>(covered), 1e6 - lag_us - 100.0) << rate;
  }
}

MediaTime FrameTime(int64_t frame) {
  return MediaTime::FromMicroseconds(static_cast<int64_t>(
      std::llround(static_cast<double>(frame) * 1e6 / kSampleRate)));
}

TEST(TimeStretcherTest, QuarterSpeedPreservesLowFrequencyPitch) {
  const Stretched run = StretchChunks(0.25, 1024, 96000, 1, 100.0);
  EXPECT_NEAR(EstimateFrequency(run.samples, 1, 4800, 4800), 100.0, 5.0);
}

TEST(TimeStretcherTest, HalfSpeedKeepsToneOnsetsCloseToTheirSourceTime) {
  constexpr double rate = 0.5;
  constexpr int64_t kChunkFrames = 1024;
  constexpr int64_t kToneFrames = 4800;
  constexpr double kOnsetToleranceWallUs = 8'000.0;
  const auto tone = Tone(kToneFrames, 1, 1000.0);
  for (const int64_t phase : {0, 60, 120, 180}) {
    const int64_t onset = kSampleRate + phase;
    TimeStretcher stretcher(kSampleRate, 1);
    stretcher.SetRate(rate);
    std::vector<float> input(static_cast<size_t>(onset + kToneFrames), 0.0F);
    std::ranges::copy(tone, input.begin() + onset);
    std::optional<MediaTime> audible_onset;
    for (int64_t frame = 0; frame < std::ssize(input); frame += kChunkFrames) {
      const auto count = std::min(kChunkFrames, std::ssize(input) - frame);
      stretcher.Push(
          std::span<const float>(input).subspan(static_cast<size_t>(frame),
                                                static_cast<size_t>(count)),
          FrameTime(frame));
      const StretchedBlock block = stretcher.Pull();
      const auto audible = std::ranges::find_if(
          block.samples, [](float sample) { return std::abs(sample) >= 0.2F; });
      if (audible != block.samples.end()) {
        const auto offset =
            static_cast<double>(audible - block.samples.begin()) /
            static_cast<double>(block.samples.size());
        const auto media_us =
            std::llround(offset * static_cast<double>(
                                      block.content_duration.InMicroseconds()));
        audible_onset =
            block.content_start + TimeDelta::FromMicroseconds(media_us);
        break;
      }
    }
    ASSERT_TRUE(audible_onset.has_value()) << onset;
    EXPECT_NEAR(static_cast<double>(
                    (*audible_onset - FrameTime(onset)).InMicroseconds()) /
                    rate,
                0.0, kOnsetToleranceWallUs)
        << phase;
  }
}

TEST(TimeStretcherTest, FastStreamPulledOnceThenFinishedCoversTheWholeSource) {
  for (const double rate : {1.5, 2.0, 4.0}) {
    TimeStretcher stretcher(kSampleRate, 1);
    stretcher.SetRate(rate);
    stretcher.Push(Tone(1920, 1, 440.0), MediaTime::Zero());
    const StretchedBlock pulled = stretcher.Pull();
    const StretchedBlock finished = stretcher.Finish(StretchFinish::kZeroPad);
    ASSERT_FALSE(pulled.samples.empty()) << rate;
    EXPECT_EQ(pulled.content_start, MediaTime::Zero()) << rate;
    const MediaTime end =
        finished.samples.empty()
            ? pulled.content_start + pulled.content_duration
            : finished.content_start + finished.content_duration;
    EXPECT_EQ(end, MediaTime::FromMilliseconds(40)) << rate;
    if (!finished.samples.empty()) {
      EXPECT_EQ(finished.content_start,
                pulled.content_start + pulled.content_duration)
          << rate;
    }
  }
}

TEST(TimeStretcherTest, LeavingStretchingContinuesAtTheEndOfTheStretchedSpan) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(4.0);
  stretcher.Push(Tone(1920, 1, 440.0), MediaTime::Zero());
  const StretchedBlock pulled = stretcher.Pull();
  ASSERT_FALSE(pulled.samples.empty());
  EXPECT_EQ(pulled.content_start + pulled.content_duration,
            MediaTime::FromMilliseconds(40));
  stretcher.SetRate(1.0);
  stretcher.Push(Tone(960, 1, 440.0, 1920), MediaTime::FromMilliseconds(40));
  const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
  ASSERT_FALSE(raw.samples.empty());
  EXPECT_EQ(raw.content_start, MediaTime::FromMilliseconds(40));
  EXPECT_EQ(raw.content_start + raw.content_duration,
            MediaTime::FromMilliseconds(60));
}

TEST(TimeStretcherTest,
     LeavingStretchingKeepsSamplesThatArrivedAfterTheLastStep) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(4.0);
  stretcher.Push(std::vector<float>(3120, 0.0F), MediaTime::Zero());
  const StretchedBlock pulled = stretcher.Pull();
  ASSERT_FALSE(pulled.samples.empty());
  stretcher.SetRate(1.0);
  const std::vector<float> fresh(100, 0.5F);
  stretcher.Push(fresh, FrameTime(3120));
  const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
  ASSERT_GE(raw.samples.size(), fresh.size());
  EXPECT_EQ(std::vector<float>(raw.samples.end() - 100, raw.samples.end()),
            fresh);
  EXPECT_EQ(raw.content_start, pulled.content_start + pulled.content_duration);
  EXPECT_EQ(raw.content_start + raw.content_duration, FrameTime(3220));
  EXPECT_FALSE(stretcher.Active());
}

TEST(TimeStretcherTest, UnityHandOverNeverLeavesOrOverlapsTheSourceTimeline) {
  uint32_t seed = 12345;
  const auto next = [&seed](uint32_t bound) {
    seed = (seed * 1664525U) + 1013904223U;
    return (seed >> 8U) % bound;
  };
  for (const double rate : {0.25, 0.5, 1.5, 2.0, 3.0, 4.0}) {
    for (int trial = 0; trial < 12; ++trial) {
      TimeStretcher stretcher(kSampleRate, 1);
      stretcher.SetRate(rate);
      int64_t frame = 0;
      MediaTime expected = MediaTime::Unknown();
      const auto check = [&expected, rate](const StretchedBlock& block) {
        if (block.samples.empty()) {
          return;
        }
        ASSERT_TRUE(block.content_start.is_finite()) << rate;
        if (expected.is_finite()) {
          EXPECT_NEAR(static_cast<double>(
                          (block.content_start - expected).InMicroseconds()),
                      0.0, 2.0)
              << rate;
        }
        EXPECT_GT(block.content_duration, TimeDelta::Zero()) << rate;
        expected = block.content_start + block.content_duration;
      };
      const int pushes = 3 + static_cast<int>(next(40));
      for (int push = 0; push < pushes; ++push) {
        const auto count = size_t{1} + next(3000);
        stretcher.Push(Tone(count, 1, 300.0, static_cast<size_t>(frame)),
                       FrameTime(frame));
        frame += static_cast<int64_t>(count);
        check(stretcher.Pull());
      }
      stretcher.SetRate(1.0);
      const auto tail = size_t{1} + next(2000);
      stretcher.Push(Tone(tail, 1, 300.0, static_cast<size_t>(frame)),
                     FrameTime(frame));
      frame += static_cast<int64_t>(tail);
      const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
      check(raw);
      if (!raw.samples.empty()) {
        const MediaTime end = raw.content_start + raw.content_duration;
        EXPECT_GE(end, FrameTime(frame) - TimeDelta::FromMicroseconds(2))
            << rate;
        EXPECT_LE(end, FrameTime(frame) + TimeDelta::FromMicroseconds(2))
            << rate;
      }
      EXPECT_FALSE(stretcher.Active());
    }
  }
}

TEST(TimeStretcherTest, ExactBoundaryEndOfStreamDrainsTheHeldAudio) {
  const std::vector<float> silence(3840, 0.0F);
  TimeStretcher pulled_first(kSampleRate, 1);
  pulled_first.SetRate(4.0);
  pulled_first.Push(silence, MediaTime::Zero());
  const StretchedBlock pulled = pulled_first.Pull();
  ASSERT_EQ(pulled.samples.size(), 960U);
  EXPECT_LT(pulled.content_start + pulled.content_duration, FrameTime(3840));
  const StretchedBlock drained = pulled_first.Finish(StretchFinish::kZeroPad);
  EXPECT_FALSE(drained.samples.empty());
  EXPECT_EQ(drained.content_start,
            pulled.content_start + pulled.content_duration);
  EXPECT_EQ(drained.content_start + drained.content_duration, FrameTime(3840));
  EXPECT_FALSE(pulled_first.Active());

  TimeStretcher finished_only(kSampleRate, 1);
  finished_only.SetRate(4.0);
  finished_only.Push(silence, MediaTime::Zero());
  const StretchedBlock all = finished_only.Finish(StretchFinish::kZeroPad);
  EXPECT_FALSE(all.samples.empty());
  EXPECT_EQ(all.content_start, MediaTime::Zero());
  EXPECT_EQ(all.content_start + all.content_duration, FrameTime(3840));
}

TEST(TimeStretcherTest, MixedRatePullNeverCoversMoreThanTheInput) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(0.25);
  stretcher.Push(std::vector<float>(1560, 0.0F), MediaTime::Zero());
  const StretchedBlock slow = stretcher.Pull();
  ASSERT_FALSE(slow.samples.empty());
  EXPECT_LE(slow.content_start + slow.content_duration, FrameTime(1560));
  stretcher.SetRate(4.0);
  stretcher.Push(std::vector<float>(840, 0.0F), FrameTime(1560));
  const StretchedBlock fast = stretcher.Pull();
  if (!fast.samples.empty()) {
    EXPECT_LE(fast.content_start + fast.content_duration, FrameTime(2400));
  }
  const StretchedBlock rest = stretcher.Finish(StretchFinish::kZeroPad);
  EXPECT_EQ(rest.content_start + rest.content_duration, FrameTime(2400));
}

TEST(TimeStretcherTest, NoBlockEverCoversMediaThatHasNotBeenPushed) {
  uint32_t seed = 4242;
  const auto next = [&seed](uint32_t bound) {
    seed = (seed * 1664525U) + 1013904223U;
    return (seed >> 8U) % bound;
  };
  constexpr std::array<double, 7> kRates = {0.25, 0.5, 1.0, 1.5, 2.0, 3.0, 4.0};
  for (int trial = 0; trial < 60; ++trial) {
    TimeStretcher stretcher(kSampleRate, 1);
    int64_t frame = 0;
    MediaTime expected = MediaTime::Zero();
    const auto check = [&](const StretchedBlock& block) {
      if (block.samples.empty()) {
        return;
      }
      EXPECT_NEAR(static_cast<double>(
                      (block.content_start - expected).InMicroseconds()),
                  0.0, 2.0);
      expected = block.content_start + block.content_duration;
      EXPECT_LE(expected, FrameTime(frame) + TimeDelta::FromMicroseconds(1));
    };
    const int pushes = 3 + static_cast<int>(next(30));
    for (int push = 0; push < pushes; ++push) {
      stretcher.SetRate(kRates.at(next(kRates.size())));
      const auto count = size_t{1} + next(3000);
      stretcher.Push(Tone(count, 1, 300.0, static_cast<size_t>(frame)),
                     FrameTime(frame));
      frame += static_cast<int64_t>(count);
      check(stretcher.Pull());
    }
    check(stretcher.Finish(trial % 2 == 0 ? StretchFinish::kZeroPad
                                          : StretchFinish::kContinueRaw));
    EXPECT_NEAR(static_cast<double>(expected.InMicroseconds()),
                static_cast<double>(FrameTime(frame).InMicroseconds()), 2.0);
  }
}

TEST(TimeStretcherTest, ShortReturnToUnityEndsWhereTheNextRawBlockStarts) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(4.0);
  stretcher.Push(std::vector<float>(1920, 0.0F), MediaTime::Zero());
  const StretchedBlock pulled = stretcher.Pull();
  ASSERT_FALSE(pulled.samples.empty());
  stretcher.SetRate(1.0);
  stretcher.Push(std::vector<float>(100, 0.0F), FrameTime(1920));
  const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
  EXPECT_EQ(raw.samples.size(), 100U);
  EXPECT_EQ(raw.content_start, pulled.content_start + pulled.content_duration);
  EXPECT_EQ(raw.content_start, FrameTime(1920));
  EXPECT_EQ(raw.content_start + raw.content_duration, FrameTime(2020));
}

TEST(TimeStretcherTest, ReturnToUnityKeepsEveryFreshSample) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(4.0);
  std::vector<float> first(1920, 0.0F);
  std::fill(first.begin() + 480, first.begin() + 960, 1.0F);
  stretcher.Push(first, MediaTime::Zero());
  ASSERT_FALSE(stretcher.Pull().samples.empty());
  stretcher.SetRate(1.0);
  std::vector<float> fresh(960, 1.0F);
  std::fill(fresh.begin(), fresh.begin() + 240, -1.0F);
  stretcher.Push(fresh, FrameTime(1920));
  const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
  ASSERT_EQ(raw.samples.size(), fresh.size());
  const auto ramp = static_cast<size_t>(kSampleRate / 1000);
  EXPECT_TRUE(std::equal(raw.samples.begin() + ramp, raw.samples.end(),
                         fresh.begin() + ramp));
  EXPECT_LT(raw.samples[ramp], 0.0F);
  EXPECT_EQ(std::count(raw.samples.begin(), raw.samples.end(), -1.0F),
            240 - static_cast<std::ptrdiff_t>(ramp));
  EXPECT_EQ(raw.content_start + raw.content_duration, FrameTime(2880));
}

TEST(TimeStretcherTest, ReturnToUnityEmitsAsManyFramesAsItReportsMediaTime) {
  for (const double rate : {0.25, 0.5, 1.5, 2.0, 4.0}) {
    TimeStretcher stretcher(kSampleRate, 1);
    stretcher.SetRate(rate);
    int64_t frame = 0;
    for (int push = 0; push < 6; ++push) {
      stretcher.Push(Tone(1500, 1, 300.0, static_cast<size_t>(frame)),
                     FrameTime(frame));
      frame += 1500;
      static_cast<void>(stretcher.Pull());
    }
    stretcher.SetRate(1.0);
    stretcher.Push(Tone(777, 1, 300.0, static_cast<size_t>(frame)),
                   FrameTime(frame));
    frame += 777;
    const StretchedBlock raw = stretcher.Finish(StretchFinish::kContinueRaw);
    ASSERT_FALSE(raw.samples.empty()) << rate;
    EXPECT_NEAR(static_cast<double>(raw.samples.size()),
                static_cast<double>(raw.content_duration.InMicroseconds()) *
                    kSampleRate / 1e6,
                1.0)
        << rate;
    EXPECT_EQ(raw.content_start + raw.content_duration, FrameTime(frame))
        << rate;
  }
}

TEST(TimeStretcherTest, EndOfStreamCoversExactlyTheSourceAfterAnyChunking) {
  uint32_t seed = 777;
  const auto next = [&seed](uint32_t bound) {
    seed = (seed * 1664525U) + 1013904223U;
    return (seed >> 8U) % bound;
  };
  for (const double rate : {0.25, 0.5, 0.95, 1.05, 1.5, 2.0, 4.0}) {
    for (int trial = 0; trial < 10; ++trial) {
      TimeStretcher stretcher(kSampleRate, 2);
      int64_t frame = 0;
      MediaTime first = MediaTime::Unknown();
      MediaTime last = MediaTime::Unknown();
      MediaTime expected = MediaTime::Unknown();
      const auto record = [&](const StretchedBlock& block) {
        if (block.samples.empty()) {
          return;
        }
        if (first.is_unknown()) {
          first = block.content_start;
        }
        if (expected.is_finite()) {
          EXPECT_NEAR(static_cast<double>(
                          (block.content_start - expected).InMicroseconds()),
                      0.0, 2.0)
              << rate;
        }
        expected = block.content_start + block.content_duration;
        last = expected;
      };
      const int pushes = 2 + static_cast<int>(next(30));
      for (int push = 0; push < pushes; ++push) {
        stretcher.SetRate(rate *
                          (1.0 + (0.04 * static_cast<double>(push % 3))));
        const auto count = size_t{1} + next(4000);
        stretcher.Push(Tone(count, 2, 440.0, static_cast<size_t>(frame)),
                       FrameTime(frame));
        frame += static_cast<int64_t>(count);
        record(stretcher.Pull());
      }
      record(stretcher.Finish(StretchFinish::kZeroPad));
      EXPECT_EQ(first, MediaTime::Zero()) << rate;
      EXPECT_NEAR(static_cast<double>(last.InMicroseconds()),
                  static_cast<double>(FrameTime(frame).InMicroseconds()), 2.0)
          << rate;
    }
  }
}

TEST(TimeStretcherTest, ContentTimeFollowsSourceTimestampsThatDriftApart) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(2.0);
  MediaTime end = MediaTime::Unknown();
  for (int buffer = 0; buffer < 12; ++buffer) {
    const MediaTime start = MediaTime::FromMilliseconds(int64_t{buffer} * 105);
    stretcher.Push(Tone(4800, 1, 440.0, static_cast<size_t>(buffer) * 4800),
                   start);
    const StretchedBlock block = stretcher.Pull();
    if (!block.samples.empty()) {
      end = block.content_start + block.content_duration;
    }
  }
  const StretchedBlock finished = stretcher.Finish(StretchFinish::kZeroPad);
  if (!finished.samples.empty()) {
    end = finished.content_start + finished.content_duration;
  }
  EXPECT_NEAR(
      static_cast<double>(end.InMicroseconds()),
      static_cast<double>(
          MediaTime::FromMilliseconds((11 * 105) + 100).InMicroseconds()),
      2.0);
}

TEST(TimeStretcherTest, UnknownInputTimeGivesUnknownContentTime) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(2.0);
  stretcher.Push(Tone(4800, 1, 440.0), MediaTime::Unknown());
  const StretchedBlock block = stretcher.Pull();
  EXPECT_FALSE(block.samples.empty());
  EXPECT_TRUE(block.content_start.is_unknown());
}

TEST(TimeStretcherTest, NothingIsProducedBeforeAWindowIsAvailable) {
  TimeStretcher stretcher(kSampleRate, 2);
  stretcher.SetRate(0.5);
  const auto window = static_cast<size_t>(stretcher.WindowFrames());
  stretcher.Push(Tone(window - 1, 2, 440.0), MediaTime::Zero());
  EXPECT_TRUE(stretcher.Pull().samples.empty());
  EXPECT_TRUE(stretcher.Active());
  stretcher.Push(Tone(1, 2, 440.0, window - 1), MediaTime::Zero());
  EXPECT_FALSE(stretcher.Pull().samples.empty());
}

TEST(TimeStretcherTest, FinishStretchesInputShorterThanAWindow) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(0.5);
  stretcher.Push(Tone(300, 1, 440.0), MediaTime::Zero());
  EXPECT_TRUE(stretcher.Pull().samples.empty());
  const StretchedBlock block = stretcher.Finish(StretchFinish::kZeroPad);
  EXPECT_EQ(block.samples.size(), 600U);
  EXPECT_EQ(block.content_start, MediaTime::Zero());
  EXPECT_EQ(block.content_start + block.content_duration, FrameTime(300));
  EXPECT_FALSE(stretcher.Active());
}

TEST(TimeStretcherTest, RateChangesKeepTheOutputContinuous) {
  TimeStretcher stretcher(kSampleRate, 1);
  const std::vector<float> input = Tone(144000, 1, 997.0);
  std::vector<float> output;
  const std::array<double, 4> rates = {1.05, 0.95, 2.0, 0.5};
  size_t frame = 0;
  for (const double rate : rates) {
    stretcher.SetRate(rate);
    for (int chunk = 0; chunk < 8; ++chunk) {
      stretcher.Push(std::span<const float>(input).subspan(frame, 1024),
                     MediaTime::Zero());
      frame += 1024;
      const StretchedBlock block = stretcher.Pull();
      output.insert(output.end(), block.samples.begin(), block.samples.end());
    }
  }
  ASSERT_GT(output.size(), 20000U);
  float largest_step = 0.0F;
  for (size_t index = 1; index < output.size(); ++index) {
    largest_step =
        std::max(largest_step, std::abs(output[index] - output[index - 1]));
  }
  EXPECT_LT(largest_step, 0.12F);
}

TEST(TimeStretcherTest, ContinueRawCrossfadesIntoTheUnstretchedInput) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(0.5);
  const std::vector<float> input = Tone(20000, 1, 600.0);
  std::vector<float> output;
  for (size_t frame = 0; frame < 10240; frame += 1024) {
    stretcher.Push(std::span<const float>(input).subspan(frame, 1024),
                   MediaTime::Zero());
    const StretchedBlock block = stretcher.Pull();
    output.insert(output.end(), block.samples.begin(), block.samples.end());
  }
  const StretchedBlock rest = stretcher.Finish(StretchFinish::kContinueRaw);
  ASSERT_FALSE(rest.samples.empty());
  EXPECT_FALSE(stretcher.Active());
  const size_t joined = output.size();
  output.insert(output.end(), rest.samples.begin(), rest.samples.end());
  float largest_step = 0.0F;
  for (size_t index = 1; index < output.size(); ++index) {
    largest_step =
        std::max(largest_step, std::abs(output[index] - output[index - 1]));
  }
  EXPECT_LT(largest_step, 0.1F);
  EXPECT_GT(output.size(), joined);
  const int64_t window = stretcher.WindowFrames();
  EXPECT_LE(static_cast<int64_t>(rest.samples.size()),
            static_cast<int64_t>(2 * (window + stretcher.SearchFrames())));
}

TEST(TimeStretcherTest, ContinueRawWithoutStretchedDataReturnsTheInput) {
  TimeStretcher stretcher(kSampleRate, 2);
  stretcher.SetRate(1.5);
  const std::vector<float> input = Tone(100, 2, 440.0);
  stretcher.Push(input, MediaTime::FromSeconds(3));
  const StretchedBlock block = stretcher.Finish(StretchFinish::kContinueRaw);
  EXPECT_EQ(block.samples, input);
  EXPECT_EQ(block.content_start, MediaTime::FromSeconds(3));
  EXPECT_NEAR(static_cast<double>(block.content_duration.InMicroseconds()),
              100.0 * 1e6 / kSampleRate, 1.0);
}

TEST(TimeStretcherTest, ResetDropsBufferedInputAndRestartsTheTimeline) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(2.0);
  stretcher.Push(Tone(4800, 1, 440.0), MediaTime::FromSeconds(5));
  ASSERT_FALSE(stretcher.Pull().samples.empty());
  stretcher.Reset();
  EXPECT_FALSE(stretcher.Active());
  EXPECT_TRUE(stretcher.Finish(StretchFinish::kZeroPad).samples.empty());
  stretcher.Push(Tone(4800, 1, 440.0), MediaTime::FromSeconds(1));
  const StretchedBlock block = stretcher.Pull();
  EXPECT_EQ(block.content_start, MediaTime::FromSeconds(1));
}

TEST(TimeStretcherTest, MultichannelFramesStayAligned) {
  TimeStretcher stretcher(kSampleRate, 3);
  stretcher.SetRate(0.75);
  std::vector<float> input(static_cast<size_t>(9600) * 3U);
  for (size_t frame = 0; frame < 9600; ++frame) {
    input[(frame * 3U)] = 0.25F;
    input[(frame * 3U) + 1U] = -0.5F;
    input[(frame * 3U) + 2U] = 0.125F;
  }
  stretcher.Push(input, MediaTime::Zero());
  const StretchedBlock block = stretcher.Pull();
  ASSERT_FALSE(block.samples.empty());
  ASSERT_EQ(block.samples.size() % 3U, 0U);
  for (size_t frame = 0; frame < block.samples.size() / 3U; ++frame) {
    EXPECT_NEAR(block.samples[frame * 3U], 0.25F, 1e-5F);
    EXPECT_NEAR(block.samples[(frame * 3U) + 1U], -0.5F, 1e-5F);
    EXPECT_NEAR(block.samples[(frame * 3U) + 2U], 0.125F, 1e-5F);
  }
}

TEST(TimeStretcherTest, InvalidRatesAreIgnoredAndOthersClamped) {
  TimeStretcher stretcher(kSampleRate, 1);
  stretcher.SetRate(0.5);
  stretcher.SetRate(-1.0);
  stretcher.SetRate(std::nan(""));
  stretcher.SetRate(0.0);
  EXPECT_EQ(stretcher.Rate(), 0.5);
  stretcher.SetRate(100.0);
  EXPECT_EQ(stretcher.Rate(), TimeStretcher::kMaximumRate);
  stretcher.SetRate(0.01);
  EXPECT_EQ(stretcher.Rate(), TimeStretcher::kMinimumRate);
}

TEST(TimeStretcherTest, KeepsProducingOverALongStream) {
  TimeStretcher stretcher(kSampleRate, 2);
  stretcher.SetRate(1.5);
  const std::vector<float> chunk = Tone(1024, 2, 500.0);
  for (int index = 0; index < 600; ++index) {
    stretcher.Push(chunk, MediaTime::FromMicroseconds(index * 21333LL));
    static_cast<void>(stretcher.Pull());
  }
  stretcher.Push(chunk, MediaTime::Zero());
  const StretchedBlock block = stretcher.Pull();
  EXPECT_FALSE(block.samples.empty());
}

}
}
