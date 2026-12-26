#include "umbra/player/text_track.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "penumbra/interface/subtitle_charset.h"
#include "umbra/observability/log.h"
#include "umbra/player/events.h"
#include "umbra/player/srt_parser.h"
#include "umbra/player/text_cue_id_allocator.h"
#include "umbra/player/text_track_routing.h"

namespace umbra::player {
namespace {

void LogEncoding(const internal::SrtParseResult& parsed) {
  LUX_LOG(kText, kInfo)
          .Field("encoding", parsed.detected_encoding)
          .Field("encoding_confidence", parsed.encoding_confidence)
      << "SubRip character encoding selected";
}

struct StoredTextCue : TextCue {
  bool is_subrip_sample = false;
  std::optional<uint64_t> sample_key;
};

std::vector<StoredTextCue> ConvertCues(
    const std::vector<internal::SrtCue>& parsed_cues) {
  std::vector<StoredTextCue> cues;
  cues.reserve(parsed_cues.size());
  for (const internal::SrtCue& parsed : parsed_cues) {
    StoredTextCue cue;
    cue.id = parsed.id;
    cue.start_time = parsed.start_time;
    cue.end_time = parsed.end_time;
    cue.line = parsed.line;
    cue.position = parsed.position;
    cue.runs.reserve(parsed.runs.size());
    for (const internal::SrtStyledTextRun& parsed_run : parsed.runs) {
      StyledTextRun run;
      run.text = parsed_run.text;
      run.bold = parsed_run.bold;
      run.italic = parsed_run.italic;
      run.underline = parsed_run.underline;
      run.color = parsed_run.color;
      cue.runs.push_back(std::move(run));
    }
    cues.push_back(std::move(cue));
  }
  return cues;
}

uint64_t NextTextTrackId() {
  static std::atomic<uint64_t> next_track_id{1};
  return next_track_id.fetch_add(1);
}

size_t HeapBytes(const std::string& text) {
  return text.capacity() > std::string().capacity() ? text.capacity() : 0;
}

size_t TextCueBytes(const TextCue& cue) {
  size_t bytes = sizeof(StoredTextCue) + cue.region.capacity() +
                 cue.ruby_annotation.capacity() + HeapBytes(cue.alignment) +
                 HeapBytes(cue.position_alignment) +
                 HeapBytes(cue.line_alignment) +
                 (cue.runs.capacity() * sizeof(StyledTextRun));
  for (const StyledTextRun& run : cue.runs) {
    bytes += sizeof(StyledTextRun) + run.text.capacity() +
             run.voice.capacity() + run.language.capacity() +
             run.color.capacity() + HeapBytes(run.font_family) +
             (run.classes.capacity() * sizeof(std::string));
    for (const std::string& name : run.classes) {
      bytes += HeapBytes(name);
    }
  }
  return bytes;
}

using BitmapPtr = std::shared_ptr<const BitmapCue>;

size_t BitmapCueBytes(const BitmapCue& cue) {
  return sizeof(BitmapCue) + cue.rgba.capacity();
}

struct Listener {
  std::function<void()> callback;
  std::function<void(TextTrackListEventType)> list_callback;
  bool active = true;
};

}

class TextTrack::Impl {
 public:
  Impl(TextTrackKind track_kind, std::string track_label,
       std::string track_language, size_t budget)
      : kind(track_kind),
        label(std::move(track_label)),
        language(std::move(track_language)),
        budget_bytes(budget) {
    id += std::to_string(NextTextTrackId());
  }

  void Notify() const {
    const auto snapshot = listeners;
    for (const auto& listener : snapshot) {
      if (listener->active) {
        listener->callback();
      }
    }
  }

  bool AddCue(TextTrack& track, StoredTextCue cue);

  bool EvictPlayedCue() {
    const auto old = std::ranges::find_if(text, [this](const TextCue& item) {
      return item.end_time <= playhead;
    });
    if (old != text.end()) {
      bytes -= TextCueBytes(*old);
      text.erase(old);
      return true;
    }
    const auto old_bitmap = std::ranges::find_if(
        bitmaps,
        [this](const BitmapPtr& item) { return item->end_time <= playhead; });
    if (old_bitmap == bitmaps.end()) {
      return false;
    }
    bytes -= BitmapCueBytes(**old_bitmap);
    bitmaps.erase(old_bitmap);
    return true;
  }

