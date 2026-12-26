#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "umbra/base/json.h"
#include "umbra/settings/setting_types.h"
#include "umbra/settings/setting_value.h"
#include "umbra/settings/store.h"

namespace umbra::settings {
namespace {

std::optional<Value> ListValue(const base::JsonValue::Array& array) {
  std::vector<std::string> elements;
  for (const base::JsonValue& item : array) {
    const std::string* text = std::get_if<std::string>(&item.value);
    if (text == nullptr) {
      return std::nullopt;
    }
    elements.push_back(*text);
  }
  return Value(std::move(elements));
}

std::optional<Value> ThemeValue(ValueType type, const base::JsonValue& json) {
  const auto* number = std::get_if<base::JsonNumber>(&json.value);
  switch (type) {
    case ValueType::kBoolean:
      if (const bool* flag = std::get_if<bool>(&json.value)) {
        return Value(*flag);
      }
      break;
    case ValueType::kInteger:
    case ValueType::kDuration:
    case ValueType::kByteSize:
      if (number != nullptr) {
        if (const auto whole = number->AsInt64()) {
          return Value(*whole);
        }
      }
      break;
    case ValueType::kDouble:
      if (number != nullptr) {
        if (const auto real = number->AsDouble()) {
          return Value(*real);
        }
      }
      break;
    case ValueType::kEnum:
    case ValueType::kString:
      if (const std::string* text = std::get_if<std::string>(&json.value)) {
        return Value(*text);
      }
      break;
    case ValueType::kStringList:
      if (const auto* array =
              std::get_if<base::JsonValue::Array>(&json.value)) {
        return ListValue(*array);
      }
      break;
  }
  return std::nullopt;
}

}

absl::Status Store::ReplaceThemeJson(std::string_view json) {
  const absl::StatusOr<base::JsonValue> parsed =
      base::ParseJson(json, base::JsonLimits{});
  const auto* object =
      parsed.ok() ? std::get_if<base::JsonValue::Object>(&parsed->value)
                  : nullptr;
  if (object == nullptr) {
    return absl::InvalidArgumentError(
        "The theme settings are not a JSON object");
  }
  std::vector<ThemeSetting> settings;
  settings.reserve(object->size());
  for (const base::JsonMember& member : *object) {
    const auto found = FindSetting(registry_, member.key);
    if (!found.has_value()) {
      return RejectSetting(*redactor_, member.key, "", "is not a known setting",
                           "a key from the settings schema");
    }
    const SettingInfo& info = registry_.settings[found->index];
    std::optional<Value> value = ThemeValue(info.type, member.value);
    if (!value.has_value()) {
      return RejectSetting(*redactor_, info.name, "",
                           "has a value of the wrong type",
                           DescribeAllowed(info));
    }
    settings.emplace_back(member.key, *std::move(value));
  }
  return ReplaceTheme(settings);
}

}
