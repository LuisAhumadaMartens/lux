#include "lux/desktop_ui/desktop_theme.h"

#include <memory>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/embedded_themes.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"

namespace lux::desktop_ui {
namespace {

constexpr const char* kLayoutClass = "desktop";

}

umbra::theme::ThemeSelection DesktopSelection(const ThemeRequest& request) {
  return umbra::theme::ThemeSelection{
      .id = request.id,
      .options = request.options,
      .palette = umbra::theme::Palette::kSrgb,
      .require_signature = request.require_signature};
}

std::shared_ptr<const umbra::theme::ThemeLayout> SelectDesktopLayout(
    umbra::theme::ThemeFeed& feed, const std::string& name,
    std::vector<umbra::theme::Diagnostic>& diagnostics) {
  std::shared_ptr<const umbra::theme::ThemeLayout> layout =
      feed.SelectLayout(kLayoutClass, name, diagnostics);
  if (layout == nullptr && !name.empty()) {
    layout = feed.SelectLayout(kLayoutClass, {}, diagnostics);
  }
  return layout;
}

absl::StatusOr<DesktopTheme> OpenStartupTheme(
    const umbra::theme::ThemeStore& store, const ThemeRequest& request) {
  DesktopTheme theme;
  umbra::theme::ThemeSelection selection = DesktopSelection(request);
  theme.id = store.Resolve(selection);
  theme.feed = store.Open(selection, theme.diagnostics);
  theme.fell_back = theme.feed == nullptr;
  if (theme.feed == nullptr && !request.options.empty()) {
    selection.options = {};
    theme.feed = store.Open(selection, theme.diagnostics);
  }
  if (theme.feed == nullptr && !request.id.empty()) {
    selection.id = {};
    selection.options = request.options;
    theme.id = store.Resolve(selection);
    theme.feed = store.Open(selection, theme.diagnostics);
    if (theme.feed == nullptr && !request.options.empty()) {
      selection.options = {};
      theme.feed = store.Open(selection, theme.diagnostics);
    }
  }
  if (theme.feed == nullptr) {
    return absl::InternalError("No embedded theme can be loaded");
  }
  theme.layout =
      SelectDesktopLayout(*theme.feed, request.layout, theme.diagnostics);
  return theme;
}

absl::StatusOr<DesktopTheme> OpenDesktopTheme(const ThemeRequest& request) {
  const std::unique_ptr<umbra::theme::ThemeStore> store =
      umbra::theme::MakeEmbeddedThemeStore(umbra::theme::EmbeddedThemes());
  return OpenStartupTheme(*store, request);
}

}
