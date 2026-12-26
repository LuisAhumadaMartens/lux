#include <SDL3/SDL_events.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_video.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/substitute.h"
#include "antumbra/apps/lux-cli/task_queue.h"
#include "gpu_test_environment.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "umbra/player/events.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

std::string Creative(std::string_view origin,
                     std::string_view path = "progressive_faststart.mp4",
                     std::string_view delivery = "progressive",
                     std::string_view mime = "video/mp4",
                     std::string_view codec = "avc1.4d401e",
                     std::string_view clicks = "") {
  return absl::Substitute(R"xml(
<VAST version="4.3"><Ad id="ad"><InLine>
  <Error>$0error-[ERRORCODE]</Error>
  <Impression>$0started-$1-[APPBUNDLE]-[LIMITADTRACKING]</Impression>
  <Creatives><Creative><Linear skipoffset="25%">
    <Duration>00:00:02</Duration>
    <TrackingEvents>
      <Tracking event="skip">$0skip</Tracking>
      <Tracking event="pause">$0pause</Tracking>
      <Tracking event="resume">$0resume</Tracking>
      <Tracking event="complete">$0complete</Tracking>
    </TrackingEvents>
    <VideoClicks><ClickThrough>$0landing</ClickThrough>$5</VideoClicks>
    <MediaFiles><MediaFile delivery="$2" type="$3" width="160" height="90" codec="$4">
      $0$1
    </MediaFile></MediaFiles>
  </Linear></Creative></Creatives>
</InLine></Ad></VAST>)xml",
                          origin, path, delivery, mime, codec, clicks);
}

std::string Clickable(std::string_view origin) {
  return Creative(
      origin, "progressive_faststart.mp4", "progressive", "video/mp4",
      "avc1.4d401e",
      absl::Substitute("<ClickTracking>$0click</ClickTracking>", origin));
}

std::string SizedPod(std::string_view origin) {
  std::string ads;
  for (const int sequence : {1, 2}) {
    absl::StrAppend(&ads, absl::Substitute(R"xml(
<Ad id="ad-$1" sequence="$1"><InLine>
  <Creatives><Creative><Linear skipoffset="25%">
    <Duration>00:00:02</Duration>
    <MediaFiles>
      <MediaFile delivery="progressive" type="video/mp4" width="160" height="90" codec="avc1.4d401e">
        $0progressive_faststart.mp4
      </MediaFile>
      <MediaFile delivery="progressive" type="video/mp4" width="1280" height="720" codec="avc1.4d401f">
        $0absent_large_rendition.mp4
      </MediaFile>
    </MediaFiles>
  </Linear></Creative></Creatives>
</InLine></Ad>)xml",
                                           origin, sequence));
  }
  return absl::StrCat(R"xml(<VAST version="4.3">)xml", ads, "</VAST>");
}

std::string WideThenSquarePod(std::string_view origin) {
  return absl::Substitute(R"xml(
<VAST version="4.3">
<Ad id="wide" sequence="1"><InLine>
  <Creatives><Creative><Linear skipoffset="50%">
    <Duration>00:00:02</Duration>
    <MediaFiles>
      <MediaFile delivery="progressive" type="video/mp4" width="160" height="90" codec="avc1.4d401e">
        $0progressive_faststart.mp4
      </MediaFile>
    </MediaFiles>
  </Linear></Creative></Creatives>
</InLine></Ad>
<Ad id="square" sequence="2"><InLine>
  <Creatives><Creative><Linear>
    <Duration>00:00:01</Duration>
    <MediaFiles>
      <MediaFile delivery="progressive" type="video/mp4" width="64" height="64" codec="avc1.64000a">
        $0colour_sdr_bt709.mp4
      </MediaFile>
    </MediaFiles>
  </Linear></Creative></Creatives>
</InLine></Ad>
</VAST>)xml",
                          origin);
}

std::string VmapBreak(std::string_view origin, std::string_view id,
                      std::string_view offset, std::string_view source) {
  return absl::Substitute(R"xml(
<vmap:AdBreak timeOffset="$2" breakType="linear" breakId="$1">
  <vmap:AdSource id="$1-source" allowMultipleAds="false">$3</vmap:AdSource>
  <vmap:TrackingEvents>
    <vmap:Tracking event="breakStart">$0breakstart</vmap:Tracking>
    <vmap:Tracking event="breakEnd">$0breakend</vmap:Tracking>
    <vmap:Tracking event="error">$0vmap-error-[ERRORCODE]</vmap:Tracking>
  </vmap:TrackingEvents>
</vmap:AdBreak>)xml",
                          origin, id, offset, source);
}

std::string InlineBreak(std::string_view origin, std::string_view id,
                        std::string_view offset) {
  return VmapBreak(origin, id, offset,
                   absl::StrCat("<vmap:VASTAdData>", Creative(origin),
                                "</vmap:VASTAdData>"));
}

std::string Vmap(std::string_view breaks) {
  return absl::StrCat(
      R"xml(<vmap:VMAP xmlns:vmap="http://www.iab.net/videosuite/vmap" )xml"
      R"xml(version="1.0">)xml",
      breaks, "</vmap:VMAP>");
}

SDL_Event MouseButton(SDL_EventType type, float x, float y) {
  SDL_MouseButtonEvent button{};
  button.type = type;
  button.button = SDL_BUTTON_LEFT;
  button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
  button.clicks = 1;
  button.x = x;
  button.y = y;
  SDL_Event event{};
  std::memcpy(&event, &button, sizeof(button));
  return event;
}

SDL_Event MouseMotion(float x, float y) {
  SDL_MouseMotionEvent motion{};
  motion.type = SDL_EVENT_MOUSE_MOTION;
  motion.x = x;
  motion.y = y;
  SDL_Event event{};
  std::memcpy(&event, &motion, sizeof(motion));
  return event;
}

SDL_Event Key(SDL_Keycode key) {
  SDL_KeyboardEvent press{};
  press.type = SDL_EVENT_KEY_DOWN;
  press.key = key;
  press.mod = SDL_KMOD_NONE;
  press.down = true;
  SDL_Event event{};
  std::memcpy(&event, &press, sizeof(press));
  return event;
}

std::optional<Rect> Drawn(const RoundedRectCommand& command) {
  if (command.fill.alpha <= 0 &&
      (command.border_width <= 0 || command.border.alpha <= 0)) {
    return std::nullopt;
  }
  return command.rect;
}

std::optional<Rect> Drawn(const IconCommand& command) {
  return command.color.alpha > 0 ? std::optional(command.rect) : std::nullopt;
}

