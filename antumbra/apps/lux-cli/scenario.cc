#include "lux/cli/scenario.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

#include "absl/strings/charconv.h"

namespace lux::cli {
namespace {

constexpr std::size_t kMaxDepth = 16;
constexpr std::int64_t kMaxMilliseconds = 1'000'000'000'000;
constexpr std::int64_t kMaxMicroseconds = 1'000'000'000'000'000;
constexpr std::int64_t kMaxIndex = 1'000'000;

struct JsonNumber {
  bool integer = false;
  std::int64_t integral = 0;
  double real = 0.0;
};

struct Json {
  using Object = std::vector<std::pair<std::string, Json>>;
  using Array = std::vector<Json>;
  std::variant<std::nullptr_t, bool, JsonNumber, std::string, Object, Array>
      value;
};

std::string Quote(std::string_view text) {
  constexpr std::size_t kLimit = 40;
  std::string result = "\"";
  for (const char character : text.substr(0, kLimit)) {
    const bool printable = character >= 0x20 && character <= 0x7e &&
                           character != '"' && character != '\\';
    result.push_back(printable ? character : '?');
  }
  if (text.size() > kLimit) {
    result += "...";
  }
  result.push_back('"');
  return result;
}

class JsonReader {
 public:
  explicit JsonReader(std::string_view input) : input_(input) {}

  std::optional<Json> Parse(std::string* error) {
    std::optional<Json> value = Read(0);
    if (value.has_value()) {
      Space();
      if (position_ != input_.size()) {
        value = Fail("unexpected text after the document");
      }
    }
    if (!value.has_value()) {
      *error = "scenario is not valid JSON: " + message_ + " at byte " +
               std::to_string(failure_position_);
    }
    return value;
  }

 private:
  std::nullopt_t Fail(std::string message) {
    if (message_.empty()) {
      message_ = std::move(message);
      failure_position_ = position_;
    }
    return std::nullopt;
  }

  void Space() {
    while (position_ < input_.size() &&
           (input_[position_] == ' ' || input_[position_] == '\n' ||
            input_[position_] == '\r' || input_[position_] == '\t')) {
      ++position_;
    }
  }

  bool Take(char value) {
    Space();
    if (position_ < input_.size() && input_[position_] == value) {
      ++position_;
      return true;
    }
    return false;
  }

  bool TakeLiteral(std::string_view literal) {
    if (input_.substr(position_, literal.size()) != literal) {
      return false;
    }
    position_ += literal.size();
    return true;
  }

  std::optional<Json> Read(std::size_t depth) {
    Space();
    if (position_ == input_.size()) {
      return Fail("the document ends early");
    }
    if (depth > kMaxDepth) {
      return Fail("the document is nested too deeply");
    }
    const char first = input_[position_];
    if (first == '{') {
      ++position_;
      return ReadObject(depth);
    }
    if (first == '[') {
      ++position_;
      return ReadArray(depth);
    }
    if (first == '"') {
      std::optional<std::string> text = ReadString();
      if (!text.has_value()) {
        return std::nullopt;
      }
      return Json{std::move(*text)};
    }
    if (TakeLiteral("null")) {
      return Json{nullptr};
    }
    if (TakeLiteral("true")) {
      return Json{true};
    }
    if (TakeLiteral("false")) {
      return Json{false};
    }
    return ReadNumber();
  }

  std::optional<Json> ReadObject(std::size_t depth) {
    Json::Object object;
    if (Take('}')) {
      return Json{std::move(object)};
    }
    for (;;) {
      Space();
      std::optional<std::string> key = ReadString();
      if (!key.has_value()) {
        return std::nullopt;
      }
      if (!Take(':')) {
        return Fail("expected a colon");
      }
      for (const auto& entry : object) {
        if (entry.first == *key) {
          return Fail("duplicate field " + Quote(*key));
        }
      }
      std::optional<Json> value = Read(depth + 1);
      if (!value.has_value()) {
        return std::nullopt;
      }
      object.emplace_back(std::move(*key), std::move(*value));
      if (Take('}')) {
        return Json{std::move(object)};
      }
      if (!Take(',')) {
        return Fail("expected a comma or a closing brace");
      }
    }
  }

