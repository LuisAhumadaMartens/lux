#include "penumbra/desktop/audio_converter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {
namespace {

constexpr double kStretchOverlapFrames = 480.0;

double StretchedFrames(double source_frames, double rate) {
  return (source_frames + (std::max(rate - 1.0, 0.0) * kStretchOverlapFrames)) /
         rate;
}

DecodedAudioBuffer InterleavedS16(const std::vector<int16_t>& samples,
                                  int32_t channels, int32_t sample_rate,
                                  MediaTime time) {
  DecodedAudioBuffer buffer;
  buffer.presentation_time = time;
  buffer.frame_count = static_cast<int32_t>(samples.size()) / channels;
  buffer.sample_rate = sample_rate;
  buffer.channel_count = channels;
  buffer.format = SampleFormat::kS16;
  buffer.planes[0] = reinterpret_cast<const uint8_t*>(samples.data());
  return buffer;
}

AudioConversionConfig Config(int32_t output_rate, int32_t output_channels,
                             uint64_t output_mask = 0,
                             AudioDownmixMode downmix = AudioDownmixMode::kAuto,
                             float volume = 1.0F, int32_t ramp_frames = 128) {
  AudioConversionConfig config;
  config.output_sample_rate = output_rate;
  config.output_channel_count = output_channels;
  config.output_channel_mask = output_mask;
  config.downmix_mode = downmix;
  config.volume = volume;
  config.gain_ramp_frames = ramp_frames;
  return config;
}

std::vector<int16_t> StereoSineSamples(size_t frames) {
  std::vector<int16_t> samples(frames * 2U);
  for (size_t frame = 0; frame < frames; ++frame) {
    const auto sample = static_cast<int16_t>(frame % 2U == 0U ? 12000 : -12000);
    samples[frame * 2U] = sample;
    samples[(frame * 2U) + 1U] = sample;
  }
  return samples;
}

std::vector<int16_t> StereoToneSamples(size_t frames, int32_t sample_rate,
                                       double frequency) {
  std::vector<int16_t> samples(frames * 2U);
  for (size_t frame = 0; frame < frames; ++frame) {
    const double phase = 2.0 * std::acos(-1.0) * frequency *
                         static_cast<double>(frame) /
                         static_cast<double>(sample_rate);
    const auto sample = static_cast<int16_t>(std::sin(phase) * 12000.0);
    samples[frame * 2U] = sample;
    samples[(frame * 2U) + 1U] = sample;
  }
  return samples;
}

double EstimateToneFrequency(const ConvertedAudio& audio) {
  constexpr size_t kWindowFrames = 4096;
  if (std::cmp_less(audio.frame_count, kWindowFrames)) {
    return 0.0;
  }
  double maximum_power = 0.0;
  size_t maximum_bin = 0;
  for (size_t bin = 30; bin < kWindowFrames / 2; ++bin) {
    const double angle = 2.0 * std::acos(-1.0) * static_cast<double>(bin) /
                         static_cast<double>(kWindowFrames);
    const double coefficient = 2.0 * std::cos(angle);
    double previous = 0.0;
    double previous_previous = 0.0;
    for (size_t frame = 0; frame < kWindowFrames; ++frame) {
      const size_t index = frame * static_cast<size_t>(audio.channel_count);
      const double current = static_cast<double>(audio.samples[index]) +
                             (coefficient * previous) - previous_previous;
      previous_previous = previous;
      previous = current;
    }
    const double power = (previous * previous) +
                         (previous_previous * previous_previous) -
                         (coefficient * previous * previous_previous);
    if (power > maximum_power) {
      maximum_power = power;
      maximum_bin = bin;
    }
  }
  return static_cast<double>(maximum_bin) * audio.sample_rate /
         static_cast<double>(kWindowFrames);
}

ConvertedAudio ConvertToneAtRate(double rate, bool preserves_pitch) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  if (!converter.ok()) {
    return {};
  }
  (*converter)->SetPreservesPitch(preserves_pitch);
  if (!(*converter)->SetTimeStretchRatio(rate).ok()) {
    return {};
  }
  const auto samples = StereoToneSamples(size_t{48000}, 48000, 1000.0);
  auto converted =
      (*converter)
          ->Convert(InterleavedS16(samples, 2, 48000, MediaTime::Zero()), 0x3);
  if (!converted.ok()) {
    return {};
  }
  auto drained = (*converter)->Drain();
  if (!drained.ok()) {
    return {};
  }
  converted->samples.insert(converted->samples.end(), drained->samples.begin(),
                            drained->samples.end());
  converted->frame_count += drained->frame_count;
  return *converted;
}

