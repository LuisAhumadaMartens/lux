#include "umbra/pipeline/output_conditions_tracker.h"

#include "penumbra/interface/port_types.h"

namespace umbra::pipeline {

void OutputConditionsTracker::Reset() {
  conditions_ = {};
  overload_lowered_ = false;
}

bool OutputConditionsTracker::Observe(
    const penumbra::OutputConditions& reported) {
  const penumbra::OutputConditions previous = conditions_;
  if (reported.display_width > 0 && reported.display_height > 0) {
    conditions_.display_width = reported.display_width;
    conditions_.display_height = reported.display_height;
  }
  if (reported.overload_height > 0 &&
      (conditions_.overload_height == 0 ||
       reported.overload_height < conditions_.overload_height)) {
    conditions_.overload_height = reported.overload_height;
    overload_lowered_ = true;
  }
  return conditions_ != previous;
}

}
