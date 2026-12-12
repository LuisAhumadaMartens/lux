#include "lux/desktop_ui/caption_fonts.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/match.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/font_memory.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/base/byte_reader.h"
#include "umbra/observability/log.h"

namespace lux::desktop_ui {
namespace {

constexpr std::size_t kMaxAttachmentFaces = 64;
constexpr std::size_t kMaxAttachedRunBytes = 4096;

std::size_t AttachmentFaceCount(const penumbra::SharedBytes& bytes) {
  constexpr std::size_t kTagLength = 4;
  if (bytes.size() < kTagLength) {
    return 0;
  }
  const std::string_view tag(reinterpret_cast<const char*>(bytes.data()),
                             kTagLength);
  if (tag != "ttcf") {
    const bool standalone = tag == std::string_view("\0\1\0\0", kTagLength) ||
                            tag == "OTTO" || tag == "true";
    return standalone ? 1 : 0;
  }
  umbra::base::ByteReader header(bytes.span().subspan(kTagLength));
  const auto version = header.ReadU32();
  const auto count = header.ReadU32();
  constexpr std::uint32_t kVersion1 = 0x00010000;
  constexpr std::uint32_t kVersion2 = 0x00020000;
  if (!version.ok() || (*version != kVersion1 && *version != kVersion2) ||
      !count.ok() || *count > kMaxAttachmentFaces) {
    return 0;
  }
  constexpr std::size_t kSignatureFields = 3;
  const std::size_t words =
      *count + (*version == kVersion2 ? kSignatureFields : 0);
  return words <= header.remaining() / sizeof(std::uint32_t) ? *count : 0;
}

std::vector<CaptionFonts::Face> OpenFaces(
    const CaptionFontAttachments& attachments) {
  std::vector<CaptionFonts::Face> faces;
  if (attachments == nullptr) {
    return faces;
  }
  const auto memory = std::make_shared<FontMemory>();
  constexpr std::size_t kMaxFaceInputBytes = 64U << 20;
  std::size_t remaining_bytes = kMaxFaceInputBytes;
  std::size_t attempts = 0;
  for (const auto& bytes : *attachments) {
    const std::size_t count = AttachmentFaceCount(bytes);
    for (std::size_t index = 0; index < count; ++index) {
      if (attempts == kMaxAttachmentFaces) {
        return faces;
      }
      if (bytes.size() > remaining_bytes) {
        break;
      }
      remaining_bytes -= bytes.size();
      ++attempts;
      auto face = FontFace::Create(bytes.span(), index, memory);
      if (!face.ok() || !(*face)->Scalable()) {
        continue;
      }
      auto families = (*face)->FamilyNames();
      if (families.empty()) {
        continue;
      }
      auto shaper = TextShaper::Create(bytes.span(), index);
      if (!shaper.ok()) {
        continue;
      }
      faces.push_back({.id = faces.size() + 1,
                       .families = std::move(families),
                       .rasteriser = *std::move(face),
                       .shaper = *std::move(shaper),
                       .reported_shaping_fallback = false,
                       .reported_invalid_outline = false});
    }
  }
  return faces;
}

}

CaptionFonts::CaptionFonts(CaptionFontAttachments attachments)
    : attachments_(std::move(attachments)) {}

const std::vector<CaptionFonts::Face>& CaptionFonts::Faces() const {
  if (!faces_.has_value()) {
    faces_ = OpenFaces(attachments_);
  }
  return *faces_;
}

void CaptionFonts::Face::WarnShapingFallback() const {
  if (!reported_shaping_fallback) {
    reported_shaping_fallback = true;
    LUX_LOG(kText, kWarning) << "ASS caption font could not shape all text; "
                                "using the bundled fallback";
  }
}

bool CaptionFonts::Face::SupportsRun(std::string_view text) const {
  if (text.size() <= kMaxAttachedRunBytes) {
    return true;
  }
  WarnShapingFallback();
  return false;
}

ShapedText CaptionFonts::Face::Shape(std::string_view text,
                                     TextDirection direction,
                                     const TextShaper& fallback) const {
  if (!SupportsRun(text)) {
    return fallback.Shape(text, direction);
  }
  ShapedText shaped = shaper->Shape(text, direction);
  bool missing = shaped.glyphs.empty() && !text.empty();
  for (auto& glyph : shaped.glyphs) {
    glyph.face_id = id;
    missing = missing || glyph.glyph == 0;
  }
  if (!missing) {
    return shaped;
  }
  WarnShapingFallback();
  if (shaped.glyphs.empty()) {
    return fallback.Shape(text, direction);
  }
  ShapedText result;
  result.direction = shaped.direction;
  std::span<const ShapedGlyph> remaining(shaped.glyphs);
  std::size_t previous = text.size();
  std::size_t missing_start = text.size();
  std::size_t missing_end = 0;
  const auto append_missing = [&] {
    if (missing_start >= missing_end) {
      return;
    }
    const ShapedText substitute =
        fallback.Shape(text.substr(missing_start, missing_end - missing_start),
                       shaped.direction);
    for (auto glyph : substitute.glyphs) {
      glyph.cluster += static_cast<std::uint32_t>(missing_start);
      result.glyphs.push_back(glyph);
    }
    result.advance += substitute.advance;
    missing_start = text.size();
    missing_end = 0;
  };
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
          shaped.direction == TextDirection::kRightToLeft ? previous : next;
      missing_start =
          std::min(missing_start, static_cast<std::size_t>(cluster));
      missing_end = std::max(missing_end, limit);
    } else {
      append_missing();
      for (const auto& glyph : group) {
        result.advance += glyph.x_advance;
        result.glyphs.push_back(glyph);
      }
    }
    previous = cluster;
  }
  append_missing();
  return result;
}

const CaptionFonts::Face* CaptionFonts::Match(std::string_view family,
                                              bool bold, bool italic) const {
  if (family.empty()) {
    return nullptr;
  }
  const Face* best = nullptr;
  int lowest = std::numeric_limits<int>::max();
  for (const Face& face : Faces()) {
    if (std::ranges::none_of(face.families, [family](std::string_view name) {
          return absl::EqualsIgnoreCase(family, name);
        })) {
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
  const auto& faces = Faces();
  return id > 0 && id <= faces.size() ? &faces.at(id - 1) : nullptr;
}

}
