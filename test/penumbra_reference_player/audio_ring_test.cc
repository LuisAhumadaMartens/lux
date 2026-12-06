#include "penumbra/reference_player/audio_ring.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

constexpr int32_t kRate = 48000;
constexpr size_t kChannels = 2;

class FakeClock {
 public:
  [[nodiscard]] int64_t Now() const { return now_us.load(); }
  std::atomic<int64_t> now_us{0};
};

std::vector<float> Ramp(size_t frames, float first = 1.0F) {
  std::vector<float> samples(frames * kChannels);
  for (size_t index = 0; index < samples.size(); ++index) {
    samples[index] = first + static_cast<float>(index);
  }
  return samples;
}

std::vector<float> ReadFrames(AudioRing& ring, size_t frames,
                              size_t* returned_frames = nullptr) {
  std::vector<float> samples(frames * kChannels, -1.0F);
  std::vector<uint8_t> bytes(samples.size() * sizeof(float));
  const size_t read = ring.Read(bytes);
  EXPECT_EQ(read % (kChannels * sizeof(float)), 0U);
  std::memcpy(samples.data(), bytes.data(), read);
  if (returned_frames != nullptr) {
    *returned_frames = read / (kChannels * sizeof(float));
  }
  return samples;
}

class AudioRingTest : public testing::Test {
 protected:
  AudioRing MakeRing(size_t capacity_frames = 48000, bool paused = false) {
    return {kChannels, capacity_frames, kRate, paused,
            [this] { return clock_.Now(); }};
  }

  FakeClock clock_;
};

TEST_F(AudioRingTest, ReturnsPushedSamplesInOrder) {
  AudioRing ring = MakeRing();
  const std::vector<float> first = Ramp(100, 1.0F);
  const std::vector<float> second = Ramp(60, 1000.0F);
  EXPECT_EQ(ring.Push(first, MediaTime::Zero(), 1e6 / kRate), 100U);
  EXPECT_EQ(ring.Push(second, MediaTime::FromSeconds(1), 1e6 / kRate), 60U);
  EXPECT_EQ(ring.BufferedFrames(), 160U);
  size_t frames = 0;
  const std::vector<float> out = ReadFrames(ring, 160, &frames);
  ASSERT_EQ(frames, 160U);
  EXPECT_EQ(std::vector<float>(out.begin(), out.begin() + 200), first);
  EXPECT_EQ(std::vector<float>(out.begin() + 200, out.end()), second);
  EXPECT_EQ(ring.BufferedFrames(), 0U);
}

TEST_F(AudioRingTest, IgnoresTrailingPartialFramesOnPushAndRead) {
  AudioRing ring = MakeRing();
  std::vector<float> samples = Ramp(10);
  samples.push_back(99.0F);
  EXPECT_EQ(ring.Push(samples, MediaTime::Zero(), 20.0), 10U);
  std::vector<uint8_t> bytes((5 * kChannels * sizeof(float)) + 3);
  EXPECT_EQ(ring.Read(bytes), 5 * kChannels * sizeof(float));
  EXPECT_EQ(ring.BufferedFrames(), 5U);
}

TEST_F(AudioRingTest, ReportsTheMediaTimeOfTheFirstFrameHandedOver) {
  AudioRing ring = MakeRing();
  const double per_frame = 1e6 / kRate;
  ring.Push(Ramp(480), MediaTime::FromSeconds(2), per_frame);
  ring.Push(Ramp(480), MediaTime::FromSeconds(10), per_frame);

  clock_.now_us = 5000;
  ReadFrames(ring, 240);
  AudioReadRecord record = ring.LatestRead();
  EXPECT_EQ(record.sequence, 1U);
  EXPECT_EQ(record.media_time, MediaTime::FromSeconds(2));
  EXPECT_EQ(record.frames, 240);
  EXPECT_EQ(record.observed_at_us, 5000);

  clock_.now_us = 15000;
  ReadFrames(ring, 240);
  record = ring.LatestRead();
  EXPECT_EQ(record.sequence, 2U);
  EXPECT_EQ(record.media_time, MediaTime::FromMilliseconds(2005));
  EXPECT_EQ(record.observed_at_us, 15000);

  clock_.now_us = 25000;
  ReadFrames(ring, 480);
  record = ring.LatestRead();
  EXPECT_EQ(record.sequence, 3U);
  EXPECT_EQ(record.media_time, MediaTime::FromSeconds(10));
}