void ExpectFivePointOneChannelRoute(size_t channel, float expected_left,
                                    float expected_right) {
  std::vector<int16_t> samples(size_t{128} * 6U);
  for (size_t frame = 0; frame < size_t{128}; ++frame) {
    samples.at((frame * size_t{6}) + channel) = 10000;
  }
  auto converter = AudioConverter::Create(Config(48000, 2));
  ASSERT_TRUE(converter.ok()) << converter.status();
  const auto input = InterleavedS16(samples, 6, 48000, MediaTime::Zero());
  auto converted = (*converter)->Convert(input, 0x3f);
  ASSERT_TRUE(converted.ok()) << converted.status();
  const size_t sample_index = size_t{64} * 2U;
  EXPECT_NEAR(converted->samples.at(sample_index), expected_left, 0.0001F);
  EXPECT_NEAR(converted->samples.at(sample_index + 1U), expected_right,
              0.0001F);
}

TEST(AudioConverterTest, PreservesFivePointOneChannelOrder) {
  const std::array<int16_t, 6> samples = {1000, 2000, 3000, 4000, 5000, 6000};
  auto converter =
      AudioConverter::Create(Config(48000, 6, 0x3f, AudioDownmixMode::kNone));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted =
      (*converter)
          ->Convert(InterleavedS16({samples.begin(), samples.end()}, 6, 48000,
                                   MediaTime::FromSeconds(2)),
                    0x3f);
  ASSERT_TRUE(converted.ok()) << converted.status();
  ASSERT_EQ(converted->frame_count, 1);
  ASSERT_EQ(converted->samples.size(), 6U);
  EXPECT_NEAR(converted->samples[0], 1000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[1], 2000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[2], 3000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[3], 4000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[4], 5000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[5], 6000.0F / 32768.0F, 0.0001F);
  EXPECT_EQ(converted->presentation_time, MediaTime::FromSeconds(2));
}

TEST(AudioConverterTest, PreservesSevenPointOneChannelOrder) {
  const std::array<int16_t, 8> samples = {1000, 2000, 3000, 4000,
                                          5000, 6000, 7000, 8000};
  auto converter =
      AudioConverter::Create(Config(48000, 8, 0x63f, AudioDownmixMode::kNone));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted =
      (*converter)
          ->Convert(InterleavedS16({samples.begin(), samples.end()}, 8, 48000,
                                   MediaTime::Zero()),
                    0x63f);
  ASSERT_TRUE(converted.ok()) << converted.status();
  ASSERT_EQ(converted->samples.size(), 8U);
  EXPECT_NEAR(converted->samples[0], 1000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[1], 2000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[2], 3000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[3], 4000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[4], 5000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[5], 6000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[6], 7000.0F / 32768.0F, 0.0001F);
  EXPECT_NEAR(converted->samples[7], 8000.0F / 32768.0F, 0.0001F);
}

TEST(AudioConverterTest, AppliesBs775StereoDownmixWithoutLfe) {
  const std::array<int16_t, 6> samples = {0, 0, 10000, 12000, 0, 0};
  auto converter = AudioConverter::Create(Config(48000, 2));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted =
      (*converter)
          ->Convert(InterleavedS16({samples.begin(), samples.end()}, 6, 48000,
                                   MediaTime::Zero()),
                    0x3f);
  ASSERT_TRUE(converted.ok()) << converted.status();
  ASSERT_EQ(converted->samples.size(), 2U);
  EXPECT_NEAR(converted->samples[0], (10000.0F / 32768.0F) * 0.70710678F,
              0.0001F);
  EXPECT_NEAR(converted->samples[1], (10000.0F / 32768.0F) * 0.70710678F,
              0.0001F);
}

