#ifndef UMBRA_THEME_TEST_MANIFEST_TEST_SUPPORT_H_
#define UMBRA_THEME_TEST_MANIFEST_TEST_SUPPORT_H_

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "umbra/base/json.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme::manifest_testing {

inline std::string ReadText(const std::string& path) {
  const std::ifstream stream(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << stream.rdbuf();
  return buffer.str();
}

inline base::JsonValue Parse(std::string_view text) {
  absl::StatusOr<base::JsonValue> parsed = base::ParseJson(
      text, base::JsonLimits{.max_nesting = 64, .max_entries = 100000});
  return parsed.ok() ? std::move(*parsed) : base::JsonValue{};
}

inline std::string Serialise(const base::JsonValue& value) {
  absl::StatusOr<std::string> text = base::SerializeCanonicalJson(value);
  return text.ok() ? *text : std::string();
}

inline std::vector<std::string> SplitPointer(std::string_view pointer) {
  std::vector<std::string> tokens;
  size_t start = 1;
  while (start <= pointer.size() && !pointer.empty()) {
    const size_t end = std::min(pointer.find('/', start), pointer.size());
    std::string token(pointer.substr(start, end - start));
    for (size_t at = token.find('~'); at != std::string::npos;
         at = token.find('~', at + 1)) {
      if (at + 1 < token.size()) {
        token.replace(at, 2, token[at + 1] == '1' ? "/" : "~");
      }
    }
    tokens.push_back(std::move(token));
    start = end + 1;
  }
  return tokens;
}

inline size_t ToIndex(const std::string& text) {
  size_t value = 0;
  std::from_chars(text.data(), std::to_address(text.end()), value);
  return value;
}

inline base::JsonValue* Walk(base::JsonValue* root,
                             const std::vector<std::string>& tokens,
                             size_t count) {
  base::JsonValue* current = root;
  for (size_t index = 0; index < count && current != nullptr; ++index) {
    if (auto* object = std::get_if<base::JsonValue::Object>(&current->value)) {
      base::JsonValue* next = nullptr;
      for (base::JsonMember& member : *object) {
        if (member.key == tokens[index]) {
          next = &member.value;
        }
      }
      current = next;
    } else if (auto* array =
                   std::get_if<base::JsonValue::Array>(&current->value)) {
      const size_t position = ToIndex(tokens[index]);
      current = position < array->size() ? &(*array)[position] : nullptr;
    } else {
      current = nullptr;
    }
  }
  return current;
}

inline void Edit(base::JsonValue& root, std::string_view operation,
                 std::string_view pointer, const base::JsonValue& value) {
  const std::vector<std::string> tokens = SplitPointer(pointer);
  base::JsonValue* parent = Walk(&root, tokens, tokens.size() - 1);
  if (parent == nullptr) {
    return;
  }
  const std::string& last = tokens.back();
  if (operation == "append") {
    base::JsonValue* target = Walk(&root, tokens, tokens.size());
    if (auto* array = target == nullptr ? nullptr
                                        : std::get_if<base::JsonValue::Array>(
                                              &target->value)) {
      array->push_back(value);
    }
    return;
  }
  if (auto* object = std::get_if<base::JsonValue::Object>(&parent->value)) {
    for (auto it = object->begin(); it != object->end(); ++it) {
      if (it->key == last) {
        if (operation == "remove") {
          object->erase(it);
        } else {
          it->value = value;
        }
        return;
      }
    }
    if (operation == "set") {
      object->push_back(base::JsonMember{.key = last, .value = value});
    }
  } else if (auto* array =
                 std::get_if<base::JsonValue::Array>(&parent->value)) {
    const size_t position = ToIndex(last);
    if (position < array->size()) {
      if (operation == "remove") {
        array->erase(array->begin() + static_cast<std::ptrdiff_t>(position));
      } else {
        (*array)[position] = value;
      }
    }
  }
}

struct Node {
  std::map<std::string, Node> children;
  std::string type;
  std::string value;
};

inline std::string Render(const Node& node) {
  std::string text = "{";
  bool first = true;
  for (const auto& [name, child] : node.children) {
    if (!first) {
      text += ",";
    }
    first = false;
    text += R"(")" + name + R"(":)";
    if (child.children.empty()) {
      text +=
          R"({"$type":")" + child.type + R"(","$value":)" + child.value + "}";
    } else {
      text += Render(child);
    }
  }
  return text + "}";
}

inline std::string SampleValue(const std::string& type) {
  if (type == "color") {
    return R"({"colorSpace":"oklch","components":[0.5,0.1,200]})";
  }
  if (type == "dimension") {
    return R"({"value":4,"unit":"px"})";
  }
  if (type == "duration") {
    return R"({"value":120,"unit":"ms"})";
  }
  if (type == "number") {
    return "0.5";
  }
  if (type == "cubicBezier") {
    return "[0.2,0,0,1]";
  }
  if (type == "fontFamily") {
    return R"(["inherit","system"])";
  }
  if (type == "fontWeight") {
    return "400";
  }
  return R"({"color":{"colorSpace":"srgb","components":[0,0,0]},)"
         R"("offsetX":{"value":0,"unit":"px"},"offsetY":{"value":2,"unit":"px"},)"
         R"("blur":{"value":4,"unit":"px"},"spread":{"value":0,"unit":"px"}})";
}

inline void Insert(Node& root, const std::string& path, std::string type,
                   std::string value) {
  Node* node = &root;
  size_t start = 0;
  while (true) {
    const size_t end = path.find('.', start);
    node = &node->children[path.substr(start, end - start)];
    if (end == std::string::npos) {
      break;
    }
    start = end + 1;
  }
  node->type = std::move(type);
  node->value = std::move(value);
}

inline std::string SemanticTokens(
    const Contract& contract,
    const std::map<std::string, std::string>& overrides = {},
    std::initializer_list<std::string_view> omit = {}) {
  Node root;
  for (const auto& [name, type] : contract.semantic_tokens) {
    bool skipped = false;
    for (const std::string_view item : omit) {
      skipped = skipped || item == name;
    }
    if (skipped) {
      continue;
    }
    const auto replacement = overrides.find(name);
    const std::string sample =
        name == "color.surface.scrim" ? "\"#000000\"" : SampleValue(type);
    Insert(root, name, type,
           replacement == overrides.end() ? sample : replacement->second);
  }
  return Render(root);
}

inline void CollectFiles(const base::JsonValue& value,
                         std::vector<std::string>& out) {
  if (const auto* text = std::get_if<std::string>(&value.value)) {
    for (const std::string_view suffix :
         {".tokens.json", ".svg", ".txt", ".woff2", ".otf", ".ttf"}) {
      if (text->size() > suffix.size() && text->ends_with(suffix) &&
          text->find(' ') == std::string::npos &&
          text->find('{') == std::string::npos) {
        out.push_back(*text);
      }
    }
  } else if (const auto* object =
                 std::get_if<base::JsonValue::Object>(&value.value)) {
    for (const base::JsonMember& member : *object) {
      CollectFiles(member.value, out);
    }
  } else if (const auto* array =
                 std::get_if<base::JsonValue::Array>(&value.value)) {
    for (const base::JsonValue& item : *array) {
      CollectFiles(item, out);
    }
  }
}

inline void CollectParts(const base::JsonValue& value,
                         std::set<std::string>& parts) {
  if (const auto* object = std::get_if<base::JsonValue::Object>(&value.value)) {
    for (const base::JsonMember& member : *object) {
      const auto* text = std::get_if<std::string>(&member.value.value);
      if (member.key == "target" && text != nullptr &&
          text->starts_with("icon.")) {
        parts.insert(text->substr(5));
      }
      CollectParts(member.value, parts);
    }
  } else if (const auto* array =
                 std::get_if<base::JsonValue::Array>(&value.value)) {
    for (const base::JsonValue& item : *array) {
      CollectParts(item, parts);
    }
  }
}

inline std::string IconWithParts(const std::set<std::string>& parts) {
  std::string svg = R"(<svg viewBox="0 0 24 24">)";
  for (const std::string& part : parts) {
    svg += R"(<path id=")" + part + R"(" d="M 1 1 L 5 1 L 5 5 Z"/>)";
  }
  return svg + "</svg>";
}

inline const base::JsonValue* Find(const base::JsonValue* value,
                                   std::string_view key) {
  const auto* object =
      value == nullptr ? nullptr
                       : std::get_if<base::JsonValue::Object>(&value->value);
  if (object == nullptr) {
    return nullptr;
  }
  for (const base::JsonMember& member : *object) {
    if (member.key == key) {
      return &member.value;
    }
  }
  return nullptr;
}

inline std::string BaseTokenFile(const base::JsonValue& manifest) {
  const base::JsonValue* base_list = Find(Find(&manifest, "tokens"), "base");
  const auto* list =
      base_list == nullptr
          ? nullptr
          : std::get_if<base::JsonValue::Array>(&base_list->value);
  if (list == nullptr || list->empty()) {
    return {};
  }
  const auto* path = std::get_if<std::string>(&(*list)[0].value);
  return path == nullptr ? std::string() : *path;
}

inline ThemeFiles FilesFor(
    const std::string& manifest, const Contract& contract,
    const std::map<std::string, std::string>& overrides = {},
    std::initializer_list<std::string_view> omit = {}) {
  ThemeFiles files;
  files["theme.json"] = manifest;
  const base::JsonValue parsed = Parse(manifest);
  std::vector<std::string> referenced;
  CollectFiles(parsed, referenced);
  const std::string base_file = BaseTokenFile(parsed);
  std::set<std::string> parts;
  CollectParts(parsed, parts);
  for (const std::string& path : referenced) {
    if (path.ends_with(".tokens.json")) {
      files[path] = path == base_file
                        ? SemanticTokens(contract, overrides, omit)
                        : std::string("{}");
    } else if (path.ends_with(".svg")) {
      files[path] = IconWithParts(parts);
    } else {
      files[path] = "x";
    }
  }
  return files;
}

}

#endif
