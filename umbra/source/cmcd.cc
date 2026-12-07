#include "umbra/source/cmcd.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "umbra/source/credentials.h"

namespace umbra::source {
namespace {

struct Entry {
  std::string_view header;
  std::string key;
  std::string value;
};

constexpr std::size_t kMaxRequestHintBytes = 1024;

absl::StatusOr<std::string> QuotedString(const std::string& text,
                                         std::size_t limit,
                                         std::string_view too_long,
                                         std::string_view not_printable) {
  if (text.size() > limit) {
    return absl::InvalidArgumentError(too_long);
  }
  std::string result = "\"";
  for (const unsigned char c : text) {
    if (c < 0x20 || c > 0x7e) {
      return absl::InvalidArgumentError(not_printable);
    }
    if (c == '"' || c == '\\') {
      result += '\\';
    }
    result += static_cast<char>(c);
  }
  result += '"';
  return result;
}

absl::StatusOr<std::string> QuotedId(const std::string& id) {
  return QuotedString(id, 64, "CMCD ID exceeds 64 characters",
                      "CMCD ID must be printable ASCII");
}

absl::StatusOr<std::string> QuotedHint(const std::string& hint) {
  return QuotedString(hint, kMaxRequestHintBytes,
                      "CMCD next request exceeds 1024 characters",
                      "CMCD next request must be printable ASCII");
}

std::string Decimal(std::int64_t milli) {
  std::string result = std::to_string(milli / 1000);
  std::int64_t fraction = milli % 1000;
  if (fraction != 0) {
    int digits = 3;
    while (fraction % 10 == 0) {
      fraction /= 10;
      --digits;
    }
    const std::string text = std::to_string(fraction);
    result += '.';
    result.append(static_cast<std::size_t>(digits) - text.size(), '0');
    result += text;
  }
  return result;
}

absl::StatusOr<std::string_view> ObjectToken(CmcdObjectType type) {
  switch (type) {
    case CmcdObjectType::kManifest:
      return "m";
    case CmcdObjectType::kAudio:
      return "a";
    case CmcdObjectType::kVideo:
      return "v";
    case CmcdObjectType::kMuxedAudioVideo:
      return "av";
    case CmcdObjectType::kInitialization:
      return "i";
    case CmcdObjectType::kCaption:
      return "c";
    case CmcdObjectType::kTimedText:
      return "tt";
    case CmcdObjectType::kKey:
      return "k";
    case CmcdObjectType::kOther:
      return "o";
  }
  return absl::InvalidArgumentError("Invalid CMCD object type");
}

absl::StatusOr<std::string_view> FormatToken(CmcdStreamingFormat format) {
  switch (format) {
    case CmcdStreamingFormat::kDash:
      return "d";
    case CmcdStreamingFormat::kHls:
      return "h";
    case CmcdStreamingFormat::kSmooth:
      return "s";
    case CmcdStreamingFormat::kOther:
      return "o";
  }
  return absl::InvalidArgumentError("Invalid CMCD streaming format");
}

absl::StatusOr<std::string_view> StreamTypeToken(CmcdStreamType type) {
  switch (type) {
    case CmcdStreamType::kLive:
      return "l";
    case CmcdStreamType::kVod:
      return "v";
  }
  return absl::InvalidArgumentError("Invalid CMCD stream type");
}

absl::Status AppendInteger(std::vector<Entry>& entries, std::string_view header,
                           std::string key,
                           const std::optional<std::int64_t>& value,
                           std::string_view error) {
  if (value) {
    if (*value < 0 || *value > kCmcdMaxInteger) {
      return absl::InvalidArgumentError(error);
    }
    entries.push_back({header, std::move(key), std::to_string(*value)});
  }
  return absl::OkStatus();
}

bool IsMediaObject(const std::optional<CmcdObjectType>& type) {
  return type == CmcdObjectType::kAudio || type == CmcdObjectType::kVideo ||
         type == CmcdObjectType::kMuxedAudioVideo;
}

absl::Status AppendMediaInteger(std::vector<Entry>& entries, bool media,
                                std::string_view header, std::string key,
                                const std::optional<std::int64_t>& value,
                                std::int64_t rounding, std::string_view error) {
  if (!value) {
    return absl::OkStatus();
  }
  if (*value < 0 || *value > kCmcdMaxInteger - (rounding / 2)) {
    return absl::InvalidArgumentError(error);
  }
  if (media) {
    entries.push_back(
        {header, std::move(key),
         std::to_string((*value + rounding / 2) / rounding * rounding)});
  }
  return absl::OkStatus();
}

absl::Status AppendHint(std::vector<Entry>& entries, std::string_view header,
                        std::string key,
                        const std::optional<std::string>& hint) {
  if (!hint) {
    return absl::OkStatus();
  }
  auto quoted = QuotedHint(*hint);
  if (!quoted.ok()) {
    return quoted.status();
  }
  entries.push_back({header, std::move(key), std::move(*quoted)});
  return absl::OkStatus();
}

absl::Status AppendObjectAndRate(std::vector<Entry>& entries,
                                 const CmcdData& data) {
  if (data.object_type) {
    auto token = ObjectToken(*data.object_type);
    if (!token.ok()) {
      return token.status();
    }
    entries.push_back({"CMCD-Object", "ot", std::string(*token)});
  }
  if (data.playback_rate_milli) {
    if (*data.playback_rate_milli < 0 ||
        *data.playback_rate_milli > kCmcdMaxInteger) {
      return absl::InvalidArgumentError("Invalid CMCD playback rate");
    }
    entries.push_back(
        {"CMCD-Session", "pr", Decimal(*data.playback_rate_milli)});
  }
  return absl::OkStatus();
}

absl::Status AppendSession(std::vector<Entry>& entries, const CmcdData& data) {
  if (data.streaming_format) {
    auto token = FormatToken(*data.streaming_format);
    if (!token.ok()) {
      return token.status();
    }
    entries.push_back({"CMCD-Session", "sf", std::string(*token)});
  }
  if (data.session_id) {
    auto id = QuotedId(*data.session_id);
    if (!id.ok()) {
      return id.status();
    }
    entries.push_back({"CMCD-Session", "sid", std::move(*id)});
  }
  if (data.stream_type) {
    auto token = StreamTypeToken(*data.stream_type);
    if (!token.ok()) {
      return token.status();
    }
    entries.push_back({"CMCD-Session", "st", std::string(*token)});
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<Entry>> Entries(const CmcdData& data) {
  std::vector<Entry> entries;
  const bool media = IsMediaObject(data.object_type);
  if (auto status = AppendMediaInteger(entries, media, "CMCD-Request", "bl",
                                       data.buffer_length_ms, 100,
                                       "Invalid CMCD buffer length");
      !status.ok()) {
    return status;
  }
  if (auto status = AppendInteger(entries, "CMCD-Object", "br",
                                  data.bitrate_kbps, "Invalid CMCD bitrate");
      !status.ok()) {
    return status;
  }
  if (data.buffer_starvation) {
    entries.push_back({"CMCD-Status", "bs", {}});
  }
  if (data.content_id) {
    auto id = QuotedId(*data.content_id);
    if (!id.ok()) {
      return id.status();
    }
    entries.push_back({"CMCD-Session", "cid", std::move(*id)});
  }
  if (auto status = AppendInteger(entries, "CMCD-Object", "d", data.duration_ms,
                                  "Invalid CMCD object duration");
      !status.ok()) {
    return status;
  }
  if (auto status =
          AppendMediaInteger(entries, media, "CMCD-Request", "dl",
                             data.deadline_ms, 100, "Invalid CMCD deadline");
      !status.ok()) {
    return status;
  }
  if (auto status = AppendMediaInteger(entries, media, "CMCD-Request", "mtp",
                                       data.measured_throughput_kbps, 100,
                                       "Invalid CMCD measured throughput");
      !status.ok()) {
    return status;
  }
  if (auto status =
          AppendHint(entries, "CMCD-Request", "nor", data.next_object_request);
      !status.ok()) {
    return status;
  }
  if (auto status =
          AppendHint(entries, "CMCD-Request", "nrr", data.next_range_request);
      !status.ok()) {
    return status;
  }
  if (auto status = AppendObjectAndRate(entries, data); !status.ok()) {
    return status;
  }
  if (auto status =
          AppendMediaInteger(entries, true, "CMCD-Status", "rtp",
                             data.requested_max_throughput_kbps, 100,
                             "Invalid CMCD requested maximum throughput");
      !status.ok()) {
    return status;
  }
  if (auto status = AppendSession(entries, data); !status.ok()) {
    return status;
  }
  if (data.startup) {
    entries.push_back({"CMCD-Request", "su", {}});
  }
  if (auto status = AppendMediaInteger(entries, media, "CMCD-Object", "tb",
                                       data.top_bitrate_kbps, 1,
                                       "Invalid CMCD top bitrate");
      !status.ok()) {
    return status;
  }
  return entries;
}

void AppendEntry(std::string& out, const Entry& entry) {
  if (!out.empty()) {
    out += ',';
  }
  out += entry.key;
  if (!entry.value.empty()) {
    out += '=';
    out += entry.value;
  }
}

std::string EncodeQuery(std::string_view input) {
  constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char c : input) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' ||
        c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += kHex[c >> 4];
      out += kHex[c & 15];
    }
  }
  return out;
}

}

