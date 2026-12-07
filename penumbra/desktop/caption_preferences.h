#ifndef PENUMBRA_DESKTOP_CAPTION_PREFERENCES_H_
#define PENUMBRA_DESKTOP_CAPTION_PREFERENCES_H_

#include <array>
#include <functional>
#include <memory>

#include "penumbra/interface/port.h"

namespace penumbra::desktop {

template <typename T>
struct CaptionAppearanceValue {
  bool use_value = false;
  T value{};
};

enum class CaptionDisplayType { kForcedOnly, kAutomatic, kAlwaysOn, kUnknown };
enum class CaptionAppearanceEdge {
  kUndefined,
  kNone,
  kRaised,
  kDepressed,
  kUniform,
  kDropShadow
};

struct CaptionAppearance {
  CaptionDisplayType display = CaptionDisplayType::kUnknown;
  CaptionAppearanceValue<double> size;
  CaptionAppearanceValue<std::array<double, 3>> foreground;
  CaptionAppearanceValue<double> foreground_opacity;
  CaptionAppearanceValue<std::array<double, 3>> background;
  CaptionAppearanceValue<double> background_opacity;
  CaptionAppearanceValue<std::array<double, 3>> window;
  CaptionAppearanceValue<double> window_opacity;
  CaptionAppearanceValue<CaptionAppearanceEdge> edge;
};

CaptionPreferences MapCaptionAppearance(const CaptionAppearance& appearance);

class CaptionAppearanceSource {
 public:
  virtual ~CaptionAppearanceSource() = default;
  [[nodiscard]] virtual CaptionAppearance Read() const = 0;
  virtual void Observe(std::function<void()> changed) = 0;
};

std::unique_ptr<CaptionAppearanceSource> CreateCaptionAppearanceSource();

class DesktopCaptionPreferences final {
 public:
  explicit DesktopCaptionPreferences(
      std::unique_ptr<CaptionAppearanceSource> source);
  ~DesktopCaptionPreferences();
  DesktopCaptionPreferences(const DesktopCaptionPreferences&) = delete;
  DesktopCaptionPreferences& operator=(const DesktopCaptionPreferences&) =
      delete;

  [[nodiscard]] CaptionPreferences Get() const;
  void SetObserver(std::shared_ptr<CaptionPreferencesObserver> observer);

 private:
  struct State;
  std::shared_ptr<State> state_;
  std::shared_ptr<CaptionAppearanceSource> source_;
};

}

#endif
