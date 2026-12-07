#ifndef LUX_DESKTOP_UI_DESKTOP_UI_H_
#define LUX_DESKTOP_UI_DESKTOP_UI_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "absl/status/statusor.h"
#include "lux/design_tokens/design_tokens.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/input_translator.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "umbra/player/text_track.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/machine.h"

namespace lux::desktop_ui {

struct DesktopUiOptions {
  design_tokens::Context context;
  design_tokens::Overrides overrides;
  Locale locale = Locale::kEnglish;
  SDL_Window* window = nullptr;
};

class DesktopUi {
 public:
  using EffectSink =
      std::function<void(const std::vector<umbra::ui::SequencedEffect>&)>;

  static absl::StatusOr<std::unique_ptr<DesktopUi>> Create(
      penumbra::desktop::GpuPresenter& presenter, umbra::ui::UiMachine& machine,
      const DesktopUiOptions& options);

  ~DesktopUi();
  DesktopUi(const DesktopUi&) = delete;
  DesktopUi& operator=(const DesktopUi&) = delete;

  void SetEffectSink(EffectSink sink) { sink_ = std::move(sink); }
  bool HandleEvent(const SDL_Event& event);
  bool Frame(std::int64_t now_us);
  bool Frame() { return Frame(machine_.NowMicros()); }

  [[nodiscard]] std::optional<std::int64_t> NextTimerDeadlineUs() const;
  [[nodiscard]] const Layout& GetLayout() const { return layout_; }
  [[nodiscard]] const DrawList& GetDrawList() const { return draw_list_; }
  [[nodiscard]] const design_tokens::Tokens& Tokens() const { return tokens_; }
  void SetTokens(const design_tokens::Context& context,
                 const design_tokens::Overrides& overrides);
  void SetCaptionCues(std::vector<umbra::player::TextCue> cues,
                      std::int64_t media_time_us);
  void SetCaptionPreferences(penumbra::CaptionPreferences preferences);
  void SetCaptionLayout(const CaptionLayoutOptions& options);

 private:
  struct PendingTimer {
    std::int64_t due_us = 0;
    umbra::ui::TimerFired timer;
  };

  struct PresentationGeometry {
    penumbra::desktop::PixelSize target;
    penumbra::desktop::PixelRect video;
    float density = 1.0F;

    friend bool operator==(const PresentationGeometry&,
                           const PresentationGeometry&) = default;
  };

  DesktopUi(penumbra::desktop::GpuPresenter& presenter,
            umbra::ui::UiMachine& machine, const DesktopUiOptions& options);

  void Dispatch(const std::vector<umbra::ui::Input>& inputs);
  void Apply(const std::vector<umbra::ui::SequencedEffect>& effects);
  [[nodiscard]] PresentationGeometry Geometry() const;
  bool ComposeFrame(const PresentationGeometry& geometry);

  penumbra::desktop::GpuPresenter& presenter_;
  umbra::ui::UiMachine& machine_;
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
  std::vector<umbra::player::TextCue> caption_cues_;
  std::int64_t caption_media_time_us_ = 0;
  penumbra::CaptionPreferences caption_preferences_;
  CaptionLayoutOptions caption_layout_;
  std::vector<PendingTimer> timers_;
  EffectSink sink_;
  bool animating_ = false;
};

}

#endif
