#ifndef UMBRA_PLAYER_SETTINGS_ACCESS_H_
#define UMBRA_PLAYER_SETTINGS_ACCESS_H_

#include <string_view>

#include "absl/status/status.h"
#include "umbra/player/settings.h"

namespace umbra::settings {
class Snapshot;
}

namespace umbra::player::internal {

class SettingsAccess {
 public:
  static absl::Status SetUserFromString(Settings& settings,
                                        std::string_view key,
                                        std::string_view value);
  [[nodiscard]] static settings::Snapshot Snapshot(const Settings& settings);
};

}

#endif