std::optional<Rect> Drawn(const GlyphCommand& command) {
  if (command.color.alpha <= 0) {
    return std::nullopt;
  }
  return Rect{command.origin.x, command.origin.y - command.font_size,
              command.font_size, command.font_size};
}

std::optional<Rect> Drawn(const ImageCommand& command) {
  return command.opacity > 0 ? std::optional(command.rect) : std::nullopt;
}

std::optional<Rect> Drawn(const GlassCommand& command) {
  return command.opacity > 0 ? std::optional(command.rect) : std::nullopt;
}

Rect Under(const Affine& motion, const Rect& rect) {
  const std::array<Point, 4> corners = {
      motion.Apply(Point{rect.x, rect.y}),
      motion.Apply(Point{rect.Right(), rect.y}),
      motion.Apply(Point{rect.x, rect.Bottom()}),
      motion.Apply(Point{rect.Right(), rect.Bottom()})};
  const auto [left, right] = std::ranges::minmax(corners, {}, &Point::x);
  const auto [top, bottom] = std::ranges::minmax(corners, {}, &Point::y);
  return Rect{left.x, top.y, right.x - left.x, bottom.y - top.y};
}

std::ptrdiff_t CommandsOverTheAd(const DrawList& list, const Rect& ad_area) {
  std::vector<std::pair<Affine, float>> motions{{Affine{}, 1.0F}};
  std::vector<Rect> clips{ad_area};
  std::ptrdiff_t over = 0;
  for (const DrawCommand& command : list.Commands()) {
    std::visit(
        [&](const auto& drawn) {
          using Kind = std::decay_t<decltype(drawn)>;
          const auto [motion, opacity] = motions.back();
          if constexpr (std::is_same_v<Kind, PushMotionCommand>) {
            motions.emplace_back(motion.After(drawn.transform),
                                 opacity * drawn.opacity);
          } else if constexpr (std::is_same_v<Kind, PopMotionCommand>) {
            motions.pop_back();
          } else if constexpr (std::is_same_v<Kind, PushClipCommand>) {
            clips.push_back(
                clips.back().Intersected(Under(motion, drawn.rect)));
          } else if constexpr (std::is_same_v<Kind, PopClipCommand>) {
            clips.pop_back();
          } else {
            const std::optional<Rect> rect = Drawn(drawn);
            if (opacity > 0 && rect.has_value() &&
                !Under(motion, *rect).Intersected(clips.back()).Empty()) {
              ++over;
            }
          }
        },
        command);
  }
  return over;
}

Rect CentreOf(const Rect& area) {
  return Rect{area.x + (area.width / 4), area.y + (area.height / 4),
              area.width / 2, area.height / 2};
}

class VastWindowConformance : public testing::Test {
 protected:
  void SetUp() override {
    const char* const origin = SDL_getenv("LUX_VAST_TEST_ORIGIN");
    ASSERT_NE(origin, nullptr);
    origin_ = origin;
    const char* const canary = SDL_getenv("LUX_AD_MATRIX_CANARY");
    mask_the_ad_ = canary != nullptr && std::string_view(canary) == "1";
    content_ = absl::StrCat(origin_, "abr_baseline_160x90.mp4");
    umbra::player::PlayerOptions options;
    options.post_task = [this](std::function<void()> task,
                               std::chrono::microseconds delay) {
      queue_.Post(std::move(task), delay);
    };
    options.runs_on_sequence = [this] {
      const bool on_sequence = queue_.RunsOnCurrentSequence();
      if (on_sequence && std::exchange(close_on_sequence_check_, false)) {
        window_.reset();
      }
      return on_sequence;
    };
    player_ = umbra::player::Player::Create(std::move(options));
    ASSERT_NE(player_, nullptr);
    ASSERT_FALSE(player_->settings().Set("decode.prefer_hardware",
                                         std::string("never")));
    ASSERT_FALSE(player_->settings().Set("ads.enabled", true));
    ASSERT_FALSE(player_->settings().Set("ads.tracking.app_bundle",
                                         std::string("lux-test")));
    ASSERT_FALSE(
        player_->settings().Set("ads.tracking.limit_ad_tracking", true));
    queue_.RunReady();
    window_ = DesktopWindow::Create(*player_);
    if (!window_ && !penumbra::desktop::testing::GpuRequired()) {
      GTEST_SKIP() << "Desktop window unavailable";
    }
    ASSERT_NE(window_, nullptr);
    player_->set_src(content_);
    player_->Play([](const auto&) {});
    ASSERT_TRUE(PumpUntil([this] { return player_->current_time() >= 0.2; }));
  }

