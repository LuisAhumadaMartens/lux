#ifndef TEST_UMBRA_UI_FAKE_UI_PLAYER_H_
#define TEST_UMBRA_UI_FAKE_UI_PLAYER_H_

#include <string>
#include <string_view>
#include <vector>

#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::ui {

class FakeUiPlayer final : public UiPlayer {
 public:
  void SetObserver(Observer* observer) override { observer_ = observer; }
  void Play() override {
    calls.emplace_back("play");
    if (reject_play) {
      Emit(PlayerSignal::kPlayRejected);
      return;
    }
    if (start_inside_play) {
      sample.paused = false;
      Emit(PlayerSignal::kPlaying);
    }
  }
  void Pause() override { calls.emplace_back("pause"); }
  void Seek(Micros position_us, bool precise) override {
    calls.push_back((precise ? "seek:" : "fast_seek:") +
                    std::to_string(position_us));
  }
  void SetVolume(double volume) override {
    calls.push_back("volume:" + std::to_string(volume));
  }
  void SetMuted(bool muted) override {
    calls.emplace_back(muted ? "muted:true" : "muted:false");
  }
  [[nodiscard]] bool SelectAudio(std::string_view id) override {
    calls.push_back("audio:" + std::string(id));
    for (AudioOption& option : tracks.audio) {
      option.selected = option.id == id;
    }
    return accept_selection;
  }
  [[nodiscard]] bool SelectQuality(std::string_view id) override {
    calls.push_back("quality:" + std::string(id));
    return accept_selection;
  }
  [[nodiscard]] bool SelectAutomaticQuality() override {
    calls.emplace_back("quality:auto");
    return accept_selection;
  }
  [[nodiscard]] bool SelectText(std::string_view id) override {
    calls.push_back("text:" + std::string(id));
    for (TextOption& option : tracks.text) {
      option.showing = option.id == id;
    }
    return accept_selection;
  }
  void HideText() override {
    calls.emplace_back("text:off");
    for (TextOption& option : tracks.text) {
      option.showing = false;
    }
  }
  void SetRate(double rate) override {
    calls.push_back("rate:" + std::to_string(rate));
    sample.rate = rate;
    tracks.rate = rate;
  }
  [[nodiscard]] PlayerSample Sample() const override { return sample; }
  [[nodiscard]] TrackCatalogue Tracks() const override { return tracks; }

  void Emit(PlayerSignal signal) {
    if (observer_ != nullptr) {
      observer_->OnPlayerSignal(signal);
    }
  }
  [[nodiscard]] bool Observed() const { return observer_ != nullptr; }

  PlayerSample sample;
  TrackCatalogue tracks;
  std::vector<std::string> calls;
  bool reject_play = false;
  bool start_inside_play = false;
  bool accept_selection = true;

 private:
  Observer* observer_ = nullptr;
};

}

#endif
