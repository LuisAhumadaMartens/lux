#ifndef UMBRA_MANIFEST_REFRESH_H_
#define UMBRA_MANIFEST_REFRESH_H_

#include <functional>
#include <memory>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "umbra/manifest/presentation.h"

namespace umbra::manifest {

[[nodiscard]] bool HlsDateRangeEndOnNextValid(const HlsDateRange& range);

[[nodiscard]] absl::Status MergeHlsDateRange(
    const HlsDateRange& previous, HlsDateRange& next, bool strict,
    const std::function<void(std::string_view)>& warning_sink = {});

[[nodiscard]] absl::StatusOr<std::shared_ptr<const Presentation>>
RefreshPresentation(
    const std::shared_ptr<const Presentation>& previous, Presentation next,
    const std::function<void(std::string_view)>& warning_sink = {});

[[nodiscard]] std::shared_ptr<const Presentation> JoinHlsMediaPeriods(
    const std::shared_ptr<const Presentation>& presentation);

}

#endif
