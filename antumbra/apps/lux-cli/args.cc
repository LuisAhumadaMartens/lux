#include "lux/cli/args.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/charconv.h"
#include "settings_index.h"

namespace lux::cli {
namespace {

struct Setting {
  std::string type;
  std::string default_value;
};

std::string ReadDefaultValue(const std::string& line) {
  std::string value = line.substr(17);
  if (!value.empty() && value.back() == ',') {
    value.pop_back();
  }
  if (line.find(R"("default": ")") != std::string::npos) {
    const std::size_t start = line.find('\"', 15) + 1;
    const std::size_t end = line.rfind('\"');
    value = line.substr(start, end - start);
  }
  return value;
}

bool AppendListItem(const std::string& line, std::string& items) {
  const std::size_t first = line.find_first_not_of(' ');
  std::string item =
      first == std::string::npos ? std::string() : line.substr(first);
  if (item.starts_with("]")) {
    return true;
  }
  if (item.ends_with(",")) {
    item.pop_back();
  }
  if (!items.empty()) {
    items.append(", ");
  }
  items.append(item);
  return false;
}

std::map<std::string, Setting> ReadSettings() {
  std::istringstream input{std::string(kSettingsIndex)};
  std::map<std::string, Setting> settings;
  std::string line;
  std::string key;
  std::string list_items;
  bool in_list = false;
  while (std::getline(input, line)) {
    if (in_list) {
      if (AppendListItem(line, list_items)) {
        settings[key].default_value = "[" + list_items + "]";
        in_list = false;
      }
    } else if (line.size() > 6 && line.starts_with("    \"") &&
               line.find("\": {") != std::string::npos) {
      const std::size_t start = line.find('\"') + 1;
      key = line.substr(start, line.find('\"', start) - start);
      settings[key] = {};
    } else if (!key.empty() && line.starts_with("      \"type\": ")) {
      const std::size_t start = line.find('\"', 12) + 1;
      settings[key].type = line.substr(start, line.find('\"', start) - start);
    } else if (!key.empty() && line.starts_with("      \"default\": ")) {
      settings[key].default_value = ReadDefaultValue(line);
      in_list = settings[key].default_value == "[";
      list_items.clear();
    } else if (line.starts_with("    },")) {
      key.clear();
    }
  }
  return settings;
}

std::string ExpectedType(std::string_view type) {
  if (type == "boolean") {
    return "a boolean";
  }
  if (type == "integer" || type == "duration" || type == "byte_size") {
    if (type == "duration") {
      return "a duration in integer milliseconds";
    }
    if (type == "byte_size") {
      return "an integer byte size";
    }
    return "an integer";
  }
  if (type == "double") {
    return "a number";
  }
  if (type == "enum") {
    return "an enum value";
  }
  if (type == "string_list") {
    return "a comma-separated list";
  }
  return "a string";
}

bool IsInteger(std::string_view value) {
  std::int64_t parsed = 0;
  const char* const begin = value.data();
  const char* const end =
      std::next(begin, static_cast<std::ptrdiff_t>(value.size()));
  const auto result = std::from_chars(begin, end, parsed);
  return !value.empty() && result.ec == std::errc{} && result.ptr == end;
}

std::optional<double> ParseNumber(std::string_view value) {
  std::size_t position = 0;
  if (value.starts_with('-')) {
    ++position;
  }
  const auto digits = [&] {
    const std::size_t start = position;
    while (position < value.size() && value[position] >= '0' &&
           value[position] <= '9') {
      ++position;
    }
    return position != start;
  };
  bool has_digits = digits();
  if (position < value.size() && value[position] == '.') {
    ++position;
    has_digits = digits() || has_digits;
  }
  if (!has_digits) {
    return std::nullopt;
  }
  if (position < value.size() &&
      (value[position] == 'e' || value[position] == 'E')) {
    ++position;
    if (position < value.size() &&
        (value[position] == '+' || value[position] == '-')) {
      ++position;
    }
    if (!digits()) {
      return std::nullopt;
    }
  }
  if (position != value.size()) {
    return std::nullopt;
  }
  double parsed = 0.0;
  const char* const begin = value.data();
  const char* const end =
      std::next(begin, static_cast<std::ptrdiff_t>(value.size()));
  const absl::from_chars_result result = absl::from_chars(begin, end, parsed);
  if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(parsed)) {
    return std::nullopt;
  }
  return parsed;
}

bool IsValid(std::string_view type, std::string_view value) {
  if (type == "boolean") {
    return value == "true" || value == "false";
  }
  if (type == "integer" || type == "duration" || type == "byte_size") {
    return IsInteger(value);
  }
  return true;
}

std::optional<SettingValue> ParseSettingValue(std::string_view type,
                                              std::string_view value) {
  if (!IsValid(type, value)) {
    return std::nullopt;
  }
  if (type == "boolean") {
    return SettingValue(value == "true");
  }
  if (type == "integer" || type == "duration" || type == "byte_size") {
    std::int64_t parsed = 0;
    const char* const begin = value.data();
    const char* const end =
        std::next(begin, static_cast<std::ptrdiff_t>(value.size()));
    static_cast<void>(std::from_chars(begin, end, parsed));
    return SettingValue(parsed);
  }
  if (type == "double") {
    const auto parsed = ParseNumber(value);
    if (!parsed.has_value()) {
      return std::nullopt;
    }
    return SettingValue(*parsed);
  }
  if (type == "string_list") {
    std::vector<std::string> parsed;
    std::size_t start = 0;
    while (start < value.size()) {
      const std::size_t separator = value.find(',', start);
      const std::size_t end =
          separator == std::string_view::npos ? value.size() : separator;
      parsed.emplace_back(value.substr(start, end - start));
      if (separator == std::string_view::npos) {
        break;
      }
      start = separator + 1;
    }
    return SettingValue(std::move(parsed));
  }
  return SettingValue(std::string(value));
}

enum class OptionKind {
  kHelp,
  kVersion,
  kListSettings,
  kHeadless,
  kFullscreen,
  kStats,
  kSet,
  kStart,
  kLogLevel,
  kTrace,
  kCaBundle,
  kEvidence,
  kScenario,
  kDisplaySize,
  kSource,
  kUnknown,
};

OptionKind Classify(std::string_view argument) {
  constexpr std::array<std::pair<std::string_view, OptionKind>, 10> kOptions{{
      {"--help", OptionKind::kHelp},
      {"-h", OptionKind::kHelp},
      {"--version", OptionKind::kVersion},
      {"--list-settings", OptionKind::kListSettings},
      {"--headless", OptionKind::kHeadless},
      {"--fullscreen", OptionKind::kFullscreen},
      {"--stats", OptionKind::kStats},
      {"--set", OptionKind::kSet},
      {"--start", OptionKind::kStart},
      {"--log-level", OptionKind::kLogLevel},
  }};
  for (const auto& [name, kind] : kOptions) {
    if (argument == name) {
      return kind;
    }
  }
  if (argument == "--trace") {
    return OptionKind::kTrace;
  }
  if (argument == "--ca-bundle") {
    return OptionKind::kCaBundle;
  }
  if (argument == "--evidence") {
    return OptionKind::kEvidence;
  }
  if (argument == "--scenario") {
    return OptionKind::kScenario;
  }
  if (argument == "--display-size") {
    return OptionKind::kDisplaySize;
  }
  if (argument.starts_with('-')) {
    return OptionKind::kUnknown;
  }
  return OptionKind::kSource;
}

bool RequiresValue(OptionKind kind) {
  return kind == OptionKind::kSet || kind == OptionKind::kStart ||
         kind == OptionKind::kLogLevel || kind == OptionKind::kTrace ||
         kind == OptionKind::kCaBundle || kind == OptionKind::kEvidence ||
         kind == OptionKind::kScenario || kind == OptionKind::kDisplaySize;
}

std::optional<std::string> NextValue(const std::vector<std::string>& args,
                                     std::size_t* index, std::string_view flag,
                                     std::string* error) {
  if (*index + 1 >= args.size() || args[*index + 1].starts_with("--")) {
    *error = std::string(flag) + " requires a value";
    return std::nullopt;
  }
  ++*index;
  return args[*index];
}

bool IsLogLevel(std::string_view level) {
  return level == "verbose" || level == "debug" || level == "info" ||
         level == "warning" || level == "error";
}

std::optional<std::int32_t> ParseDimension(std::string_view text) {
  std::int32_t value = 0;
  const char* const begin = text.data();
  const char* const limit =
      std::next(begin, static_cast<std::ptrdiff_t>(text.size()));
  const auto [end, error] = std::from_chars(begin, limit, value);
  if (error != std::errc() || end != limit || value <= 0) {
    return std::nullopt;
  }
  return value;
}

std::optional<DisplaySize> ParseDisplaySize(std::string_view text) {
  const std::size_t separator = text.find('x');
  if (separator == std::string_view::npos) {
    return std::nullopt;
  }
  const auto width = ParseDimension(text.substr(0, separator));
  const auto height = ParseDimension(text.substr(separator + 1));
  if (!width.has_value() || !height.has_value()) {
    return std::nullopt;
  }
  return DisplaySize{.width = *width, .height = *height};
}

bool ApplyOption(OptionKind kind, std::string value, Options* options,
                 std::string* error) {
  switch (kind) {
    case OptionKind::kHelp:
      options->help = true;
      break;
    case OptionKind::kVersion:
      options->version = true;
      break;
    case OptionKind::kListSettings:
      options->list_settings = true;
      break;
    case OptionKind::kHeadless:
      options->headless = true;
      break;
    case OptionKind::kFullscreen:
      options->fullscreen = true;
      break;
    case OptionKind::kStats:
      options->stats = true;
      break;
    case OptionKind::kSet:
      options->assignments.push_back(std::move(value));
      break;
    case OptionKind::kStart: {
      const auto seconds = ParseNumber(value);
      if (!seconds.has_value() || *seconds < 0.0) {
        *error = "--start requires a non-negative time in seconds";
        return false;
      }
      options->start_seconds = seconds;
      break;
    }
    case OptionKind::kLogLevel:
      if (!IsLogLevel(value)) {
        *error = "--log-level must be verbose, debug, info, warning or error";
        return false;
      }
      options->log_level = std::move(value);
      break;
    case OptionKind::kTrace:
      options->trace_categories = std::move(value);
      break;
    case OptionKind::kCaBundle:
      if (value.empty()) {
        *error = "--ca-bundle requires a non-empty path";
        return false;
      }
      options->ca_bundle_path = std::move(value);
      break;
    case OptionKind::kEvidence:
      if (value.empty()) {
        *error = "--evidence requires a non-empty path";
        return false;
      }
      options->evidence_path = std::move(value);
      break;
    case OptionKind::kScenario:
      if (value.empty()) {
        *error = "--scenario requires a non-empty path";
        return false;
      }
      options->scenario_path = std::move(value);
      break;
    case OptionKind::kDisplaySize:
      options->display_size = ParseDisplaySize(value);
      if (!options->display_size.has_value()) {
        *error = "--display-size requires <width>x<height> in pixels";
        return false;
      }
      break;
    case OptionKind::kSource:
    case OptionKind::kUnknown:
      break;
  }
  return true;
}

std::string CheckOptionCombinations(const Options& options) {
  if (options.fullscreen && options.headless) {
    return "--fullscreen cannot be combined with --headless";
  }
  if (options.display_size.has_value() && !options.headless) {
    return "--display-size requires --headless";
  }
  if (options.scenario_path.has_value() && options.start_seconds.has_value()) {
    return "--start cannot be combined with --scenario";
  }
  return {};
}

}

