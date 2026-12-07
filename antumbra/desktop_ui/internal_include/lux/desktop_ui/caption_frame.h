#ifndef LUX_DESKTOP_UI_CAPTION_FRAME_H_
#define LUX_DESKTOP_UI_CAPTION_FRAME_H_

#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/player.h"

namespace lux::desktop_ui {

class DesktopUi;

void RefreshCaptionFrame(umbra::player::Player& player, penumbra::Port& port,
                         DesktopUi& ui, double media_time,
                         penumbra::CaptionPreferences& platform_preferences);

}

#endif