  bool PumpUntil(const std::function<bool()>& done) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(10);
    do {
      queue_.RunReady();
      player_->DispatchEvents();
      const auto error = player_->error();
      if (error) {
        ADD_FAILURE() << error->message();
        return false;
      }
      if (!window_->PumpEvents()) {
        return false;
      }
      if (!Render()) {
        return false;
      }
      if (done()) {
        return true;
      }
    } while (Clock::now() < deadline);
    return false;
  }

  bool Render() {
    static_cast<void>(window_->RenderFrame());
    return AdAreaClear();
  }

  DrawList Presented() {
    const DrawList* const drawn =
        internal::DesktopWindowAccess::DrawCommands(*window_);
    return drawn == nullptr ? DrawList() : *drawn;
  }

  Rect AdArea() {
    if (window_ == nullptr ||
        internal::DesktopWindowAccess::Ui(*window_) == nullptr) {
      return {};
    }
    return CurrentLayout().provider_reserved;
  }

  bool AdAreaClear() {
    const Rect ad_area = AdArea();
    if (ad_area.Empty()) {
      return true;
    }
    DrawList presented = Presented();
    if (mask_the_ad_) {
      presented.FillRoundedRect(CentreOf(ad_area), 0, Rgba{0, 0, 0, 1});
    }
    const std::ptrdiff_t over = CommandsOverTheAd(presented, ad_area);
    if (over == 0) {
      return true;
    }
    ADD_FAILURE() << over << " draw commands cover the ad:\n"
                  << presented.Describe();
    return false;
  }

  umbra::ui::UiDriver& Driver() {
    return internal::DesktopWindowAccess::Driver(*window_);
  }

  bool AdActive() { return Driver().TakeSnapshot()->modes.ad_active; }

  std::string PreferredRatio() {
    const auto ratio = Driver().TakeSnapshot()->size.ratio;
    return absl::StrCat(ratio.width, ":", ratio.height);
  }

  static float LockedRatio() {
    int count = 0;
    const std::unique_ptr<SDL_Window*, void (*)(void*)> windows(
        SDL_GetWindows(&count), &SDL_free);
    float minimum = 0.0F;
    float maximum = 0.0F;
    EXPECT_EQ(count, 1);
    if (count == 1) {
      EXPECT_TRUE(SDL_GetWindowAspectRatio(*windows, &minimum, &maximum));
    }
    return maximum;
  }

  void SizeFromThePicture() {
    ASSERT_FALSE(
        player_->settings().Set("ui.size.mode", std::string("dynamic")));
    ASSERT_TRUE(PumpUntil([this] {
      return Driver().TakeSnapshot()->size.latched &&
             PreferredRatio() == "16:9";
    }));
  }

  bool SkipAvailable() {
    return Driver().TakeSnapshot()->modes.ad_skip ==
           umbra::ui::AdSkip::kAvailable;
  }

  std::optional<umbra::ui::ControlId> FocusTarget() {
    const auto* focused =
        std::get_if<umbra::ui::focus::On>(&Driver().State().focus);
    return focused == nullptr ? std::nullopt : std::optional(focused->target);
  }

  void Send(SDL_Event event) {
    SDL_PushEvent(&event);
    ASSERT_TRUE(window_->PumpEvents());
  }

  void Click(umbra::ui::ControlId id) {
    ASSERT_TRUE(Render());
    const auto& layout =
        internal::DesktopWindowAccess::Ui(*window_)->GetLayout();
    const ControlLayout* control = layout.Find(id);
    ASSERT_NE(control, nullptr);
    const Point centre = control->hit.Centre();
    Send(MouseMotion(centre.x, centre.y));
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_DOWN, centre.x, centre.y));
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_UP, centre.x, centre.y));
  }

  void Focus(umbra::ui::ControlId id) {
    for (int presses = 0; presses < 8 && FocusTarget() != id; ++presses) {
      Send(Key(SDLK_TAB));
      ASSERT_TRUE(Render());
    }
    ASSERT_EQ(FocusTarget(), id);
  }

  void FocusAndPress(umbra::ui::ControlId id) {
    ASSERT_NO_FATAL_FAILURE(Focus(id));
    Send(Key(SDLK_RETURN));
  }

  void StartClickable() {
    ASSERT_TRUE(internal::DesktopWindowAccess::PlayVast(
        *window_, Clickable(origin_),
        [this](const std::string& url) { opened_.push_back(url); }));
    ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
    ASSERT_TRUE(PumpUntil([this] { return SkipAvailable(); }));
    ASSERT_NE(umbra::ui::FindControl(Driver().TakeSnapshot()->controls.controls,
                                     umbra::ui::ControlId::kAdLearnMore),
              nullptr);
  }

  const Layout& CurrentLayout() {
    return internal::DesktopWindowAccess::Ui(*window_)->GetLayout();
  }

  bool LayoutFills(SDL_Window* window) {
    int width = 0;
    int height = 0;
    const float density = SDL_GetWindowPixelDensity(window);
    if (density <= 0 || !SDL_GetWindowSizeInPixels(window, &width, &height)) {
      return false;
    }
    const Size viewport = CurrentLayout().viewport;
    return std::abs((viewport.width * density) - static_cast<float>(width)) <
               1 &&
           std::abs((viewport.height * density) - static_cast<float>(height)) <
               1;
  }

  void ExpectAdBandFits(std::string_view when) {
    const Layout& layout = CurrentLayout();
    EXPECT_FLOAT_EQ(layout.band.x, 0) << when;
    EXPECT_FLOAT_EQ(layout.band.width, layout.viewport.width) << when;
    EXPECT_FLOAT_EQ(layout.band.Bottom(), layout.viewport.height) << when;
    EXPECT_FLOAT_EQ(layout.provider_reserved.width, layout.viewport.width)
        << when;
    EXPECT_FLOAT_EQ(layout.provider_reserved.Bottom(), layout.band.y) << when;
    ASSERT_TRUE(layout.ad_position.has_value()) << when;
    for (const umbra::ui::ControlId id :
         {umbra::ui::ControlId::kPlayPause, umbra::ui::ControlId::kSkipAd,
          umbra::ui::ControlId::kFullscreen}) {
      const ControlLayout* control = layout.Find(id);
      ASSERT_NE(control, nullptr) << when;
      EXPECT_GE(control->hit.x, 0) << when;
      EXPECT_LE(control->hit.Right(), layout.viewport.width) << when;
      EXPECT_GE(control->hit.y, layout.band.y) << when;
      EXPECT_LE(control->hit.Bottom(), layout.viewport.height) << when;
    }
  }

  bool Play(std::string_view xml) {
    return window_->PlayVast(xml, [errors = errors_](std::string_view code) {
      errors->emplace_back(code);
    });
  }

  bool AdPaused() {
    return Driver().TakeSnapshot()->modes.ad_phase ==
           umbra::ui::AdPhase::kPaused;
  }

  void ActivatePlayPause(std::string_view label) {
    const auto snapshot = Driver().TakeSnapshot();
    const auto* control = umbra::ui::FindControl(
        snapshot->controls.controls, umbra::ui::ControlId::kPlayPause);
    ASSERT_NE(control, nullptr);
    ASSERT_TRUE(control->visible && control->enabled);
    ASSERT_EQ(control->label_key, label);
    Driver().Dispatch(
        umbra::ui::Activate{.id = umbra::ui::ControlId::kPlayPause});
  }

  void CheckPauseAndResume() {
    ASSERT_TRUE(
        PumpUntil([this] { return player_->current_ad_break_time() >= 0.2; }));
    const bool paused = player_->paused();
    const double content = player_->current_time();
    ASSERT_NO_FATAL_FAILURE(ActivatePlayPause("control.pause"));
    ASSERT_TRUE(PumpUntil([this] { return AdPaused(); }));
    EXPECT_EQ(player_->paused(), paused);
    const double held = player_->current_ad_break_time();
    const auto wait =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    ASSERT_TRUE(
        PumpUntil([wait] { return std::chrono::steady_clock::now() >= wait; }));
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), held);
    ASSERT_NO_FATAL_FAILURE(ActivatePlayPause("control.play"));
    ASSERT_TRUE(PumpUntil(
        [this, held] { return player_->current_ad_break_time() > held; }));
    EXPECT_EQ(player_->paused(), paused);
    EXPECT_DOUBLE_EQ(player_->current_time(), content);
  }

  void CompleteCreative(std::string_view xml) {
    const std::size_t previous_errors = errors_->size();
    ASSERT_TRUE(Play(xml));
    ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
    ASSERT_TRUE(PumpUntil([this] {
      return Driver().TakeSnapshot()->modes.ad_skip ==
             umbra::ui::AdSkip::kAvailable;
    }));
    const double held = player_->current_time();
    ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }))
        << "Ad position " << player_->current_ad_break_time()
        << ", content position " << player_->current_time() << ", held at "
        << held;
    ASSERT_TRUE(PumpUntil([this, held] {
      return player_->current_time() > held + 0.1;
    })) << "Content position "
        << player_->current_time() << ", held at " << held;
    EXPECT_EQ(errors_->size(), previous_errors);
    EXPECT_EQ(errors_.use_count(), 1);
    EXPECT_EQ(player_->src(), content_);
    EXPECT_FALSE(player_->paused());
  }

  bool PumpFor(std::chrono::milliseconds duration) {
    const auto wait = std::chrono::steady_clock::now() + duration;
    return PumpUntil(
        [wait] { return std::chrono::steady_clock::now() >= wait; });
  }

  void LoadScheduleContent() {
    content_ = absl::StrCat(origin_, "flash_beep_vp9_vorbis.webm");
    player_->set_src(content_);
    player_->Play([](const auto&) {});
    ASSERT_TRUE(PumpUntil([this] {
      return player_->current_time() >= 0.2 &&
             std::isfinite(player_->duration());
    }));
  }

  std::string BreakId() {
    const auto active = player_->current_ad_break();
    return active ? active->id : std::string();
  }

  std::vector<bool> MarkersPlayed() {
    std::vector<bool> played;
    for (const auto& marker : Driver().TakeSnapshot()->seek_bar.ad_markers) {
      played.push_back(marker.played);
    }
    return played;
  }

  void SkipBreak() {
    ASSERT_TRUE(PumpUntil([this] { return SkipAvailable(); }));
    Driver().Dispatch(umbra::ui::Activate{.id = umbra::ui::ControlId::kSkipAd});
    ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
  }

  cli::TaskQueue queue_;
  bool mask_the_ad_ = false;
  std::vector<std::string> opened_;
  std::shared_ptr<std::vector<std::string>> errors_ =
      std::make_shared<std::vector<std::string>>();
  bool close_on_sequence_check_ = false;
  std::unique_ptr<umbra::player::Player> player_;
  std::unique_ptr<DesktopWindow> window_;
  std::string content_;
  std::string origin_;
};

