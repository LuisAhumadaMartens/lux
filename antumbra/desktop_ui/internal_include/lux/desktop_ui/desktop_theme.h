#ifndef LUX_DESKTOP_UI_DESKTOP_THEME_H_
#define LUX_DESKTOP_UI_DESKTOP_THEME_H_

#include <memory>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"

namespace lux::desktop_ui {

struct ThemeRequest {
  std::string id;
  std::vector<std::string> options;
  std::string layout;
  bool require_signature = false;

  friend bool operator==(const ThemeRequest&, const ThemeRequest&) = default;
};

struct DesktopTheme {
  std::string id;
  std::shared_ptr<umbra::theme::ThemeFeed> feed;
  std::shared_ptr<const umbra::theme::ThemeLayout> layout;
  std::vector<umbra::theme::Diagnostic> diagnostics;
  bool fell_back = false;
};

[[nodiscard]] umbra::theme::ThemeSelection DesktopSelection(
    const ThemeRequest& request);

[[nodiscard]] std::shared_ptr<const umbra::theme::ThemeLayout>
SelectDesktopLayout(umbra::theme::ThemeFeed& feed, const std::string& name,
                    std::vector<umbra::theme::Diagnostic>& diagnostics);

[[nodiscard]] absl::StatusOr<DesktopTheme> OpenStartupTheme(
    const umbra::theme::ThemeStore& store, const ThemeRequest& request);

[[nodiscard]] absl::StatusOr<DesktopTheme> OpenDesktopTheme(
    const ThemeRequest& request);

}

#endif