  void TrimPlayedCuesToBudget() {
    while (bytes > budget_bytes && EvictPlayedCue()) {
    }
  }

  TextTrackKind kind;
  std::string label;
  std::string language;
  std::string id = "text-track";
  TextTrackMode mode = TextTrackMode::kDisabled;
  size_t budget_bytes;
  size_t bytes = 0;
  double playhead = 0.0;
  uint64_t mode_revision = 0;
  std::vector<StoredTextCue> text;
  std::vector<BitmapPtr> bitmaps;
  std::optional<uint64_t> next_generated_cue_id = 1;
  std::vector<uint64_t> active_ids;
  std::vector<uint64_t> batch_initial_active_ids;
  size_t cue_batch_depth = 0;
  std::vector<std::shared_ptr<Listener>> listeners;
  std::function<void()> mode_observer;
  std::vector<std::weak_ptr<const std::function<void()>>> list_mode_observers;
  std::string subrip_bytes;
  std::string fallback_encoding;
  std::shared_ptr<const penumbra::SubtitleCharsetConverter> charset_converter;
  std::string text_encoding;
  double text_encoding_confidence = 0.0;
  bool auto_detect_encoding = true;
  bool has_subrip_source = false;
};

TextTrack::TextTrack(TextTrackKind kind, std::string label,
                     std::string language, size_t memory_budget_bytes)
    : impl_(std::make_unique<Impl>(kind, std::move(label), std::move(language),
                                   memory_budget_bytes)) {}
TextTrack::~TextTrack() = default;
TextTrackKind TextTrack::kind() const { return impl_->kind; }
const std::string& TextTrack::label() const { return impl_->label; }
const std::string& TextTrack::language() const { return impl_->language; }
const std::string& TextTrack::id() const { return impl_->id; }
TextTrackMode TextTrack::mode() const { return impl_->mode; }
uint64_t TextTrack::ModeRevision() const { return impl_->mode_revision; }

void TextTrack::set_mode(TextTrackMode mode) {
  ++impl_->mode_revision;
  if (impl_->mode == mode) {
    return;
  }
  const bool had_active = !impl_->active_ids.empty();
  impl_->mode = mode;
  const auto observer = impl_->mode_observer;
  const auto list_observers = impl_->list_mode_observers;
  if (mode == TextTrackMode::kDisabled) {
    impl_->active_ids.clear();
    if (had_active && impl_->cue_batch_depth == 0) {
      impl_->Notify();
    }
  } else {
    Update(impl_->playhead);
  }
  if (observer) {
    observer();
  }
  for (const auto& list_observer : list_observers) {
    if (const auto notify = list_observer.lock()) {
      (*notify)();
    }
  }
}

void internal::TextTrackBudget::Set(TextTrack& track,
                                    std::size_t memory_budget_bytes) {
  track.impl_->budget_bytes = memory_budget_bytes;
  track.impl_->TrimPlayedCuesToBudget();
}

void internal::TextTrackModeObserver::Set(TextTrack& track,
                                          std::function<void()> observer) {
  track.impl_->mode_observer = std::move(observer);
}

std::shared_ptr<const std::function<void()>>
internal::TextTrackModeObserver::AddForList(TextTrack& track,
                                            std::function<void()> observer) {
  auto entry =
      std::make_shared<const std::function<void()>>(std::move(observer));
  auto& observers = track.impl_->list_mode_observers;
  std::erase_if(observers,
                [](const auto& existing) { return existing.expired(); });
  observers.push_back(entry);
  return entry;
}

bool TextTrack::LoadSubRip(std::string bytes, std::string fallback_encoding,
                           bool auto_detect) {
  return LoadSubRipWithConverter(std::move(bytes), std::move(fallback_encoding),
                                 auto_detect, nullptr);
}

bool TextTrack::LoadSubRipWithConverter(
    std::string bytes, std::string fallback_encoding, bool auto_detect,
    std::shared_ptr<const penumbra::SubtitleCharsetConverter>
        charset_converter) {
  internal::SrtParseOptions options;
  options.fallback_encoding = fallback_encoding;
  options.auto_detect = auto_detect;
  options.charset_converter = charset_converter;
  const internal::SrtParseResult parsed =
      internal::ParseSubRip(bytes, std::move(options));
  if (!parsed.decoded) {
    return false;
  }
  std::vector<StoredTextCue> cues = ConvertCues(parsed.cues);
  size_t bytes_used = 0;
  for (const TextCue& cue : cues) {
    const size_t cue_bytes = TextCueBytes(cue);
    if (cue_bytes > impl_->budget_bytes - bytes_used) {
      return false;
    }
    bytes_used += cue_bytes;
  }
  LogEncoding(parsed);
  const bool had_active_cues = !impl_->active_ids.empty();
  impl_->text = std::move(cues);
  impl_->bitmaps.clear();
  impl_->active_ids.clear();
  impl_->bytes = bytes_used;
  impl_->subrip_bytes = std::move(bytes);
  impl_->fallback_encoding = std::move(fallback_encoding);
  impl_->charset_converter = std::move(charset_converter);
  impl_->text_encoding = parsed.detected_encoding;
  impl_->text_encoding_confidence = parsed.encoding_confidence;
  impl_->auto_detect_encoding = auto_detect;
  impl_->has_subrip_source = true;
  Update(impl_->playhead);
  if (had_active_cues || !impl_->active_ids.empty()) {
    impl_->Notify();
  }
  return true;
}

bool TextTrack::SetEncodingOverride(std::string encoding) {
  if (!impl_->has_subrip_source) {
    return false;
  }
  internal::SrtParseOptions options;
  options.fallback_encoding = impl_->fallback_encoding;
  options.encoding_override = std::move(encoding);
  options.auto_detect = impl_->auto_detect_encoding;
  options.charset_converter = impl_->charset_converter;
  const internal::SrtParseResult parsed =
      internal::ParseSubRip(impl_->subrip_bytes, std::move(options));
  if (!parsed.decoded) {
    return false;
  }
  std::vector<StoredTextCue> cues = ConvertCues(parsed.cues);
  size_t bytes_used = 0;
  for (const TextCue& cue : cues) {
    const size_t cue_bytes = TextCueBytes(cue);
    if (cue_bytes > impl_->budget_bytes - bytes_used) {
      return false;
    }
    bytes_used += cue_bytes;
  }
  LogEncoding(parsed);
  const bool had_active_cues = !impl_->active_ids.empty();
  impl_->text = std::move(cues);
  impl_->active_ids.clear();
  impl_->bitmaps.clear();
  impl_->bytes = bytes_used;
  impl_->text_encoding = parsed.detected_encoding;
  impl_->text_encoding_confidence = parsed.encoding_confidence;
  Update(impl_->playhead);
  if (had_active_cues || !impl_->active_ids.empty()) {
    impl_->Notify();
  }
  return true;
}

const std::string& TextTrack::TextEncoding() const {
  return impl_->text_encoding;
}

double TextTrack::TextEncodingConfidence() const {
  return impl_->text_encoding_confidence;
}

bool TextTrack::AddCue(TextCue cue) {
  return impl_->AddCue(*this, {std::move(cue), false, std::nullopt});
}

bool TextTrack::Impl::AddCue(TextTrack& track, StoredTextCue cue) {
  if (!std::isfinite(cue.start_time) || !std::isfinite(cue.end_time) ||
      cue.start_time < 0.0 || cue.end_time < cue.start_time) {
    return false;
  }
  if (std::ranges::find(text, cue.id, &TextCue::id) != text.end() ||
      std::ranges::any_of(bitmaps, [&cue](const BitmapPtr& item) {
        return item->id == cue.id;
      })) {
    return false;
  }
  const size_t cue_bytes = TextCueBytes(cue);
  if (cue_bytes > budget_bytes) {
    return false;
  }
  while (bytes > budget_bytes - cue_bytes) {
    if (!EvictPlayedCue()) {
      return false;
    }
  }
  bytes += cue_bytes;
  text.push_back(std::move(cue));
  std::ranges::stable_sort(text, [](const TextCue& left, const TextCue& right) {
    if (left.start_time != right.start_time) {
      return left.start_time < right.start_time;
    }
    return left.id < right.id;
  });
  track.Update(playhead);
  return true;
}

std::optional<uint64_t> internal::TextTrackCueIdAllocator::AllocateCueId(
    TextTrack& track) {
  auto& next_id = track.impl_->next_generated_cue_id;
  while (next_id.has_value()) {
    const uint64_t id = *next_id;
    if (id == std::numeric_limits<uint64_t>::max()) {
      next_id.reset();
    } else {
      ++*next_id;
    }
    const bool used =
        std::ranges::any_of(
            track.impl_->text,
            [id](const TextCue& item) { return item.id == id; }) ||
        std::ranges::any_of(track.impl_->bitmaps, [id](const BitmapPtr& item) {
          return item->id == id;
        });
    if (!used) {
      return id;
    }
  }
  return std::nullopt;
}

bool internal::TextTrackCueIdAllocator::Add(TextTrack& track, TextCue cue,
                                            uint64_t* assigned_id) {
  return AddWithOrigin(track, std::move(cue), assigned_id, false);
}

bool internal::TextTrackCueIdAllocator::Add(TextTrack& track, BitmapCue cue,
                                            uint64_t* assigned_id) {
  const std::optional<uint64_t> id = AllocateCueId(track);
  if (!id.has_value()) {
    return false;
  }
  cue.id = *id;
  if (!track.AddBitmapCue(std::move(cue))) {
    return false;
  }
  if (assigned_id != nullptr) {
    *assigned_id = *id;
  }
  return true;
}

bool internal::TextTrackCueIdAllocator::AddWithOrigin(
    TextTrack& track, TextCue cue, uint64_t* assigned_id, bool is_subrip_sample,
    std::optional<uint64_t> sample_key) {
  const std::optional<uint64_t> id = AllocateCueId(track);
  if (!id.has_value()) {
    return false;
  }
  cue.id = *id;
  if (!track.impl_->AddCue(track,
                           {std::move(cue), is_subrip_sample, sample_key})) {
    return false;
  }
  if (assigned_id != nullptr) {
    *assigned_id = *id;
  }
  return true;
}

bool internal::TextTrackCueIdAllocator::AddKeyedSample(TextTrack& track,
                                                       TextCue cue) {
  const uint64_t key = cue.id;
  if (std::ranges::find(track.impl_->text, key, &StoredTextCue::sample_key) !=
      track.impl_->text.end()) {
    return true;
  }
  return AddWithOrigin(track, std::move(cue), nullptr, false, key);
}

bool internal::TextTrackCueIdAllocator::AddSubRipSample(TextTrack& track,
                                                        double start,
                                                        double end,
                                                        std::string_view text) {
  const auto same_sample = [start, end, text](const StoredTextCue& cue) {
    return cue.is_subrip_sample && cue.start_time == start &&
           cue.end_time == end && cue.runs.size() == 1 &&
           cue.runs.front().text == text;
  };
  if (std::ranges::any_of(track.impl_->text, same_sample)) {
    return true;
  }
  TextCue cue;
  cue.start_time = start;
  cue.end_time = end;
  StyledTextRun run;
  run.text = text;
  cue.runs.push_back(std::move(run));
  return AddWithOrigin(track, std::move(cue), nullptr, true);
}

void internal::TextTrackCueIdAllocator::End(TextTrack& track, uint64_t id,
                                            double time) {
  const auto found = std::ranges::find(track.impl_->text, id, &TextCue::id);
  if (found == track.impl_->text.end()) {
    return;
  }
  if (time <= found->start_time) {
    track.RemoveCue(id);
    return;
  }
  if (time < found->end_time) {
    found->end_time = time;
    track.Update(track.impl_->playhead);
  }
}

void internal::TextTrackCueIdAllocator::BeginBatch(TextTrack& track) {
  if (track.impl_->cue_batch_depth++ == 0) {
    track.impl_->batch_initial_active_ids = track.impl_->active_ids;
  }
}

void internal::TextTrackCueIdAllocator::EndBatch(TextTrack& track) {
  if (--track.impl_->cue_batch_depth != 0) {
    return;
  }
  const bool changed =
      track.impl_->batch_initial_active_ids != track.impl_->active_ids;
  track.impl_->batch_initial_active_ids.clear();
  if (changed) {
    track.impl_->Notify();
  }
}

bool internal::TextTrackCueIdAllocator::MatchesCaption(const TextTrack& track,
                                                       uint64_t id,
                                                       const TextCue& cue) {
  const auto found = std::ranges::find(track.impl_->text, id, &TextCue::id);
  if (found == track.impl_->text.end() || found->line != cue.line ||
      found->position != cue.position ||
      found->runs.size() != cue.runs.size()) {
    return false;
  }
  return std::ranges::equal(
      found->runs, cue.runs,
      [](const StyledTextRun& left, const StyledTextRun& right) {
        return left.text == right.text && left.italic == right.italic &&
               left.underline == right.underline &&
               left.has_foreground_color == right.has_foreground_color &&
               left.foreground_argb == right.foreground_argb &&
               left.has_background_color == right.has_background_color &&
               left.background_argb == right.background_argb;
      });
}

bool TextTrack::AddBitmapCue(BitmapCue cue) {
  const bool dimensions_valid =
      cue.width > 0 && cue.height > 0 &&
      cue.width <= std::numeric_limits<size_t>::max() / 4 / cue.height &&
      static_cast<size_t>(cue.width) * cue.height * 4 == cue.rgba.size();
  if (!std::isfinite(cue.start_time) || !std::isfinite(cue.end_time) ||
      cue.start_time < 0.0 || cue.end_time < cue.start_time ||
      !dimensions_valid) {
    return false;
  }
  if (std::any_of(impl_->text.begin(), impl_->text.end(),
                  [&cue](const TextCue& item) { return item.id == cue.id; }) ||
      std::any_of(
          impl_->bitmaps.begin(), impl_->bitmaps.end(),
          [&cue](const BitmapPtr& item) { return item->id == cue.id; })) {
    return false;
  }
  const size_t bytes = BitmapCueBytes(cue);
  if (bytes > impl_->budget_bytes) {
    return false;
  }
  while (impl_->bytes > impl_->budget_bytes - bytes) {
    if (!impl_->EvictPlayedCue()) {
      return false;
    }
  }
  impl_->bytes += bytes;
  impl_->bitmaps.push_back(std::make_shared<const BitmapCue>(std::move(cue)));
  std::stable_sort(impl_->bitmaps.begin(), impl_->bitmaps.end(),
                   [](const BitmapPtr& left, const BitmapPtr& right) {
                     if (left->start_time != right->start_time) {
                       return left->start_time < right->start_time;
                     }
                     return left->id < right->id;
                   });
  Update(impl_->playhead);
  return true;
}

void TextTrack::RemoveCue(uint64_t id) {
  const auto before = impl_->text.size() + impl_->bitmaps.size();
  std::erase_if(impl_->text, [id](const TextCue& cue) { return cue.id == id; });
  std::erase_if(impl_->bitmaps,
                [id](const BitmapPtr& cue) { return cue->id == id; });
  if (before != impl_->text.size() + impl_->bitmaps.size()) {
    impl_->bytes = 0;
    for (const TextCue& cue : impl_->text) {
      impl_->bytes += TextCueBytes(cue);
    }
    for (const BitmapPtr& cue : impl_->bitmaps) {
      impl_->bytes += BitmapCueBytes(*cue);
    }
    Update(impl_->playhead);
  }
}

void TextTrack::Update(double media_time) {
  if (!std::isfinite(media_time)) {
    return;
  }
  impl_->playhead = media_time;
  impl_->TrimPlayedCuesToBudget();
  const std::vector<uint64_t> old = impl_->active_ids;
  impl_->active_ids.clear();
  if (impl_->mode != TextTrackMode::kDisabled) {
    for (const TextCue& cue : impl_->text) {
      if (cue.start_time <= media_time && media_time < cue.end_time) {
        impl_->active_ids.push_back(cue.id);
      }
    }
  }
  if (old != impl_->active_ids && impl_->cue_batch_depth == 0) {
    impl_->Notify();
  }
}

std::vector<TextCue> TextTrack::cues() const {
  return {impl_->text.begin(), impl_->text.end()};
}
size_t TextTrack::CueCount() const { return impl_->text.size(); }
const TextCue* TextTrack::CueAt(size_t index) const {
  return index < impl_->text.size() ? &impl_->text[index] : nullptr;
}
std::vector<TextCue> TextTrack::active_cues() const {
  std::vector<TextCue> result;
  result.reserve(impl_->active_ids.size());
  for (const uint64_t id : impl_->active_ids) {
    const auto found =
        std::find_if(impl_->text.begin(), impl_->text.end(),
                     [id](const TextCue& cue) { return cue.id == id; });
    if (found != impl_->text.end()) {
      result.push_back(*found);
    }
  }
  return result;
}
size_t TextTrack::ActiveCueCount() const { return impl_->active_ids.size(); }
const TextCue* TextTrack::ActiveCueAt(size_t index) const {
  if (index >= impl_->active_ids.size()) {
    return nullptr;
  }
  const uint64_t id = impl_->active_ids[index];
  const auto found =
      std::find_if(impl_->text.begin(), impl_->text.end(),
                   [id](const TextCue& cue) { return cue.id == id; });
  return found == impl_->text.end() ? nullptr : &*found;
}
std::vector<BitmapCue> TextTrack::bitmap_cues() const {
  std::vector<BitmapCue> copies;
  copies.reserve(impl_->bitmaps.size());
  for (const BitmapPtr& cue : impl_->bitmaps) {
    copies.push_back(*cue);
  }
  return copies;
}
std::vector<SharedBitmapCue> TextTrack::ActiveBitmapCues(
    double media_time) const {
  std::vector<BitmapPtr> active;
  for (const BitmapPtr& cue : impl_->bitmaps) {
    if (cue->start_time <= media_time && media_time < cue->end_time) {
      active.push_back(cue);
    }
  }
  return active;
}
size_t TextTrack::memory_usage_bytes() const { return impl_->bytes; }

size_t TextTrack::MemoryBudgetBytes() const { return impl_->budget_bytes; }
Subscription TextTrack::AddCueChangeListener(std::function<void()> listener) {
  auto entry = std::make_shared<Listener>();
  entry->callback = std::move(listener);
  impl_->listeners.push_back(entry);
  return Subscription([this, entry] {
    entry->active = false;
    std::erase(impl_->listeners, entry);
  });
}

class TextTrackList::Impl {
 public:
  struct Entry {
    std::shared_ptr<TextTrack> track;
    std::shared_ptr<const std::function<void()>> mode_observer;
  };
  std::vector<Entry> tracks;
  std::vector<std::shared_ptr<Listener>> listeners;
  void Notify(TextTrackListEventType event) const {
    const auto snapshot = listeners;
    for (const auto& listener : snapshot) {
      if (listener->active && listener->list_callback) {
        listener->list_callback(event);
      }
    }
  }
};

TextTrackList::TextTrackList() : impl_(std::make_unique<Impl>()) {}
TextTrackList::~TextTrackList() = default;
size_t TextTrackList::length() const { return impl_->tracks.size(); }
std::shared_ptr<TextTrack> TextTrackList::item(size_t index) const {
  return index < impl_->tracks.size() ? impl_->tracks[index].track : nullptr;
}
void TextTrackList::Add(std::shared_ptr<TextTrack> track) {
  if (track == nullptr) {
    return;
  }
  auto mode_observer = internal::TextTrackModeObserver::AddForList(
      *track, [this] { NotifyChange(); });
  impl_->tracks.push_back(
      {.track = std::move(track), .mode_observer = std::move(mode_observer)});
  impl_->Notify(TextTrackListEventType::kAddTrack);
  NotifyChange();
}
bool TextTrackList::Remove(const std::string& id) {
  const auto found = std::find_if(
      impl_->tracks.begin(), impl_->tracks.end(),
      [&id](const auto& entry) { return entry.track->id() == id; });
  if (found == impl_->tracks.end()) {
    return false;
  }
  impl_->tracks.erase(found);
  impl_->Notify(TextTrackListEventType::kRemoveTrack);
  NotifyChange();
  return true;
}
void TextTrackList::NotifyChange() {
  impl_->Notify(TextTrackListEventType::kChange);
}
Subscription TextTrackList::AddChangeListener(std::function<void()> listener) {
  auto entry = std::make_shared<Listener>();
  entry->list_callback =
      [listener = std::move(listener)](TextTrackListEventType event) {
        if (event == TextTrackListEventType::kChange) {
          listener();
        }
      };
  impl_->listeners.push_back(entry);
  return Subscription([this, entry] {
    entry->active = false;
    std::erase(impl_->listeners, entry);
  });
}

Subscription TextTrackList::AddEventListener(
    std::function<void(TextTrackListEventType)> listener) {
  auto entry = std::make_shared<Listener>();
  entry->list_callback = std::move(listener);
  impl_->listeners.push_back(entry);
  return Subscription([this, entry] {
    entry->active = false;
    std::erase(impl_->listeners, entry);
  });
}

}
