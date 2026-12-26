#include "umbra/player/text_track_routing.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/subtitle_charset.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/demux/webvtt_codec.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/observability/log.h"
#include "umbra/player/ass_parser.h"
#include "umbra/player/language_preferences.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/player/webvtt_parser.h"
#include "umbra/text/cea_decoder.h"
#include "umbra/text/ttml_parser.h"
#include "umbra/text/ttml_sample.h"

namespace umbra::player::internal {
namespace {

constexpr std::uint64_t kMpegTsModulus = std::uint64_t{1} << 33;
constexpr double kMpegTsRate = 90000.0;
constexpr size_t kMaxCaptionHistory = 4096;

class CaptionCueBatch {
 public:
  explicit CaptionCueBatch(TextTrack& track) : track_(track) {
    TextTrackCueIdAllocator::BeginBatch(track_);
  }
  CaptionCueBatch(const CaptionCueBatch&) = delete;
  CaptionCueBatch& operator=(const CaptionCueBatch&) = delete;
  ~CaptionCueBatch() { TextTrackCueIdAllocator::EndBatch(track_); }

 private:
  TextTrack& track_;
};

void LogCaptionHistoryLimit() {
  LUX_LOG(kText, kWarning) << "Caption update precedes retained history";
}

void LogCaptionInsertionFailure() {
  LUX_LOG(kText, kWarning) << "Caption cue allocation or insertion failed";
}

uint32_t CaptionForeground(uint8_t color) {
  constexpr std::array<uint32_t, 4> kAlpha = {255, 255, 128, 0};
  const uint32_t opacity = color >> 6;
  const uint32_t alpha = kAlpha.at(opacity);
  const uint32_t red = ((color >> 4) & 3) * 85;
  const uint32_t green = ((color >> 2) & 3) * 85;
  const uint32_t blue = (color & 3) * 85;
  return (alpha << 24) | (red << 16) | (green << 8) | blue;
}

double Percent(double value) { return std::clamp(value, 0.0, 100.0); }

void PlaceCaptionCue(TextCue& cue, const text::CaptionSnapshot& snapshot) {
  constexpr double kAnalogueRows = 15.0;
  constexpr double kAnalogueColumns = 32.0;
  constexpr double kDigitalRows = 75.0;
  constexpr double kDigitalColumns = 210.0;
  constexpr double kFull = 100.0;
  constexpr std::array<const char*, 3> kLineAlignments = {"start", "center",
                                                          "end"};
  constexpr std::array<const char*, 3> kPositionAlignments = {
      "line-left", "center", "line-right"};
  constexpr std::array<const char*, 3> kTextAlignments = {"start", "center",
                                                          "end"};
  constexpr size_t kAnchorPoints = 9;
  constexpr size_t kAnchorColumns = 3;
  cue.snap_to_lines = false;
  cue.line_auto = false;
  size_t vertical = 0;
  size_t horizontal = 0;
  if (!snapshot.digital) {
    cue.line = Percent(snapshot.row * kFull / kAnalogueRows);
    cue.position = Percent(snapshot.column * kFull / kAnalogueColumns);
  } else {
    const size_t anchor =
        std::min<size_t>(snapshot.anchor_point, kAnchorPoints - 1);
    vertical = anchor / kAnchorColumns;
    horizontal = anchor % kAnchorColumns;
    cue.line = Percent(snapshot.relative_positioning
                           ? snapshot.row
                           : snapshot.row * kFull / kDigitalRows);
    cue.position = Percent(snapshot.relative_positioning
                               ? snapshot.column
                               : snapshot.column * kFull / kDigitalColumns);
  }
  cue.line_alignment = kLineAlignments.at(vertical);
  cue.position_alignment = kPositionAlignments.at(horizontal);
  cue.alignment = kTextAlignments.at(horizontal);
}

TextCue MakeCaptionCue(const text::CaptionSnapshot& snapshot, double end_time) {
  TextCue cue;
  cue.start_time = snapshot.time;
  cue.end_time = end_time;
  PlaceCaptionCue(cue, snapshot);
  if (!snapshot.text.empty() && snapshot.runs.empty()) {
    StyledTextRun run;
    run.text = snapshot.text;
    cue.runs.push_back(std::move(run));
    return cue;
  }
  for (const text::CaptionRun& caption_run : snapshot.runs) {
    StyledTextRun run;
    run.text = caption_run.text;
    if (caption_run.style.has_attributes) {
      run.italic = (caption_run.style.attributes[1] & 0x80) != 0;
      run.underline = (caption_run.style.attributes[1] & 0x40) != 0;
    }
    if (caption_run.style.has_colors) {
      run.foreground_argb = CaptionForeground(caption_run.style.colors[0]);
      run.has_foreground_color = true;
    }
    cue.runs.push_back(std::move(run));
  }
  return cue;
}

std::optional<uint64_t> AddCaptionCue(TextTrack& track, TextCue cue,
                                      bool has_text) {
  if (!has_text) {
    return std::nullopt;
  }
  uint64_t id = 0;
  if (TextTrackCueIdAllocator::Add(track, std::move(cue), &id)) {
    return id;
  }
  return std::nullopt;
}

std::string_view Trim(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                            value.front() == '\r' || value.front() == '\n')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t' ||
                            value.back() == '\r' || value.back() == '\n')) {
    value.remove_suffix(1);
  }
  return value;
}

