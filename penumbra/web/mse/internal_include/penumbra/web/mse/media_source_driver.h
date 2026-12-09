#ifndef PENUMBRA_WEB_MSE_MEDIA_SOURCE_DRIVER_H_
#define PENUMBRA_WEB_MSE_MEDIA_SOURCE_DRIVER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"

namespace penumbra::web {

enum class ElementReadyState : uint8_t {
  kHaveNothing,
  kHaveMetadata,
  kHaveCurrentData,
  kHaveFutureData,
  kHaveEnoughData,
};

struct BufferedRange {
  MediaTime start;
  MediaTime end;

  friend constexpr bool operator==(const BufferedRange&,
                                   const BufferedRange&) = default;
};

struct SourceBufferSpec {
  uint32_t track_id = 0;
  std::string mime_type;
};

struct OpenRequest {
  SeekTicket epoch = 0;
  std::vector<SourceBufferSpec> buffers;
  TimeDelta timestamp_offset;
};

struct ElementSnapshot {
  SeekTicket epoch = 0;
  absl::Duration observed_at;
  MediaTime current_time;
  ElementReadyState ready_state = ElementReadyState::kHaveNothing;
  bool advancing = false;
  bool seeking = false;
  bool ended = false;
  uint64_t total_video_frames = 0;
  uint64_t dropped_video_frames = 0;
  uint64_t corrupted_video_frames = 0;
  int32_t display_width = 0;
  int32_t display_height = 0;
  int32_t video_height = 0;
};

enum class OperationOutcome : uint8_t {
  kDone,
  kQuotaExceeded,
  kFailed,
  kAborted,
};

struct OperationResult {
  uint64_t operation = 0;
  uint32_t track_id = 0;
  OperationOutcome outcome = OperationOutcome::kDone;
  std::vector<BufferedRange> buffered;
};

enum class ElementErrorKind : uint8_t {
  kDecode,
  kNotSupported,
  kPlaybackNotAllowed,
  kSourceClosed,
};

struct ElementError {
  ElementErrorKind kind = ElementErrorKind::kDecode;
  std::string message;
};

class MediaSourceClient {
 public:
  virtual ~MediaSourceClient() = default;
  virtual void OnOperation(OperationResult result) = 0;
  virtual void OnElement(const ElementSnapshot& snapshot) = 0;
  virtual void OnBufferedChanged(uint32_t track_id,
                                 std::vector<BufferedRange> buffered,
                                 MediaTime trimmed_end) = 0;
  virtual void OnStreamingChanged(bool streaming) = 0;
  virtual void OnElementError(ElementError error) = 0;
};

class MediaSourceDriver {
 public:
  virtual ~MediaSourceDriver() = default;
  [[nodiscard]] virtual bool IsTypeSupported(
      std::string_view mime_type) const = 0;
  [[nodiscard]] virtual bool SupportsChangeType() const = 0;
  virtual void Open(OpenRequest request, MediaSourceClient* client) = 0;
  virtual void SetTimeline(const Timeline& timeline) = 0;
  virtual void Append(uint64_t operation, uint32_t track_id,
                      SharedBytes bytes) = 0;
  virtual void Remove(uint64_t operation, uint32_t track_id, MediaTime start,
                      MediaTime end) = 0;
  virtual void ChangeType(uint32_t track_id, std::string mime_type) = 0;
  virtual void Reset(SeekTicket epoch, std::optional<MediaTime> position) = 0;
  virtual void SetCurrentTime(MediaTime position) = 0;
  virtual void SetPlaybackRate(double rate) = 0;
  virtual void SetPreservesPitch(bool preserves_pitch) = 0;
  virtual void SetVolume(double volume) = 0;
  virtual void EndOfStream() = 0;
  virtual void Close() = 0;
};

}

#endif
