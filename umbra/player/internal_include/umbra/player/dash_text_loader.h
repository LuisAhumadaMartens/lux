#ifndef UMBRA_PLAYER_DASH_TEXT_LOADER_H_
#define UMBRA_PLAYER_DASH_TEXT_LOADER_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/media_time.h"
#include "umbra/base/task_runner.h"
#include "umbra/manifest/presentation.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"

namespace umbra::player::internal {

struct DashTextSource {
  std::shared_ptr<const manifest::Track> track;
  penumbra::MediaTime period_end = penumbra::MediaTime::Infinite();
};

struct DashTextLoaderConfig {
  std::shared_ptr<TextTrack> track;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  TextTrackUrlLoader load;
  std::size_t max_payload_bytes = 0;
  TextParseOptions parse;
  std::function<void(const std::string&, TextSegmentTiming)> deliver;
};

class DashTextLoader final
    : public std::enable_shared_from_this<DashTextLoader> {
 public:
  explicit DashTextLoader(DashTextLoaderConfig config);
  ~DashTextLoader() = default;
  DashTextLoader(const DashTextLoader&) = delete;
  DashTextLoader& operator=(const DashTextLoader&) = delete;

  void Update(const std::vector<DashTextSource>& sources,
              std::string_view manifest_url, bool live);
  void Stop();

 private:
  struct Request {
    std::int64_t start_us = 0;
    std::string url;
    std::string init_url;
    std::shared_ptr<const std::string> init;
    DashTextTiming timing;
  };

  struct Window {
    std::vector<Request> requests;
    std::set<std::string> init_urls;
    std::optional<std::int64_t> start;
  };

  void Collect(const DashTextSource& source, std::string_view manifest_url,
               Window& window) const;
  void Forget(std::optional<std::int64_t> window_start);
  void WatchTrack();
  void Pump();
  [[nodiscard]] bool StartNext();
  void RequestInit(const std::string& url);
  void OnInit(const std::string& url,
              const absl::StatusOr<std::string>& payload);
  void RequestSegment(const Request& request);
  void OnSegment(const Request& request,
                 const absl::StatusOr<std::string>& payload);
  void Deliver(const Request& request, const std::string& payload) const;
  void DeliverMp4(const Request& request, const std::string& payload) const;
  [[nodiscard]] bool Paused() const;

  DashTextLoaderConfig config_;
  std::deque<Request> pending_;
  std::set<std::int64_t> requested_;
  std::map<std::int64_t, int> failures_;
  std::map<std::string, std::shared_ptr<const std::string>> init_sections_;
  int in_flight_ = 0;
  bool live_ = false;
  bool pumping_ = false;
  bool stopped_ = false;
};

}

#endif