std::optional<std::uint64_t> ParseUnsigned(std::string_view value);

std::optional<double> ParseVttTime(std::string_view value) {
  value = Trim(value);
  const std::size_t first = value.find(':');
  if (first == std::string_view::npos) {
    return std::nullopt;
  }
  const std::size_t second = value.find(':', first + 1);
  const std::size_t dot = value.find(
      '.', second == std::string_view::npos ? first + 1 : second + 1);
  if (second == std::string_view::npos || dot == std::string_view::npos ||
      dot <= second + 1 || value.size() - dot != 4) {
    return std::nullopt;
  }
  const std::optional<std::uint64_t> hours =
      ParseUnsigned(value.substr(0, first));
  const std::optional<std::uint64_t> minutes =
      ParseUnsigned(value.substr(first + 1, second - first - 1));
  const std::optional<std::uint64_t> seconds =
      ParseUnsigned(value.substr(second + 1, dot - second - 1));
  const std::optional<std::uint64_t> millis =
      ParseUnsigned(value.substr(dot + 1));
  if (!hours.has_value() || !minutes.has_value() || !seconds.has_value() ||
      !millis.has_value() || *minutes > 59 || *seconds > 59) {
    return std::nullopt;
  }
  const auto hour_value = static_cast<long double>(*hours);
  const auto minute_value = static_cast<long double>(*minutes);
  const auto second_value = static_cast<long double>(*seconds);
  const auto millisecond_value = static_cast<long double>(*millis);
  const long double total_seconds =
      (((hour_value * 60.0L) + minute_value) * 60.0L) + second_value +
      (millisecond_value / 1000.0L);
  const auto result = static_cast<double>(total_seconds);
  return std::isfinite(result) ? std::optional<double>(result) : std::nullopt;
}

std::optional<std::uint64_t> ParseUnsigned(std::string_view value) {
  if (value.empty()) {
    return std::nullopt;
  }
  std::uint64_t result = 0;
  for (const char character : value) {
    if (character < '0' || character > '9') {
      return std::nullopt;
    }
    const auto digit = static_cast<std::uint64_t>(character - '0');
    if (result > (std::numeric_limits<std::uint64_t>::max() - digit) / 10) {
      return std::nullopt;
    }
    result = (result * 10) + digit;
  }
  return result;
}

std::optional<std::string_view> TimestampMapFields(std::string_view bytes) {
  constexpr std::string_view kPrefix = "X-TIMESTAMP-MAP=";
  while (!bytes.empty()) {
    const std::size_t line_end = bytes.find_first_of("\r\n");
    const std::string_view header = Trim(bytes.substr(0, line_end));
    if (header.empty()) {
      return std::nullopt;
    }
    if (header.starts_with(kPrefix)) {
      return header.substr(kPrefix.size());
    }
    if (line_end == std::string_view::npos) {
      return std::nullopt;
    }
    std::size_t next = line_end + 1;
    if (bytes[line_end] == '\r' && next < bytes.size() && bytes[next] == '\n') {
      ++next;
    }
    bytes.remove_prefix(next);
  }
  return std::nullopt;
}

bool ParseTimestampMapField(std::string_view field,
                            std::optional<double>& local,
                            std::optional<std::uint64_t>& mpegts) {
  const std::size_t separator = field.find(':');
  if (separator == std::string_view::npos) {
    return false;
  }
  const std::string_view name = Trim(field.substr(0, separator));
  const std::string_view value = Trim(field.substr(separator + 1));
  if (name == "LOCAL") {
    local = ParseVttTime(value);
    return local.has_value();
  }
  if (name == "MPEGTS") {
    mpegts = ParseUnsigned(value);
    return mpegts.has_value() && *mpegts < kMpegTsModulus;
  }
  return true;
}

}

CeaCaptionSelection::CeaCaptionSelection(TextTrackList& tracks)
    : tracks_(&tracks) {}

void CeaCaptionSelection::SetPreferences(uint8_t channel, bool prefer_digital,
                                         bool enabled) {
  channel_ = channel;
  prefer_digital_ = prefer_digital;
  enabled_ = enabled;
  Select();
}

void CeaCaptionSelection::SetPreferences(uint8_t channel, bool prefer_digital,
                                         bool enabled,
                                         ManifestTextPreferences manifest) {
  manifest_ = std::move(manifest);
  SetPreferences(channel, prefer_digital, enabled);
}

