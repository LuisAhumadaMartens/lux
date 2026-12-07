#ifndef PENUMBRA_DESKTOP_CAPTION_PREFERENCES_MAC_H_
#define PENUMBRA_DESKTOP_CAPTION_PREFERENCES_MAC_H_

#include <MediaAccessibility/MediaAccessibility.h>

#include <memory>

#include "penumbra/desktop/caption_preferences.h"

namespace penumbra::desktop {

struct CaptionAppearanceMacApi {
  decltype(&MACaptionAppearanceGetDisplayType) display =
      MACaptionAppearanceGetDisplayType;
  decltype(&MACaptionAppearanceGetRelativeCharacterSize) size =
      MACaptionAppearanceGetRelativeCharacterSize;
  decltype(&MACaptionAppearanceCopyForegroundColor) foreground =
      MACaptionAppearanceCopyForegroundColor;
  decltype(&MACaptionAppearanceGetForegroundOpacity) foreground_opacity =
      MACaptionAppearanceGetForegroundOpacity;
  decltype(&MACaptionAppearanceCopyBackgroundColor) background =
      MACaptionAppearanceCopyBackgroundColor;
  decltype(&MACaptionAppearanceGetBackgroundOpacity) background_opacity =
      MACaptionAppearanceGetBackgroundOpacity;
  decltype(&MACaptionAppearanceCopyWindowColor) window =
      MACaptionAppearanceCopyWindowColor;
  decltype(&MACaptionAppearanceGetWindowOpacity) window_opacity =
      MACaptionAppearanceGetWindowOpacity;
  decltype(&MACaptionAppearanceGetTextEdgeStyle) edge =
      MACaptionAppearanceGetTextEdgeStyle;
};

std::unique_ptr<CaptionAppearanceSource> CreateCaptionAppearanceSource(
    CaptionAppearanceMacApi api);

}

#endif
