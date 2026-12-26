#ifndef LUX_DESKTOP_UI_DESKTOP_UI_H_
#define LUX_DESKTOP_UI_DESKTOP_UI_H_

#include <SDL3/SDL_events.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/accessibility_bridge.h"
#include "lux/desktop_ui/accessibility_publisher.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/input_translator.h"
#include "lux/desktop_ui/interface_fonts.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/system_fallback.h"
#include "lux/desktop_ui/text_shaper.h"
#include "lux/desktop_ui/theme_animator.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/system_fonts.h"
#include "umbra/player/text_track.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {

struct DesktopUiOptions {
  std::shared_ptr<umbra::theme::ThemeFeed> theme;
  umbra::theme::Contexts contexts;
  Locale locale = Locale::kEnglish;
};

class DesktopUi {
 public:
  static absl::StatusOr<std::unique_ptr<DesktopUi>> Create(
      penumbra::desktop::WindowPresenter& presenter,
      umbra::ui::UiDriver& driver, const DesktopUiOptions& options);

  ~DesktopUi();
  DesktopUi(const DesktopUi&) = delete;
  DesktopUi& operator=(const DesktopUi&) = delete;

  bool HandleEvent(const SDL_Event& event,
                   std::span<const std::string> seek_devices = {});
  bool Frame(std::int64_t now_us);
  bool Frame() { return Frame(driver_.NowMicros()); }

  [[nodiscard]] const Layout& GetLayout() const { return layout_; }
  [[nodiscard]] const DrawList& GetDrawList() const { return draw_list_; }
  [[nodiscard]] const Style& CurrentStyle() const { return style_; }
  [[nodiscard]] const std::string& ThemeId() const { return theme_id_; }
  [[nodiscard]] const umbra::theme::Contexts& Contexts() const {
    return options_.contexts;
  }
  [[nodiscard]] umbra::theme::Palette ThemePalette() const { return palette_; }
  absl::Status SetTheme(std::shared_ptr<umbra::theme::ThemeFeed> theme,
                        const umbra::theme::Contexts& contexts);
  void SetReducedMotion(bool reduced);
  absl::Status SetInterfaceFont(std::vector<std::uint8_t> data);
  absl::Status SetSystemFont(std::vector<std::uint8_t> data);
  absl::Status SetSystemFontProvider(
      std::shared_ptr<const penumbra::SystemFontProvider> provider);
  void SetCaptionFonts(CaptionFontAttachments attachments);
  void SetCaptionCues(std::vector<umbra::player::TextCue> cues,
                      std::int64_t media_time_us,
                      std::vector<std::string> languages = {},
                      std::vector<std::string> tracks = {});
  void SetCaptionBitmaps(
      std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps);
  void SetCaptionPreferences(penumbra::CaptionPreferences preferences);
  void SetCaptionLayout(const CaptionLayoutOptions& options);
  void SetAccessibilityBridge(std::unique_ptr<AccessibilityBridge> bridge);
  bool HandleAccessibilityRequest(const AccessibilityRequest& request);

 private:
  struct PresentationGeometry {
    penumbra::desktop::PixelSize target;
    penumbra::desktop::PixelRect video;
    float density = 1.0F;

    friend bool operator==(const PresentationGeometry&,
                           const PresentationGeometry&) = default;
  };

  DesktopUi(penumbra::desktop::WindowPresenter& presenter,
            umbra::ui::UiDriver& driver, const DesktopUiOptions& options);

  [[nodiscard]] PresentationGeometry Geometry() const;
  void FollowTarget(const penumbra::desktop::OverlayTargetInfo& target);
  bool FollowGamut(penumbra::desktop::OverlayGamut gamut);
  bool ComposeFrame(const PresentationGeometry& geometry);
  void ReportAnimatedSlots();
  [[nodiscard]] float ChromeAlpha();
  absl::Status ApplyInterfaceFonts(
      std::shared_ptr<const std::vector<std::uint8_t>> inherited,
      std::shared_ptr<const std::vector<std::uint8_t>> system);

  penumbra::desktop::WindowPresenter& presenter_;
  umbra::ui::UiDriver& driver_;
  DesktopUiOptions options_;
  std::string theme_id_;
  umbra::theme::Palette palette_ = umbra::theme::Palette::kSrgb;
  penumbra::desktop::OverlayGamut gamut_ =
      penumbra::desktop::OverlayGamut::kSrgb;
  std::string icons_body_;
  Style style_;
  ThemeAnimator animator_;
  std::uint16_t animated_slots_ = 0;
  std::uint16_t reduced_animation_slots_ = 0;
  StringCatalogue catalogue_;
  std::shared_ptr<const std::vector<std::uint8_t>> inherited_font_;
  std::shared_ptr<const std::vector<std::uint8_t>> system_font_;
  std::shared_ptr<const penumbra::SystemFontProvider> system_font_provider_;
  std::shared_ptr<const SystemFallback> system_fallback_;
  std::vector<std::string> caption_languages_;
  std::shared_ptr<const FontFace> shared_face_;
  std::shared_ptr<TextShaper> shaper_;
  std::shared_ptr<UiOverlayBuilder> overlay_;
  InputTranslator translator_;
  ChromeFade fade_;
  std::shared_ptr<const umbra::ui::ViewModel> snapshot_;
  Layout layout_;
  DrawList draw_list_;
  PresentationGeometry geometry_;
  std::int64_t frame_time_us_ = 0;
  std::shared_ptr<CaptionFonts> caption_fonts_ =
      std::make_shared<CaptionFonts>(nullptr);
  std::vector<umbra::player::TextCue> caption_cues_;
  std::vector<std::shared_ptr<const umbra::player::BitmapCue>> caption_bitmaps_;
  std::int64_t caption_media_time_us_ = 0;
  penumbra::CaptionPreferences caption_preferences_;
  CaptionLayoutOptions caption_layout_;
  std::unique_ptr<CaptionMotions> caption_motions_;
  std::vector<std::string> caption_tracks_;
  std::unique_ptr<AccessibilityPublisher> accessibility_;
  bool animating_ = false;
};

}

#endif