void CeaCaptionSelection::AddManifestCandidate(
    const std::shared_ptr<TextTrack>& track, bool is_default, bool forced) {
  if (track == nullptr) {
    return;
  }
  manifest_candidates_.push_back(ManifestCandidate{
      .track = track, .is_default = is_default, .forced = forced});
  Select();
}

std::shared_ptr<TextTrack> CeaCaptionSelection::FindManifestCandidate() const {
  std::vector<const ManifestCandidate*> live;
  for (const ManifestCandidate& candidate : manifest_candidates_) {
    if (ContainsTrack(candidate.track.get())) {
      live.push_back(&candidate);
    }
  }
  const auto find_language = [this, &live](bool forced) {
    std::vector<const ManifestCandidate*> pool;
    std::vector<std::string> languages;
    for (const ManifestCandidate* candidate : live) {
      if (candidate->forced == forced) {
        pool.push_back(candidate);
        languages.push_back(candidate->track->language());
      }
    }
    const auto index = FindPreferredLanguage(manifest_.languages, languages);
    return index.has_value() ? pool[*index] : nullptr;
  };
  const ManifestCandidate* chosen = nullptr;
  if (manifest_.prefer_language) {
    chosen = find_language(false);
  } else {
    chosen = find_language(true);
    for (const ManifestCandidate* candidate : live) {
      if (chosen == nullptr && candidate->forced) {
        chosen = candidate;
      }
    }
  }
  for (const ManifestCandidate* candidate : live) {
    if (chosen == nullptr && candidate->is_default) {
      chosen = candidate;
    }
  }
  return chosen == nullptr ? nullptr : chosen->track;
}

void CeaCaptionSelection::Clear() {
  ++selection_revision_;
  candidates_.fill(nullptr);
  manifest_candidates_.clear();
  enabled_ = false;
  const auto previous = std::exchange(automatic_, nullptr);
  if (previous != nullptr && previous->mode() == TextTrackMode::kShowing &&
      previous->ModeRevision() == automatic_mode_revision_) {
    previous->set_mode(TextTrackMode::kDisabled);
  }
}

void CeaCaptionSelection::AddCandidate(
    bool digital, uint8_t service, const std::shared_ptr<TextTrack>& track) {
  const size_t index = service - 1U;
  if (index >= (digital ? kPairedDigitalServices : kAnalogChannels)) {
    return;
  }
  auto& candidate =
      std::span(candidates_)[digital ? kAnalogChannels + index : index];
  if (candidate == nullptr) {
    candidate = track;
    Select();
  }
}

std::shared_ptr<TextTrack> CeaCaptionSelection::FindCandidate(
    bool digital) const {
  const size_t index = channel_ - 1U;
  if (index >= kAnalogChannels) {
    return nullptr;
  }
  const auto& candidate =
      std::span(candidates_)[digital ? kAnalogChannels + (index / 2) : index];
  return ContainsTrack(candidate.get()) ? candidate : nullptr;
}

bool CeaCaptionSelection::ContainsTrack(const TextTrack* candidate) const {
  for (size_t index = 0; index < tracks_->length(); ++index) {
    if (tracks_->item(index).get() == candidate) {
      return true;
    }
  }
  return false;
}

bool CeaCaptionSelection::OtherTrackShowing(const TextTrack* current) const {
  for (size_t index = 0; index < tracks_->length(); ++index) {
    const std::shared_ptr<TextTrack> track = tracks_->item(index);
    if (track.get() != current && track->mode() == TextTrackMode::kShowing &&
        (track->kind() == TextTrackKind::kCaptions ||
         track->kind() == TextTrackKind::kSubtitles)) {
      return true;
    }
  }
  return false;
}

void CeaCaptionSelection::Select() {
  const uint64_t revision = ++selection_revision_;
  const auto previous = automatic_;
  if (previous != nullptr &&
      previous->ModeRevision() != automatic_mode_revision_) {
    viewer_changed_mode_ = ContainsTrack(previous.get());
    automatic_.reset();
  }
  if (viewer_changed_mode_) {
    return;
  }
  std::shared_ptr<TextTrack> next;
  if (enabled_ && !OtherTrackShowing(previous.get())) {
    next = FindManifestCandidate();
    if (next == nullptr) {
      next = FindCandidate(prefer_digital_);
    }
    if (next == nullptr) {
      next = FindCandidate(!prefer_digital_);
    }
  }
  if (next == previous) {
    return;
  }
  automatic_.reset();
  if (previous != nullptr) {
    previous->set_mode(TextTrackMode::kDisabled);
  }
  if (next != nullptr && revision == selection_revision_ &&
      next->mode() == TextTrackMode::kDisabled && ContainsTrack(next.get()) &&
      !OtherTrackShowing(nullptr)) {
    automatic_ = next;
    automatic_mode_revision_ = next->ModeRevision() + 1;
    next->set_mode(TextTrackMode::kShowing);
  }
}

