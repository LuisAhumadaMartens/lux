#include "umbra/observability/trace.h"

int main() {
  const int probe_value = 1;
#if LUX_TRACE_ENABLED
  umbra::observability::SetTraceCategoryMask(0x3FFF);
#endif
  LUX_TRACE(kNet, "trace_probe_unique_scope");
  LUX_TRACE_INSTANT(kManifest, "trace_probe_unique_instant");
  LUX_TRACE_COUNTER(kAbr, "trace_probe_unique_counter", probe_value);
#if LUX_TRACE_ENABLED
  return umbra::observability::FormatTrace(umbra::observability::DumpTrace())
                 .empty()
             ? 1
             : 0;
#else
  return 0;
#endif
}
