#ifndef UMBRA_BASE_XML_CHARACTER_REFERENCE_H_
#define UMBRA_BASE_XML_CHARACTER_REFERENCE_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace umbra::base {

[[nodiscard]] std::optional<std::uint32_t> ParseXmlCharacterReference(
    std::string_view reference);
void AppendXmlCharacterUtf8(std::uint32_t code_point, std::string& output);

}

#endif