std::string NewCmcdSessionId() {
  constexpr std::string_view kHex = "0123456789abcdef";
  constexpr int kDigits = 32;
  std::random_device random;
  std::uniform_int_distribution<int> digit(0, 15);
  std::string id;
  id.reserve(kDigits);
  for (int i = 0; i < kDigits; ++i) {
    id.push_back(kHex[static_cast<std::size_t>(digit(random))]);
  }
  return id;
}

absl::StatusOr<CmcdHeaders> SerializeCmcdHeaders(const CmcdData& data) {
  auto entries = Entries(data);
  if (!entries.ok()) {
    return entries.status();
  }
  CmcdHeaders headers;
  for (const std::string_view name :
       {"CMCD-Object", "CMCD-Request", "CMCD-Session", "CMCD-Status"}) {
    std::string value;
    for (const auto& entry : *entries) {
      if (entry.header == name) {
        AppendEntry(value, entry);
      }
    }
    if (!value.empty()) {
      headers.emplace_back(name, std::move(value));
    }
  }
  return headers;
}

absl::StatusOr<std::string> SerializeCmcdQuery(const CmcdData& data) {
  auto entries = Entries(data);
  if (!entries.ok()) {
    return entries.status();
  }
  std::string value;
  for (const auto& entry : *entries) {
    AppendEntry(value, entry);
  }
  if (value.empty()) {
    return std::string();
  }
  return "CMCD=" + EncodeQuery(value);
}

