#ifndef UMBRA_PLAYER_UI_PLAYER_UI_ADAPTER_H_
#define UMBRA_PLAYER_UI_PLAYER_UI_ADAPTER_H_

#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::player_ui {

[[nodiscard]] ui::Micros SecondsToMicros(double seconds);
[[nodiscard]] ui::UiConfig UiConfigFromSettings(const player::Player& player,
                                                ui::Layout layout, bool rtl);

[[nodiscard]] bool IsUiConfigSetting(std::string_view key);
[[nodiscard]] player::Subscription WatchUiConfig(
    player::Player& player, ui::Layout layout, bool rtl,
    std::function<void(ui::UiConfig)> apply);

class PlayerUiAdapter final : public ui::UiPlayer {
 public:
  explicit PlayerUiAdapter(player::Player& player);
  PlayerUiAdapter(const PlayerUiAdapter&) = delete;
  PlayerUiAdapter& operator=(const PlayerUiAdapter&) = delete;
  PlayerUiAdapter(PlayerUiAdapter&&) = delete;
  PlayerUiAdapter& operator=(PlayerUiAdapter&&) = delete;
  ~PlayerUiAdapter() override;

  void SetObserver(Observer* observer) override;
  void Play() override;
  void Pause() override;
  void Seek(ui::Micros position_us, bool precise) override;
  void SetVolume(double volume) override;
  void SetMuted(bool muted) override;
  [[nodiscard]] bool SelectAudio(std::string_view id) override;
  [[nodiscard]] bool SelectQuality(std::string_view id) override;
  [[nodiscard]] bool SelectAutomaticQuality() override;
  [[nodiscard]] bool SelectText(std::string_view id) override;
  void HideText() override;
  void SetRate(double rate) override;
  [[nodiscard]] ui::PlayerSample Sample() const override;
  [[nodiscard]] ui::TrackCatalogue Tracks() const override;

 private:
  template <typename Event>
  void Forward(ui::PlayerSignal signal);
  void Signal(ui::PlayerSignal signal);

  player::Player& player_;
  Observer* observer_ = nullptr;
  std::vector<player::Subscription> subscriptions_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
};

}

#endif