TEST(AudioConverterTest, RoutesEachFivePointOneChannelToStereo) {
  ExpectFivePointOneChannelRoute(0, 10000.0F / 32768.0F, 0.0F);
  ExpectFivePointOneChannelRoute(1, 0.0F, 10000.0F / 32768.0F);
  ExpectFivePointOneChannelRoute(2, 10000.0F * 0.70710678F / 32768.0F,
                                 10000.0F * 0.70710678F / 32768.0F);
  ExpectFivePointOneChannelRoute(3, 0.0F, 0.0F);
  ExpectFivePointOneChannelRoute(4, 10000.0F * 0.70710678F / 32768.0F, 0.0F);
  ExpectFivePointOneChannelRoute(5, 0.0F, 10000.0F * 0.70710678F / 32768.0F);
}

TEST(AudioConverterTest, UsesBitstreamDownmixCoefficientsWhenPresent) {
  std::vector<int16_t> samples(size_t{128} * 6U);
  for (size_t frame = 0; frame < size_t{128}; ++frame) {
    samples[(frame * 6U) + 3U] = 10000;
  }
  DecodedAudioBuffer input =
      InterleavedS16(samples, 6, 48000, MediaTime::Zero());
  input.has_downmix_metadata = true;
  input.lfe_mix_level = 0.25F;
  auto converter = AudioConverter::Create(Config(48000, 2));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted = (*converter)->Convert(input, 0x3f);
  ASSERT_TRUE(converted.ok()) << converted.status();
  const size_t sample_index = size_t{64} * 2U;
  EXPECT_NEAR(converted->samples[sample_index], 10000.0F * 0.25F / 32768.0F,
              0.0001F);
  EXPECT_NEAR(converted->samples[sample_index + 1U],
              10000.0F * 0.25F / 32768.0F, 0.0001F);
}

TEST(AudioConverterTest, DownmixesOpusFamilyOneChannelOrder) {
  std::vector<int16_t> samples(size_t{128} * 6U);
  const std::vector<int16_t> channel_values = {1000, 3000, 2000,
                                               5000, 6000, 4000};
  for (size_t frame = 0; frame < size_t{128}; ++frame) {
    for (size_t channel = 0; channel < channel_values.size(); ++channel) {
      samples[(frame * channel_values.size()) + channel] =
          channel_values.at(channel);
    }
  }
  DecodedAudioBuffer input =
      InterleavedS16(samples, 6, 48000, MediaTime::Zero());
  input.channel_layout = {
      AudioChannel::kFrontLeft,  AudioChannel::kFrontCenter,
      AudioChannel::kFrontRight, AudioChannel::kSideLeft,
      AudioChannel::kSideRight,  AudioChannel::kLowFrequency,
      AudioChannel::kUnknown,    AudioChannel::kUnknown};
  auto converter = AudioConverter::Create(Config(48000, 2));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted = (*converter)->Convert(input, 0);
  ASSERT_TRUE(converted.ok()) << converted.status();
  const size_t sample_index = size_t{64} * 2U;
  EXPECT_NEAR(
      converted->samples[sample_index],
      (1000.0F + 3000.0F * 0.70710678F + 5000.0F * 0.70710678F) / 32768.0F,
      0.0001F);
  EXPECT_NEAR(
      converted->samples[sample_index + 1U],
      (2000.0F + 3000.0F * 0.70710678F + 6000.0F * 0.70710678F) / 32768.0F,
      0.0001F);
}

TEST(AudioConverterTest, ConvertsPlanarFloatAndAppliesVolume) {
  const std::array<float, 4> left = {0.2F, -0.2F, 0.4F, -0.4F};
  const std::array<float, 4> right = {-0.1F, 0.1F, -0.3F, 0.3F};
  DecodedAudioBuffer input;
  input.presentation_time = MediaTime::FromMilliseconds(50);
  input.frame_count = 4;
  input.sample_rate = 48000;
  input.channel_count = 2;
  input.format = SampleFormat::kF32Planar;
  input.planes[0] = reinterpret_cast<const uint8_t*>(left.data());
  input.planes[1] = reinterpret_cast<const uint8_t*>(right.data());
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 0.5F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(converted.ok()) << converted.status();
  EXPECT_NEAR(converted->samples[0], 0.1F, 0.0001F);
  EXPECT_NEAR(converted->samples[1], -0.05F, 0.0001F);
  EXPECT_EQ(converted->presentation_time, input.presentation_time);
}