  std::optional<Json> ReadArray(std::size_t depth) {
    Json::Array array;
    if (Take(']')) {
      return Json{std::move(array)};
    }
    for (;;) {
      std::optional<Json> value = Read(depth + 1);
      if (!value.has_value()) {
        return std::nullopt;
      }
      array.push_back(std::move(*value));
      if (array.size() > kMaxScenarioSteps) {
        return Fail("an array is too long");
      }
      if (Take(']')) {
        return Json{std::move(array)};
      }
      if (!Take(',')) {
        return Fail("expected a comma or a closing bracket");
      }
    }
  }

  std::optional<std::string> ReadString() {
    if (position_ >= input_.size() || input_[position_] != '"') {
      Fail("expected a string");
      return std::nullopt;
    }
    ++position_;
    std::string result;
    while (position_ < input_.size()) {
      const char value = input_[position_++];
      if (value == '"') {
        return result;
      }
      if (value == '\\') {
        if (!ReadEscape(&result)) {
          return std::nullopt;
        }
      } else if (static_cast<unsigned char>(value) < 0x20) {
        Fail("a control character in a string");
        return std::nullopt;
      } else {
        result.push_back(value);
      }
    }
    Fail("a string is not closed");
    return std::nullopt;
  }

  bool ReadEscape(std::string* result) {
    if (position_ == input_.size()) {
      Fail("a string is not closed");
      return false;
    }
    const char escaped = input_[position_++];
    switch (escaped) {
      case '"':
      case '\\':
      case '/':
        result->push_back(escaped);
        return true;
      case 'b':
        result->push_back('\b');
        return true;
      case 'f':
        result->push_back('\f');
        return true;
      case 'n':
        result->push_back('\n');
        return true;
      case 'r':
        result->push_back('\r');
        return true;
      case 't':
        result->push_back('\t');
        return true;
      case 'u':
        return ReadUnicodeEscape(result);
      default:
        Fail("an unknown escape in a string");
        return false;
    }
  }

  bool ReadUnicodeEscape(std::string* result) {
    if (position_ + 4 > input_.size()) {
      Fail("an incomplete unicode escape");
      return false;
    }
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < 4; ++index) {
      const char digit = input_[position_++];
      value <<= 4;
      if (digit >= '0' && digit <= '9') {
        value += static_cast<std::uint32_t>(digit - '0');
      } else if (digit >= 'a' && digit <= 'f') {
        value += static_cast<std::uint32_t>(digit - 'a' + 10);
      } else if (digit >= 'A' && digit <= 'F') {
        value += static_cast<std::uint32_t>(digit - 'A' + 10);
      } else {
        Fail("an invalid unicode escape");
        return false;
      }
    }
    if (value >= 0xd800 && value <= 0xdfff) {
      Fail("a surrogate in a unicode escape");
      return false;
    }
    if (value <= 0x7f) {
      result->push_back(static_cast<char>(value));
    } else if (value <= 0x7ff) {
      result->push_back(static_cast<char>(0xc0 | (value >> 6)));
      result->push_back(static_cast<char>(0x80 | (value & 0x3f)));
    } else {
      result->push_back(static_cast<char>(0xe0 | (value >> 12)));
      result->push_back(static_cast<char>(0x80 | ((value >> 6) & 0x3f)));
      result->push_back(static_cast<char>(0x80 | (value & 0x3f)));
    }
    return true;
  }

  bool ReadDigits() {
    const std::size_t start = position_;
    while (position_ < input_.size() && input_[position_] >= '0' &&
           input_[position_] <= '9') {
      ++position_;
    }
    return position_ != start;
  }

  bool ScanFraction() {
    if (position_ < input_.size() && input_[position_] == '.') {
      ++position_;
      if (!ReadDigits()) {
        Fail("a number needs digits after the point");
        return false;
      }
    }
    return true;
  }

  bool ScanExponent() {
    if (position_ >= input_.size() ||
        (input_[position_] != 'e' && input_[position_] != 'E')) {
      return true;
    }
    ++position_;
    if (position_ < input_.size() &&
        (input_[position_] == '+' || input_[position_] == '-')) {
      ++position_;
    }
    if (!ReadDigits()) {
      Fail("a number needs digits in its exponent");
      return false;
    }
    return true;
  }