void CaptionCueTimeline::Apply(TextTrack& track,
                               const text::CaptionSnapshot& snapshot) {
  if (!std::isfinite(snapshot.time) || snapshot.time < 0.0) {
    return;
  }
  const uint8_t window = snapshot.digital ? snapshot.window : 0;
  const auto floor = history_floor_.find(window);
  if (floor != history_floor_.end() && snapshot.time < floor->second) {
    LogCaptionHistoryLimit();
    return;
  }
  const CaptionCueBatch batch(track);
  auto& edits = edits_[window];
  auto next = edits.lower_bound(snapshot.time);
  const bool replace = next != edits.end() && next->first == snapshot.time;
  const auto following = replace ? std::next(next) : next;
  const double end_time = following == edits.end()
                              ? std::numeric_limits<double>::max()
                              : following->first;
  TextCue cue = MakeCaptionCue(snapshot, end_time);
  if (replace && next->second.has_value()) {
    if (!snapshot.text.empty() && TextTrackCueIdAllocator::MatchesCaption(
                                      track, next->second.value(), cue)) {
      return;
    }
    track.RemoveCue(next->second.value());
  }
  if (replace) {
    next = edits.erase(next);
  }
  const auto previous = next == edits.begin() ? edits.end() : std::prev(next);
  if (previous != edits.end()) {
    const auto previous_id = previous->second;
    if (previous_id.has_value()) {
      TextTrackCueIdAllocator::End(track, previous_id.value(), snapshot.time);
    }
  }
  const auto id = AddCaptionCue(track, std::move(cue), !snapshot.text.empty());
  edits.emplace(snapshot.time, id);
  if (id.has_value()) {
    owned_.push_back(id.value());
  }
  if (edits.size() > kMaxCaptionHistory) {
    edits.erase(edits.begin());
    history_floor_[window] = edits.begin()->first;
  }
  Prune(track);
  if (!snapshot.text.empty() && !id.has_value()) {
    LogCaptionInsertionFailure();
  }
}

void CaptionCueTimeline::Prune(TextTrack& track) {
  if (++changes_ != 256) {
    return;
  }
  changes_ = 0;
  std::set<uint64_t> present;
  for (const TextCue& item : track.cues()) {
    present.insert(item.id);
  }
  std::erase_if(owned_,
                [&present](uint64_t item) { return !present.contains(item); });
}

void CaptionCueTimeline::Reset(TextTrack& track) {
  const std::vector<uint64_t> owned = std::exchange(owned_, {});
  edits_.clear();
  history_floor_.clear();
  changes_ = 0;
  const CaptionCueBatch batch(track);
  for (const uint64_t id : owned) {
    track.RemoveCue(id);
  }
}

std::optional<TextFormat> SniffTextFormat(std::string_view bytes) {
  if (bytes.starts_with("\xef\xbb\xbf")) {
    bytes.remove_prefix(3);
  }
  bytes = Trim(bytes);
  if (bytes.starts_with("WEBVTT")) {
    return TextFormat::kWebVtt;
  }
  if (bytes.starts_with("[Script Info]")) {
    return TextFormat::kAss;
  }
  if (bytes.starts_with("<") && (bytes.find("<tt") != std::string_view::npos ||
                                 bytes.find(":tt") != std::string_view::npos)) {
    return TextFormat::kTtml;
  }
  std::size_t position = 0;
  while (position < bytes.size()) {
    const std::size_t end = bytes.find_first_of("\r\n", position);
    const std::string_view line = bytes.substr(
        position, end == std::string_view::npos ? bytes.size() - position
                                                : end - position);
    const std::size_t arrow = line.find("-->");
    if (arrow != std::string_view::npos &&
        line.substr(0, arrow).find(',') != std::string_view::npos) {
      return TextFormat::kSubRip;
    }
    if (end == std::string_view::npos) {
      break;
    }
    position = end + 1;
    if (bytes[end] == '\r' && position < bytes.size() &&
        bytes[position] == '\n') {
      ++position;
    }
  }
  return std::nullopt;
}

std::optional<WebVttTimestampMap> ParseWebVttTimestampMap(
    std::string_view bytes) {
  std::optional<std::string_view> fields = TimestampMapFields(bytes);
  if (!fields.has_value()) {
    return std::nullopt;
  }
  std::optional<double> local;
  std::optional<std::uint64_t> mpegts;
  const std::size_t line_end = fields->find_first_of("\r\n");
  *fields = fields->substr(0, line_end);
  while (!fields->empty()) {
    const std::size_t comma = fields->find(',');
    const std::string_view field = Trim(fields->substr(0, comma));
    if (!ParseTimestampMapField(field, local, mpegts)) {
      return std::nullopt;
    }
    if (comma == std::string_view::npos) {
      break;
    }
    fields->remove_prefix(comma + 1);
  }
  if (!local.has_value() || !mpegts.has_value()) {
    return std::nullopt;
  }
  return WebVttTimestampMap{.local_seconds = *local, .mpegts = *mpegts};
}