TEST(AudioConverterTest, ResamplesToDeviceRateAndKeepsContiguousTimestamps) {
  const std::vector<int16_t> samples = StereoSineSamples(size_t{4410});
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto input = InterleavedS16(samples, 2, 44100, MediaTime::FromSeconds(3));
  auto first = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_GT(first->frame_count, 0);
  EXPECT_EQ(first->sample_rate, 48000);
  input.presentation_time =
      MediaTime::FromSeconds(3) + TimeDelta::FromMicroseconds(100000);
  auto second = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(
      second->presentation_time,
      first->presentation_time +
          TimeDelta::FromMicroseconds(
              (static_cast<int64_t>(first->frame_count) * 1'000'000 + 24000) /
              48000));
  EXPECT_EQ(second->sample_rate, 48000);
}

TEST(AudioConverterTest, DrainReturnsResamplerDelaySamples) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  int32_t output_frames = 0;
  MediaTime end = MediaTime::Zero();
  const std::vector<int16_t> samples(size_t{441} * 2U, 12000);
  for (int32_t chunk = 0; chunk < 100; ++chunk) {
    auto converted =
        (*converter)
            ->Convert(InterleavedS16(samples, 2, 44100,
                                     MediaTime::FromMicroseconds(
                                         static_cast<int64_t>(chunk) * 10000)),
                      0x3);
    ASSERT_TRUE(converted.ok()) << converted.status();
    EXPECT_EQ(converted->presentation_time, end);
    end = converted->presentation_time + converted->content_duration;
    output_frames += converted->frame_count;
  }
  auto drained = (*converter)->Drain();
  ASSERT_TRUE(drained.ok()) << drained.status();
  EXPECT_EQ(drained->presentation_time, end);
  EXPECT_EQ(drained->presentation_time + drained->content_duration,
            MediaTime::FromSeconds(1));
  output_frames += drained->frame_count;
  EXPECT_EQ(output_frames, 48000);
  auto empty = (*converter)->Drain();
  ASSERT_TRUE(empty.ok()) << empty.status();
  EXPECT_EQ(empty->frame_count, 0);
}

TEST(AudioConverterTest, ConvertsPlanarSignedThirtyTwoBitSamples) {
  const std::array<int32_t, 2> left = {1073741824, -1073741824};
  const std::array<int32_t, 2> right = {-536870912, 536870912};
  DecodedAudioBuffer input;
  input.presentation_time = MediaTime::Zero();
  input.frame_count = 2;
  input.sample_rate = 48000;
  input.channel_count = 2;
  input.format = SampleFormat::kS32Planar;
  input.planes[0] = reinterpret_cast<const uint8_t*>(left.data());
  input.planes[1] = reinterpret_cast<const uint8_t*>(right.data());
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(converted.ok()) << converted.status();
  ASSERT_EQ(converted->samples.size(), 4U);
  EXPECT_NEAR(converted->samples[0], 0.5F, 0.0001F);
  EXPECT_NEAR(converted->samples[1], -0.25F, 0.0001F);
}

TEST(AudioConverterTest, ConvertsInterleavedFloatSamples) {
  const std::array<float, 4> samples = {0.25F, -0.25F, 0.5F, -0.5F};
  DecodedAudioBuffer input;
  input.presentation_time = MediaTime::Zero();
  input.frame_count = 2;
  input.sample_rate = 48000;
  input.channel_count = 2;
  input.format = SampleFormat::kF32;
  input.planes[0] = reinterpret_cast<const uint8_t*>(samples.data());
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto converted = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(converted.ok()) << converted.status();
  EXPECT_NEAR(converted->samples[0], 0.25F, 0.0001F);
  EXPECT_NEAR(converted->samples[1], -0.25F, 0.0001F);
}