ParseResult ParseArguments(const std::vector<std::string>& args) {
  ParseResult result;
  bool has_source = false;
  bool options_ended = false;
  for (std::size_t index = 0; index < args.size(); ++index) {
    const std::string& argument = args[index];
    if (!options_ended && argument == "--") {
      options_ended = true;
      continue;
    }
    const OptionKind kind =
        options_ended ? OptionKind::kSource : Classify(argument);
    if (kind == OptionKind::kUnknown) {
      result.error = "unknown option: " + argument;
      break;
    }
    if (kind == OptionKind::kSource) {
      if (has_source) {
        result.error = "only one source may be specified";
        break;
      }
      result.options.source = argument;
      has_source = true;
      continue;
    }
    std::string value;
    if (RequiresValue(kind)) {
      auto next = NextValue(args, &index, argument, &result.error);
      if (!next) {
        break;
      }
      value = std::move(*next);
    }
    if (!ApplyOption(kind, std::move(value), &result.options, &result.error)) {
      break;
    }
  }
  if (result.error.empty() && !result.options.help && !result.options.version &&
      !result.options.list_settings && !has_source) {
    result.error = "a URL or path is required";
  }
  if (result.error.empty()) {
    result.error = CheckOptionCombinations(result.options);
  }
  return result;
}