TEST_F(VastWindowConformance, CanaryOverlayOverTheAdIsDetected) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(PumpUntil([this] { return AdActive() && !AdArea().Empty(); }));
  const Rect ad_area = AdArea();
  const DrawList presented = Presented();
  ASSERT_FALSE(presented.Empty());
  ASSERT_EQ(CommandsOverTheAd(presented, ad_area), 0);

  DrawList masked = presented;
  masked.FillRoundedRect(CentreOf(ad_area), 0, Rgba{0, 0, 0, 0.5F});
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.StrokeRoundedRect(CentreOf(ad_area), 0, 2, Rgba{1, 1, 1, 1});
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.DrawIcon(CentreOf(ad_area), IconId::kDot, Rgba{1, 1, 1, 1});
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.DrawGlyph(1, CentreOf(ad_area).Centre(), 16, Rgba{1, 1, 1, 1});
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.DrawImage(CentreOf(ad_area), nullptr);
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.FillRoundedRect(CentreOf(ad_area), 0, Rgba{0, 0, 0, 0});
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 0);

  const Rect below{ad_area.x, ad_area.Bottom(), ad_area.width, ad_area.height};
  const Affine up = Affine::Translation(0, -ad_area.height);
  masked = presented;
  masked.PushMotion(up, 1);
  masked.FillRoundedRect(below, 0, Rgba{1, 1, 1, 1});
  masked.PopMotion();
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 1);
  masked = presented;
  masked.PushClip(below);
  masked.PushMotion(up, 1);
  masked.FillRoundedRect(below, 0, Rgba{1, 1, 1, 1});
  masked.PopMotion();
  masked.PopClip();
  EXPECT_EQ(CommandsOverTheAd(masked, ad_area), 0);
}

TEST_F(VastWindowConformance, HostCanCloseWindowWhileCheckingAdSequence) {
  close_on_sequence_check_ = true;
  EXPECT_FALSE(window_->PlayVast(Creative(origin_)));
  EXPECT_EQ(window_, nullptr);
  EXPECT_FALSE(player_->current_ad_break().has_value());
}

TEST_F(VastWindowConformance,
       FullscreenDuringABreakResizesTheAdAndItsControls) {
  int windows = 0;
  SDL_Window** const list = SDL_GetWindows(&windows);
  ASSERT_EQ(windows, 1);
  SDL_Window* const window = *list;
  SDL_free(static_cast<void*>(list));
  ASSERT_TRUE(SDL_SetWindowSize(window, 320, 180));
  ASSERT_TRUE(SDL_SyncWindow(window));
  ASSERT_TRUE(window_->PumpEvents());

  ASSERT_TRUE(Play(SizedPod(origin_)));
  ASSERT_TRUE(PumpUntil([this] { return AdActive() && SkipAvailable(); }));
  ASSERT_NO_FATAL_FAILURE(ActivatePlayPause("control.pause"));
  ASSERT_TRUE(PumpUntil([this] { return AdPaused(); }));
  ASSERT_TRUE(PumpUntil([this, window] { return LayoutFills(window); }));
  ASSERT_NO_FATAL_FAILURE(ExpectAdBandFits("windowed"));
  const float windowed_width = CurrentLayout().viewport.width;
  const Layout windowed = CurrentLayout();
  EXPECT_TRUE(errors_->empty());

  ASSERT_NO_FATAL_FAILURE(Click(umbra::ui::ControlId::kFullscreen));
  static_cast<void>(SDL_SyncWindow(window));
  if ((SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) == 0) {
    GTEST_SKIP() << "Fullscreen is unavailable";
  }
  ASSERT_TRUE(PumpUntil([this, window, windowed_width] {
    return LayoutFills(window) &&
           CurrentLayout().viewport.width > windowed_width;
  }));
  ASSERT_TRUE(AdActive());
  ASSERT_NO_FATAL_FAILURE(ExpectAdBandFits("fullscreen"));
  const Layout& fullscreen = CurrentLayout();
  EXPECT_FLOAT_EQ(fullscreen.band.height, windowed.band.height);
  for (const umbra::ui::ControlId id :
       {umbra::ui::ControlId::kPlayPause, umbra::ui::ControlId::kFullscreen}) {
    const ControlLayout* before = windowed.Find(id);
    const ControlLayout* after = fullscreen.Find(id);
    ASSERT_NE(before, nullptr);
    ASSERT_NE(after, nullptr);
    EXPECT_FLOAT_EQ(after->hit.width, before->hit.width);
    EXPECT_FLOAT_EQ(after->hit.height, before->hit.height);
    EXPECT_FLOAT_EQ(after->icon.width, before->icon.width);
  }

  ASSERT_NO_FATAL_FAILURE(Click(umbra::ui::ControlId::kSkipAd));
  EXPECT_TRUE(PumpUntil([this] { return !errors_->empty(); }))
      << "The second ad kept the rendition for the small window";
  EXPECT_EQ(*errors_, (std::vector<std::string>{"401"}));

  ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
  ASSERT_NO_FATAL_FAILURE(Click(umbra::ui::ControlId::kFullscreen));
  static_cast<void>(SDL_SyncWindow(window));
  const bool restored = PumpUntil([this, window, windowed_width] {
    return LayoutFills(window) &&
           CurrentLayout().viewport.width == windowed_width;
  });
  int width = 0;
  int height = 0;
  static_cast<void>(SDL_GetWindowSizeInPixels(window, &width, &height));
  ASSERT_TRUE(restored) << "fullscreen "
                        << ((SDL_GetWindowFlags(window) &
                             SDL_WINDOW_FULLSCREEN) != 0)
                        << ", window " << width << "x" << height
                        << " pixels, viewport "
                        << CurrentLayout().viewport.width << "x"
                        << CurrentLayout().viewport.height
                        << ", windowed width " << windowed_width;
  const double content = player_->current_time();
  EXPECT_TRUE(PumpUntil(
      [this, content] { return player_->current_time() > content + 0.1; }));
  EXPECT_FALSE(player_->paused());
}