bool MapWebVttCues(std::vector<TextCue>& cues,
                   std::optional<WebVttTimestampMap> map,
                   double segment_start_seconds,
                   double container_offset_seconds) {
  if (!std::isfinite(segment_start_seconds) ||
      !std::isfinite(container_offset_seconds)) {
    return false;
  }
  double offset = segment_start_seconds;
  if (map.has_value()) {
    if (!std::isfinite(map->local_seconds) || map->mpegts >= kMpegTsModulus) {
      return false;
    }
    const long double expected =
        static_cast<long double>(segment_start_seconds -
                                 container_offset_seconds) *
        kMpegTsRate;
    const auto base = static_cast<long double>(map->mpegts);
    const long double turns = std::round(
        (expected - base) / static_cast<long double>(kMpegTsModulus));
    const long double unwrapped =
        base + (turns * static_cast<long double>(kMpegTsModulus));
    if (unwrapped <
            static_cast<long double>(std::numeric_limits<double>::lowest()) ||
        unwrapped >
            static_cast<long double>(std::numeric_limits<double>::max())) {
      return false;
    }
    offset = static_cast<double>(unwrapped / kMpegTsRate) - map->local_seconds +
             container_offset_seconds;
  }
  for (TextCue& cue : cues) {
    cue.start_time += offset;
    cue.end_time += offset;
    if (!std::isfinite(cue.start_time) || !std::isfinite(cue.end_time)) {
      return false;
    }
  }
  std::erase_if(
      cues, [](const TextCue& cue) { return cue.end_time < cue.start_time; });
  return true;
}

namespace {

void NoteAssWarnings(const AssResult& parsed, TextTrackWarnings* warnings) {
  if (warnings == nullptr) {
    return;
  }
  for (const AssWarning& warning : parsed.warnings) {
    if (warning.out_of_subset) {
      warnings->out_of_subset = true;
    }
  }
}

}

base::ErrorDetail TextFeatureUnsupportedDetail(const TextTrack& track) {
  const base::ErrorCode code = base::ErrorCode::kTextFeatureUnsupported;
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return base::ErrorDetail(code, entry->category, entry->severity,
                           entry->retryable,
                           {{"track", track.id()}, {"format", "ass"}}, nullptr);
}

namespace {

struct ParsedTextPayload {
  std::vector<TextCue> cues;
  std::vector<BitmapCue> bitmaps;
};

WebVttOptions MakeWebVttOptions(const TextParseOptions& parse) {
  WebVttOptions options;
  options.enable_style_blocks = parse.webvtt_style_blocks;
  options.max_cue_text_bytes = parse.WebVttMaxCueTextBytes();
  return options;
}

std::optional<ParsedTextPayload> ParseTextPayload(
    TextFormat format, std::string_view bytes, TextSegmentTiming timing,
    TextTrackWarnings* warnings, const TextParseOptions& parse) {
  ParsedTextPayload payload;
  if (format == TextFormat::kWebVtt) {
    WebVttResult parsed = WebVttParser::Parse(bytes, MakeWebVttOptions(parse));
    const std::optional<WebVttTimestampMap> map =
        ParseWebVttTimestampMap(bytes);
    if (!MapWebVttCues(parsed.cues, map, timing.start_seconds,
                       timing.container_offset_seconds)) {
      return std::nullopt;
    }
    payload.cues = std::move(parsed.cues);
  } else if (format == TextFormat::kAss) {
    AssResult parsed = AssParser::Parse(bytes);
    NoteAssWarnings(parsed, warnings);
    payload.cues = std::move(parsed.cues);
  } else {
    text::TtmlParserOptions options;
    options.sample_time_offset = timing.start_seconds;
    options.max_document_bytes = parse.ttml_max_document_bytes;
    auto parsed = text::ParseTtml(bytes, options);
    if (!parsed.ok()) {
      return std::nullopt;
    }
    payload.cues = std::move(parsed->text_cues);
    payload.bitmaps = std::move(parsed->bitmap_cues);
  }
  return payload;
}

bool SameRun(const StyledTextRun& left, const StyledTextRun& right) {
  return left.text == right.text && left.voice == right.voice &&
         left.classes == right.classes && left.bold == right.bold &&
         left.italic == right.italic && left.underline == right.underline;
}

bool SameTime(double left, double right) {
  return std::abs(left - right) < 0.0005;
}

bool SameCue(const TextCue& left, const TextCue& right) {
  return SameTime(left.start_time, right.start_time) &&
         SameTime(left.end_time, right.end_time) &&
         left.region == right.region && left.line == right.line &&
         left.line_auto == right.line_auto && left.position == right.position &&
         left.size == right.size && left.alignment == right.alignment &&
         left.vertical == right.vertical &&
         std::ranges::equal(left.runs, right.runs, SameRun);
}

bool SameCue(const BitmapCue& left, const BitmapCue& right) {
  return SameTime(left.start_time, right.start_time) &&
         SameTime(left.end_time, right.end_time) && left.width == right.width &&
         left.height == right.height && left.rgba == right.rgba;
}

template <typename Cue>
void AddSegmentCues(TextTrack& track, std::vector<Cue> cues,
                    std::vector<Cue> present, bool (TextTrack::*add)(Cue)) {
  for (Cue& cue : cues) {
    if (cue.end_time <= 0.0) {
      continue;
    }
    cue.start_time = std::max(cue.start_time, 0.0);
    if (std::ranges::any_of(present, [&cue](const Cue& existing) {
          return SameCue(existing, cue);
        })) {
      continue;
    }
    present.push_back(cue);
    const bool taken = std::ranges::any_of(
        present.begin(), std::prev(present.end()),
        [&cue](const Cue& existing) { return existing.id == cue.id; });
    if (taken) {
      static_cast<void>(TextTrackCueIdAllocator::Add(track, std::move(cue)));
    } else {
      static_cast<void>((track.*add)(std::move(cue)));
    }
  }
}

}

