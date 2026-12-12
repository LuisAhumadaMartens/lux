#ifndef TEST_UMBRA_PIPELINE_FAKE_SAMPLE_SOURCE_H_
#define TEST_UMBRA_PIPELINE_FAKE_SAMPLE_SOURCE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline::test {

struct SourceControl {
  struct Request {
    penumbra::SeekTicket ticket = 0;
    uint32_t track_id = 0;
    size_t max_samples = 0;
  };

  SourceDescription description;
  int64_t sample_ms = 100;
  int64_t keyframe_interval_ms = 0;
  bool opened = false;
  bool closed = false;
  bool held = false;
  penumbra::SeekTicket seek_ticket = 1;
  std::shared_ptr<SampleSink> sink;
  std::vector<Request> queued;
  std::vector<Request> requests;
  std::vector<penumbra::MediaTime> seeks;
  struct Restart {
    penumbra::SeekTicket ticket = 0;
    uint32_t track_id = 0;
    TrackRestart window;
    penumbra::MediaTime start;
  };
  std::vector<Restart> restarts;
  std::optional<base::ErrorDetail> restart_error;
  bool restartable = false;
  bool mark_access_points = false;
  bool omit_configuration = false;
  std::map<uint32_t, bool> announce;
  std::map<uint32_t, std::shared_ptr<const penumbra::StreamInfo>>
      pending_configuration;
  std::vector<std::string> audio_selections;
  std::vector<std::string> video_selections;
  size_t video_selection_clears = 0;
  bool video_selection_manual = false;
  VideoReplacement video_replacement = VideoReplacement::kUnavailable;
  std::vector<int32_t> replacement_queries;
  std::optional<absl::Time> timeline_start;
  std::shared_ptr<penumbra::EvidenceRecorder> evidence;
  std::map<uint32_t, int64_t> cursor_ms;
  bool scans_for_access_points = false;
  bool decline_scan = false;
  std::optional<SeekPoint> inline_scan_result;
  std::vector<penumbra::MediaTime> scans;
  std::function<void(SeekPoint)> scan_resolved;

  void CompleteOpen();
  void FailOpen(base::ErrorDetail detail) const;
  void Hold() { held = true; }
  void Release();
  void Deliver(const Request& request);

 private:
  [[nodiscard]] std::shared_ptr<const penumbra::StreamInfo> Stated(
      uint32_t track_id);

  std::map<uint32_t, std::shared_ptr<const penumbra::StreamInfo>> stated_;
};

class FakeSampleSource final : public SampleSource {
 public:
  explicit FakeSampleSource(std::shared_ptr<SourceControl> control)
      : control_(std::move(control)) {}
  void Open(std::shared_ptr<SampleSink> sink) override;
  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override;
  [[nodiscard]] SeekPoint ResolveSeek(penumbra::MediaTime position,
                                      SeekMode mode,
                                      FastSeekSnap snap) const override;
  [[nodiscard]] bool ScansForAccessPoints() const override;
  [[nodiscard]] bool ResolveSeekByScanning(
      penumbra::MediaTime position, FastSeekSnap snap,
      std::function<void(SeekPoint)> resolved) override;
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime decode_position) override;
  [[nodiscard]] bool SelectAudioTrack(std::string_view id) override;
  [[nodiscard]] bool SelectVideoTrack(std::string_view id) override;
  [[nodiscard]] bool ClearVideoTrackSelection() override;
  [[nodiscard]] bool RestartTrack(penumbra::SeekTicket ticket,
                                  uint32_t track_id,
                                  const TrackRestart& window) override;
  [[nodiscard]] VideoReplacement VideoReplacementBelow(int32_t height) override;
  [[nodiscard]] std::string SelectedAudioTrackId() const override;
  [[nodiscard]] std::string SelectedVideoTrackId() const override;
  [[nodiscard]] std::optional<absl::Time> DateAt(
      penumbra::MediaTime position) const override;
  [[nodiscard]] std::optional<absl::Time> TimelineStartDate() const override;
  void SetEvidenceRecorder(
      const std::shared_ptr<penumbra::EvidenceRecorder>& recorder) override;
  void Close() override;

 private:
  std::shared_ptr<SourceControl> control_;
};

}

#endif