TEST_F(VastWindowConformance, SkipsAtTheOffsetAndRestoresTheContentPlayhead) {
  ASSERT_TRUE(
      player_->SetClientSideAdBreaks({{.id = "later", .content_start = 6.0}}));
  const auto scheduled = player_->ad_breaks();
  int loads = 0;
  const auto subscription =
      player_->AddEventListener<umbra::player::LoadStartEvent>(
          [&loads](const auto&) { ++loads; });
  const std::string xml = Creative(origin_);
  ASSERT_TRUE(window_->PlayVast(xml));
  EXPECT_FALSE(window_->PlayVast(xml));
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  const double held = player_->current_time();
  const auto active = player_->current_ad_break();
  ASSERT_TRUE(active.has_value());
  EXPECT_EQ(active->id, "vast-preroll");
  EXPECT_NEAR(active->content_start, held, 0.04);
  EXPECT_EQ(player_->src(), content_);
  EXPECT_EQ(Driver().TakeSnapshot()->modes.ad_skip,
            umbra::ui::AdSkip::kWaiting);
  ASSERT_TRUE(PumpUntil([this] {
    return Driver().TakeSnapshot()->modes.ad_skip ==
           umbra::ui::AdSkip::kAvailable;
  }));
  EXPECT_DOUBLE_EQ(player_->current_time(), held);
  EXPECT_GE(player_->current_ad_break_time(), 0.5);
  const auto snapshot = Driver().TakeSnapshot();
  const auto* skip = umbra::ui::FindControl(snapshot->controls.controls,
                                            umbra::ui::ControlId::kSkipAd);
  ASSERT_NE(skip, nullptr);
  EXPECT_TRUE(skip->visible);
  EXPECT_TRUE(skip->enabled);
  Driver().Dispatch(umbra::ui::Activate{.id = umbra::ui::ControlId::kSkipAd});
  ASSERT_TRUE(PumpUntil([this, held] {
    return !AdActive() && player_->current_time() > held + 0.1;
  }));
  EXPECT_EQ(player_->src(), content_);
  EXPECT_FALSE(player_->paused());
  EXPECT_FALSE(player_->current_ad_break().has_value());
  EXPECT_TRUE(std::isnan(player_->current_ad_break_time()));
  EXPECT_EQ(player_->ad_breaks(), scheduled);
  EXPECT_EQ(loads, 0);
}

TEST_F(VastWindowConformance,
       QueuedSkipCannotStartAnotherCreativeOnReplacementContent) {
  const std::string ad = absl::Substitute(R"xml(<Ad id="ad"><InLine>
    <Error>$0error-[ERRORCODE]</Error>
    <Creatives><Creative><Linear skipoffset="00:00:00">
      <Duration>00:00:02</Duration>
      <TrackingEvents><Tracking event="skip">$0replaced-skip</Tracking></TrackingEvents>
      <MediaFiles><MediaFile delivery="progressive" type="video/mp4" codec="avc1.4d401e"
        width="160" height="90">$0progressive_faststart.mp4</MediaFile></MediaFiles>
    </Linear></Creative></Creatives></InLine></Ad>)xml",
                                          origin_);
  const auto pod = absl::StrCat(R"(<VAST version="4.3">)", ad, ad, "</VAST>");
  ASSERT_TRUE(Play(pod));
  ASSERT_EQ(Driver().TakeSnapshot()->modes.ad_skip,
            umbra::ui::AdSkip::kAvailable);
  Driver().Dispatch(umbra::ui::Activate{.id = umbra::ui::ControlId::kSkipAd});
  player_->set_src(content_);
  ASSERT_TRUE(Render());
  EXPECT_FALSE(player_->current_ad_break().has_value());
  EXPECT_FALSE(AdActive());
  EXPECT_EQ(*errors_, (std::vector<std::string>{"405"}));
  player_->Play([](const auto&) {});
  EXPECT_TRUE(PumpUntil([this] { return player_->current_time() > 0.1; }));
}

TEST_F(VastWindowConformance,
       CompletesTheCreativeAndRecoversFromUnsupportedMedia) {
  ASSERT_TRUE(Play(Creative(origin_, "unsupported.mp4", "progressive",
                            "video/mp4", "unknown")));
  ASSERT_EQ(*errors_, (std::vector<std::string>{"403"}));
  EXPECT_EQ(errors_.use_count(), 1);
  const double recovered = player_->current_time();
  ASSERT_TRUE(PumpUntil([this, recovered] {
    return !AdActive() && player_->current_time() > recovered + 0.1;
  }));
  CompleteCreative(Creative(origin_));
}

