#include "lux/desktop_ui/caption_fonts.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>
#include <string_view>
#include <utility>

#include "absl/strings/match.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/observability/log.h"

namespace lux::desktop_ui {
namespace {

constexpr std::size_t kMaxAttachmentFaces = 64;

bool IsSfnt(const penumbra::SharedBytes& bytes) {
  constexpr std::size_t kTagLength = 4;
  if (bytes.size() < kTagLength) {
    return false;
  }
  const std::string_view tag(reinterpret_cast<const char*>(bytes.data()),
                             kTagLength);
  return tag == std::string_view("\0\1\0\0", kTagLength) || tag == "OTTO" ||
         tag == "true" || tag == "ttcf";
}

}

CaptionFonts::CaptionFonts(CaptionFontAttachments attachments)
    : attachments_(std::move(attachments)) {
  if (attachments_ == nullptr) {
    return;
  }
  std::size_t attempts = 0;
  for (const auto& bytes : *attachments_) {
    if (!IsSfnt(bytes)) {
      continue;
    }
    std::size_t count = 1;
    for (std::size_t index = 0; index < count; ++index) {
      if (attempts == kMaxAttachmentFaces) {
        return;
      }
      ++attempts;
      auto face = FontFace::Create(bytes.span(), index);
      if (!face.ok()) {
        continue;
      }
      count = std::min((*face)->Count(), kMaxAttachmentFaces);
      if (!(*face)->Scalable() || (*face)->Family().empty()) {
        continue;
      }
      auto shaper = TextShaper::Create(bytes.span(), index);
      if (!shaper.ok()) {
        continue;
      }
      faces_.push_back({.id = faces_.size() + 1,
                        .rasteriser = *std::move(face),
                        .shaper = *std::move(shaper),
                        .reported_missing_glyph = false});
    }
  }
}

ShapedText CaptionFonts::Face::Shape(std::string_view text,
                                     TextDirection direction,
                                     const TextShaper& fallback) const {
  ShapedText shaped = shaper->Shape(text, direction);
  bool missing = false;
  for (auto& glyph : shaped.glyphs) {
    glyph.face_id = id;
    missing = missing || glyph.glyph == 0;
  }
  if (!missing) {
    return shaped;
  }
  if (!reported_missing_glyph) {
    reported_missing_glyph = true;
    LUX_LOG(kText, kWarning)
        << "ASS caption font lacks a glyph; using the bundled fallback";
  }
  ShapedText result;
  result.direction = direction;
  std::span<const ShapedGlyph> remaining(shaped.glyphs);
  std::size_t previous = text.size();
  while (!remaining.empty()) {
    const auto cluster = remaining.front().cluster;
    const auto end =
        std::ranges::find_if(remaining, [cluster](const ShapedGlyph& glyph) {
          return glyph.cluster != cluster;
        });
    const auto group =
        remaining.first(static_cast<std::size_t>(end - remaining.begin()));
    remaining = remaining.subspan(group.size());
    if (std::ranges::any_of(
            group, [](const ShapedGlyph& glyph) { return glyph.glyph == 0; })) {
      const auto next =
          remaining.empty() ? text.size() : remaining.front().cluster;
      const auto limit =
          direction == TextDirection::kRightToLeft ? previous : next;
      ShapedText substitute =
          fallback.Shape(text.substr(cluster, limit - cluster), direction);
      for (auto& glyph : substitute.glyphs) {
        glyph.cluster += cluster;
      }
      result.advance += substitute.advance;
      result.glyphs.insert(result.glyphs.end(), substitute.glyphs.begin(),
                           substitute.glyphs.end());
    } else {
      for (const auto& glyph : group) {
        result.advance += glyph.x_advance;
        result.glyphs.push_back(glyph);
      }
    }
    previous = cluster;
  }
  return result;
}

const CaptionFonts::Face* CaptionFonts::Match(std::string_view family,
                                              bool bold, bool italic) const {
  if (family.empty()) {
    return nullptr;
  }
  const Face* best = nullptr;
  int lowest = std::numeric_limits<int>::max();
  for (const Face& face : faces_) {
    if (!absl::EqualsIgnoreCase(family, face.rasteriser->Family())) {
      continue;
    }
    const int score = static_cast<int>(face.rasteriser->Bold() != bold) +
                      static_cast<int>(face.rasteriser->Italic() != italic);
    if (score == 0) {
      return &face;
    }
    if (score < lowest) {
      lowest = score;
      best = &face;
    }
  }
  if (best != nullptr && !reported_style_fallback_) {
    reported_style_fallback_ = true;
    LUX_LOG(kText, kWarning) << "ASS caption font style unavailable; using an "
                                "attached fallback style";
  }
  if (best == nullptr && !reported_fallback_ &&
      (bold || italic || !absl::EqualsIgnoreCase(family, "Inter"))) {
    reported_fallback_ = true;
    LUX_LOG(kText, kWarning)
        << "ASS caption font unavailable; using the bundled fallback";
  }
  return best;
}

const CaptionFonts::Face* CaptionFonts::Find(std::size_t id) const {
  return id > 0 && id <= faces_.size() ? &faces_.at(id - 1) : nullptr;
}

}