TEST(AudioConverterTest, MuteAndVolumeChangesUseGainRamp) {
  const std::vector<int16_t> samples(32, 16000);
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 8));
  ASSERT_TRUE(converter.ok()) << converter.status();
  auto input = InterleavedS16(samples, 2, 48000, MediaTime::Zero());
  auto first = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_NEAR(first->samples.front(), 16000.0F / 32768.0F, 0.0001F);
  (*converter)->SetMuted(true);
  input.presentation_time = MediaTime::FromMilliseconds(1);
  auto muted = (*converter)->Convert(input, 0x3);
  ASSERT_TRUE(muted.ok()) << muted.status();
  EXPECT_GT(muted->samples.front(), 0.0F);
  EXPECT_NEAR(muted->samples[14], 0.0F, 0.0001F);
  EXPECT_NEAR(muted->samples.back(), 0.0F, 0.0001F);
}

TEST(AudioConverterTest, PreservesToneFrequencyAtSupportedPlaybackRates) {
  for (const double rate : {0.5, 1.5, 2.0}) {
    const auto converted = ConvertToneAtRate(rate, true);
    EXPECT_NEAR(EstimateToneFrequency(converted), 1000.0, 20.0) << rate;
    EXPECT_NEAR(converted.frame_count, StretchedFrames(48000.0, rate), 2.0)
        << rate;
  }
}

TEST(AudioConverterTest, RateChangesKeepAdjacentOutputSamplesContinuous) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  const auto all_samples = StereoToneSamples(size_t{144000}, 48000, 997.0);
  const std::vector<int16_t> first_samples(all_samples.begin(),
                                           all_samples.begin() + 96000);
  const std::vector<int16_t> second_samples(all_samples.begin() + 96000,
                                            all_samples.begin() + 192000);
  const std::vector<int16_t> third_samples(all_samples.begin() + 192000,
                                           all_samples.end());
  auto first =
      (*converter)
          ->Convert(InterleavedS16(first_samples, 2, 48000, MediaTime::Zero()),
                    0x3);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(1.05).ok());
  auto second = (*converter)
                    ->Convert(InterleavedS16(second_samples, 2, 48000,
                                             MediaTime::FromSeconds(1)),
                              0x3);
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(0.95).ok());
  auto third = (*converter)
                   ->Convert(InterleavedS16(third_samples, 2, 48000,
                                            MediaTime::FromSeconds(2)),
                             0x3);
  ASSERT_TRUE(third.ok()) << third.status();
  ASSERT_GT(first->frame_count, 0);
  ASSERT_GT(second->frame_count, 0);
  ASSERT_GT(third->frame_count, 0);
  const float first_before = first->samples.at(first->samples.size() - 2U);
  const float first_after = second->samples.front();
  const float second_before = second->samples.at(second->samples.size() - 2U);
  const float second_after = third->samples.front();
  EXPECT_LT(std::abs(first_after - first_before), 0.12F);
  EXPECT_LT(std::abs(second_after - second_before), 0.12F);
}

TEST(AudioConverterTest, ResamplingChangesToneFrequencyWithPlaybackRate) {
  for (const double rate : {0.5, 1.5, 2.0}) {
    const auto converted = ConvertToneAtRate(rate, false);
    EXPECT_NEAR(EstimateToneFrequency(converted), 1000.0 * rate, 30.0) << rate;
  }
}

struct StreamedAudio {
  std::vector<ConvertedAudio> blocks;
  ConvertedAudio all;
};