absl::Status AddCmcdQuery(std::string& url, const std::string& cmcd) {
  const size_t fragment = url.find('#');
  const size_t end = fragment == std::string::npos ? url.size() : fragment;
  const size_t query = url.find('?');
  const bool has_query = query != std::string::npos && query < end;
  if (has_query) {
    size_t start = query + 1;
    while (start < end) {
      const size_t separator = url.find('&', start);
      const size_t param_end =
          separator == std::string::npos ? end : std::min(separator, end);
      const auto parameter =
          std::string_view(url).substr(start, param_end - start);
      const auto name = PercentDecode(parameter.substr(0, parameter.find('=')));
      if (name.has_value() && *name == "CMCD") {
        return absl::InvalidArgumentError("URL already contains CMCD");
      }
      start = param_end + 1;
    }
  }
  std::string prefix;
  if (!has_query) {
    prefix = "?";
  } else if (end > query + 1 && url[end - 1] != '&') {
    prefix = "&";
  }
  url.insert(end, prefix + cmcd);
  return absl::OkStatus();
}

absl::StatusOr<std::string> RemoveInjectedCmcdQuery(std::string url,
                                                    const std::string& cmcd) {
  if (!cmcd.starts_with("CMCD=")) {
    return absl::InvalidArgumentError("invalid injected CMCD query");
  }
  const auto expected = PercentDecode(std::string_view(cmcd).substr(5));
  if (!expected.has_value()) {
    return absl::InvalidArgumentError("invalid injected CMCD query");
  }
  const size_t fragment = url.find('#');
  const size_t end = fragment == std::string::npos ? url.size() : fragment;
  const size_t query = url.find('?');
  if (query == std::string::npos || query >= end) {
    return url;
  }
  size_t match_start = std::string::npos;
  size_t match_end = 0;
  bool other_cmcd = false;
  for (size_t start = query + 1; start < end;) {
    const size_t separator = url.find('&', start);
    const size_t param_end =
        separator == std::string::npos ? end : std::min(separator, end);
    const auto parameter =
        std::string_view(url).substr(start, param_end - start);
    const size_t equals = parameter.find('=');
    const auto name = PercentDecode(parameter.substr(0, equals));
    const auto value = equals == std::string_view::npos
                           ? std::nullopt
                           : PercentDecode(parameter.substr(equals + 1));
    if (name.has_value() && *name == "CMCD" && value == expected) {
      if (match_start != std::string::npos) {
        return absl::InvalidArgumentError(
            "ambiguous injected CMCD in final URL");
      }
      match_start = start;
      match_end = param_end;
    } else if (name.has_value() && *name == "CMCD") {
      other_cmcd = true;
    }
    start = param_end + 1;
  }
  if (match_start == std::string::npos && other_cmcd) {
    return absl::InvalidArgumentError(
        "cannot identify injected CMCD in final URL");
  }
  if (match_start != std::string::npos) {
    if (match_start > query + 1) {
      url.erase(match_start - 1, match_end - match_start + 1);
    } else if (match_end < end) {
      url.erase(match_start, match_end - match_start + 1);
    } else {
      url.erase(query, match_end - query);
    }
  }
  return url;
}

}
