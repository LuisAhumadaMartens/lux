#ifndef PENUMBRA_REFERENCE_PLAYER_AUDIO_RING_H_
#define PENUMBRA_REFERENCE_PLAYER_AUDIO_RING_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "penumbra/interface/components.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {

struct AudioReadRecord {
  uint64_t sequence = 0;
  MediaTime media_time = MediaTime::Unknown();
  int64_t frames = 0;
  int64_t observed_at_us = 0;
  double media_rate = 0.0;
};

struct AudioRecording {
  std::shared_ptr<EvidenceRecorder> recorder;
  uint32_t track_id = 0;
};

class AudioRing final : public AudioSource {
 public:
  static constexpr size_t kSegmentSlots = 4096;

  AudioRing(size_t channels, size_t capacity_frames, int32_t sample_rate,
            bool paused, std::function<int64_t()> monotonic_micros,
            AudioRecording recording = {});

  size_t Push(std::span<const float> samples, MediaTime start,
              double media_microseconds_per_frame, uint64_t ticket = 0,
              bool silence = false) noexcept;
  size_t Read(std::span<uint8_t> destination) noexcept override;
  void Clear() noexcept;
  void SetPaused(bool paused) noexcept;
  void SetRecordsUnderruns(bool records) noexcept;

  [[nodiscard]] AudioReadRecord LatestRead() const noexcept;
  [[nodiscard]] size_t BufferedFrames() const noexcept;
  [[nodiscard]] size_t CapacityFrames() const noexcept {
    return capacity_frames_;
  }
  [[nodiscard]] bool Starved() const noexcept;
  [[nodiscard]] bool Paused() const noexcept;
  [[nodiscard]] uint64_t ReadCalls() const noexcept;
  [[nodiscard]] uint64_t DroppedFrames() const noexcept;

 private:
  struct Segment {
    std::atomic<int64_t> start_frame{0};
    std::atomic<int64_t> media_us{0};
    std::atomic<double> microseconds_per_frame{0.0};
    std::atomic<uint64_t> ticket{0};
    std::atomic<bool> silence{false};
  };

  struct Located {
    uint64_t index = 0;
    int64_t start_frame = 0;
    int64_t media_us = 0;
    double microseconds_per_frame = 0.0;
    uint64_t ticket = 0;
    bool silence = false;
    bool valid = false;
  };

  [[nodiscard]] int64_t NowMicros() const noexcept;
  [[nodiscard]] Located Locate(int64_t frame) noexcept;
  [[nodiscard]] static MediaTime TimeIn(const Located& located,
                                        int64_t frame) noexcept;
  [[nodiscard]] MediaTime MediaTimeAt(int64_t frame) noexcept;
  void RecordRead(int64_t first_frame, size_t count, size_t wanted,
                  bool paused) noexcept;
  [[nodiscard]] double MediaRateAt(int64_t frame) noexcept;
  void Publish(MediaTime media_time, int64_t frames, int64_t observed_at_us,
               double media_rate) noexcept;

  size_t channels_;
  int32_t sample_rate_;
  size_t capacity_frames_;
  size_t fade_frames_;
  std::function<int64_t()> monotonic_micros_;
  std::vector<float> samples_;
  std::vector<Segment> segments_;
  AudioRecording recording_;

  std::atomic<uint64_t> head_{0};
  std::atomic<uint64_t> tail_{0};
  std::atomic<uint64_t> segment_head_{0};
  std::atomic<uint64_t> dropped_frames_{0};
  std::atomic<uint64_t> read_calls_{0};
  std::atomic<bool> paused_{false};
  std::atomic<bool> starved_{false};
  std::atomic<bool> records_underruns_{true};

  std::atomic<uint64_t> record_sequence_{0};
  std::atomic<int64_t> record_media_us_{0};
  std::atomic<int64_t> record_frames_{0};
  std::atomic<int64_t> record_observed_us_{0};
  std::atomic<double> record_media_rate_{0.0};

  uint64_t segment_hint_ = 0;
  float gain_ = 1.0F;
};

}

#endif
