#include "lux/desktop_ui/strings.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/strings/str_cat.h"
#include "lux/desktop_ui/ui_strings/generated/strings.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui {
namespace {

std::string ArgumentText(const umbra::ui::TextArg& arg) {
  struct Visitor {
    std::string operator()(std::int64_t value) const {
      return absl::StrCat(value);
    }
    std::string operator()(double value) const { return absl::StrCat(value); }
    std::string operator()(const std::string& value) const { return value; }
  };
  return std::visit(Visitor{}, arg.value);
}

const umbra::ui::TextArg* FindArgument(
    std::string_view name, const std::vector<umbra::ui::TextArg>& args) {
  for (const auto& arg : args) {
    if (arg.name == name) {
      return &arg;
    }
  }
  return nullptr;
}

struct NumberValue {
  std::int64_t integer;
  bool integral;
};

std::optional<NumberValue> NumberArgument(const umbra::ui::TextArg* argument) {
  if (argument == nullptr) {
    return std::nullopt;
  }
  if (const auto* value = std::get_if<std::int64_t>(&argument->value)) {
    return NumberValue{.integer = *value, .integral = true};
  }
  if (const auto* value = std::get_if<double>(&argument->value)) {
    if (!std::isfinite(*value)) {
      return NumberValue{.integer = 0, .integral = false};
    }
    if (*value < -9'223'372'036'854'775'808.0 ||
        *value >= 9'223'372'036'854'775'808.0 || *value != std::trunc(*value)) {
      return NumberValue{.integer = 0, .integral = false};
    }
    return NumberValue{.integer = static_cast<std::int64_t>(*value),
                       .integral = true};
  }
  return std::nullopt;
}

std::string PluralCategory(const NumberValue& number, Locale locale) {
  if (!number.integral) {
    return "other";
  }
  const std::int64_t remainder10 = number.integer % 10;
  const std::int64_t remainder100 = number.integer % 100;
  const std::int64_t mod10 = remainder10 < 0 ? -remainder10 : remainder10;
  const std::int64_t mod100 = remainder100 < 0 ? -remainder100 : remainder100;
  if (locale != Locale::kRussian) {
    return number.integer == 1 || number.integer == -1 ? "one" : "other";
  }
  if (mod10 == 1 && mod100 != 11) {
    return "one";
  }
  if (mod10 >= 2 && mod10 <= 4 && (mod100 < 12 || mod100 > 14)) {
    return "few";
  }
  if (mod10 == 0 || (mod10 >= 5 && mod10 <= 9) ||
      (mod100 >= 11 && mod100 <= 14)) {
    return "many";
  }
  return "other";
}

std::size_t MatchingBrace(std::string_view text, std::size_t opening) {
  std::size_t depth = 0;
  for (std::size_t index = opening; index < text.size(); ++index) {
    if (text[index] == '{') {
      ++depth;
    } else if (text[index] == '}') {
      --depth;
      if (depth == 0) {
        return index;
      }
    }
  }
  return std::string_view::npos;
}

std::vector<std::string_view> SplitTopLevel(std::string_view text) {
  std::vector<std::string_view> parts;
  std::size_t depth = 0;
  std::size_t start = 0;
  for (std::size_t index = 0; index < text.size(); ++index) {
    if (text[index] == '{') {
      ++depth;
    } else if (text[index] == '}') {
      --depth;
    } else if (text[index] == ',' && depth == 0) {
      parts.push_back(text.substr(start, index - start));
      start = index + 1;
    }
  }
  parts.push_back(text.substr(start));
  return parts;
}

std::string_view Trim(std::string_view text) {
  const auto is_space = [](char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
  };
  while (!text.empty() && is_space(text.front())) {
    text.remove_prefix(1);
  }
  while (!text.empty() && is_space(text.back())) {
    text.remove_suffix(1);
  }
  return text;
}

struct Branch {
  std::string_view selector;
  std::string_view body;
};

std::vector<Branch> ParseBranches(std::string_view text) {
  std::vector<Branch> branches;
  std::size_t index = 0;
  const auto is_space = [](char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n';
  };
  while (index < text.size()) {
    while (index < text.size() && is_space(text[index])) {
      ++index;
    }
    if (index == text.size()) {
      break;
    }
    const std::size_t selector_start = index;
    while (index < text.size() && !is_space(text[index]) &&
           text[index] != '{') {
      ++index;
    }
    const std::string_view selector =
        text.substr(selector_start, index - selector_start);
    while (index < text.size() && is_space(text[index])) {
      ++index;
    }
    if (index >= text.size() || text[index] != '{') {
      return {};
    }
    const std::size_t close = MatchingBrace(text, index);
    if (close == std::string_view::npos) {
      return {};
    }
    branches.push_back(
        Branch{.selector = selector,
               .body = text.substr(index + 1, close - index - 1)});
    index = close + 1;
  }
  return branches;
}

const Branch* FindBranch(std::string_view selector,
                         const std::vector<Branch>& branches) {
  for (const auto& branch : branches) {
    if (branch.selector == selector) {
      return &branch;
    }
  }
  return nullptr;
}

const Branch* SelectBranch(std::string_view kind,
                           const umbra::ui::TextArg& argument,
                           const std::vector<Branch>& branches, Locale locale,
                           std::optional<std::string>& plural_value) {
  if (kind == "plural") {
    const std::optional<NumberValue> number = NumberArgument(&argument);
    if (!number.has_value()) {
      return FindBranch("other", branches);
    }
    plural_value = ArgumentText(argument);
    const std::string category = PluralCategory(*number, locale);
    if (const Branch* branch = FindBranch(category, branches)) {
      return branch;
    }
    return FindBranch("other", branches);
  }
  if (kind == "select") {
    const std::string value = ArgumentText(argument);
    if (const Branch* branch = FindBranch(value, branches)) {
      return branch;
    }
    return FindBranch("other", branches);
  }
  return nullptr;
}

std::string FormatMessage(
    std::string_view text, const std::vector<umbra::ui::TextArg>& args,
    Locale locale,
    const std::optional<std::string>& plural_value = std::nullopt);

std::string FormatArgument(std::string_view expression,
                           const std::vector<umbra::ui::TextArg>& args,
                           Locale locale,
                           const std::optional<std::string>& plural_value) {
  const std::vector<std::string_view> parts = SplitTopLevel(expression);
  const std::string_view name = Trim(parts.front());
  const umbra::ui::TextArg* argument = FindArgument(name, args);
  if (parts.size() == 1) {
    return argument == nullptr ? absl::StrCat("{", expression, "}")
                               : ArgumentText(*argument);
  }
  if (parts.size() < 3 || argument == nullptr) {
    return absl::StrCat("{", expression, "}");
  }
  const std::string_view kind = Trim(parts[1]);
  const std::vector<Branch> branches = ParseBranches(parts[2]);
  std::optional<std::string> selected_plural;
  const Branch* selected =
      SelectBranch(kind, *argument, branches, locale, selected_plural);
  if (selected == nullptr) {
    return absl::StrCat("{", expression, "}");
  }
  return FormatMessage(selected->body, args, locale,
                       kind == "plural" ? selected_plural : plural_value);
}

std::string FormatMessage(std::string_view text,
                          const std::vector<umbra::ui::TextArg>& args,
                          Locale locale,
                          const std::optional<std::string>& plural_value) {
  std::string result;
  std::size_t index = 0;
  while (index < text.size()) {
    if (text[index] == '#' && plural_value.has_value()) {
      absl::StrAppend(&result, *plural_value);
      ++index;
      continue;
    }
    if (text[index] == '{') {
      const std::size_t close = MatchingBrace(text, index);
      if (close != std::string_view::npos) {
        const std::string_view expression =
            text.substr(index + 1, close - index - 1);
        absl::StrAppend(&result,
                        FormatArgument(expression, args, locale, plural_value));
        index = close + 1;
        continue;
      }
    }
    result.push_back(text[index]);
    ++index;
  }
  return result;
}

std::string_view Template(std::string_view key, Locale locale) {
  for (const auto& message : generated::kMessages) {
    if (message.key == key) {
      switch (locale) {
        case Locale::kEnglish:
          return message.english;
        case Locale::kRussian:
          return message.russian;
        case Locale::kPseudoAccented:
          return message.pseudo_accented;
        case Locale::kPseudoMirrored:
          return message.pseudo_mirrored;
      }
    }
  }
  return key;
}

}