  std::optional<Json> ReadNumber() {
    const std::size_t start = position_;
    if (position_ < input_.size() && input_[position_] == '-') {
      ++position_;
    }
    if (position_ < input_.size() && input_[position_] == '0') {
      ++position_;
    } else if (!ReadDigits()) {
      position_ = start;
      return Fail("expected a value");
    }
    if (!ScanFraction() || !ScanExponent()) {
      return std::nullopt;
    }
    const std::string_view text = input_.substr(start, position_ - start);
    const bool integer = text.find_first_of(".eE") == std::string_view::npos;
    const char* const begin = text.data();
    const char* const end = std::to_address(text.end());
    JsonNumber number;
    number.integer = integer;
    if (integer) {
      const auto parsed = std::from_chars(begin, end, number.integral);
      if (parsed.ec != std::errc{} || parsed.ptr != end) {
        return Fail("a number is out of range");
      }
      number.real = static_cast<double>(number.integral);
    } else {
      const auto parsed = absl::from_chars(begin, end, number.real);
      if (parsed.ec != std::errc{} || parsed.ptr != end ||
          !std::isfinite(number.real)) {
        return Fail("a number is out of range");
      }
    }
    return Json{number};
  }

  std::string_view input_;
  std::size_t position_ = 0;
  std::size_t failure_position_ = 0;
  std::string message_;
};

const Json* Find(const Json::Object& object, std::string_view name) {
  for (const auto& entry : object) {
    if (entry.first == name) {
      return &entry.second;
    }
  }
  return nullptr;
}

class StepReader {
 public:
  StepReader(const Json::Object* object, std::size_t number, std::string* error)
      : object_(object),
        context_("scenario step " + std::to_string(number)),
        error_(error) {}

  bool Read(ScenarioStep* step) {
    const Json* action = Find(*object_, "do");
    if (action == nullptr) {
      return Fail("needs a \"do\" field");
    }
    const auto* action_name = std::get_if<std::string>(&action->value);
    if (action_name == nullptr) {
      return Fail("\"do\" must be a string");
    }
    if (!ReadAction(*action_name, step)) {
      return false;
    }
    if (const Json* after = Find(*object_, "after")) {
      if (!ReadAfter(*after, step)) {
        return false;
      }
    }
    return CheckFields(*action_name);
  }

 private:
  bool Fail(const std::string& message) {
    *error_ = context_ + " " + message;
    return false;
  }

  bool ReadAction(const std::string& name, ScenarioStep* step) {
    if (name == "play") {
      step->action = ScenarioAction::kPlay;
      return true;
    }
    if (name == "pause") {
      step->action = ScenarioAction::kPause;
      return true;
    }
    if (name == "quit") {
      step->action = ScenarioAction::kQuit;
      return true;
    }
    if (name == "seek") {
      step->action = ScenarioAction::kSeek;
      return ReadInteger("target_us", kMaxMicroseconds, &step->target_us) &&
             ReadMode(step) && ReadOrigin(step);
    }
    if (name == "seek_to_live") {
      step->action = ScenarioAction::kSeekToLive;
      return true;
    }
    if (name == "rate") {
      step->action = ScenarioAction::kRate;
      return ReadRate(step);
    }
    if (name == "select_audio") {
      step->action = ScenarioAction::kSelectAudio;
      return ReadInteger("index", kMaxIndex, &step->index);
    }
    if (name == "select_quality") {
      step->action = ScenarioAction::kSelectQuality;
      return ReadQuality(step);
    }
    if (name == "theme") {
      step->action = ScenarioAction::kTheme;
      return ReadTheme(step);
    }
    return Fail("has an unknown action " + Quote(name));
  }

  bool ReadInteger(std::string_view name, std::int64_t maximum,
                   std::int64_t* value) {
    const Json* field = Find(*object_, name);
    if (field == nullptr) {
      return Fail("needs a " + Quote(name) + " field");
    }
    return IntegerValue(name, *field, maximum, value);
  }

  bool IntegerValue(std::string_view name, const Json& field,
                    std::int64_t maximum, std::int64_t* value) {
    const auto* number = std::get_if<JsonNumber>(&field.value);
    if (number == nullptr || !number->integer || number->integral < 0 ||
        number->integral > maximum) {
      return Fail(Quote(name) + " must be an integer from 0 to " +
                  std::to_string(maximum));
    }
    *value = number->integral;
    return true;
  }

