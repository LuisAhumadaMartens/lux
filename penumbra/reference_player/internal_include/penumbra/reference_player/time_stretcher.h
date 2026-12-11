#ifndef PENUMBRA_REFERENCE_PLAYER_TIME_STRETCHER_H_
#define PENUMBRA_REFERENCE_PLAYER_TIME_STRETCHER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

#include "penumbra/interface/media_time.h"

namespace penumbra {

struct StretchedBlock {
  std::vector<float> samples;
  MediaTime content_start = MediaTime::Unknown();
  TimeDelta content_duration = TimeDelta::Zero();
};

enum class StretchFinish : uint8_t {
  kZeroPad,
  kContinueRaw,
};

class TimeStretcher final {
 public:
  static constexpr double kMinimumRate = 0.25;
  static constexpr double kMaximumRate = 4.0;

  TimeStretcher(int32_t sample_rate, int32_t channel_count);

  void SetRate(double rate);
  [[nodiscard]] double Rate() const { return rate_; }
  [[nodiscard]] bool Active() const { return primed_ || !input_.empty(); }
  [[nodiscard]] int32_t WindowFrames() const { return window_; }
  [[nodiscard]] int32_t SearchFrames() const { return search_; }

  void Push(std::span<const float> samples, MediaTime start);
  [[nodiscard]] StretchedBlock Pull();
  [[nodiscard]] StretchedBlock Finish(StretchFinish mode);
  void Reset();

 private:
  struct Anchor {
    int64_t frame = 0;
    MediaTime time = MediaTime::Unknown();
  };

  struct Cursor {
    StretchedBlock* block = nullptr;
    double first_position = 0.0;
    double last_position = 0.0;
    bool started = false;
  };

  [[nodiscard]] int64_t FrameCountOf(const std::vector<float>& samples) const;
  [[nodiscard]] int64_t FrameCount() const;
  [[nodiscard]] int64_t Total() const { return origin_ + FrameCount(); }
  [[nodiscard]] MediaTime TimeAt(double position) const;
  [[nodiscard]] std::ptrdiff_t Samples(int64_t frames) const;
  [[nodiscard]] int64_t BestCandidate(int64_t lowest, int64_t highest) const;
  void AppendCrossfade(std::vector<float>& out, int64_t candidate,
                       int64_t frames, int64_t fade) const;
  [[nodiscard]] double LeadAfter(int64_t frames) const;
  [[nodiscard]] int64_t FramesToReach(double end_position) const;
  [[nodiscard]] bool StepReady() const;
  void HandOver(Cursor& cursor) const;
  void Run(Cursor& cursor, double end_position);
  void EmitFirst(Cursor& cursor, int64_t frames);
  void EmitStep(Cursor& cursor, int64_t frames);
  void Begin(Cursor& cursor, double position) const;
  void End(Cursor& cursor) const;
  void Trim();
  void Clear();

  int32_t sample_rate_;
  size_t channels_;
  int32_t window_;
  int32_t overlap_;
  int32_t search_;
  double rate_ = 1.0;
  std::vector<float> input_;
  int64_t origin_ = 0;
  std::deque<Anchor> anchors_;
  std::vector<float> tail_;
  bool primed_ = false;
  double ideal_ = 0.0;
  double content_position_ = 0.0;
  double lead_ = 0.0;
  double label_position_ = 0.0;
};

}

#endif