TEST_F(AudioRingTest, MapsFramesWithTheSegmentRate) {
  AudioRing ring = MakeRing();
  ring.Push(Ramp(480), MediaTime::Zero(), 2.0 * 1e6 / kRate);
  ReadFrames(ring, 240);
  ReadFrames(ring, 240);
  EXPECT_EQ(ring.LatestRead().media_time, MediaTime::FromMilliseconds(10));
}

TEST_F(AudioRingTest, ReportsUnknownMediaTimeForUntimedAudio) {
  AudioRing ring = MakeRing();
  ring.Push(Ramp(100), MediaTime::Unknown(), 20.0);
  ReadFrames(ring, 50);
  EXPECT_EQ(ring.LatestRead().sequence, 1U);
  EXPECT_FALSE(ring.LatestRead().media_time.is_finite());
}

TEST_F(AudioRingTest, FlagsStarvationOnlyWhenTheDeviceReadsMoreThanAvailable) {
  AudioRing ring = MakeRing();
  EXPECT_FALSE(ring.Starved());
  EXPECT_EQ(ring.ReadCalls(), 0U);
  size_t frames = 0;
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 0U);
  EXPECT_TRUE(ring.Starved());
  EXPECT_EQ(ring.ReadCalls(), 1U);
  EXPECT_EQ(ring.LatestRead().sequence, 0U);

  ring.Push(Ramp(100), MediaTime::Zero(), 20.0);
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 100U);
  EXPECT_FALSE(ring.Starved());

  ring.Push(Ramp(50), MediaTime::FromSeconds(1), 20.0);
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 50U);
  EXPECT_TRUE(ring.Starved());
  EXPECT_EQ(ring.LatestRead().sequence, 2U);
}

TEST_F(AudioRingTest, ClearDiscardsBufferedAudioAndStartsANewSegment) {
  AudioRing ring = MakeRing();
  ring.Push(Ramp(1000), MediaTime::FromSeconds(5), 20.0);
  ReadFrames(ring, 100);
  ring.Clear();
  EXPECT_EQ(ring.BufferedFrames(), 0U);
  size_t frames = 0;
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 0U);

  ring.Push(Ramp(100), MediaTime::FromSeconds(9), 20.0);
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 100U);
  EXPECT_EQ(ring.LatestRead().media_time, MediaTime::FromSeconds(9));
}

TEST_F(AudioRingTest, DropsAndCountsAudioThatDoesNotFit) {
  AudioRing ring = MakeRing(100);
  EXPECT_EQ(ring.Push(Ramp(80), MediaTime::Zero(), 20.0), 80U);
  EXPECT_EQ(ring.Push(Ramp(80), MediaTime::FromSeconds(1), 20.0), 20U);
  EXPECT_EQ(ring.DroppedFrames(), 60U);
  EXPECT_EQ(ring.BufferedFrames(), 100U);
  ReadFrames(ring, 100);
  EXPECT_EQ(ring.Push(Ramp(100), MediaTime::FromSeconds(2), 20.0), 100U);
  size_t frames = 0;
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 100U);
  EXPECT_EQ(ring.LatestRead().media_time, MediaTime::FromSeconds(2));
}

TEST_F(AudioRingTest, WrapsAroundTheStorage) {
  AudioRing ring = MakeRing(100);
  for (int round = 0; round < 7; ++round) {
    const std::vector<float> samples = Ramp(60, static_cast<float>(round));
    ASSERT_EQ(ring.Push(samples, MediaTime::FromSeconds(round), 20.0), 60U);
    size_t frames = 0;
    EXPECT_EQ(ReadFrames(ring, 60, &frames), samples);
    EXPECT_EQ(frames, 60U);
    EXPECT_EQ(ring.LatestRead().media_time, MediaTime::FromSeconds(round));
  }
}

TEST_F(AudioRingTest, ReportsUnknownTimeWhenItsSegmentWasOverwritten) {
  AudioRing ring = MakeRing(AudioRing::kSegmentSlots * 4);
  const size_t pushes = AudioRing::kSegmentSlots + 100;
  for (size_t index = 0; index < pushes; ++index) {
    ASSERT_EQ(
        ring.Push(Ramp(2), MediaTime::FromSeconds(static_cast<int64_t>(index)),
                  1000.0),
        2U);
  }
  ReadFrames(ring, 2 * (pushes - 1));
  const AudioReadRecord record = ring.LatestRead();
  EXPECT_EQ(record.frames, 2 * static_cast<int64_t>(pushes - 1));
  EXPECT_FALSE(record.media_time.is_finite());
  ReadFrames(ring, 1);
  EXPECT_EQ(ring.LatestRead().media_time,
            MediaTime::FromSeconds(static_cast<int64_t>(pushes - 1)));
}

