#ifndef UMBRA_FETCH_SEGMENT_FETCHER_H_
#define UMBRA_FETCH_SEGMENT_FETCHER_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "umbra/base/task_runner.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/presentation.h"

namespace umbra::fetch {

struct StreamSelection {
  std::shared_ptr<const manifest::Track> track;
  std::string base_url;
  bool dynamic = false;
  std::optional<penumbra::MediaTime> period_end;
  std::optional<penumbra::MediaTime> period_start;
  bool period_closed = false;
};

struct StreamSuccessor {
  std::shared_ptr<const manifest::Track> track;
  std::string base_url;
  penumbra::MediaTime start;
};

enum class RestartAlignment : uint8_t {
  kSegmentContainingEarliest,
  kFirstSegmentAtOrAfterEarliest,
};

struct StreamRestart {
  penumbra::MediaTime earliest;
  penumbra::MediaTime latest;
  RestartAlignment alignment = RestartAlignment::kSegmentContainingEarliest;
};

struct FetcherDependencies {
  std::shared_ptr<penumbra::HttpTransport> transport;
  std::shared_ptr<penumbra::CryptoProvider> crypto;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::shared_ptr<SegmentSink> sink;
  std::shared_ptr<LoadPolicy> policy;
  std::shared_ptr<TransferTimingSink> timing;
  std::shared_ptr<IndexResolver> resolver;
};

class SegmentFetcher {
  class Impl;

 public:
  class Hold {
   public:
    Hold(Hold&& other) noexcept;
    Hold& operator=(Hold&& other) noexcept;
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
    ~Hold();

   private:
    friend class SegmentFetcher;
    explicit Hold(std::shared_ptr<Impl> impl);
    void Release();

    std::shared_ptr<Impl> impl_;
  };

  static absl::StatusOr<std::unique_ptr<SegmentFetcher>> Create(
      FetcherDependencies dependencies, const FetchConfig& config);

  ~SegmentFetcher();
  SegmentFetcher(const SegmentFetcher&) = delete;
  SegmentFetcher& operator=(const SegmentFetcher&) = delete;

  absl::Status SelectTrack(StreamKind kind, StreamSelection selection,
                           SwitchMode mode);
  absl::Status UpdateTrack(
      StreamKind kind, std::shared_ptr<const manifest::Track> track,
      bool dynamic, std::optional<std::string> base_url = std::nullopt,
      std::optional<penumbra::MediaTime> period_end = std::nullopt,
      bool period_closed = false);
  void ClearTrack(StreamKind kind);
  void SetSuccessor(StreamKind kind, std::optional<StreamSuccessor> successor);
  uint64_t Seek(penumbra::MediaTime position);
  [[nodiscard]] std::optional<uint64_t> RestartStream(
      StreamKind kind, const StreamRestart& restart);
  void OnBufferChanged();
  void Retry(StreamKind kind);
  [[nodiscard]] Hold HoldScheduling();

  [[nodiscard]] LoaderState State(StreamKind kind) const;
  [[nodiscard]] std::optional<penumbra::TimeDelta> NextSegmentDuration(
      StreamKind kind) const;
  [[nodiscard]] size_t InFlightRequests() const;
  [[nodiscard]] size_t InitCacheSize() const;

 private:
  explicit SegmentFetcher(std::shared_ptr<Impl> impl);

  std::shared_ptr<Impl> impl_;
};

}

#endif
