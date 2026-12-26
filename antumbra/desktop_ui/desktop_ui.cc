#include "lux/desktop_ui/desktop_ui.h"

#include <SDL3/SDL_events.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/accessibility_bridge.h"
#include "lux/desktop_ui/accessibility_publisher.h"
#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_theme.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/interface_fonts.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/overlay_builder.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/system_fallback.h"
#include "lux/desktop_ui/theme_animator.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/system_fonts.h"
#include "umbra/player/text_track.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/section_decode.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/animation.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

absl::StatusOr<Style> MediaStyleOf(umbra::theme::ThemeFeed& theme,
                                   umbra::theme::Palette palette,
                                   const umbra::theme::Contexts& contexts,
                                   const Style& selected) {
  umbra::theme::Contexts media = contexts;
  media.scheme = umbra::theme::kMediaScheme;
  std::vector<umbra::theme::Diagnostic> diagnostics;
  if (media == contexts) {
    return selected;
  }
  if (!theme.Select(palette, media, diagnostics)) {
    return absl::InvalidArgumentError(
        diagnostics.empty()
            ? std::string("The media colours cannot be resolved")
            : diagnostics.front().message);
  }
  const absl::StatusOr<Style> colours = StyleOf(theme, palette);
  if (!theme.Select(palette, contexts, diagnostics)) {
    return absl::InternalError("The theme cannot be resolved again");
  }
  if (!colours.ok()) {
    return colours.status();
  }
  return WithColoursOf(selected, *colours);
}

umbra::theme::Palette PaletteFor(penumbra::desktop::OverlayGamut gamut) {
  switch (gamut) {
    case penumbra::desktop::OverlayGamut::kDisplayP3:
      return umbra::theme::Palette::kDisplayP3;
    case penumbra::desktop::OverlayGamut::kRec2020:
      return umbra::theme::Palette::kRec2020;
    case penumbra::desktop::OverlayGamut::kSrgb:
      break;
  }
  return umbra::theme::Palette::kSrgb;
}

std::uint16_t SlotBits(const umbra::theme::AnimationMap& animations) {
  std::uint16_t bits = 0;
  for (std::size_t index = 0; index < umbra::ui::kAnimationSlotCount; ++index) {
    const auto slot = static_cast<umbra::ui::AnimationSlot>(index);
    if (animations.contains(std::string(umbra::ui::AnimationSlotName(slot)))) {
      bits |= umbra::ui::AnimationSlotBit(slot);
    }
  }
  return bits;
}

absl::StatusOr<umbra::theme::AnimationMap> AnimationsOf(
    const umbra::theme::ThemeFeed& theme) {
  return umbra::theme::DecodeAnimationsSection(theme.Bodies().at(
      static_cast<std::size_t>(umbra::theme::ThemeSection::kAnimations)));
}

absl::StatusOr<std::shared_ptr<const ThemeSources>> SourcesOf(
    const std::string& icons, umbra::theme::AnimationMap animations,
    std::uint16_t slots, bool reduced_motion, umbra::theme::Palette palette) {
  if (slots == 0) {
    return std::shared_ptr<const ThemeSources>();
  }
  absl::StatusOr<umbra::theme::IconMap> drawings =
      umbra::theme::DecodeIconsSection(icons);
  if (!drawings.ok()) {
    return drawings.status();
  }
  absl::StatusOr<umbra::theme::IconMap> decorations =
      umbra::theme::DecodeDecorationsSection(icons);
  if (!decorations.ok()) {
    return decorations.status();
  }
  auto sources = std::make_shared<ThemeSources>();
  sources->icons = *std::move(drawings);
  sources->decorations = *std::move(decorations);
  for (std::size_t index = 0; index < umbra::ui::kAnimationSlotCount; ++index) {
    const auto slot = static_cast<umbra::ui::AnimationSlot>(index);
    if ((slots & umbra::ui::AnimationSlotBit(slot)) != 0) {
      sources->slots.emplace(umbra::ui::AnimationSlotName(slot));
    }
  }
  sources->animations = std::move(animations);
  sources->reduced_motion = reduced_motion;
  sources->palette = palette;
  return std::shared_ptr<const ThemeSources>(std::move(sources));
}

}

