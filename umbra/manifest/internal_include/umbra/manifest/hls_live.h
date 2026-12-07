#ifndef UMBRA_MANIFEST_HLS_LIVE_H_
#define UMBRA_MANIFEST_HLS_LIVE_H_

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/tick_clock.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"

namespace umbra::manifest {

struct HlsMediaPlaylistTarget {
  TrackId track;
  std::string uri;
  bool video = false;

  friend bool operator==(const HlsMediaPlaylistTarget&,
                         const HlsMediaPlaylistTarget&) = default;
};

struct HlsMediaPlaylistRefreshUpdate {
  std::shared_ptr<const Presentation> presentation;
  std::vector<HlsMediaPlaylistTarget> targets;
  std::vector<HlsMediaPlaylistTarget> stale_targets;
  bool initial = false;
  absl::Status status;
  int http_status = 0;
  std::string playlist_uri;
  std::vector<penumbra::HttpHeader> response_headers;
};

struct HlsRefreshCmcd {
  bool query = false;
  std::string session_id;
  std::string content_id;
};

struct HlsMediaPlaylistRefresherConfig {
  std::shared_ptr<const Presentation> presentation;
  std::vector<HlsMediaPlaylistTarget> targets;
  std::shared_ptr<penumbra::HttpTransport> transport;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::size_t max_playlist_bytes = std::size_t{16} * 1024 * 1024;
  bool strict = false;
  bool stale_playlist_failover = true;
  bool include_credentials = false;
  std::optional<HlsRefreshCmcd> cmcd;
  const base::TickClock* clock = nullptr;
  std::function<void(HlsMediaPlaylistRefreshUpdate)> on_update;
};

class HlsMediaPlaylistRefresher {
 public:
  static absl::StatusOr<std::unique_ptr<HlsMediaPlaylistRefresher>> Create(
      HlsMediaPlaylistRefresherConfig config);
  ~HlsMediaPlaylistRefresher();
  HlsMediaPlaylistRefresher(const HlsMediaPlaylistRefresher&) = delete;
  HlsMediaPlaylistRefresher& operator=(const HlsMediaPlaylistRefresher&) =
      delete;

  void Start();
  void UpdateSelection(std::shared_ptr<const Presentation> presentation,
                       std::vector<HlsMediaPlaylistTarget> targets);
  void DeferRetry(const std::string& playlist_uri, absl::Duration delay);
  void Stop();

 private:
  class Impl;
  explicit HlsMediaPlaylistRefresher(std::shared_ptr<Impl> impl);
  std::shared_ptr<Impl> impl_;
};

}

#endif
