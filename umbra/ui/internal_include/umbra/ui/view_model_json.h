#ifndef UMBRA_UI_VIEW_MODEL_JSON_H_
#define UMBRA_UI_VIEW_MODEL_JSON_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {

enum class Section : std::uint8_t {
  kControls,
  kMenu,
  kSeekBar,
  kFocus,
  kAnnouncements,
  kModes
};

inline constexpr std::array<Section, 6> kSections{
    Section::kControls, Section::kMenu,          Section::kSeekBar,
    Section::kFocus,    Section::kAnnouncements, Section::kModes};

enum class JsonStyle : std::uint8_t { kCompact, kIndented };

class JsonWriter {
 public:
  explicit JsonWriter(JsonStyle style) : style_(style) {}

  void Begin(char open);
  void End(char close);
  void Key(std::string_view key);
  void String(std::string_view value);
  void Int(std::int64_t value);
  void Bool(bool value);
  void Null();
  void Double(double value);
  [[nodiscard]] std::string Take();

 private:
  void Raw(std::string_view value);
  void Separate();
  void Newline();

  JsonStyle style_;
  std::string text_;
  std::vector<bool> stack_;
  bool after_key_ = false;
};

[[nodiscard]] std::string_view SectionName(Section section);
[[nodiscard]] std::string_view PresentationName(PresentationMode mode);
[[nodiscard]] std::uint64_t SectionVersion(const ViewModel& view_model,
                                           Section section);
void WriteSection(JsonWriter& out, const ViewModel& view_model,
                  Section section);
[[nodiscard]] std::string SectionToJson(const ViewModel& view_model,
                                        Section section);

}

#endif