absl::StatusOr<std::unique_ptr<DesktopUi>> DesktopUi::Create(
    penumbra::desktop::WindowPresenter& presenter, umbra::ui::UiDriver& driver,
    const DesktopUiOptions& options) {
  std::unique_ptr<DesktopUi> ui(new DesktopUi(presenter, driver, options));
  absl::StatusOr<InterfaceFonts> fonts = BuildInterfaceFonts(nullptr, nullptr);
  if (!fonts.ok()) {
    return fonts.status();
  }
  ui->shared_face_ = fonts->face;
  ui->shaper_ = fonts->shaper;
  absl::StatusOr<std::shared_ptr<UiOverlayBuilder>> overlay =
      UiOverlayBuilder::Create(ui->shared_face_);
  if (!overlay.ok()) {
    return overlay.status();
  }
  ui->overlay_ = *std::move(overlay);
  ui->overlay_->SetInterfaceFaces(fonts->face, fonts->system_face);
  std::shared_ptr<umbra::theme::ThemeFeed> theme = options.theme;
  if (theme == nullptr) {
    absl::StatusOr<DesktopTheme> opened = OpenDesktopTheme(ThemeRequest{});
    if (!opened.ok()) {
      return opened.status();
    }
    theme = std::move(opened->feed);
  }
  if (absl::Status themed = ui->SetTheme(std::move(theme), options.contexts);
      !themed.ok()) {
    return themed;
  }
  ui->overlay_->SetBeforeBuild(
      [view = ui.get()](const penumbra::desktop::OverlayTargetInfo& target) {
        view->FollowTarget(target);
      });
  presenter.SetOverlaySource(ui->overlay_);
  return ui;
}

DesktopUi::DesktopUi(penumbra::desktop::WindowPresenter& presenter,
                     umbra::ui::UiDriver& driver,
                     const DesktopUiOptions& options)
    : presenter_(presenter),
      driver_(driver),
      options_(options),
      catalogue_(options.locale) {}

DesktopUi::~DesktopUi() {
  if (overlay_ != nullptr) {
    overlay_->SetBeforeBuild({});
  }
  presenter_.SetOverlaySource(nullptr);
}

absl::Status DesktopUi::SetTheme(std::shared_ptr<umbra::theme::ThemeFeed> theme,
                                 const umbra::theme::Contexts& contexts) {
  if (theme == nullptr) {
    return absl::InvalidArgumentError("A theme is required");
  }
  std::vector<umbra::theme::Diagnostic> diagnostics;
  umbra::theme::Contexts opposite = contexts;
  opposite.reduced_motion = !contexts.reduced_motion;
  umbra::theme::AnimationMap other_motion;
  if (theme->Select(palette_, opposite, diagnostics)) {
    absl::StatusOr<umbra::theme::AnimationMap> decoded = AnimationsOf(*theme);
    if (!decoded.ok()) {
      return decoded.status();
    }
    other_motion = *std::move(decoded);
  }
  diagnostics.clear();
  if (!theme->Select(palette_, contexts, diagnostics)) {
    return absl::InvalidArgumentError(
        diagnostics.empty() ? std::string("The theme cannot be resolved")
                            : diagnostics.front().message);
  }
  const umbra::theme::SectionBodies& bodies = theme->Bodies();
  const auto body =
      [&bodies](umbra::theme::ThemeSection section) -> const std::string& {
    return bodies.at(static_cast<std::size_t>(section));
  };
  absl::StatusOr<std::string> id =
      umbra::theme::DecodeThemeId(body(umbra::theme::ThemeSection::kPalette));
  if (!id.ok()) {
    return id.status();
  }
  const absl::StatusOr<Style> style = StyleOf(*theme, palette_);
  if (!style.ok()) {
    return style.status();
  }
  const absl::StatusOr<Style> media_style =
      MediaStyleOf(*theme, palette_, contexts, *style);
  if (!media_style.ok()) {
    return media_style.status();
  }
  absl::StatusOr<umbra::theme::AnimationMap> animations = AnimationsOf(*theme);
  if (!animations.ok()) {
    return animations.status();
  }
  const std::string& icons = body(umbra::theme::ThemeSection::kIcons);
  const std::uint16_t current = SlotBits(*animations);
  const std::uint16_t other = SlotBits(other_motion);
  absl::StatusOr<std::shared_ptr<const ThemeSources>> sources =
      SourcesOf(icons, *std::move(animations), current | other,
                contexts.reduced_motion, palette_);
  if (!sources.ok()) {
    return sources.status();
  }
  if (icons != icons_body_) {
    const absl::StatusOr<umbra::theme::IconMap> decoded =
        umbra::theme::DecodeIconsSection(icons);
    if (!decoded.ok()) {
      return decoded.status();
    }
    if (absl::Status drawn = overlay_->SetIcons(*decoded); !drawn.ok()) {
      return drawn;
    }
    icons_body_ = icons;
  }
  options_.theme = std::move(theme);
  options_.contexts = contexts;
  theme_id_ = *std::move(id);
  style_ = *style;
  media_style_ = *media_style;
  animator_.SetTheme(*std::move(sources));
  animated_slots_ = current | other;
  reduced_animation_slots_ = contexts.reduced_motion ? current : other;
  ReportAnimatedSlots();
  return absl::OkStatus();
}