bool LoadTextTrackPayload(
    TextTrack& track, std::string_view bytes, std::string fallback_encoding,
    bool auto_detect, double segment_start_seconds, TextTrackWarnings* warnings,
    const TextParseOptions& parse,
    std::shared_ptr<const penumbra::SubtitleCharsetConverter>
        charset_converter) {
  const std::optional<TextFormat> format = SniffTextFormat(bytes);
  if (!format.has_value()) {
    return false;
  }
  if (*format == TextFormat::kSubRip) {
    return track.LoadSubRipWithConverter(
        std::string(bytes), std::move(fallback_encoding), auto_detect,
        std::move(charset_converter));
  }
  std::optional<ParsedTextPayload> payload =
      ParseTextPayload(*format, bytes, {.start_seconds = segment_start_seconds},
                       warnings, parse);
  if (!payload.has_value()) {
    return false;
  }
  for (TextCue& cue : payload->cues) {
    if (!track.AddCue(std::move(cue))) {
      return false;
    }
  }
  for (BitmapCue& cue : payload->bitmaps) {
    if (!track.AddBitmapCue(std::move(cue))) {
      return false;
    }
  }
  return true;
}

bool LoadTextSegmentPayload(
    TextTrack& track, std::string_view bytes, std::string fallback_encoding,
    bool auto_detect, TextSegmentTiming timing, TextTrackWarnings* warnings,
    const TextParseOptions& parse,
    std::shared_ptr<const penumbra::SubtitleCharsetConverter>
        charset_converter) {
  const std::optional<TextFormat> format = SniffTextFormat(bytes);
  if (!format.has_value()) {
    return false;
  }
  if (*format == TextFormat::kSubRip) {
    return track.LoadSubRipWithConverter(
        std::string(bytes), std::move(fallback_encoding), auto_detect,
        std::move(charset_converter));
  }
  std::optional<ParsedTextPayload> payload =
      ParseTextPayload(*format, bytes, timing, warnings, parse);
  if (!payload.has_value()) {
    return false;
  }
  AddSegmentCues(track, std::move(payload->cues), track.cues(),
                 &TextTrack::AddCue);
  AddSegmentCues(track, std::move(payload->bitmaps), track.bitmap_cues(),
                 &TextTrack::AddBitmapCue);
  return true;
}

