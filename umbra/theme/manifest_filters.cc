#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "json_access.h"
#include "manifest_internal.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/json.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/effect_names.h"

namespace umbra::theme {
namespace {

constexpr size_t kMaxStacks = 16;
constexpr std::string_view kEffect = "effect";
constexpr std::string_view kFillFilter = "ui.video.fill.filter";

class StackChecker {
 public:
  explicit StackChecker(ManifestContext& context) : context_(&context) {}

  void CheckStack(const std::string& member, const base::JsonValue& value) {
    const base::JsonValue::Array* stack = AsArray(&value);
    if (stack == nullptr) {
      context_->Error("theme.filter.stack", member,
                      "a filter stack is an array of operations");
      return;
    }
    const auto limit =
        static_cast<size_t>(context_->contract->max_filter_operations);
    if (stack->empty() || stack->size() > limit) {
      context_->Error(
          "theme.filter.length", member,
          absl::StrCat("a filter stack has one to ", limit, " operations"));
    }
    const bool has_effect = std::ranges::any_of(
        *stack, [](const base::JsonValue& item) { return IsEffect(item); });
    for (size_t index = 0; index < stack->size(); ++index) {
      const base::JsonValue& item = (*stack)[index];
      const std::string item_member = Child(member, index);
      if (IsEffect(item)) {
        if (stack->size() != 1) {
          context_->Error("theme.filter.effect.stack", item_member,
                          "a registered effect occupies the whole stack");
        }
        CheckEffect(item_member, item);
      } else {
        CheckOperation(item_member, item, index, has_effect);
      }
    }
  }

 private:
  static bool IsEffect(const base::JsonValue& item) {
    const base::JsonValue::Object* object = AsObject(&item);
    const std::string* name =
        object == nullptr ? nullptr : AsString(Member(*object, "op"));
    return name != nullptr && *name == kEffect;
  }

  void CheckEffect(const std::string& member, const base::JsonValue& item) {
    const base::JsonValue::Object* object = AsObject(&item);
    for (const base::JsonMember& entry : *object) {
      if (entry.key != "op" && entry.key != "name" && entry.key != "fallback" &&
          entry.key != "parameters") {
        context_->Error("theme.filter.member", Child(member, entry.key),
                        absl::StrCat("an effect has no member ", entry.key));
      }
    }
    const std::string* name = AsString(Member(*object, "name"));
    if (name == nullptr || !IsEffectName(*name)) {
      context_->Error("theme.filter.effect.name", Child(member, "name"),
                      "an effect name is a reverse-DNS name of three to "
                      "eight lower-case segments");
    }
    if (const base::JsonValue* parameters = Member(*object, "parameters")) {
      const base::JsonValue::Object* values = AsObject(parameters);
      bool valid = values != nullptr &&
                   values->size() <= penumbra::kMaxVideoFilterEffectParameters;
      if (valid) {
        for (const base::JsonMember& entry : *values) {
          valid = valid && IsEffectParameterName(entry.key) &&
                  AsNumber(&entry.value).has_value();
        }
      }
      if (!valid) {
        context_->Error("theme.filter.effect.parameters",
                        Child(member, "parameters"),
                        "effect parameters are up to sixteen numbers with "
                        "lower-case names");
      }
    }
    const base::JsonValue* fallback = Member(*object, "fallback");
    if (fallback == nullptr) {
      context_->Error("theme.filter.effect.fallback", Child(member, "fallback"),
                      "an effect needs a built-in fallback stack");
      return;
    }
    CheckFallback(Child(member, "fallback"), *fallback);
  }

  void CheckFallback(const std::string& member, const base::JsonValue& value) {
    const base::JsonValue::Array* fallback = AsArray(&value);
    const auto limit =
        static_cast<size_t>(context_->contract->max_effect_fallback_operations);
    if (fallback == nullptr || fallback->empty() || fallback->size() > limit) {
      context_->Error("theme.filter.effect.fallback", member,
                      absl::StrCat("an effect fallback has one to ", limit,
                                   " built-in operations"));
      return;
    }
    for (size_t index = 0; index < fallback->size(); ++index) {
      const base::JsonValue& item = (*fallback)[index];
      if (IsEffect(item)) {
        context_->Error("theme.filter.effect.nested", Child(member, index),
                        "a fallback holds built-in operations, not an effect");
      } else {
        CheckOperation(Child(member, index), item, index, false);
      }
    }
  }

  void CheckOperation(const std::string& member, const base::JsonValue& item,
                      size_t index, bool beside_effect) {
    const base::JsonValue::Object* object = AsObject(&item);
    const std::string* name =
        object == nullptr ? nullptr : AsString(Member(*object, "op"));
    if (name == nullptr) {
      context_->Error("theme.filter.operation", member,
                      "an operation is an object with an op member");
      return;
    }
    const auto found = context_->contract->filter_operations.find(*name);
    if (found == context_->contract->filter_operations.end()) {
      context_->Error("theme.filter.operation", Child(member, "op"),
                      absl::StrCat(*name, " is not a filter operation"));
      return;
    }
    if (beside_effect) {
      return;
    }
    if (found->second.first_only && index != 0) {
      context_->Error("theme.filter.blur.position", member,
                      "a blur can only be the first operation");
    }
    CheckParameters(member, *object, *name, found->second);
  }