StreamedAudio StreamTone(AudioConverter& converter, size_t total_frames,
                         size_t buffer_frames, bool drain) {
  StreamedAudio result;
  result.all.sample_rate = 48000;
  result.all.channel_count = 2;
  const auto samples = StereoToneSamples(total_frames, 48000, 1000.0);
  for (size_t frame = 0; frame < total_frames; frame += buffer_frames) {
    const size_t count = std::min(buffer_frames, total_frames - frame);
    const std::vector<int16_t> chunk(
        samples.begin() + static_cast<std::ptrdiff_t>(frame * 2U),
        samples.begin() + static_cast<std::ptrdiff_t>((frame + count) * 2U));
    auto converted = converter.Convert(
        InterleavedS16(
            chunk, 2, 48000,
            MediaTime::FromMicroseconds(static_cast<int64_t>(
                std::llround(static_cast<double>(frame) * 1e6 / 48000.0)))),
        0x3);
    if (!converted.ok()) {
      return result;
    }
    result.all.samples.insert(result.all.samples.end(),
                              converted->samples.begin(),
                              converted->samples.end());
    result.all.frame_count += converted->frame_count;
    result.blocks.push_back(std::move(*converted));
  }
  if (drain) {
    auto drained = converter.Drain();
    if (drained.ok()) {
      result.all.samples.insert(result.all.samples.end(),
                                drained->samples.begin(),
                                drained->samples.end());
      result.all.frame_count += drained->frame_count;
      result.blocks.push_back(std::move(*drained));
    }
  }
  return result;
}

TEST(AudioConverterTest, StretchesBufferByBufferAtSlowAndFastRates) {
  for (const double rate : {0.5, 1.5, 2.0}) {
    auto converter = AudioConverter::Create(
        Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
    ASSERT_TRUE(converter.ok()) << converter.status();
    ASSERT_TRUE((*converter)->SetTimeStretchRatio(rate).ok());
    const StreamedAudio streamed = StreamTone(**converter, 96000, 1024, true);
    EXPECT_NEAR(streamed.all.frame_count, StretchedFrames(96000.0, rate), 2.0)
        << rate;
    EXPECT_NEAR(EstimateToneFrequency(streamed.all), 1000.0, 20.0) << rate;
  }
}

std::vector<const ConvertedAudio*> NonEmptyBlocks(
    const StreamedAudio& streamed) {
  std::vector<const ConvertedAudio*> blocks;
  for (const ConvertedAudio& block : streamed.blocks) {
    if (block.frame_count > 0) {
      blocks.push_back(&block);
    }
  }
  return blocks;
}

struct ContentCoverage {
  std::vector<double> gaps_us;
  int64_t covered_us = 0;
  bool all_positive = true;
  MediaTime first_start = MediaTime::Unknown();
};

ContentCoverage MeasureContentCoverage(const StreamedAudio& streamed) {
  ContentCoverage coverage;
  const ConvertedAudio* previous = nullptr;
  for (const ConvertedAudio* block : NonEmptyBlocks(streamed)) {
    coverage.all_positive =
        coverage.all_positive && block->content_duration > TimeDelta::Zero();
    coverage.covered_us += block->content_duration.InMicroseconds();
    if (previous == nullptr) {
      coverage.first_start = block->presentation_time;
    } else {
      const TimeDelta gap =
          block->presentation_time -
          (previous->presentation_time + previous->content_duration);
      coverage.gaps_us.push_back(static_cast<double>(gap.InMicroseconds()));
    }
    previous = block;
  }
  return coverage;
}

double LargestAbsolute(const std::vector<double>& values) {
  double largest = 0.0;
  for (const double value : values) {
    largest = std::max(largest, std::abs(value));
  }
  return largest;
}

ContentCoverage StreamCoverageAt(double rate) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  if (!converter.ok() || !(*converter)->SetTimeStretchRatio(rate).ok()) {
    return ContentCoverage{.gaps_us = {},
                           .covered_us = 0,
                           .all_positive = false,
                           .first_start = MediaTime::Unknown()};
  }
  return MeasureContentCoverage(StreamTone(**converter, 48000, 1024, true));
}

struct CoverageSummary {
  bool contiguous = false;
  bool starts_at_zero = false;
  double covered_us = 0.0;
};

CoverageSummary Summarise(const ContentCoverage& coverage) {
  return CoverageSummary{
      .contiguous = coverage.all_positive && coverage.gaps_us.size() > 10U &&
                    LargestAbsolute(coverage.gaps_us) <= 2.0,
      .starts_at_zero = coverage.first_start == MediaTime::Zero(),
      .covered_us = static_cast<double>(coverage.covered_us)};
}

TEST(AudioConverterTest, StretchedBlocksReportContiguousContentTime) {
  for (const double rate : {0.5, 2.0}) {
    const CoverageSummary summary = Summarise(StreamCoverageAt(rate));
    EXPECT_TRUE(summary.contiguous) << rate;
    EXPECT_TRUE(summary.starts_at_zero) << rate;
    EXPECT_NEAR(summary.covered_us, 1e6, 50.0) << rate;
  }
}

