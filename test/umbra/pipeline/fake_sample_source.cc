#include "fake_sample_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/tracks.h"

namespace umbra::pipeline::test {

void SourceControl::CompleteOpen() {
  for (const auto& stream : description.streams) {
    cursor_ms[stream.info.track_id] = 0;
  }
  sink->OnOpened(description);
}

void SourceControl::FailOpen(base::ErrorDetail detail) const {
  sink->OnOpenFailed(std::move(detail));
}

void SourceControl::Release() {
  held = false;
  const std::vector<Request> pending = std::move(queued);
  queued.clear();
  for (const Request& request : pending) {
    Deliver(request);
  }
}

std::shared_ptr<const penumbra::StreamInfo> SourceControl::Stated(
    uint32_t track_id) {
  std::shared_ptr<const penumbra::StreamInfo>& stated = stated_[track_id];
  const auto stream = std::ranges::find_if(
      description.streams, [track_id](const penumbra::StreamConfig& config) {
        return config.info.track_id == track_id;
      });
  if ((std::exchange(announce[track_id], false) || stated == nullptr) &&
      stream != description.streams.end()) {
    stated = std::make_shared<const penumbra::StreamInfo>(stream->info);
  }
  if (const auto pending = pending_configuration.find(track_id);
      pending != pending_configuration.end()) {
    stated = std::move(pending->second);
    pending_configuration.erase(pending);
  }
  return stated;
}

void SourceControl::Deliver(const Request& request) {
  const int64_t total_ms = description.duration.InMicroseconds() / 1000;
  int64_t& cursor = cursor_ms[request.track_id];
  if (cursor >= total_ms) {
    sink->OnEndOfStream(request.ticket, request.track_id);
    return;
  }
  const auto stream = std::ranges::find_if(
      description.streams, [&request](const penumbra::StreamConfig& config) {
        return config.info.track_id == request.track_id;
      });
  const bool sparse_access_points =
      mark_access_points && keyframe_interval_ms > 0 &&
      stream != description.streams.end() &&
      stream->info.type() == penumbra::StreamType::kVideo;
  std::vector<penumbra::EncodedSample> samples;
  while (samples.size() < request.max_samples && cursor < total_ms) {
    penumbra::EncodedSample sample;
    sample.track_id = request.track_id;
    sample.data = penumbra::SharedBytes::Adopt({1, 2, 3, 4});
    sample.pts = {.value = cursor,
                  .time_base = penumbra::Rational::Of(1, 1000)};
    sample.duration = {.value = sample_ms,
                       .time_base = penumbra::Rational::Of(1, 1000)};
    sample.key_frame =
        !sparse_access_points || cursor % keyframe_interval_ms == 0;
    std::shared_ptr<const penumbra::StreamInfo> stated =
        Stated(request.track_id);
    if (!omit_configuration) {
      sample.config_change = std::move(stated);
    }
    samples.push_back(std::move(sample));
    cursor += sample_ms;
  }
  const bool partial = samples.size() < request.max_samples;
  sink->OnSamples(request.ticket, request.track_id, std::move(samples));
  if (cursor >= total_ms && partial) {
    sink->OnEndOfStream(request.ticket, request.track_id);
  }
}

void FakeSampleSource::Open(std::shared_ptr<SampleSink> sink) {
  control_->sink = std::move(sink);
  control_->opened = true;
}

void FakeSampleSource::RequestSamples(penumbra::SeekTicket ticket,
                                      uint32_t track_id, size_t max_samples) {
  const SourceControl::Request request{
      .ticket = ticket, .track_id = track_id, .max_samples = max_samples};
  control_->requests.push_back(request);
  if (control_->held) {
    control_->queued.push_back(request);
    return;
  }
  control_->Deliver(request);
}

SeekPoint FakeSampleSource::ResolveSeek(penumbra::MediaTime position,
                                        SeekMode mode,
                                        FastSeekSnap snap) const {
  const int64_t target_ms = position.InMicroseconds() / 1000;
  const int64_t gop_ms = std::max<int64_t>(control_->keyframe_interval_ms, 1);
  const int64_t previous_ms = control_->keyframe_interval_ms == 0
                                  ? target_ms
                                  : (target_ms / gop_ms) * gop_ms;
  int64_t presentation_ms = target_ms;
  if (mode == SeekMode::kFast) {
    presentation_ms = previous_ms;
    if (snap == FastSeekSnap::kNearest &&
        target_ms - previous_ms > gop_ms / 2) {
      presentation_ms += gop_ms;
    }
  }
  if (control_->keyframe_interval_ms > 0 &&
      control_->description.duration.is_finite()) {
    presentation_ms =
        std::min(presentation_ms,
                 control_->description.duration.InMicroseconds() / 1000);
  }
  return {.presentation_time =
              penumbra::MediaTime::FromMilliseconds(presentation_ms),
          .decode_time = penumbra::MediaTime::FromMilliseconds(
              mode == SeekMode::kFast ? presentation_ms : previous_ms)};
}

bool FakeSampleSource::ScansForAccessPoints() const {
  return control_->scans_for_access_points;
}

bool FakeSampleSource::ResolveSeekByScanning(
    penumbra::MediaTime position, FastSeekSnap snap,
    std::function<void(SeekPoint)> resolved) {
  static_cast<void>(snap);
  if (control_->decline_scan || !control_->scans_for_access_points) {
    return false;
  }
  control_->scans.push_back(position);
  if (control_->inline_scan_result.has_value()) {
    resolved(*control_->inline_scan_result);
  } else {
    control_->scan_resolved = std::move(resolved);
  }
  return true;
}

void FakeSampleSource::Seek(penumbra::SeekTicket ticket,
                            penumbra::MediaTime decode_position) {
  control_->seek_ticket = ticket;
  control_->seeks.push_back(decode_position);
  for (auto& [track, cursor] : control_->cursor_ms) {
    cursor = decode_position.InMicroseconds() / 1000;
  }
}

bool FakeSampleSource::RestartTrack(penumbra::SeekTicket ticket,
                                    uint32_t track_id,
                                    const TrackRestart& window) {
  const auto cursor = control_->cursor_ms.find(track_id);
  if (!control_->restartable || cursor == control_->cursor_ms.end() ||
      !window.earliest.is_finite() || !window.latest.is_finite() ||
      window.latest < window.earliest) {
    return false;
  }
  const auto stream =
      std::ranges::find_if(control_->description.streams,
                           [track_id](const penumbra::StreamConfig& config) {
                             return config.info.track_id == track_id;
                           });
  const bool every_sample_is_an_access_point =
      !control_->mark_access_points || control_->keyframe_interval_ms <= 0 ||
      stream == control_->description.streams.end() ||
      stream->info.type() != penumbra::StreamType::kVideo;
  const int64_t step_ms = every_sample_is_an_access_point
                              ? control_->sample_ms
                              : control_->keyframe_interval_ms;
  const int64_t earliest_ms = window.earliest.InMicroseconds() / 1000;
  const int64_t latest_ms = window.latest.InMicroseconds() / 1000;
  const int64_t containing_ms = (earliest_ms / step_ms) * step_ms;
  int64_t start_ms = containing_ms;
  if (!every_sample_is_an_access_point && containing_ms < earliest_ms) {
    start_ms =
        std::min(containing_ms + step_ms, (latest_ms / step_ms) * step_ms);
  }
  cursor->second = start_ms;
  control_->announce[track_id] = true;
  std::erase_if(control_->queued,
                [track_id](const SourceControl::Request& request) {
                  return request.track_id == track_id;
                });
  control_->restarts.push_back(
      {.ticket = ticket,
       .track_id = track_id,
       .window = window,
       .start = penumbra::MediaTime::FromMilliseconds(start_ms)});
  if (control_->restart_error.has_value()) {
    const auto sink = control_->sink;
    sink->OnSourceError(*control_->restart_error);
  }
  return true;
}

bool FakeSampleSource::SelectAudioTrack(std::string_view id) {
  const auto found = std::ranges::find(control_->description.audio_tracks, id,
                                       &umbra::player::AudioTrack::id);
  if (found == control_->description.audio_tracks.end()) {
    return false;
  }
  for (auto& track : control_->description.audio_tracks) {
    track.enabled = track.id == id;
  }
  control_->audio_selections.emplace_back(id);
  return true;
}

bool FakeSampleSource::SelectVideoTrack(std::string_view id) {
  const auto found = std::ranges::find(control_->description.video_tracks, id,
                                       &umbra::player::VideoTrack::id);
  if (found == control_->description.video_tracks.end()) {
    return false;
  }
  for (auto& track : control_->description.video_tracks) {
    track.selected = track.id == id;
  }
  control_->video_selections.emplace_back(id);
  control_->video_selection_manual = true;
  return true;
}

bool FakeSampleSource::ClearVideoTrackSelection() {
  ++control_->video_selection_clears;
  control_->video_selection_manual = false;
  const auto automatic = std::ranges::find_if(
      control_->description.video_tracks,
      [](const umbra::player::VideoTrack& track) {
        return track.kind == umbra::player::VideoTrackKind::kMain;
      });
  for (auto& track : control_->description.video_tracks) {
    track.selected = automatic != control_->description.video_tracks.end() &&
                     track.id == automatic->id;
  }
  return true;
}

VideoReplacement FakeSampleSource::VideoReplacementBelow(int32_t height) {
  control_->replacement_queries.push_back(height);
  return control_->video_selection_manual ? VideoReplacement::kUnavailable
                                          : control_->video_replacement;
}

std::string FakeSampleSource::SelectedAudioTrackId() const {
  const auto selected = std::ranges::find_if(
      control_->description.audio_tracks,
      [](const umbra::player::AudioTrack& track) { return track.enabled; });
  return selected == control_->description.audio_tracks.end() ? std::string{}
                                                              : selected->id;
}

std::string FakeSampleSource::SelectedVideoTrackId() const {
  const auto selected = std::ranges::find_if(
      control_->description.video_tracks,
      [](const umbra::player::VideoTrack& track) { return track.selected; });
  return selected == control_->description.video_tracks.end() ? std::string{}
                                                              : selected->id;
}

std::optional<absl::Time> FakeSampleSource::DateAt(
    penumbra::MediaTime position) const {
  if (!control_->timeline_start.has_value()) {
    return std::nullopt;
  }
  return *control_->timeline_start +
         absl::Microseconds(position.InMicroseconds());
}

std::optional<absl::Time> FakeSampleSource::TimelineStartDate() const {
  return control_->timeline_start;
}

void FakeSampleSource::SetEvidenceRecorder(
    const std::shared_ptr<penumbra::EvidenceRecorder>& recorder) {
  control_->evidence = recorder;
}

void FakeSampleSource::Close() { control_->closed = true; }

}