  void CheckParameters(const std::string& member,
                       const base::JsonValue::Object& object,
                       const std::string& name,
                       const FilterOperation& operation) {
    size_t units = 0;
    for (const base::JsonMember& entry : object) {
      if (entry.key == "op") {
        continue;
      }
      const std::string entry_member = Child(member, entry.key);
      const auto parameter = operation.parameters.find(entry.key);
      if (parameter == operation.parameters.end()) {
        context_->Error("theme.filter.member", entry_member,
                        absl::StrCat(name, " has no parameter ", entry.key));
        continue;
      }
      if (name == "blur") {
        ++units;
      }
      CheckParameter(entry_member, entry.value, parameter->second);
    }
    if (name == "blur") {
      if (units != 1) {
        context_->Error("theme.filter.blur.unit", member,
                        "a blur sets exactly one of radius_px and "
                        "radius_percent");
      }
      return;
    }
    for (const auto& [key, parameter] : operation.parameters) {
      if (Member(object, key) == nullptr) {
        context_->Error("theme.filter.parameter", member,
                        absl::StrCat(name, " needs the parameter ", key));
      }
    }
  }

  void CheckParameter(const std::string& member, const base::JsonValue& value,
                      const FilterParameter& parameter) {
    if (parameter.is_colour) {
      if (!CheckColour(value)) {
        context_->Error("theme.filter.colour", member,
                        "a tint colour is a token reference or a colour "
                        "object");
      }
      return;
    }
    const std::optional<double> number = AsNumber(&value);
    if (!number.has_value() || *number < parameter.minimum ||
        *number > parameter.maximum) {
      context_->Error(
          "theme.filter.range", member,
          absl::StrCat("the value must be a number from ", parameter.minimum,
                       " to ", parameter.maximum));
    }
  }

  ManifestContext* context_;
};

bool UsesPixelBlur(const base::JsonValue& value) {
  const base::JsonValue::Array* stack = AsArray(&value);
  if (stack == nullptr) {
    return false;
  }
  return std::ranges::any_of(*stack, [](const base::JsonValue& item) {
    const base::JsonValue::Object* object = AsObject(&item);
    if (object == nullptr) {
      return false;
    }
    if (Member(*object, "radius_px") != nullptr) {
      return true;
    }
    const base::JsonValue* fallback = Member(*object, "fallback");
    return fallback != nullptr && UsesPixelBlur(*fallback);
  });
}

void CheckFillFilter(ManifestContext& context, const std::string& member,
                     const base::JsonValue::Object& settings,
                     const base::JsonValue::Object& filters) {
  const base::JsonValue* value = Member(settings, kFillFilter);
  if (value == nullptr) {
    return;
  }
  const std::string* name = AsString(value);
  if (name == nullptr || name->empty()) {
    return;
  }
  const std::string pointer = Child(member, kFillFilter);
  const base::JsonValue* stack = Member(filters, *name);
  if (stack == nullptr) {
    context.Error("theme.filter.unknown", pointer,
                  absl::StrCat("the filter stack ", *name, " does not exist"));
    return;
  }
  if (UsesPixelBlur(*stack)) {
    context.Error("theme.filter.ambient", pointer,
                  absl::StrCat("the stack ", *name,
                               " blurs by pixels, and an ambient fill blurs "
                               "by a percentage of the shorter side"));
  }
}

}

void CheckFilters(ManifestContext& context,
                  const base::JsonValue::Object& manifest) {
  static const base::JsonValue::Object kNone;
  const base::JsonValue* value = Member(manifest, "filters");
  const base::JsonValue::Object* filters = AsObject(value);
  if (value != nullptr && filters == nullptr) {
    context.Error("theme.manifest.type", "/filters",
                  "filters must be an object");
  }
  if (filters == nullptr) {
    filters = &kNone;
  }
  if (filters->size() > kMaxStacks) {
    context.Error(
        "theme.filter.limit", "/filters",
        absl::StrCat("a theme has at most ", kMaxStacks, " filter stacks"));
  }
  StackChecker plain(context);
  for (const base::JsonMember& stack : *filters) {
    const std::string member = Child("/filters", stack.key);
    if (!IsThemeName(stack.key)) {
      context.Error("theme.filter.name", member,
                    "a filter stack name is a lower-case name");
    }
    plain.CheckStack(member, stack.value);
  }
  if (const base::JsonValue::Object* settings =
          AsObject(Member(manifest, "settings"))) {
    CheckFillFilter(context, "/settings", *settings, *filters);
  }
  if (const base::JsonValue::Object* options =
          AsObject(Member(manifest, "options"))) {
    for (const base::JsonMember& option : *options) {
      const base::JsonValue::Object* body = AsObject(&option.value);
      const base::JsonValue::Object* overlays =
          body == nullptr ? nullptr : AsObject(Member(*body, "settings"));
      if (overlays == nullptr) {
        continue;
      }
      for (const base::JsonMember& overlay : *overlays) {
        if (const base::JsonValue::Object* settings =
                AsObject(&overlay.value)) {
          CheckFillFilter(
              context,
              Child(Child(Child("/options", option.key), "settings"),
                    overlay.key),
              *settings, *filters);
        }
      }
    }
  }
}

}