TEST_F(VastWindowConformance, PlaysEachCreativeOfAPodBeforeTheContent) {
  const std::string single = Creative(origin_);
  const std::size_t begin = single.find("<Ad ");
  const std::size_t end = single.find("</Ad>") + 5;
  ASSERT_NE(begin, std::string::npos);
  const std::string ad = single.substr(begin, end - begin);
  const std::string pod =
      absl::StrCat(single.substr(0, end), ad, single.substr(end));
  ASSERT_TRUE(Play(pod));
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  const double content = player_->current_time();
  EXPECT_EQ(Driver().TakeSnapshot()->modes.ad_pod_size, 2U);
  ASSERT_TRUE(PumpUntil([this] {
    const auto snapshot = Driver().TakeSnapshot();
    return snapshot->modes.ad_active && snapshot->modes.ad_pod_index == 2U &&
           snapshot->modes.ad_phase == umbra::ui::AdPhase::kPlaying;
  }));
  const double first = player_->current_ad_break_time();
  EXPECT_GE(first, 1.5);
  EXPECT_DOUBLE_EQ(player_->current_time(), content);
  ASSERT_TRUE(PumpUntil(
      [this, first] { return player_->current_ad_break_time() > first; }));
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_TRUE(errors_->empty());
  EXPECT_FALSE(player_->paused());
  EXPECT_FALSE(player_->current_ad_break().has_value());
}

TEST_F(VastWindowConformance, FollowAdsSizesForEachCreativeThenForTheContent) {
  ASSERT_FALSE(player_->settings().Set("ui.size.dynamic.follow_ads", true));
  ASSERT_NO_FATAL_FAILURE(SizeFromThePicture());
  ASSERT_TRUE(Play(WideThenSquarePod(origin_)));
  ASSERT_TRUE(
      PumpUntil([this] { return AdActive() && PreferredRatio() == "1:1"; }));
  EXPECT_FLOAT_EQ(LockedRatio(), 1.0F);
  ASSERT_TRUE(
      PumpUntil([this] { return !AdActive() && PreferredRatio() == "16:9"; }));
  EXPECT_FLOAT_EQ(LockedRatio(), 16.0F / 9.0F);
  EXPECT_TRUE(errors_->empty());
}

TEST_F(VastWindowConformance, CreativesKeepTheContentRatioWithoutFollowAds) {
  ASSERT_NO_FATAL_FAILURE(SizeFromThePicture());
  ASSERT_TRUE(Play(WideThenSquarePod(origin_)));
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  std::set<std::string> ratios;
  ASSERT_TRUE(PumpUntil([this, &ratios] {
    ratios.insert(PreferredRatio());
    return !AdActive();
  }));
  EXPECT_EQ(ratios, std::set<std::string>{"16:9"});
  EXPECT_TRUE(errors_->empty());
}

TEST_F(VastWindowConformance, MouseOnLearnMoreOpensTheClickThroughAndPauses) {
  StartClickable();
  const double content = player_->current_time();
  Click(umbra::ui::ControlId::kAdLearnMore);
  EXPECT_EQ(opened_,
            std::vector<std::string>{absl::StrCat(origin_, "landing")});
  ASSERT_TRUE(PumpUntil([this] {
    return Driver().TakeSnapshot()->modes.ad_phase ==
           umbra::ui::AdPhase::kPaused;
  }));
  EXPECT_TRUE(AdActive());
  EXPECT_DOUBLE_EQ(player_->current_time(), content);
  Click(umbra::ui::ControlId::kSkipAd);
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_EQ(opened_.size(), 1U);
  EXPECT_TRUE(errors_->empty());
  EXPECT_FALSE(player_->paused());
}

TEST_F(VastWindowConformance, KeyboardOnLearnMoreOpensTheClickThrough) {
  ASSERT_FALSE(
      player_->settings().Set("ads.click_through.pause_on_click", false));
  StartClickable();
  FocusAndPress(umbra::ui::ControlId::kAdLearnMore);
  EXPECT_EQ(opened_,
            std::vector<std::string>{absl::StrCat(origin_, "landing")});
  EXPECT_NE(Driver().TakeSnapshot()->modes.ad_phase,
            umbra::ui::AdPhase::kPaused);
  EXPECT_TRUE(AdActive());
  EXPECT_FALSE(player_->paused());
  const double content = player_->current_time();
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_EQ(opened_.size(), 1U);
}

TEST_F(VastWindowConformance,
       MouseOnSkipEndsTheCreativeWithoutOpeningAnything) {
  StartClickable();
  const double content = player_->current_time();
  Click(umbra::ui::ControlId::kSkipAd);
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_TRUE(opened_.empty());
  EXPECT_FALSE(player_->paused());
}

TEST_F(VastWindowConformance,
       KeyboardOnSkipEndsTheCreativeWithoutOpeningAnything) {
  StartClickable();
  const double content = player_->current_time();
  FocusAndPress(umbra::ui::ControlId::kSkipAd);
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_TRUE(opened_.empty());
  EXPECT_FALSE(player_->paused());
}

TEST_F(VastWindowConformance, FocusMovesToSkipAndReturnsToPlayPause) {
  ASSERT_NO_FATAL_FAILURE(Focus(umbra::ui::ControlId::kPlayPause));
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(PumpUntil([this] {
    return SkipAvailable() && FocusTarget() == umbra::ui::ControlId::kSkipAd;
  }));
  const double content = player_->current_time();
  Send(Key(SDLK_ESCAPE));
  ASSERT_TRUE(Render());
  ASSERT_TRUE(AdActive());
  ASSERT_EQ(FocusTarget(), umbra::ui::ControlId::kSkipAd);
  Send(Key(SDLK_RETURN));
  ASSERT_TRUE(Render());
  EXPECT_FALSE(AdActive());
  ASSERT_TRUE(PumpUntil(
      [this, content] { return player_->current_time() > content + 0.1; }));
  EXPECT_EQ(FocusTarget(), umbra::ui::ControlId::kPlayPause);
}

TEST_F(VastWindowConformance, PlaybackKeyPausesAndResumesTheCreative) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(
      PumpUntil([this] { return player_->current_ad_break_time() >= 0.2; }));
  const double content = player_->current_time();
  Send(Key(SDLK_K));
  ASSERT_TRUE(PumpUntil([this] { return AdPaused(); }));
  const double held = player_->current_ad_break_time();
  const auto wait =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  ASSERT_TRUE(
      PumpUntil([wait] { return std::chrono::steady_clock::now() >= wait; }));
  EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), held);
  EXPECT_DOUBLE_EQ(player_->current_time(), content);
  Send(Key(SDLK_K));
  ASSERT_TRUE(PumpUntil(
      [this, held] { return player_->current_ad_break_time() > held; }));
  EXPECT_DOUBLE_EQ(player_->current_time(), content);
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
}