  bool ReadMode(ScenarioStep* step) {
    const Json* mode = Find(*object_, "mode");
    if (mode == nullptr) {
      return true;
    }
    const auto* text = std::get_if<std::string>(&mode->value);
    if (text != nullptr && *text == "accurate") {
      step->fast = false;
      return true;
    }
    if (text != nullptr && *text == "fast") {
      step->fast = true;
      return true;
    }
    return Fail(R"(has an unknown seek mode; use "accurate" or "fast")");
  }

  bool ReadOrigin(ScenarioStep* step) {
    const Json* origin = Find(*object_, "from");
    if (origin == nullptr) {
      return true;
    }
    const auto* text = std::get_if<std::string>(&origin->value);
    if (text != nullptr && *text == "zero") {
      step->from_seekable_start = false;
      return true;
    }
    if (text != nullptr && *text == "seekable_start") {
      step->from_seekable_start = true;
      return true;
    }
    return Fail(
        R"(has an unknown seek origin; use "zero" or "seekable_start")");
  }

  bool ReadRate(ScenarioStep* step) {
    const Json* field = Find(*object_, "rate");
    if (field == nullptr) {
      return Fail("needs a \"rate\" field");
    }
    const auto* number = std::get_if<JsonNumber>(&field->value);
    if (number == nullptr || !(number->real > 0.0)) {
      return Fail("\"rate\" must be a number above zero");
    }
    step->rate = number->real;
    return true;
  }

  bool ReadQuality(ScenarioStep* step) {
    const Json* field = Find(*object_, "index");
    if (field == nullptr) {
      return Fail("needs an \"index\" field");
    }
    if (const auto* text = std::get_if<std::string>(&field->value)) {
      if (*text != "auto") {
        return Fail(R"("index" must be an integer or "auto")");
      }
      step->automatic = true;
      return true;
    }
    step->automatic = false;
    return IntegerValue("index", *field, kMaxIndex, &step->index);
  }

  bool ReadTheme(ScenarioStep* step) {
    const Json* field = Find(*object_, "id");
    if (field == nullptr) {
      return Fail("needs an \"id\" field");
    }
    const auto* text = std::get_if<std::string>(&field->value);
    if (text == nullptr) {
      return Fail("\"id\" must be a string");
    }
    step->theme = *text;
    return true;
  }

  bool ReadAfter(const Json& after, ScenarioStep* step) {
    const auto* condition = std::get_if<Json::Object>(&after.value);
    if (condition == nullptr) {
      return Fail("\"after\" must be an object");
    }
    if (condition->size() != 1) {
      return Fail(
          "\"after\" needs exactly one of \"event\", \"ms\" or "
          "\"position_us\"");
    }
    const auto& [name, value] = condition->front();
    if (name == "event") {
      const auto* text = std::get_if<std::string>(&value.value);
      if (text == nullptr) {
        return Fail("\"event\" must be a string");
      }
      if (!IsScenarioEvent(*text)) {
        return Fail("has an unknown event " + Quote(*text));
      }
      step->wait = ScenarioWait::kEvent;
      step->event = *text;
      return true;
    }
    if (name == "ms") {
      step->wait = ScenarioWait::kDelay;
      return IntegerValue("ms", value, kMaxMilliseconds, &step->wait_value);
    }
    if (name == "position_us") {
      step->wait = ScenarioWait::kPosition;
      return IntegerValue("position_us", value, kMaxMicroseconds,
                          &step->wait_value);
    }
    return Fail("has an unknown condition " + Quote(name));
  }

  bool CheckFields(const std::string& action) {
    for (const auto& entry : *object_) {
      const std::string& name = entry.first;
      if (name == "do" || name == "after") {
        continue;
      }
      const bool applies = (name == "target_us" && action == "seek") ||
                           (name == "mode" && action == "seek") ||
                           (name == "from" && action == "seek") ||
                           (name == "rate" && action == "rate") ||
                           (name == "index" && (action == "select_audio" ||
                                                action == "select_quality")) ||
                           (name == "id" && action == "theme");
      if (applies) {
        continue;
      }
      const bool known = name == "target_us" || name == "mode" ||
                         name == "from" || name == "rate" || name == "index" ||
                         name == "id";
      if (known) {
        return Fail("has the field " + Quote(name) +
                    ", which does not apply to " + Quote(action));
      }
      return Fail("has an unknown field " + Quote(name));
    }
    return true;
  }

