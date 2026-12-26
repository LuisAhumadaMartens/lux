#ifndef UMBRA_THEME_THEME_FILES_H_
#define UMBRA_THEME_THEME_FILES_H_

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace umbra::theme {

inline constexpr size_t kMaxTotalBytes = size_t{1} << 20;
inline constexpr size_t kMaxFiles = 512;
inline constexpr size_t kMaxBundleBytes = size_t{8} << 20;
inline constexpr size_t kMaxJsonNesting = 32;
inline constexpr size_t kMaxTokens = 4096;
inline constexpr size_t kMaxAliasChain = 16;
inline constexpr size_t kMaxFontFaceBytes = size_t{256} << 10;
inline constexpr size_t kMaxFontBytes = size_t{512} << 10;
inline constexpr size_t kMaxDiagnostics = 100;

enum class Severity { kError, kWarning };

struct Diagnostic {
  Severity severity = Severity::kError;
  std::string rule;
  std::string file;
  std::string member;
  std::string message;
};

using ThemeFiles = std::map<std::string, std::string>;

[[nodiscard]] bool HasErrors(const std::vector<Diagnostic>& diagnostics);
void Report(std::vector<Diagnostic>& diagnostics, Severity severity,
            std::string rule, std::string file, std::string member,
            std::string message);
void ReportRenderFailure(std::vector<Diagnostic>& diagnostics,
                         std::string message);

[[nodiscard]] bool IsJsonFile(std::string_view path);
[[nodiscard]] bool IsFontFile(std::string_view path);
[[nodiscard]] bool IsBinaryFile(std::string_view path);

bool CheckFiles(const ThemeFiles& files, std::vector<Diagnostic>& diagnostics);

}

#endif
