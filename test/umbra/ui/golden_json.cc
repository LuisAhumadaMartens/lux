#include "golden_json.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "umbra/ui/effect.h"
#include "umbra/ui/view_model.h"
#include "umbra/ui/view_model_json.h"

namespace umbra::ui {
namespace {

template <class... Fs>
struct Overloaded : Fs... {
  using Fs::operator()...;
};
template <class... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;

constexpr std::array<std::string_view, 3> kTimers{"auto_hide", "spinner",
                                                  "value_text"};

void WriteEffect(JsonWriter& out, const SequencedEffect& sequenced) {
  out.Begin('{');
  out.Key("sequence");
  out.Int(static_cast<std::int64_t>(sequenced.sequence));
  std::visit(
      Overloaded{[&out](const PlayerPlay&) {
                   out.Key("effect");
                   out.String("player_play");
                 },
                 [&out](const PlayerPause&) {
                   out.Key("effect");
                   out.String("player_pause");
                 },
                 [&out](const PlayerSeek& seek) {
                   out.Key("effect");
                   out.String("player_seek");
                   out.Key("position_us");
                   out.Int(seek.position_us);
                   out.Key("precise");
                   out.Bool(seek.precise);
                 },
                 [&out](const PlayerSetVolume& volume) {
                   out.Key("effect");
                   out.String("player_set_volume");
                   out.Key("volume");
                   out.Double(volume.volume);
                 },
                 [&out](const PlayerSetMuted& muted) {
                   out.Key("effect");
                   out.String("player_set_muted");
                   out.Key("muted");
                   out.Bool(muted.muted);
                 },
                 [&out](const PlayerToggleCaptions&) {
                   out.Key("effect");
                   out.String("player_toggle_captions");
                 },
                 [&out](const RequestPresentation& request) {
                   out.Key("effect");
                   out.String("request_presentation");
                   out.Key("mode");
                   out.String(PresentationName(request.mode));
                 },
                 [&out](const StartTimer& timer) {
                   out.Key("effect");
                   out.String("start_timer");
                   out.Key("kind");
                   out.String(kTimers.at(static_cast<std::size_t>(timer.kind)));
                   out.Key("generation");
                   out.Int(static_cast<std::int64_t>(timer.generation));
                   out.Key("delay_us");
                   out.Int(timer.delay_us);
                 },
                 [&out](const BackToApp&) {
                   out.Key("effect");
                   out.String("back_to_app");
                 },
                 [&out](const CustomAction& action) {
                   out.Key("effect");
                   out.String("custom_action");
                   out.Key("name");
                   out.String(action.name);
                 },
                 [&out](const MenuChoice& choice) {
                   out.Key("effect");
                   out.String("menu_choice");
                   out.Key("item");
                   out.String(choice.item_id);
                 },
                 [&out](const SkipAdRequested&) {
                   out.Key("effect");
                   out.String("skip_ad");
                 },
                 [&out](const SetCaptionMirroring& mirroring) {
                   out.Key("effect");
                   out.String("set_caption_mirroring");
                   out.Key("enabled");
                   out.Bool(mirroring.enabled);
                 }},
      sequenced.effect);
  out.End('}');
}

}

std::string ToJson(const ViewModel& view_model,
                   const std::vector<SequencedEffect>& effects) {
  JsonWriter out(JsonStyle::kIndented);
  out.Begin('{');
  out.Key("effects");
  out.Begin('[');
  for (const SequencedEffect& effect : effects) {
    WriteEffect(out, effect);
  }
  out.End(']');
  out.Key("view_model");
  out.Begin('{');
  for (const Section section : kSections) {
    out.Key(SectionName(section));
    WriteSection(out, view_model, section);
  }
  out.End('}');
  out.End('}');
  return out.Take();
}

}
