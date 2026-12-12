#ifndef LUX_DESKTOP_UI_DESKTOP_UI_H_
#define LUX_DESKTOP_UI_DESKTOP_UI_H_

#include <SDL3/SDL_events.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "absl/status/statusor.h"
#include "lux/design_tokens/design_tokens.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/input_translator.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "umbra/player/text_track.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {

struct DesktopUiOptions {
  design_tokens::Context context;
  design_tokens::Overrides overrides;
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

  bool HandleEvent(const SDL_Event& event);
  bool Frame(std::int64_t now_us);
  bool Frame() { return Frame(driver_.NowMicros()); }

  [[nodiscard]] const Layout& GetLayout() const { return layout_; }
  [[nodiscard]] const DrawList& GetDrawList() const { return draw_list_; }
  [[nodiscard]] const design_tokens::Tokens& Tokens() const { return tokens_; }
  void SetTokens(const design_tokens::Context& context,
                 const design_tokens::Overrides& overrides);
  void SetCaptionFonts(CaptionFontAttachments attachments);
  void SetCaptionCues(std::vector<umbra::player::TextCue> cues,
                      std::int64_t media_time_us);
  void SetCaptionPreferences(penumbra::CaptionPreferences preferences);
  void SetCaptionLayout(const CaptionLayoutOptions& options);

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
  bool ComposeFrame(const PresentationGeometry& geometry);

  penumbra::desktop::WindowPresenter& presenter_;
  umbra::ui::UiDriver& driver_;
  DesktopUiOptions options_;
  design_tokens::Tokens tokens_;
  StringCatalogue catalogue_;
  std::shared_ptr<const FontFace> shared_face_;
  std::unique_ptr<TextShaper> shaper_;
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
  std::int64_t caption_media_time_us_ = 0;
  penumbra::CaptionPreferences caption_preferences_;
  CaptionLayoutOptions caption_layout_;
  bool animating_ = false;
};

}

#endif
