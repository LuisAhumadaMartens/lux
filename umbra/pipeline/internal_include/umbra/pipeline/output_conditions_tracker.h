#ifndef UMBRA_PIPELINE_OUTPUT_CONDITIONS_TRACKER_H_
#define UMBRA_PIPELINE_OUTPUT_CONDITIONS_TRACKER_H_

#include "penumbra/interface/port_types.h"

namespace umbra::pipeline {

class OutputConditionsTracker {
 public:
  void Reset();
  bool Observe(const penumbra::OutputConditions& reported);
  [[nodiscard]] const penumbra::OutputConditions& Current() const {
    return conditions_;
  }

 private:
  penumbra::OutputConditions conditions_;
};

}

#endif