  const Json::Object* object_;
  std::string context_;
  std::string* error_;
};

bool ReadSteps(const Json::Array& steps, Scenario* scenario,
               std::string* error) {
  if (steps.empty()) {
    *error = "scenario needs at least one step";
    return false;
  }
  for (std::size_t index = 0; index < steps.size(); ++index) {
    const std::size_t number = index + 1;
    const auto* object = std::get_if<Json::Object>(&steps[index].value);
    if (object == nullptr) {
      *error = "scenario step " + std::to_string(number) + " must be an object";
      return false;
    }
    ScenarioStep step;
    if (!StepReader(object, number, error).Read(&step)) {
      return false;
    }
    if (!scenario->steps.empty() &&
        scenario->steps.back().action == ScenarioAction::kQuit) {
      *error = "scenario step " + std::to_string(number - 1) +
               " is \"quit\", which must be the last step";
      return false;
    }
    scenario->steps.push_back(std::move(step));
  }
  return true;
}

}

std::string_view ScenarioActionName(ScenarioAction action) {
  switch (action) {
    case ScenarioAction::kPlay:
      return "play";
    case ScenarioAction::kPause:
      return "pause";
    case ScenarioAction::kSeek:
      return "seek";
    case ScenarioAction::kSeekToLive:
      return "seek_to_live";
    case ScenarioAction::kRate:
      return "rate";
    case ScenarioAction::kSelectAudio:
      return "select_audio";
    case ScenarioAction::kSelectQuality:
      return "select_quality";
    case ScenarioAction::kTheme:
      return "theme";
    case ScenarioAction::kQuit:
      return "quit";
  }
  return "";
}

ScenarioParseResult ParseScenario(std::string_view text) {
  ScenarioParseResult result;
  std::optional<Json> document = JsonReader(text).Parse(&result.error);
  if (!document.has_value()) {
    return result;
  }
  const auto* root = std::get_if<Json::Object>(&document->value);
  if (root == nullptr) {
    result.error = "scenario must be a JSON object";
    return result;
  }
  for (const auto& entry : *root) {
    if (entry.first != "schema" && entry.first != "steps") {
      result.error = "scenario has an unknown field " + Quote(entry.first);
      return result;
    }
  }
  const Json* schema = Find(*root, "schema");
  if (schema == nullptr) {
    result.error = "scenario needs a \"schema\" field";
    return result;
  }
  const auto* version = std::get_if<JsonNumber>(&schema->value);
  if (version == nullptr || !version->integer || version->integral != 1) {
    result.error = "scenario \"schema\" must be 1";
    return result;
  }
  const Json* steps = Find(*root, "steps");
  if (steps == nullptr) {
    result.error = "scenario needs a \"steps\" field";
    return result;
  }
  const auto* list = std::get_if<Json::Array>(&steps->value);
  if (list == nullptr) {
    result.error = "scenario \"steps\" must be an array";
    return result;
  }
  if (!ReadSteps(*list, &result.scenario, &result.error)) {
    result.scenario.steps.clear();
  }
  return result;
}

ScenarioParseResult ReadScenarioFile(const std::string& path) {
  ScenarioParseResult result;
  std::ifstream file(path, std::ios::in | std::ios::binary);
  if (!file) {
    result.error = "cannot read the scenario file: " + path;
    return result;
  }
  std::string text;
  std::array<char, 65536> buffer{};
  while (
      file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) ||
      file.gcount() > 0) {
    text.append(buffer.data(), static_cast<std::size_t>(file.gcount()));
    if (static_cast<std::int64_t>(text.size()) > kMaxScenarioBytes) {
      result.error = "the scenario file is larger than 16 MiB: " + path;
      return result;
    }
  }
  if (file.bad()) {
    result.error = "cannot read the scenario file: " + path;
    return result;
  }
  return ParseScenario(text);
}

}