TEST_F(VastWindowConformance, SeekAndVolumeKeysDoNothingDuringACreative) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(
      PumpUntil([this] { return player_->current_ad_break_time() >= 0.2; }));
  const double content = player_->current_time();
  const double ad = player_->current_ad_break_time();
  const double volume = player_->volume();
  for (const SDL_Keycode key : {SDLK_J, SDLK_L, SDLK_LEFT, SDLK_RIGHT,
                                SDLK_DOWN, SDLK_HOME, SDLK_END}) {
    Send(Key(key));
  }
  ASSERT_TRUE(Render());
  EXPECT_TRUE(AdActive());
  EXPECT_DOUBLE_EQ(player_->current_time(), content);
  EXPECT_GE(player_->current_ad_break_time(), ad);
  EXPECT_DOUBLE_EQ(player_->volume(), volume);
  EXPECT_FALSE(player_->paused());
}

TEST_F(VastWindowConformance, MuteKeyAndControlLeaveTheCreativePlaying) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(
      PumpUntil([this] { return player_->current_ad_break_time() >= 0.1; }));
  ASSERT_FALSE(player_->muted());
  Send(Key(SDLK_M));
  ASSERT_TRUE(PumpUntil([this] { return player_->muted(); }));
  EXPECT_FALSE(AdPaused());
  ASSERT_NO_FATAL_FAILURE(Click(umbra::ui::ControlId::kMute));
  ASSERT_TRUE(PumpUntil([this] { return !player_->muted(); }));
  EXPECT_TRUE(AdActive());
  EXPECT_FALSE(AdPaused());
}

TEST_F(VastWindowConformance, EscapeDuringACreativeNeitherSkipsNorOpens) {
  StartClickable();
  Send(Key(SDLK_ESCAPE));
  ASSERT_TRUE(Render());
  EXPECT_TRUE(AdActive());
  EXPECT_TRUE(opened_.empty());
  const double content = player_->current_time();
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
}

TEST_F(VastWindowConformance, PauseControlHoldsTheCreativeUntilPlay) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_NO_FATAL_FAILURE(CheckPauseAndResume());
  const double content = player_->current_time();
  ASSERT_TRUE(PumpUntil([this, content] {
    return !AdActive() && player_->current_time() > content + 0.1;
  }));
  EXPECT_TRUE(errors_->empty());
}

TEST_F(VastWindowConformance, PreRollControlsLeaveNewContentPaused) {
  player_->Load();
  ASSERT_TRUE(player_->paused());
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_NO_FATAL_FAILURE(CheckPauseAndResume());
  ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
  EXPECT_TRUE(player_->paused());
  EXPECT_DOUBLE_EQ(player_->current_time(), 0);
}

TEST_F(VastWindowConformance, BandPausePreservesAPendingContentPlayRequest) {
  player_->Load();
  ASSERT_TRUE(Play(Creative(origin_)));
  const auto results =
      std::make_shared<std::vector<umbra::player::PlayResultCode>>();
  player_->Play([results](const umbra::player::PlayResult& result) {
    results->push_back(result.code);
  });
  ASSERT_NO_FATAL_FAILURE(CheckPauseAndResume());
  EXPECT_TRUE(results->empty());
  ASSERT_TRUE(
      PumpUntil([this, &results] { return !AdActive() && !results->empty(); }));
  EXPECT_EQ(*results, (std::vector{umbra::player::PlayResultCode::kOk}));
}

TEST_F(VastWindowConformance, PostRollControlsLeaveEndedContentAtTheEnd) {
  player_->set_src(origin_ + "progressive_faststart.mp4");
  player_->Play({});
  ASSERT_TRUE(PumpUntil([this] { return player_->ended(); }));
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_NO_FATAL_FAILURE(CheckPauseAndResume());
  ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
  EXPECT_TRUE(player_->ended());
  EXPECT_TRUE(player_->paused());
}

TEST_F(VastWindowConformance, ClickThroughPauseResumesOnTheFirstActivation) {
  std::string opened;
  ASSERT_TRUE(internal::DesktopWindowAccess::PlayVast(
      *window_, Creative(origin_),
      [&opened](const std::string& url) { opened = url; }));
  ASSERT_TRUE(
      PumpUntil([this] { return player_->current_ad_break_time() >= 0.2; }));
  Driver().Dispatch(
      umbra::ui::Activate{.id = umbra::ui::ControlId::kAdLearnMore});
  ASSERT_TRUE(PumpUntil([this] { return AdPaused(); }));
  EXPECT_EQ(opened, origin_ + "landing");
  EXPECT_FALSE(player_->paused());
  const double held = player_->current_ad_break_time();
  ASSERT_NO_FATAL_FAILURE(ActivatePlayPause("control.play"));
  ASSERT_TRUE(PumpUntil(
      [this, held] { return player_->current_ad_break_time() > held; }));
  EXPECT_FALSE(player_->paused());
  ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
}

TEST_F(VastWindowConformance, ClosingTheWindowDuringACreativeResumesContent) {
  ASSERT_TRUE(Play(Creative(origin_)));
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  ASSERT_TRUE(
      PumpUntil([this] { return player_->current_ad_break_time() >= 0.2; }));
  const double held = player_->current_time();
  window_.reset();
  EXPECT_FALSE(player_->current_ad_break().has_value());
  EXPECT_TRUE(errors_->empty());
  EXPECT_EQ(errors_.use_count(), 1);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (player_->current_time() <= held + 0.1 &&
         std::chrono::steady_clock::now() < deadline) {
    queue_.RunReady();
    player_->DispatchEvents();
  }
  EXPECT_GT(player_->current_time(), held + 0.1);
  EXPECT_EQ(player_->src(), content_);
  EXPECT_FALSE(player_->paused());
  if (const auto error = player_->error()) {
    ADD_FAILURE() << error->message();
  }
}

TEST_F(VastWindowConformance, MissingMediaReturns401AndResumesContent) {
  ASSERT_TRUE(Play(Creative(origin_, "missing.mp4")));
  ASSERT_TRUE(PumpUntil([this] { return !errors_->empty(); }));
  ASSERT_EQ(*errors_, (std::vector<std::string>{"401"}));
  EXPECT_EQ(errors_.use_count(), 1);
  const double recovered = player_->current_time();
  EXPECT_TRUE(PumpUntil([this, recovered] {
    return !AdActive() && player_->current_time() > recovered + 0.1;
  }));
  EXPECT_EQ(player_->src(), content_);
}

TEST_F(VastWindowConformance,
       PlaysHlsAndDashCreativesThroughTheAdaptivePipeline) {
  ASSERT_NO_FATAL_FAILURE(CompleteCreative(
      Creative(origin_, "hls-fmp4.m3u8", "streaming",
               "application/vnd.apple.mpegurl", "avc1.4d400b")));
  ASSERT_NO_FATAL_FAILURE(
      CompleteCreative(Creative(origin_, "dash.mpd", "streaming",
                                "application/dash+xml", "avc1.4d400b")));
}

