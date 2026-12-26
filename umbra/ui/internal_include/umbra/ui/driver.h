#ifndef UMBRA_UI_DRIVER_H_
#define UMBRA_UI_DRIVER_H_

#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "umbra/base/tick_clock.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/machine.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {

inline constexpr std::size_t kDefaultHostEffectCapacity = 64;

[[nodiscard]] bool IsHostEffect(const Effect& effect);

class UiDriver final : private UiPlayer::Observer {
 public:
  using PostDelayedTask =
      std::function<void(std::function<void()> task, Micros delay_us)>;

  struct Options {
    UiConfig config;
    PostDelayedTask post_delayed_task;
    std::function<void()> request_frame;
    std::size_t host_effect_capacity = kDefaultHostEffectCapacity;
  };

  UiDriver(const base::TickClock& clock, UiPlayer& player, Options options);
  UiDriver(const UiDriver&) = delete;
  UiDriver& operator=(const UiDriver&) = delete;
  ~UiDriver();

  void Dispatch(Input input);
  bool DispatchKey(std::string_view key);
  void NotifyPresentation(PresentationMode mode);
  void NotifyPresentationAvailable(PresentationMode mode, bool available);
  void SetDefaultSeekMode(DefaultSeekMode mode);
  void SetConfig(UiConfig config);

  [[nodiscard]] std::shared_ptr<const ViewModel> TakeSnapshot();
  [[nodiscard]] const SequencedEffect* PeekHostEffect() const;
  void PopHostEffect();
  void RefreshPicture();
  [[nodiscard]] std::size_t DroppedHostEffects() const {
    return dropped_host_effects_;
  }

  [[nodiscard]] const UiConfig& Config() const { return machine_.Config(); }
  [[nodiscard]] Micros NowMicros() const { return machine_.NowMicros(); }
  [[nodiscard]] const UiState& State() const { return machine_.State(); }

 private:
  void OnPlayerSignal(PlayerSignal signal) override;

  void Attach();
  void Drain();
  void Apply(SequencedEffect sequenced);
  void ApplyMenuChoice(SequencedEffect sequenced);
  void QueueHostEffect(SequencedEffect sequenced);
  void ArmTimer(const StartTimer& timer);
  void SyncMedia(const PlayerSample& sample);
  void SyncPicture(const PlayerSample& sample);
  void SyncRanges(const PlayerSample& sample);
  void RefreshMenu(bool animate_captions = false);
  void ToggleCaptions();

  UiPlayer& player_;
  UiMachine machine_;
  PostDelayedTask post_delayed_task_;
  std::size_t host_effect_capacity_;
  std::deque<Input> pending_;
  bool draining_ = false;
  std::deque<SequencedEffect> host_effects_;
  std::size_t dropped_host_effects_ = 0;
  PlayerSample sent_;
  bool has_sent_ = false;
  bool sent_picture_in_break_ = false;
  std::optional<std::uint64_t> sent_content_period_;
  std::shared_ptr<const MenuNode> menu_;
  std::string manual_quality_id_;
  std::string last_text_id_;
  bool captions_sent_ = false;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

}

#endif