TEST(AudioConverterTest, UnityRateKeepsInputTimingWithoutDelay) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  const StreamedAudio streamed = StreamTone(**converter, 8192, 1024, true);
  EXPECT_EQ(streamed.all.frame_count, 8192);
  MediaTime end = MediaTime::Zero();
  for (const ConvertedAudio& block : streamed.blocks) {
    EXPECT_EQ(block.presentation_time, end);
    EXPECT_NEAR(static_cast<double>(block.content_duration.InMicroseconds()),
                static_cast<double>(block.frame_count) * 1e6 / 48000.0, 1.0);
    end = block.presentation_time + block.content_duration;
  }
}

TEST(AudioConverterTest, ReturningToUnityRateFlushesTheStretcherSeamlessly) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(0.5).ok());
  const auto samples = StereoToneSamples(size_t{20480}, 48000, 600.0);
  ConvertedAudio all;
  all.channel_count = 2;
  size_t joined = 0;
  for (size_t frame = 0; frame < 20480; frame += 1024) {
    if (frame == 10240) {
      ASSERT_TRUE((*converter)->SetTimeStretchRatio(1.0).ok());
      joined = all.samples.size();
    }
    const std::vector<int16_t> chunk(
        samples.begin() + static_cast<std::ptrdiff_t>(frame * 2U),
        samples.begin() + static_cast<std::ptrdiff_t>((frame + 1024) * 2U));
    auto converted =
        (*converter)
            ->Convert(InterleavedS16(chunk, 2, 48000, MediaTime::Zero()), 0x3);
    ASSERT_TRUE(converted.ok()) << converted.status();
    all.samples.insert(all.samples.end(), converted->samples.begin(),
                       converted->samples.end());
    if (frame > 10240) {
      EXPECT_EQ(converted->frame_count, 1024) << frame;
      EXPECT_NEAR(
          static_cast<double>(converted->content_duration.InMicroseconds()),
          1024.0 * 1e6 / 48000.0, 1.0)
          << frame;
    }
  }
  ASSERT_GT(joined, 0U);
  float largest_step = 0.0F;
  for (size_t index = 2; index < all.samples.size(); ++index) {
    largest_step = std::max(
        largest_step, std::abs(all.samples[index] - all.samples[index - 2U]));
  }
  EXPECT_LT(largest_step, 0.12F);
  auto drained = (*converter)->Drain();
  ASSERT_TRUE(drained.ok()) << drained.status();
  EXPECT_EQ(drained->frame_count, 0);
}

TEST(AudioConverterTest, ResetDiscardsStretcherState) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(0.5).ok());
  static_cast<void>(StreamTone(**converter, 8192, 1024, false));
  (*converter)->Reset();
  auto drained = (*converter)->Drain();
  ASSERT_TRUE(drained.ok()) << drained.status();
  EXPECT_EQ(drained->frame_count, 0);
  const auto samples = StereoToneSamples(size_t{4096}, 48000, 1000.0);
  auto converted = (*converter)
                       ->Convert(InterleavedS16(samples, 2, 48000,
                                                MediaTime::FromSeconds(30)),
                                 0x3);
  ASSERT_TRUE(converted.ok()) << converted.status();
  EXPECT_GT(converted->frame_count, 0);
  EXPECT_EQ(converted->presentation_time, MediaTime::FromSeconds(30));
}

TEST(AudioConverterTest, DrainFlushesAudioHeldBackForLookahead) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(2.0).ok());
  const StreamedAudio streamed = StreamTone(**converter, 24000, 1024, false);
  ASSERT_GT(streamed.all.frame_count, 0);
  EXPECT_LT(streamed.all.frame_count, 12000);
  auto drained = (*converter)->Drain();
  ASSERT_TRUE(drained.ok()) << drained.status();
  EXPECT_GT(drained->frame_count, 0);
  EXPECT_NEAR(streamed.all.frame_count + drained->frame_count,
              StretchedFrames(24000.0, 2.0), 2);
}