TEST_F(VastWindowConformance, VmapPlaysThePreMidAndPostRollsAroundTheContent) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  ASSERT_TRUE(Play(Vmap(absl::StrCat(InlineBreak(origin_, "post", "end"),
                                     InlineBreak(origin_, "mid", "00:00:02"),
                                     InlineBreak(origin_, "pre", "start")))));
  const auto breaks = player_->ad_breaks();
  ASSERT_EQ(breaks.size(), 3U);
  EXPECT_EQ(breaks[0].id, "pre");
  EXPECT_DOUBLE_EQ(breaks[1].content_start, 2.0);
  EXPECT_TRUE(std::isinf(breaks[2].content_start));
  EXPECT_FALSE(window_->PlayVast(Creative(origin_)));

  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  EXPECT_EQ(BreakId(), "pre");
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{false, false, false}));
  const double start = player_->current_time();
  ASSERT_TRUE(PumpUntil([this] { return !AdActive(); }));
  EXPECT_NEAR(player_->current_time(), start, 0.2);

  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  EXPECT_EQ(BreakId(), "mid");
  const double held = player_->current_time();
  EXPECT_GE(held, 2.0);
  EXPECT_LT(held, 2.5);
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{true, false, false}));
  ASSERT_NO_FATAL_FAILURE(SkipBreak());
  ASSERT_TRUE(
      PumpUntil([this, held] { return player_->current_time() > held + 0.1; }));
  EXPECT_FALSE(AdActive());

  player_->set_current_time(10.5);
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }))
      << "DBG t=" << player_->current_time() << " ended=" << player_->ended()
      << " paused=" << player_->paused() << " seeking=" << player_->seeking()
      << " dur=" << player_->duration()
      << " DBG ready=" << static_cast<int>(player_->ready_state())
      << " markers=" << MarkersPlayed().size();
  EXPECT_EQ(BreakId(), "post");
  EXPECT_TRUE(player_->ended());
  ASSERT_NO_FATAL_FAILURE(SkipBreak());
  ASSERT_TRUE(PumpFor(std::chrono::milliseconds(300)));
  EXPECT_FALSE(AdActive());
  EXPECT_TRUE(player_->ended());
  EXPECT_EQ(player_->src(), content_);
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{true, true, true}));
  EXPECT_TRUE(errors_->empty());
  EXPECT_TRUE(Play(Creative(origin_)));
}

TEST_F(VastWindowConformance, VmapForwardSeekPlaysTheLastCrossedBreak) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  ASSERT_TRUE(
      Play(Vmap(absl::StrCat(InlineBreak(origin_, "early", "00:00:03"),
                             InlineBreak(origin_, "late", "00:00:04")))));
  player_->set_current_time(5.0);
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  EXPECT_EQ(BreakId(), "late");
  EXPECT_GE(player_->current_time(), 5.0);
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{true, false}));
  ASSERT_NO_FATAL_FAILURE(SkipBreak());
  ASSERT_TRUE(PumpUntil([this] { return player_->current_time() > 5.3; }));
  EXPECT_FALSE(AdActive());
  EXPECT_TRUE(errors_->empty());
}

TEST_F(VastWindowConformance, VmapForwardSeekFollowsTheSkippedBreakSetting) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  ASSERT_FALSE(player_->settings().Set("ads.seek.play_skipped_breaks",
                                       std::string("none")));
  ASSERT_TRUE(Play(Vmap(InlineBreak(origin_, "mid", "00:00:03"))));
  player_->set_current_time(5.0);
  ASSERT_TRUE(PumpUntil([this] { return player_->current_time() > 5.3; }));
  EXPECT_FALSE(AdActive());
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{true}));
  EXPECT_TRUE(Play(Creative(origin_)));
}

TEST_F(VastWindowConformance, VmapPreRollWaitsForPlay) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  player_->Pause();
  ASSERT_TRUE(Play(Vmap(InlineBreak(origin_, "pre", "start"))));
  ASSERT_TRUE(PumpFor(std::chrono::milliseconds(300)));
  EXPECT_FALSE(AdActive());
  player_->Play([](const auto&) {});
  ASSERT_TRUE(PumpUntil([this] { return AdActive(); }));
  ASSERT_NO_FATAL_FAILURE(SkipBreak());
  const double held = player_->current_time();
  EXPECT_TRUE(
      PumpUntil([this, held] { return player_->current_time() > held + 0.1; }));
}

TEST_F(VastWindowConformance, VmapAdTagBreakReportsAnErrorAndContentPlaysOn) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  const std::string tag =
      absl::StrCat("<vmap:AdTagURI templateType=\"vast4\">", origin_,
                   "never-requested</vmap:AdTagURI>");
  ASSERT_TRUE(Play(Vmap(VmapBreak(origin_, "tagged", "start", tag))));
  EXPECT_EQ(*errors_, (std::vector<std::string>{"900"}));
  const double held = player_->current_time();
  EXPECT_TRUE(
      PumpUntil([this, held] { return player_->current_time() > held + 0.3; }));
  EXPECT_FALSE(AdActive());
  EXPECT_FALSE(player_->current_ad_break().has_value());
  EXPECT_EQ(MarkersPlayed(), (std::vector<bool>{true}));
}

TEST_F(VastWindowConformance, VmapScheduleEndsWithItsSource) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  ASSERT_TRUE(Play(Vmap(InlineBreak(origin_, "mid", "00:00:02"))));
  player_->set_src(content_);
  player_->Play([](const auto&) {});
  ASSERT_TRUE(PumpUntil([this] { return player_->current_time() > 2.5; }));
  EXPECT_FALSE(AdActive());
  EXPECT_TRUE(player_->ad_breaks().empty());
  EXPECT_TRUE(MarkersPlayed().empty());
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  ASSERT_TRUE(Play(Vmap(InlineBreak(origin_, "later", "00:00:08"))));
  player_->set_src(content_);
  EXPECT_TRUE(Play(Creative(origin_)));
}

TEST_F(VastWindowConformance, VmapWithoutAPlayableScheduleIsRejected) {
  ASSERT_NO_FATAL_FAILURE(LoadScheduleContent());
  EXPECT_FALSE(Play("<vmap:VMAP"));
  EXPECT_FALSE(Play(Vmap("")));
  EXPECT_FALSE(Play(Vmap(InlineBreak(origin_, "late", "00:10:00"))));
  player_->set_src(content_);
  EXPECT_FALSE(Play(Vmap(InlineBreak(origin_, "pre", "start"))));
  EXPECT_TRUE(player_->ad_breaks().empty());
  EXPECT_TRUE(errors_->empty());
}

}
}
