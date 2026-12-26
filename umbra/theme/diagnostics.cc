#include <algorithm>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

#include "umbra/theme/theme_files.h"

namespace umbra::theme {

bool HasErrors(const std::vector<Diagnostic>& diagnostics) {
  return std::ranges::any_of(diagnostics, [](const Diagnostic& diagnostic) {
    return diagnostic.severity == Severity::kError;
  });
}

void Report(std::vector<Diagnostic>& diagnostics, Severity severity,
            std::string rule, std::string file, std::string member,
            std::string message) {
  Diagnostic diagnostic{.severity = severity,
                        .rule = std::move(rule),
                        .file = std::move(file),
                        .member = std::move(member),
                        .message = std::move(message)};
  if (diagnostics.size() < kMaxDiagnostics) {
    diagnostics.push_back(std::move(diagnostic));
    return;
  }
  if (diagnostics.size() == kMaxDiagnostics) {
    diagnostics.push_back(
        Diagnostic{.severity = Severity::kWarning,
                   .rule = "theme.diagnostics.truncated",
                   .file = "",
                   .member = "",
                   .message = "further diagnostics are not listed"});
  }
  if (severity != Severity::kError) {
    return;
  }
  const auto marker = std::prev(diagnostics.end());
  const auto warning =
      std::find_if(std::make_reverse_iterator(marker), diagnostics.rend(),
                   [](const Diagnostic& listed) {
                     return listed.severity == Severity::kWarning;
                   });
  if (warning != diagnostics.rend()) {
    std::rotate(std::prev(warning.base()), warning.base(), marker);
    *std::prev(marker) = std::move(diagnostic);
  }
}

void ReportRenderFailure(std::vector<Diagnostic>& diagnostics,
                         std::string message) {
  Report(diagnostics, Severity::kError, "theme.selection.render", "theme.json",
         "", std::move(message));
}

}