std::string HelpText() {
  return "Usage: lux-cli [options] <url-or-path>\n"
         "  --set key=value       Set an integrator setting (repeatable)\n"
         "  --list-settings       List setting defaults\n"
         "  --start <seconds>    Start playback at a position\n"
         "  --headless            Play without a window\n"
         "  --fullscreen         Open the window in fullscreen\n"
         "  --display-size <WxH>  Display size in pixels that a headless run "
         "reports\n"
         "  --ca-bundle <path>    Use a PEM CA bundle for HTTPS\n"
         "  --log-level <level>   verbose, debug, info, warning or error\n"
         "  --trace <categories>  Enable trace categories\n"
         "  --evidence <path>     Write the playback evidence log to a file\n"
         "  --scenario <path>     Apply the steps of a scenario file\n"
         "  --stats               Print playback statistics\n"
         "  --version             Print version\n"
         "  --help                Print this help\n"
         "  --                    End options before the source\n";
}

std::string VersionText() { return "lux-cli 0.0.0\n"; }

std::string ListSettings() {
  const std::map<std::string, Setting> settings = ReadSettings();
  std::ostringstream output;
  for (const auto& [key, setting] : settings) {
    output << key << '=' << setting.default_value << '\n';
  }
  return output.str();
}

AssignmentParseResult ParseAssignments(const Options& options) {
  AssignmentParseResult result;
  const std::map<std::string, Setting> settings = ReadSettings();
  for (const std::string& assignment : options.assignments) {
    const std::size_t separator = assignment.find('=');
    if (separator == std::string::npos || separator == 0) {
      result.error = "--set requires key=value: " + assignment;
      return result;
    }
    const std::string key = assignment.substr(0, separator);
    const std::string value = assignment.substr(separator + 1);
    const auto found = settings.find(key);
    if (found == settings.end()) {
      result.error = "unknown setting: " + key;
      return result;
    }
    std::optional<SettingValue> parsed =
        ParseSettingValue(found->second.type, value);
    if (!parsed.has_value()) {
      std::string error = key;
      error.append("=");
      error.append(value);
      error.append(" expects ");
      error.append(ExpectedType(found->second.type));
      result.error = std::move(error);
      return result;
    }
    result.assignments.push_back({key, std::move(*parsed)});
  }
  return result;
}

std::string ValidateAssignments(const Options& options) {
  return ParseAssignments(options).error;
}

}
