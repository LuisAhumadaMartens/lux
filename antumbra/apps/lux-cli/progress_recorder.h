#ifndef LUX_CLI_PROGRESS_RECORDER_H_
#define LUX_CLI_PROGRESS_RECORDER_H_

#include <cstddef>
#include <iomanip>
#include <ostream>

namespace lux::cli {

class ProgressRecorder {
 public:
  void Record(double position_seconds, double duration_seconds) {
    if (events_ > 0 && position_seconds < last_seconds_) {
      monotonic_ = false;
    }
    ++events_;
    last_seconds_ = position_seconds;
    duration_seconds_ = duration_seconds;
  }

  [[nodiscard]] std::size_t Events() const { return events_; }
  [[nodiscard]] bool Monotonic() const { return monotonic_; }
  [[nodiscard]] double LastSeconds() const { return last_seconds_; }
  [[nodiscard]] double DurationSeconds() const { return duration_seconds_; }

  void Print(std::ostream& output) const {
    const auto flags = output.flags();
    const auto precision = output.precision();
    output << "timeupdate_events=" << events_ << '\n'
           << "timeupdate_monotonic=" << (monotonic_ ? "true" : "false") << '\n'
           << std::fixed << std::setprecision(3)
           << "timeupdate_last_seconds=" << last_seconds_ << '\n'
           << "duration_seconds=" << duration_seconds_ << '\n';
    output.flags(flags);
    output.precision(precision);
  }

 private:
  std::size_t events_ = 0;
  bool monotonic_ = true;
  double last_seconds_ = 0.0;
  double duration_seconds_ = 0.0;
};

}

#endif
