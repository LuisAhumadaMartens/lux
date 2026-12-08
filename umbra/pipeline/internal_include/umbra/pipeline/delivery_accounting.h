#ifndef UMBRA_PIPELINE_DELIVERY_ACCOUNTING_H_
#define UMBRA_PIPELINE_DELIVERY_ACCOUNTING_H_

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "umbra/observability/metrics.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {

class DeliveryAccounting {
 public:
  explicit DeliveryAccounting(bool has_video);

  [[nodiscard]] std::vector<observability::MetricsEvent> Account(
      uint32_t track_id, const DeliveredMedia& media);
  void Reset(bool has_video);

 private:
  struct Delivered {
    std::string rendition_id;
    int64_t bitrate_bps = 0;
  };

  bool has_video_;
  std::map<uint32_t, Delivered> last_;
};

}

#endif
