#include "umbra/base/xml_character_reference.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace umbra::base {

std::optional<std::uint32_t> ParseXmlCharacterReference(
    std::string_view reference) {
  if (!reference.starts_with("&#") || !reference.ends_with(';')) {
    return std::nullopt;
  }
  std::string_view digits = reference.substr(2, reference.size() - 3);
  const bool hexadecimal = digits.starts_with('x');
  if (hexadecimal) {
    digits.remove_prefix(1);
  }
  if (digits.empty()) {
    return std::nullopt;
  }
  const std::uint32_t base = hexadecimal ? 16 : 10;
  std::uint32_t code_point = 0;
  for (const char digit : digits) {
    std::uint32_t value = 0;
    if (digit >= '0' && digit <= '9') {
      value = static_cast<std::uint32_t>(digit - '0');
    } else if (hexadecimal && digit >= 'a' && digit <= 'f') {
      value = static_cast<std::uint32_t>(digit - 'a') + 10;
    } else if (hexadecimal && digit >= 'A' && digit <= 'F') {
      value = static_cast<std::uint32_t>(digit - 'A') + 10;
    } else {
      return std::nullopt;
    }
    if (code_point > (0x10ffff - value) / base) {
      return std::nullopt;
    }
    code_point = (code_point * base) + value;
  }
  const bool valid = code_point == 0x09 || code_point == 0x0a ||
                     code_point == 0x0d ||
                     (code_point >= 0x20 && code_point <= 0xd7ff) ||
                     (code_point >= 0xe000 && code_point <= 0xfffd) ||
                     (code_point >= 0x10000 && code_point <= 0x10ffff);
  return valid ? std::optional(code_point) : std::nullopt;
}

void AppendXmlCharacterUtf8(std::uint32_t code_point, std::string& output) {
  if (code_point <= 0x7f) {
    output.push_back(static_cast<char>(code_point));
  } else if (code_point <= 0x7ff) {
    output.push_back(static_cast<char>(0xc0 | (code_point >> 6)));
    output.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
  } else if (code_point <= 0xffff) {
    output.push_back(static_cast<char>(0xe0 | (code_point >> 12)));
    output.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
  } else {
    output.push_back(static_cast<char>(0xf0 | (code_point >> 18)));
    output.push_back(static_cast<char>(0x80 | ((code_point >> 12) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | ((code_point >> 6) & 0x3f)));
    output.push_back(static_cast<char>(0x80 | (code_point & 0x3f)));
  }
}

}
