#ifndef UMBRA_ABR_LINK_METER_H_
#define UMBRA_ABR_LINK_METER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"

namespace umbra::abr {

struct LinkSample {
  std::uint64_t bytes = 0;
  absl::Duration busy_time = absl::ZeroDuration();
  absl::Duration time_to_first_byte = absl::ZeroDuration();
};

struct LinkTransferTiming {
  absl::Duration request_start = absl::ZeroDuration();
  absl::Duration response_start = absl::ZeroDuration();
  absl::Duration completion = absl::ZeroDuration();
  bool cache_hit = false;
  std::optional<penumbra::HttpNetworkInterval> network_interval = std::nullopt;
};

class LinkMeter {
 public:
  explicit LinkMeter(std::uint64_t min_sample_bytes = 16384);

  void OnBytes(std::uint64_t transfer, std::uint64_t bytes,
               absl::Duration arrival);
  [[nodiscard]] std::optional<LinkSample> OnComplete(
      std::uint64_t transfer, const LinkTransferTiming& timing);
  void OnAbandoned(std::uint64_t transfer, absl::Duration at);
  void Reset();

  [[nodiscard]] std::size_t ActiveTransfers() const { return active_.size(); }
  [[nodiscard]] std::uint64_t PendingBytes() const;

 private:
  struct Active {
    absl::Duration busy_from = absl::ZeroDuration();
    std::uint64_t window_bytes = 0;
  };

  struct Interval {
    std::uint64_t transfer = 0;
    absl::Duration begin = absl::ZeroDuration();
    absl::Duration end = absl::ZeroDuration();
  };

  struct PendingNetworkWindow {
    absl::Duration time_to_first_byte;
    std::set<std::uint64_t> transfers;
  };

  struct ClosedWindow {
    std::optional<absl::Duration> floor;
    absl::Duration end;
    absl::Duration time_to_first_byte = absl::ZeroDuration();
    std::uint64_t bytes = 0;
    std::vector<Interval> intervals;
    std::map<std::uint64_t, std::uint64_t> unclassified;
  };

  [[nodiscard]] absl::Duration Clip(absl::Duration at) const;
  [[nodiscard]] std::vector<Interval> OpenIntervals(absl::Duration now) const;
  bool WaitForNetworkIntervals(absl::Duration time_to_first_byte);
  void FinishWindow(absl::Duration time_to_first_byte);
  void FinishNetworkTransfer(std::uint64_t transfer);
  void CloseWindow(absl::Duration at, absl::Duration time_to_first_byte,
                   std::vector<Interval> intervals);
  [[nodiscard]] static absl::Duration UnionLength(
      std::vector<Interval> intervals);
  void Classify(std::uint64_t transfer, bool cache_hit,
                const std::optional<penumbra::HttpNetworkInterval>& network);
  [[nodiscard]] std::optional<LinkSample> Release();
  void CarryForward(ClosedWindow window);

  std::uint64_t min_sample_bytes_;
  std::optional<absl::Duration> floor_;
  std::uint64_t window_bytes_ = 0;
  std::map<std::uint64_t, Active> active_;
  std::vector<Interval> finished_;
  std::optional<PendingNetworkWindow> network_window_;
  std::deque<ClosedWindow> closed_;
};

}

#endif