std::vector<ConvertedAudio> StreamWithDriftingTimestamps(
    AudioConverter& converter, int32_t input_rate, int buffers, bool drain) {
  std::vector<ConvertedAudio> blocks;
  const auto frames = static_cast<size_t>(input_rate / 10);
  const auto samples = StereoToneSamples(frames, input_rate, 440.0);
  for (int buffer = 0; buffer < buffers; ++buffer) {
    auto converted = converter.Convert(
        InterleavedS16(samples, 2, input_rate,
                       MediaTime::FromMilliseconds(int64_t{buffer} * 105)),
        0x3);
    if (!converted.ok()) {
      return blocks;
    }
    blocks.push_back(std::move(*converted));
  }
  if (drain) {
    auto drained = converter.Drain();
    if (drained.ok()) {
      blocks.push_back(std::move(*drained));
    }
  }
  return blocks;
}

TEST(AudioConverterTest,
     UnityBlocksStayOnTheSourceTimelineWhenTimestampsDrift) {
  for (const int32_t input_rate : {48000, 44100}) {
    auto converter = AudioConverter::Create(
        Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
    ASSERT_TRUE(converter.ok()) << converter.status();
    const std::vector<ConvertedAudio> blocks =
        StreamWithDriftingTimestamps(**converter, input_rate, 12, false);
    ASSERT_EQ(blocks.size(), 12U);
    for (size_t index = 0; index < blocks.size(); ++index) {
      EXPECT_NEAR(
          static_cast<double>(blocks[index].presentation_time.InMicroseconds()),
          static_cast<double>(index) * 105000.0, 1500.0)
          << input_rate << " " << index;
    }
  }
}

TEST(AudioConverterTest,
     StretchedBlocksStayOnTheSourceTimelineWhenTimestampsDrift) {
  for (const double rate : {0.5, 2.0}) {
    auto converter = AudioConverter::Create(
        Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
    ASSERT_TRUE(converter.ok()) << converter.status();
    ASSERT_TRUE((*converter)->SetTimeStretchRatio(rate).ok());
    const std::vector<ConvertedAudio> blocks =
        StreamWithDriftingTimestamps(**converter, 48000, 12, true);
    MediaTime end = MediaTime::Unknown();
    for (const ConvertedAudio& block : blocks) {
      if (block.frame_count > 0) {
        end = block.presentation_time + block.content_duration;
      }
    }
    EXPECT_NEAR(static_cast<double>(end.InMicroseconds()),
                static_cast<double>((11 * 105 + 100) * 1000), 2000.0)
        << rate;
  }
}

TEST(AudioConverterTest, RatesOutsidePitchPreservedRangeMuteAudio) {
  auto converter = AudioConverter::Create(
      Config(48000, 2, 0, AudioDownmixMode::kAuto, 1.0F, 0));
  ASSERT_TRUE(converter.ok()) << converter.status();
  ASSERT_TRUE((*converter)->SetTimeStretchRatio(8.0).ok());
  const std::vector<int16_t> samples(size_t{4800} * 2U, 12000);
  auto converted =
      (*converter)
          ->Convert(InterleavedS16(samples, 2, 48000, MediaTime::Zero()), 0x3);
  ASSERT_TRUE(converted.ok()) << converted.status();
  EXPECT_EQ(converted->frame_count, 4800);
  EXPECT_EQ(std::count_if(converted->samples.begin(), converted->samples.end(),
                          [](float sample) { return sample != 0.0F; }),
            0);
}

TEST(AudioConverterTest, RejectsDisabledDownmixAndInvalidTimeStretch) {
  auto converter =
      AudioConverter::Create(Config(48000, 2, 0, AudioDownmixMode::kNone));
  ASSERT_TRUE(converter.ok()) << converter.status();
  const std::array<int16_t, 6> samples{};
  auto converted =
      (*converter)
          ->Convert(InterleavedS16({samples.begin(), samples.end()}, 6, 48000,
                                   MediaTime::Zero()),
                    0x3f);
  EXPECT_FALSE(converted.ok());
  EXPECT_FALSE((*converter)->SetTimeStretchRatio(-1.0).ok());
}

}
}