void DesktopUi::FollowTarget(
    const penumbra::desktop::OverlayTargetInfo& target) {
  const bool restyled = FollowGamut(target.gamut);
  const PresentationGeometry geometry = Geometry();
  if (snapshot_ != nullptr && (restyled || geometry != geometry_)) {
    ComposeFrame(geometry);
  }
}

bool DesktopUi::FollowGamut(penumbra::desktop::OverlayGamut gamut) {
  if (gamut == gamut_) {
    return false;
  }
  gamut_ = gamut;
  const umbra::theme::Palette previous =
      std::exchange(palette_, PaletteFor(gamut));
  if (palette_ == previous) {
    return false;
  }
  if (SetTheme(options_.theme, options_.contexts).ok()) {
    return true;
  }
  palette_ = previous;
  static_cast<void>(SetTheme(options_.theme, options_.contexts));
  return true;
}

void DesktopUi::ReportAnimatedSlots() {
  umbra::ui::UiConfig config = driver_.Config();
  config.animated_slots = animated_slots_;
  config.reduced_animation_slots = reduced_animation_slots_;
  driver_.SetConfig(std::move(config));
}

void DesktopUi::SetReducedMotion(bool reduced) {
  if (options_.contexts.reduced_motion == reduced) {
    return;
  }
  umbra::theme::Contexts contexts = options_.contexts;
  contexts.reduced_motion = reduced;
  static_cast<void>(SetTheme(options_.theme, contexts));
}

absl::Status DesktopUi::ApplyInterfaceFonts(
    std::shared_ptr<const std::vector<std::uint8_t>> inherited,
    std::shared_ptr<const std::vector<std::uint8_t>> system) {
  absl::StatusOr<InterfaceFonts> fonts =
      BuildInterfaceFonts(inherited, system, system_fallback_);
  if (!fonts.ok()) {
    return fonts.status();
  }
  inherited_font_ = std::move(inherited);
  system_font_ = std::move(system);
  shared_face_ = fonts->face;
  shaper_ = fonts->shaper;
  overlay_->SetInterfaceFaces(fonts->face, fonts->system_face,
                              system_fallback_);
  return absl::OkStatus();
}

absl::Status DesktopUi::SetInterfaceFont(std::vector<std::uint8_t> data) {
  return ApplyInterfaceFonts(
      data.empty()
          ? nullptr
          : std::make_shared<const std::vector<std::uint8_t>>(std::move(data)),
      system_font_);
}

absl::Status DesktopUi::SetSystemFont(std::vector<std::uint8_t> data) {
  return ApplyInterfaceFonts(
      inherited_font_,
      data.empty()
          ? nullptr
          : std::make_shared<const std::vector<std::uint8_t>>(std::move(data)));
}

absl::Status DesktopUi::SetSystemFontProvider(
    std::shared_ptr<const penumbra::SystemFontProvider> provider) {
  if (provider == system_font_provider_) {
    return absl::OkStatus();
  }
  system_font_provider_ = std::move(provider);
  system_fallback_ =
      system_font_provider_ == nullptr
          ? nullptr
          : std::make_shared<const SystemFallback>(system_font_provider_);
  return ApplyInterfaceFonts(inherited_font_, system_font_);
}

void DesktopUi::SetCaptionFonts(CaptionFontAttachments attachments) {
  if (caption_fonts_->Attachments() != attachments) {
    caption_fonts_ = std::make_shared<CaptionFonts>(std::move(attachments));
  }
}

void DesktopUi::SetCaptionCues(std::vector<umbra::player::TextCue> cues,
                               std::int64_t media_time_us,
                               std::vector<std::string> languages) {
  caption_cues_ = std::move(cues);
  caption_languages_ = std::move(languages);
  caption_media_time_us_ = media_time_us;
}

void DesktopUi::SetCaptionBitmaps(
    std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps) {
  caption_bitmaps_ = std::move(bitmaps);
}

void DesktopUi::SetCaptionPreferences(
    penumbra::CaptionPreferences preferences) {
  caption_preferences_ = preferences;
}

void DesktopUi::SetCaptionLayout(const CaptionLayoutOptions& options) {
  caption_layout_ = options;
}

void DesktopUi::SetAccessibilityBridge(
    std::unique_ptr<AccessibilityBridge> bridge) {
  accessibility_ = std::make_unique<AccessibilityPublisher>(std::move(bridge));
}

