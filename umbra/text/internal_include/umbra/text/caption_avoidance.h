#ifndef UMBRA_TEXT_CAPTION_AVOIDANCE_H_
#define UMBRA_TEXT_CAPTION_AVOIDANCE_H_

#include <optional>
#include <span>

#include "umbra/text/caption_layout.h"

namespace umbra::text {

[[nodiscard]] CaptionRect AvoidCaptionUi(CaptionRect home, CaptionRect safe,
                                         std::span<const CaptionRect> occupied);

class CaptionMotion {
 public:
  CaptionRect Update(CaptionRect home, CaptionRect safe,
                     std::span<const CaptionRect> occupied, double now_ms,
                     bool reduced_motion);
  [[nodiscard]] CaptionRect Target(CaptionRect home, CaptionRect safe) const;
  [[nodiscard]] bool Active(double now_ms) const;

 private:
  struct Offset {
    float x = 0;
    float y = 0;
    friend bool operator==(const Offset&, const Offset&) = default;
  };

  [[nodiscard]] Offset Sample(double now_ms) const;

  bool initialised_ = false;
  Offset start_;
  Offset target_;
  double started_ms_ = 0;
  std::optional<double> relaxing_since_ms_;
};

}

#endif