namespace {

double SampleMicros(penumbra::Timestamp timestamp) {
  const auto micros = penumbra::Rescale(timestamp.value, timestamp.time_base,
                                        penumbra::kMicrosecondTimeBase,
                                        penumbra::Rounding::kNearest);
  return micros.has_value() ? static_cast<double>(*micros)
                            : std::numeric_limits<double>::quiet_NaN();
}

struct DashSampleSpan {
  double start = 0.0;
  double length = 0.0;
  double trimmed = 0.0;
};

std::optional<DashSampleSpan> PlaceDashSample(
    const penumbra::EncodedSample& sample, const DashTextTiming& timing) {
  const auto& timeline = timing.timeline;
  if (!sample.pts.is_known() || !sample.duration.is_known() ||
      !timeline.media_origin.is_finite() ||
      !timeline.presentation_origin.is_finite()) {
    return std::nullopt;
  }
  const double pts = SampleMicros(sample.pts);
  const double duration = SampleMicros(sample.duration);
  if (!std::isfinite(pts) || !std::isfinite(duration)) {
    return std::nullopt;
  }
  const double after_period_start =
      pts - static_cast<double>(timeline.media_origin.InMicroseconds());
  DashSampleSpan span;
  span.trimmed = std::max(0.0, -after_period_start);
  span.start =
      static_cast<double>(timeline.presentation_origin.InMicroseconds()) +
      std::max(0.0, after_period_start);
  span.length = duration - span.trimmed;
  if (timing.period_end.is_finite()) {
    const auto period_end =
        static_cast<double>(timing.period_end.InMicroseconds());
    span.length = std::min(span.length, period_end - span.start);
  }
  if (span.start < 0 || span.length <= 0) {
    return std::nullopt;
  }
  return span;
}

template <typename Cue>
bool AddStppCue(TextTrack& track, Cue cue,
                const text::TtmlParserOptions& options, double start,
                double presentation_start, std::vector<Cue>& present) {
  if (options.implicit_end.has_value()) {
    const double begin = std::max(cue.start_time, start);
    const double end = std::min(cue.end_time, *options.implicit_end);
    if (begin >= end) {
      return true;
    }
    cue.start_time = presentation_start + (begin - start);
    cue.end_time = presentation_start + (end - start);
    if (std::ranges::any_of(present, [&cue](const Cue& existing) {
          return SameCue(existing, cue);
        })) {
      return true;
    }
    present.push_back(cue);
  }
  return TextTrackCueIdAllocator::Add(track, std::move(cue));
}

bool LoadStppCues(TextTrack& track, std::string_view bytes,
                  text::TtmlParserOptions options, double start = 0,
                  double presentation_start = 0) {
  text::TtmlSample sample = text::SplitTtmlSample(bytes, options.max_cues);
  options.images = std::move(sample.images);
  auto parsed = text::ParseTtml(sample.document, options);
  if (!parsed.ok()) {
    return false;
  }
  std::vector<TextCue> text_cues;
  std::vector<BitmapCue> bitmap_cues;
  if (options.implicit_end.has_value()) {
    text_cues = track.cues();
    bitmap_cues = track.bitmap_cues();
  }
  for (TextCue& cue : parsed->text_cues) {
    if (!AddStppCue(track, std::move(cue), options, start, presentation_start,
                    text_cues)) {
      return false;
    }
  }
  for (BitmapCue& cue : parsed->bitmap_cues) {
    if (!AddStppCue(track, std::move(cue), options, start, presentation_start,
                    bitmap_cues)) {
      return false;
    }
  }
  return true;
}

}

bool LoadDashStppSample(TextTrack& track, const penumbra::EncodedSample& sample,
                        penumbra::Timestamp composition_pts,
                        DashTextTiming timing, const TextParseOptions& parse) {
  const std::optional<DashSampleSpan> span = PlaceDashSample(sample, timing);
  if (!span.has_value() || !composition_pts.is_known()) {
    return false;
  }
  const double composition = SampleMicros(composition_pts);
  if (!std::isfinite(composition)) {
    return false;
  }
  const double composition_start = composition + span->trimmed;
  text::TtmlParserOptions options;
  options.implicit_end = (composition_start + span->length) / 1e6;
  options.max_document_bytes = parse.ttml_max_document_bytes;
  const std::string_view bytes(
      reinterpret_cast<const char*>(sample.data.data()), sample.data.size());
  return LoadStppCues(track, bytes, options, composition_start / 1e6,
                      span->start / 1e6);
}

namespace {

bool AddKeyedCues(TextTrack& track, std::vector<TextCue> cues) {
  for (TextCue& cue : cues) {
    if (!TextTrackCueIdAllocator::AddKeyedSample(track, std::move(cue))) {
      return false;
    }
  }
  return !cues.empty();
}

bool LoadMatroskaWebVttSample(TextTrack& track,
                              const penumbra::StreamInfo& stream,
                              std::string_view block, double start, double end,
                              const TextParseOptions& parse) {
  const std::string_view header(
      reinterpret_cast<const char*>(stream.codec_config.data()),
      stream.codec_config.size());
  WebVttOptions options = MakeWebVttOptions(parse);
  options.parse_cue_text = stream.codec_string != demux::kWebVttMetadataCodec;
  WebVttResult parsed =
      WebVttParser::ParseMatroskaBlock(header, block, start, end, options);
  return AddKeyedCues(track, std::move(parsed.cues));
}

}

void LoadDashWvttSamples(TextTrack& track,
                         std::span<const penumbra::EncodedSample> samples,
                         DashTextTiming timing, const TextParseOptions& parse) {
  for (const penumbra::EncodedSample& sample : samples) {
    const std::optional<DashSampleSpan> span = PlaceDashSample(sample, timing);
    if (!span.has_value()) {
      continue;
    }
    const std::string_view bytes(
        reinterpret_cast<const char*>(sample.data.data()), sample.data.size());
    WebVttResult parsed = WebVttParser::ParseWvttSample(
        bytes, span->start / 1e6, (span->start + span->length) / 1e6,
        MakeWebVttOptions(parse));
    for (TextCue& cue : parsed.cues) {
      static_cast<void>(
          TextTrackCueIdAllocator::AddKeyedSample(track, std::move(cue)));
    }
  }
}