TEST_F(AudioRingTest, PauseFadesOutThenStopsConsumingAndResumesWithAFadeIn) {
  AudioRing ring = MakeRing();
  std::vector<float> constant(4800 * kChannels, 1.0F);
  ring.Push(constant, MediaTime::Zero(), 1e6 / kRate);
  size_t frames = 0;
  std::vector<float> out = ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 100U);
  for (const float sample : out) {
    EXPECT_FLOAT_EQ(sample, 1.0F);
  }

  ring.SetPaused(true);
  EXPECT_TRUE(ring.Paused());
  out = ReadFrames(ring, 1000, &frames);
  EXPECT_GT(frames, 1U);
  EXPECT_LE(frames, 250U);
  for (size_t frame = 1; frame < frames; ++frame) {
    EXPECT_LE(out[frame * kChannels], out[(frame - 1) * kChannels]);
  }
  EXPECT_FLOAT_EQ(out[(frames - 1) * kChannels], 0.0F);
  EXPECT_FALSE(ring.Starved());

  const size_t buffered = ring.BufferedFrames();
  ReadFrames(ring, 1000, &frames);
  EXPECT_EQ(frames, 0U);
  EXPECT_EQ(ring.BufferedFrames(), buffered);
  EXPECT_FALSE(ring.Starved());

  ring.SetPaused(false);
  out = ReadFrames(ring, 1000, &frames);
  ASSERT_EQ(frames, 1000U);
  EXPECT_GT(out[0], 0.0F);
  EXPECT_LT(out[0], 0.1F);
  EXPECT_FLOAT_EQ(out[999 * kChannels], 1.0F);
  for (size_t frame = 1; frame < 240; ++frame) {
    EXPECT_GE(out[frame * kChannels], out[(frame - 1) * kChannels]);
  }
}

TEST_F(AudioRingTest, StartsSilentWhenCreatedPaused) {
  AudioRing ring = MakeRing(48000, true);
  ring.Push(Ramp(100), MediaTime::Zero(), 20.0);
  size_t frames = 0;
  ReadFrames(ring, 100, &frames);
  EXPECT_EQ(frames, 0U);
  EXPECT_EQ(ring.BufferedFrames(), 100U);
  EXPECT_EQ(ring.LatestRead().sequence, 0U);
}

TEST_F(AudioRingTest, DeliversEveryFrameToAConcurrentReaderInOrder) {
  constexpr size_t kTotalFrames = 200000;
  AudioRing ring = MakeRing(4096);
  std::atomic<bool> failed{false};
  std::thread reader([&] {
    float expected = 0.0F;
    size_t received = 0;
    std::vector<uint8_t> bytes(64 * kChannels * sizeof(float));
    while (received < kTotalFrames) {
      const size_t read = ring.Read(bytes);
      std::vector<float> samples(64 * kChannels);
      std::memcpy(samples.data(), bytes.data(), read);
      for (size_t index = 0; index < read / (kChannels * sizeof(float));
           ++index) {
        if (samples[index * kChannels] != expected ||
            samples[(index * kChannels) + 1] != -expected) {
          failed = true;
          return;
        }
        expected += 1.0F;
        ++received;
      }
      if (read == 0) {
        std::this_thread::yield();
      }
    }
  });
  size_t pushed = 0;
  while (pushed < kTotalFrames) {
    const size_t chunk = std::min<size_t>(37, kTotalFrames - pushed);
    std::vector<float> samples(chunk * kChannels);
    for (size_t index = 0; index < chunk; ++index) {
      samples[index * kChannels] = static_cast<float>(pushed + index);
      samples[(index * kChannels) + 1] = -static_cast<float>(pushed + index);
    }
    const size_t accepted = ring.Push(
        samples, MediaTime::FromMicroseconds(static_cast<int64_t>(pushed)),
        1.0);
    pushed += accepted;
    if (accepted == 0) {
      std::this_thread::yield();
    }
  }
  reader.join();
  EXPECT_FALSE(failed.load());
}

}
}