std::string FormatPattern(std::string_view pattern,
                          const std::vector<umbra::ui::TextArg>& args,
                          Locale locale) {
  return FormatMessage(pattern, args, locale);
}

std::string PseudoAccent(std::string_view text) {
  struct Mapping {
    char plain;
    std::string_view accented;
  };
  static constexpr std::array<Mapping, 15> kMap{{
      {.plain = 'a', .accented = "\xC3\xA1"},
      {.plain = 'e', .accented = "\xC3\xA9"},
      {.plain = 'i', .accented = "\xC3\xAD"},
      {.plain = 'o', .accented = "\xC3\xB3"},
      {.plain = 'u', .accented = "\xC3\xBA"},
      {.plain = 'c', .accented = "\xC3\xA7"},
      {.plain = 'n', .accented = "\xC3\xB1"},
      {.plain = 'y', .accented = "\xC3\xBD"},
      {.plain = 'A', .accented = "\xC3\x81"},
      {.plain = 'E', .accented = "\xC3\x89"},
      {.plain = 'I', .accented = "\xC3\x8D"},
      {.plain = 'O', .accented = "\xC3\x93"},
      {.plain = 'U', .accented = "\xC3\x9A"},
      {.plain = 'C', .accented = "\xC3\x87"},
      {.plain = 'N', .accented = "\xC3\x91"},
  }};
  std::string result = "[";
  bool in_placeholder = false;
  for (const char character : text) {
    if (character == '{') {
      in_placeholder = true;
    }
    bool mapped = false;
    if (!in_placeholder) {
      for (const auto& mapping : kMap) {
        if (mapping.plain == character) {
          absl::StrAppend(&result, mapping.accented);
          mapped = true;
          break;
        }
      }
    }
    if (!mapped) {
      result.push_back(character);
    }
    if (character == '}') {
      in_placeholder = false;
    }
  }
  absl::StrAppend(&result, " ~~]");
  return result;
}

std::string StringCatalogue::Resolve(
    std::string_view key, const std::vector<umbra::ui::TextArg>& args) const {
  return FormatMessage(Template(key, locale_), args, locale_);
}

std::string FormatClock(std::int64_t microseconds, bool with_hours) {
  const std::int64_t total_seconds =
      (microseconds < 0 ? 0 : microseconds) / 1'000'000;
  const std::int64_t hours = total_seconds / 3600;
  const std::int64_t minutes = (total_seconds / 60) % 60;
  const std::int64_t seconds = total_seconds % 60;
  if (with_hours || hours > 0) {
    return absl::StrCat(hours, ":", absl::Dec(minutes, absl::kZeroPad2), ":",
                        absl::Dec(seconds, absl::kZeroPad2));
  }
  return absl::StrCat(total_seconds / 60, ":",
                      absl::Dec(seconds, absl::kZeroPad2));
}

}
