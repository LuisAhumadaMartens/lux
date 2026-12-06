#include "umbra/source/cmcd.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace umbra::source {
namespace {

constexpr std::int64_t kMaxInteger = 999999999999999;

struct Entry {
  std::string_view header;
  std::string key;
  std::string value;
};

absl::StatusOr<std::string> QuotedId(const std::string& id) {
  if (id.size() > 64) {
    return absl::InvalidArgumentError("CMCD ID exceeds 64 characters");
  }
  std::string result = "\"";
  for (const unsigned char c : id) {
    if (c < 0x20 || c > 0x7e) {
      return absl::InvalidArgumentError("CMCD ID must be printable ASCII");
    }
    if (c == '"' || c == '\\') {
      result += '\\';
    }
    result += static_cast<char>(c);
  }
  result += '"';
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

absl::StatusOr<std::vector<Entry>> Entries(const CmcdData& data) {
  std::vector<Entry> entries;
  if (data.buffer_length_ms) {
    const std::int64_t value = *data.buffer_length_ms;
    if (value < 0 || value > kMaxInteger - 50) {
      return absl::InvalidArgumentError("Invalid CMCD buffer length");
    }
    entries.push_back(
        {"CMCD-Request", "bl", std::to_string((value + 50) / 100 * 100)});
  }
  if (data.bitrate_kbps) {
    if (*data.bitrate_kbps < 0 || *data.bitrate_kbps > kMaxInteger) {
      return absl::InvalidArgumentError("Invalid CMCD bitrate");
    }
    entries.push_back(
        {"CMCD-Object", "br", std::to_string(*data.bitrate_kbps)});
  }
  if (data.content_id) {
    auto id = QuotedId(*data.content_id);
    if (!id.ok()) {
      return id.status();
    }
    entries.push_back({"CMCD-Session", "cid", std::move(*id)});
  }
  if (data.object_type) {
    auto token = ObjectToken(*data.object_type);
    if (!token.ok()) {
      return token.status();
    }
    entries.push_back({"CMCD-Object", "ot", std::string(*token)});
  }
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
  if (data.startup) {
    entries.push_back({"CMCD-Request", "su", {}});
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

}