bool LoadTextTrackSample(TextTrack& track, const penumbra::StreamInfo& stream,
                         const penumbra::EncodedSample& sample,
                         double segment_start_seconds,
                         TextTrackWarnings* warnings,
                         const TextParseOptions& parse) {
  if (stream.codec_string == "stpp" && !sample.pts.is_known()) {
    return false;
  }
  const double start_micros = SampleMicros(sample.pts);
  if (!std::isfinite(start_micros)) {
    return false;
  }
  const double start = (start_micros / 1e6) + segment_start_seconds;
  const std::string_view bytes(
      reinterpret_cast<const char*>(sample.data.data()), sample.data.size());
  if (stream.codec_string == "stpp") {
    text::TtmlParserOptions options;
    options.sample_time_offset = start;
    options.max_document_bytes = parse.ttml_max_document_bytes;
    return LoadStppCues(track, bytes, options);
  }
  const double duration_micros = SampleMicros(sample.duration);
  if (!std::isfinite(duration_micros)) {
    return false;
  }
  const double end = start + (duration_micros / 1e6);
  if (stream.codec_string == "wvtt") {
    WebVttResult parsed = WebVttParser::ParseWvttSample(
        bytes, start, end, MakeWebVttOptions(parse));
    return AddKeyedCues(track, std::move(parsed.cues));
  }
  if (demux::IsWebVttCodec(stream.codec_string)) {
    return LoadMatroskaWebVttSample(track, stream, bytes, start, end, parse);
  }
  if (stream.codec_string == "tx3g") {
    if (bytes.size() < 2) {
      return false;
    }
    const size_t text_size =
        (static_cast<size_t>(static_cast<uint8_t>(bytes[0])) << 8) |
        static_cast<uint8_t>(bytes[1]);
    if (text_size > bytes.size() - 2) {
      return false;
    }
    TextCue cue;
    cue.start_time = start;
    cue.end_time = end;
    StyledTextRun run;
    run.text = bytes.substr(2, text_size);
    cue.runs.push_back(std::move(run));
    return track.AddCue(std::move(cue));
  }
  if (stream.codec_string == "srt") {
    return TextTrackCueIdAllocator::AddSubRipSample(track, start, end, bytes);
  }
  if (stream.codec_string == "ass" || stream.codec_string == "ssa") {
    const std::string_view codec_private(
        reinterpret_cast<const char*>(stream.codec_config.data()),
        stream.codec_config.size());
    AssResult parsed =
        AssParser::ParseMatroskaEvent(codec_private, bytes, start, end);
    NoteAssWarnings(parsed, warnings);
    for (TextCue& cue : parsed.cues) {
      if (!track.AddCue(std::move(cue))) {
        return false;
      }
    }
    return !parsed.cues.empty();
  }
  TextCue cue;
  cue.start_time = start;
  cue.end_time = end;
  StyledTextRun run;
  run.text = std::string(bytes);
  cue.runs.push_back(std::move(run));
  return track.AddCue(std::move(cue));
}

TextTrackMetadata MetadataForContainerTextTrack(
    const penumbra::StreamInfo& stream) {
  TextTrackMetadata metadata;
  metadata.label =
      stream.codec_string.empty() ? "Subtitles" : stream.codec_string;
  metadata.language = stream.language;
  if (!demux::IsWebVttCodec(stream.codec_string)) {
    return metadata;
  }
  metadata.label = demux::kWebVttCodec;
  if (stream.codec_string == demux::kWebVttCaptionsCodec) {
    metadata.kind = TextTrackKind::kCaptions;
  } else if (stream.codec_string == demux::kWebVttDescriptionsCodec) {
    metadata.kind = TextTrackKind::kDescriptions;
  } else if (stream.codec_string == demux::kWebVttMetadataCodec) {
    metadata.kind = TextTrackKind::kMetadata;
  }
  return metadata;
}

TextTrackMetadata MetadataForManifestTextTrack(
    const manifest::SwitchingSet& switching_set) {
  TextTrackMetadata metadata;
  metadata.label = switching_set.label;
  metadata.language = switching_set.language;
  if (std::ranges::find(switching_set.roles, manifest::Role::kCaption) !=
      switching_set.roles.end()) {
    metadata.kind = TextTrackKind::kCaptions;
  } else if (std::ranges::find(switching_set.roles,
                               manifest::Role::kDescription) !=
                 switching_set.roles.end() ||
             std::ranges::find(switching_set.roles, manifest::Role::kSign) !=
                 switching_set.roles.end()) {
    metadata.kind = TextTrackKind::kDescriptions;
  }
  return metadata;
}

TextTrackMetadata MetadataForHlsTextRendition(
    const manifest::HlsRendition& rendition) {
  TextTrackMetadata metadata;
  metadata.label = rendition.name;
  metadata.language = rendition.language.value_or("");
  if (rendition.type == manifest::RenditionType::kClosedCaptions) {
    metadata.kind = TextTrackKind::kCaptions;
  }
  return metadata;
}

}
