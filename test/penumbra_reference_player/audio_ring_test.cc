#include "penumbra/reference_player/audio_ring.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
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

class RingRecorder final : public EvidenceRecorder {
 public:
  void Record(const EvidenceRecord& record) noexcept override {
    const std::scoped_lock lock(mutex_);
    records_.push_back(record);
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  [[nodiscard]] std::vector<EvidenceRecord> Records() const {
    const std::scoped_lock lock(mutex_);
    return records_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<EvidenceRecord> records_;
};

class AudioRingTest : public testing::Test {
 protected:
  AudioRing MakeRing(size_t capacity_frames = 48000, bool paused = false) {
    return {kChannels, capacity_frames, kRate, paused,
            [this] { return clock_.Now(); }};
  }

  AudioRing MakeRecordingRing(size_t capacity_frames = 48000,
                              bool paused = false) {
    return {kChannels,
            capacity_frames,
            kRate,
            paused,
            [this] { return clock_.Now(); },
            AudioRecording{.recorder = recorder_, .track_id = kTrack}};
  }

  static constexpr uint32_t kTrack = 8;
  static constexpr double kPerFrame = 1e6 / kRate;

  FakeClock clock_;
  std::shared_ptr<RingRecorder> recorder_ = std::make_shared<RingRecorder>();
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

TEST_F(AudioRingTest, ReportsTheMediaRateOfTheFramesHandedOver) {
  AudioRing ring = MakeRing();
  ring.Push(Ramp(480), MediaTime::Zero(), 2.0 * 1e6 / kRate);
  ring.Push(Ramp(480), MediaTime::FromSeconds(1), 0.5 * 1e6 / kRate);
  ReadFrames(ring, 480);
  EXPECT_NEAR(ring.LatestRead().media_rate, 2.0, 1e-9);
  ReadFrames(ring, 480);
  EXPECT_NEAR(ring.LatestRead().media_rate, 0.5, 1e-9);
}

TEST_F(AudioRingTest, ReportsAnUnknownMediaRateForUnscaledSegments) {
  AudioRing ring = MakeRing();
  ring.Push(Ramp(100), MediaTime::Zero(), 0.0);
  ReadFrames(ring, 50);
  EXPECT_EQ(ring.LatestRead().media_rate, 0.0);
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

TEST_F(AudioRingTest, ReadsAreRecordedAsContiguousSpansOfTheirSegments) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(480), MediaTime::Zero(), kPerFrame, 1);
  ring.Push(Ramp(480), MediaTime::FromMilliseconds(10), kPerFrame, 1);
  ring.Push(Ramp(480), MediaTime::FromSeconds(1), kPerFrame, 2);
  for (int read = 0; read < 4; ++read) {
    ReadFrames(ring, 300);
  }
  const std::vector<EvidenceRecord> records = recorder_->Records();
  struct Expected {
    uint64_t ticket;
    int64_t pts_us;
    int64_t duration_us;
    int64_t frames;
  };
  const std::vector<Expected> expected = {
      {1, 0, 6250, 300},     {1, 6250, 3750, 180}, {1, 10000, 2500, 120},
      {1, 12500, 6250, 300}, {1, 18750, 1250, 60}, {2, 1'000'000, 5000, 240}};
  ASSERT_EQ(records.size(), expected.size());
  for (size_t index = 0; index < expected.size(); ++index) {
    const EvidenceRecord& record = records[index];
    EXPECT_EQ(record.kind, EvidenceKind::kAudioRendered) << index;
    EXPECT_EQ(record.track_id, kTrack) << index;
    EXPECT_EQ(record.value, kRate) << index;
    EXPECT_EQ(record.ticket, expected[index].ticket) << index;
    EXPECT_EQ(record.media_time_us, expected[index].pts_us) << index;
    EXPECT_EQ(record.duration_us, expected[index].duration_us) << index;
    EXPECT_EQ(record.count, expected[index].frames) << index;
  }
}

TEST_F(AudioRingTest, ASpanLastsAsLongAsTheMediaItCarries) {
  for (const double stretch : {0.5, 2.0}) {
    recorder_ = std::make_shared<RingRecorder>();
    AudioRing ring = MakeRecordingRing();
    ring.Push(Ramp(960), MediaTime::Zero(), kPerFrame * stretch, 1);
    ReadFrames(ring, 480);
    ReadFrames(ring, 480);
    const std::vector<EvidenceRecord> records = recorder_->Records();
    ASSERT_EQ(records.size(), 2U) << stretch;
    EXPECT_EQ(records[0].duration_us, std::llround(480 * kPerFrame * stretch));
    EXPECT_EQ(records[0].media_time_us + records[0].duration_us,
              records[1].media_time_us)
        << stretch;
  }
}

TEST_F(AudioRingTest, AReadThatDrainsThePlayingRingRecordsAnUnderrun) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(100), MediaTime::FromSeconds(2), kPerFrame, 3);
  ReadFrames(ring, 160);
  std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].kind, EvidenceKind::kAudioRendered);
  EXPECT_EQ(records[0].count, 100);
  EXPECT_EQ(records[1].kind, EvidenceKind::kAudioSilence);
  EXPECT_EQ(records[1].detail,
            static_cast<uint8_t>(AudioSilenceReason::kUnderrun));
  EXPECT_EQ(records[1].count, 60);
  EXPECT_EQ(records[1].ticket, 3U);
  EXPECT_EQ(records[1].track_id, kTrack);
  EXPECT_EQ(records[1].value, kRate);
  EXPECT_EQ(records[1].media_time_us, 2'002'083);
  ReadFrames(ring, 160);
  records = recorder_->Records();
  ASSERT_EQ(records.size(), 3U);
  EXPECT_EQ(records[2].kind, EvidenceKind::kAudioSilence);
  EXPECT_EQ(records[2].count, 160);
  EXPECT_EQ(records[2].media_time_us, 2'002'083);
}