bool DesktopUi::HandleAccessibilityRequest(
    const AccessibilityRequest& request) {
  if (accessibility_ == nullptr) {
    return false;
  }
  std::optional<umbra::ui::Intent> intent = accessibility_->Resolve(request);
  if (!intent.has_value()) {
    return false;
  }
  driver_.Dispatch(umbra::ui::Input{*std::move(intent)});
  return true;
}

bool DesktopUi::HandleEvent(const SDL_Event& event) {
  const bool chrome_visible =
      snapshot_ != nullptr && snapshot_->modes.chrome_visible;
  const bool fullscreen =
      std::holds_alternative<umbra::ui::presentation::Fullscreen>(
          driver_.State().presentation);
  std::vector<umbra::ui::Input> inputs =
      translator_.Translate(event, layout_, chrome_visible, fullscreen);
  const bool handled = !inputs.empty();
  for (umbra::ui::Input& input : inputs) {
    driver_.Dispatch(std::move(input));
  }
  return handled;
}

bool DesktopUi::Frame(std::int64_t now_us) {
  std::shared_ptr<const umbra::ui::ViewModel> taken = driver_.TakeSnapshot();
  if (taken != nullptr) {
    snapshot_ = std::move(taken);
  }
  frame_time_us_ = now_us;
  if (snapshot_ != nullptr) {
    animator_.Update(*snapshot_, now_us);
  }
  if (snapshot_ == nullptr || !ComposeFrame(Geometry())) {
    return false;
  }
  if (accessibility_ != nullptr) {
    accessibility_->Publish(*snapshot_, layout_, catalogue_);
  }
  const umbra::ui::SeekBarSection& seek = snapshot_->seek_bar;
  animating_ =
      snapshot_->modes.spinner || !fade_.Settled() ||
      animator_.Active(now_us) || seek.scrub.has_value() ||
      ((snapshot_->modes.chrome_visible || snapshot_->progress.visible) &&
       seek.playhead.rate != 0);
  return animating_;
}

float DesktopUi::ChromeAlpha() {
  const bool visible = snapshot_->modes.chrome_visible;
  if (animator_.Animates(visible ? umbra::ui::AnimationSlot::kControlsShow
                                 : umbra::ui::AnimationSlot::kControlsHide)) {
    fade_.Snap(visible);
  }
  const float alpha = fade_.Advance(visible, frame_time_us_, style_);
  return animator_.Playing(umbra::ui::AnimationSlot::kControlsHide,
                           frame_time_us_)
             ? 1.0F
             : alpha;
}

DesktopUi::PresentationGeometry DesktopUi::Geometry() const {
  return {.target = presenter_.TargetPixels(),
          .video = presenter_.VideoRect(),
          .density = presenter_.PixelDensity()};
}

bool DesktopUi::ComposeFrame(const PresentationGeometry& geometry) {
  const auto& [pixels, video, density] = geometry;
  if (pixels.width <= 0 || pixels.height <= 0 || !std::isfinite(density) ||
      density <= 0) {
    return false;
  }
  geometry_ = geometry;
  const Size logical{static_cast<float>(pixels.width) / density,
                     static_cast<float>(pixels.height) / density};
  LayoutInput layout_input;
  layout_input.viewport = logical;
  layout_input.view_model = snapshot_.get();
  layout_input.style = &style_;
  layout_input.shaper = shaper_.get();
  layout_input.catalogue = &catalogue_;
  layout_ = ComputeLayout(layout_input);
  FrameInput input;
  input.view_model = snapshot_.get();
  input.layout = &layout_;
  input.style = &media_style_;
  input.panel_style = &style_;
  input.shaper = shaper_.get();
  input.catalogue = &catalogue_;
  input.now_us = frame_time_us_;
  input.interaction = translator_.GetInteraction();
  input.animator = &animator_;
  input.chrome_alpha = ChromeAlpha();
  input.viewport = logical;
  input.video_rect = Rect{static_cast<float>(video.x) / density,
                          static_cast<float>(video.y) / density,
                          static_cast<float>(video.width) / density,
                          static_cast<float>(video.height) / density};
  input.pixel_density = density;
  input.caption_fonts = caption_fonts_.get();
  input.caption_languages = caption_languages_;
  input.captions = &caption_cues_;
  input.caption_bitmaps = &caption_bitmaps_;
  input.media_time_us = caption_media_time_us_;
  input.caption_preferences = caption_preferences_;
  input.caption_layout = caption_layout_;
  draw_list_ = Compose(input);
  overlay_->SetDrawList(draw_list_, caption_fonts_);
  return true;
}

}
