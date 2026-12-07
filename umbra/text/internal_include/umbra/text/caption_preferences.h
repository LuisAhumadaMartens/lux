#ifndef UMBRA_TEXT_CAPTION_PREFERENCES_H_
#define UMBRA_TEXT_CAPTION_PREFERENCES_H_

#include "penumbra/interface/port_types.h"
#include "umbra/settings/store.h"

namespace umbra::text {

[[nodiscard]] penumbra::CaptionPreferences ResolveCaptionPreferences(
    const settings::Snapshot& settings,
    const penumbra::CaptionPreferences& platform);

}

#endif