TEST_F(AudioRingTest, ARingThatHoldsNoAudioRecordsNothingWhilePaused) {
  AudioRing ring = MakeRecordingRing(48000, true);
  ReadFrames(ring, 160);
  EXPECT_TRUE(recorder_->Records().empty());
}

TEST_F(AudioRingTest, TheFadeOutOfAPauseIsRenderedAudioWithoutSilence) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(2000), MediaTime::Zero(), kPerFrame, 1);
  ReadFrames(ring, 100);
  ring.SetPaused(true);
  ReadFrames(ring, 1000);
  ReadFrames(ring, 1000);
  const std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_EQ(records.size(), 2U);
  for (const EvidenceRecord& record : records) {
    EXPECT_EQ(record.kind, EvidenceKind::kAudioRendered);
  }
  EXPECT_EQ(records[0].media_time_us + records[0].duration_us,
            records[1].media_time_us);
}

TEST_F(AudioRingTest, UnderrunsAreNotRecordedWhileTheirRecordingIsOff) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(100), MediaTime::Zero(), kPerFrame, 1);
  ring.SetRecordsUnderruns(false);
  ReadFrames(ring, 160);
  ReadFrames(ring, 160);
  ASSERT_EQ(recorder_->Records().size(), 1U);
  ring.SetRecordsUnderruns(true);
  ReadFrames(ring, 160);
  EXPECT_EQ(recorder_->Records().size(), 2U);
}

TEST_F(AudioRingTest, SilenceTheContinuityPlannerInsertedIsRecordedAsAGap) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(480), MediaTime::Zero(), kPerFrame, 1);
  ring.Push(Ramp(960), MediaTime::FromMilliseconds(10), kPerFrame, 1, true);
  ring.Push(Ramp(480), MediaTime::FromMilliseconds(30), kPerFrame, 1);
  ReadFrames(ring, 1920);
  const std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_EQ(records.size(), 3U);
  EXPECT_EQ(records[0].kind, EvidenceKind::kAudioRendered);
  EXPECT_EQ(records[1].kind, EvidenceKind::kAudioSilence);
  EXPECT_EQ(records[1].detail, static_cast<uint8_t>(AudioSilenceReason::kGap));
  EXPECT_EQ(records[1].count, 960);
  EXPECT_EQ(records[1].media_time_us, 10'000);
  EXPECT_EQ(records[2].kind, EvidenceKind::kAudioRendered);
  EXPECT_EQ(records[2].media_time_us, 30'000);
  EXPECT_EQ(records[0].media_time_us + records[0].duration_us,
            records[1].media_time_us);
}

TEST_F(AudioRingTest, UntimedAudioIsRecordedWithAnUnknownTime) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(100), MediaTime::Unknown(), kPerFrame, 1);
  ReadFrames(ring, 100);
  const std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records[0].media_time_us, kEvidenceUnknown);
  EXPECT_EQ(records[0].count, 100);
}

TEST_F(AudioRingTest, ClearedAudioLeavesNoRecordAndTheNextTicketStartsClean) {
  AudioRing ring = MakeRecordingRing();
  ring.Push(Ramp(480), MediaTime::Zero(), kPerFrame, 1);
  ReadFrames(ring, 100);
  ring.Clear();
  ring.Push(Ramp(480), MediaTime::FromSeconds(30), kPerFrame, 2);
  ReadFrames(ring, 480);
  const std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].ticket, 1U);
  EXPECT_EQ(records[0].count, 100);
  EXPECT_EQ(records[1].ticket, 2U);
  EXPECT_EQ(records[1].media_time_us, 30'000'000);
  EXPECT_EQ(records[1].count, 480);
}

TEST_F(AudioRingTest,
       AReaderRacingClearsAndPushesRecordsEveryGenerationInOrder) {
  constexpr uint64_t kGenerations = 200;
  AudioRing ring = MakeRecordingRing(4096);
  std::atomic<bool> done{false};
  std::thread reader([&] {
    std::vector<uint8_t> bytes(64 * kChannels * sizeof(float));
    while (!done.load()) {
      if (ring.Read(bytes) == 0) {
        std::this_thread::yield();
      }
    }
  });
  for (uint64_t ticket = 1; ticket <= kGenerations; ++ticket) {
    int64_t pushed = 0;
    for (int chunk = 0; chunk < 20; ++chunk) {
      const std::vector<float> samples = Ramp(37);
      size_t accepted = 0;
      while (accepted == 0) {
        accepted = ring.Push(samples, MediaTime::FromMicroseconds(pushed), 1.0,
                             ticket);
        if (accepted == 0) {
          std::this_thread::yield();
        }
      }
      pushed += static_cast<int64_t>(accepted);
    }
    ring.Clear();
  }
  const std::vector<float> tail = Ramp(37);
  while (ring.Push(tail, MediaTime::Zero(), 1.0, kGenerations + 1) == 0) {
    std::this_thread::yield();
  }
  while (ring.BufferedFrames() > 0) {
    std::this_thread::yield();
  }
  done = true;
  reader.join();
  uint64_t last_ticket = 0;
  int64_t next_us = 0;
  for (const EvidenceRecord& record : recorder_->Records()) {
    if (record.kind != EvidenceKind::kAudioRendered) {
      continue;
    }
    ASSERT_GE(record.ticket, last_ticket);
    ASSERT_GT(record.count, 0);
    if (record.ticket == last_ticket) {
      ASSERT_EQ(record.media_time_us, next_us);
    }
    last_ticket = record.ticket;
    next_us = record.media_time_us + record.duration_us;
  }
  EXPECT_GT(last_ticket, 0U);
}

}
}
