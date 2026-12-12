#include <chrono>
#include <functional>
#include <memory>
#include <source_location>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/default_port.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/url_redactor.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/source_router.h"
#include "umbra/source/scheme_registry.h"
#include "umbra/source/source_resolver.h"

namespace umbra::player {
namespace {

#if !defined(LUX_DEFAULT_DESKTOP_PORT) && !defined(LUX_DEFAULT_WEB_PORT)
class UnavailableFactory final : public penumbra::PlayerFactory {
 public:
  [[nodiscard]] absl::StatusOr<penumbra::PortLimits> GetLimits()
      const override {
    return absl::UnimplementedError("no Penumbra port is linked");
  }
  absl::StatusOr<std::unique_ptr<penumbra::Player>> CreatePlayer(
      [[maybe_unused]] penumbra::PlayerConfig config,
      [[maybe_unused]] std::shared_ptr<penumbra::PlayerCallbacks> callbacks)
      override {
    return absl::UnimplementedError("no Penumbra port is linked");
  }
};
#endif

class PostedRunner final : public penumbra::ControlTaskRunner,
                           public base::SequencedTaskRunner {
 public:
  explicit PostedRunner(PlayerOptions options)
      : post_(std::move(options.post_task)),
        on_sequence_(std::move(options.runs_on_sequence)) {}

  absl::Status PostTask(penumbra::ControlTaskRunner::Task task,
                        absl::Duration delay) override {
    auto shared =
        std::make_shared<penumbra::ControlTaskRunner::Task>(std::move(task));
    post_([shared] { std::move (*shared)(); },
          absl::ToChronoMicroseconds(delay));
    return absl::OkStatus();
  }

 protected:
  bool DoPostTask(base::TaskRunner::Task task, absl::Duration delay,
                  [[maybe_unused]] std::source_location posted_from) override {
    auto shared = std::make_shared<base::TaskRunner::Task>(std::move(task));
    post_([shared] { std::move (*shared)(); },
          absl::ToChronoMicroseconds(delay));
    return true;
  }

  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return !on_sequence_ || on_sequence_();
  }

 private:
  std::function<void(std::function<void()>, std::chrono::microseconds)> post_;
  std::function<bool()> on_sequence_;
};

}

std::unique_ptr<Player> Player::Create(PlayerOptions options) {
  if (!options.post_task ||
      (options.ca_bundle_path.has_value() && options.ca_bundle_path->empty())) {
    return nullptr;
  }
#if defined(LUX_DEFAULT_DESKTOP_PORT) || defined(LUX_DEFAULT_WEB_PORT)
  auto created = penumbra::CreateDefaultPort(
      options.headless, options.ca_bundle_path,
      penumbra::DisplayBox{.width = options.headless_display_width,
                           .height = options.headless_display_height});
  if (!created.ok()) {
    return nullptr;
  }
  return internal::PlayerAccess::CreateWithPort(std::move(options),
                                                std::move(*created));
#else
  if (options.ca_bundle_path.has_value()) {
    return nullptr;
  }
  auto control = std::make_shared<PostedRunner>(options);
  internal::PlayerDependencies dependencies;
  dependencies.factory = std::make_shared<UnavailableFactory>();
  return internal::PlayerAccess::Create(std::move(options), std::move(control),
                                        std::move(dependencies));
#endif
}

}

namespace umbra::player::internal {

std::unique_ptr<Player> PlayerAccess::CreateWithPort(
    PlayerOptions options, std::unique_ptr<penumbra::Port> created_port) {
  if (!options.post_task || created_port == nullptr) {
    return nullptr;
  }
  auto control = std::make_shared<PostedRunner>(options);
  auto port = std::shared_ptr<penumbra::Port>(std::move(created_port));
  if (!port->SetControlTaskRunner(control).ok()) {
    return nullptr;
  }
  PlayerDependencies dependencies;
  dependencies.port = port;
  dependencies.factory = std::shared_ptr<penumbra::PlayerFactory>(
      port, static_cast<penumbra::PlayerFactory*>(port.get()));
  dependencies.capabilities = std::shared_ptr<penumbra::CapabilityProvider>(
      port, static_cast<penumbra::CapabilityProvider*>(port.get()));
  auto registry = std::make_shared<source::SchemeRegistry>();
  if (!registry->RegisterFrom(*port).ok()) {
    return nullptr;
  }
  auto http = port->GetHttpTransport();
  if (!http.ok()) {
    return nullptr;
  }
  auto redactor = std::make_shared<base::UrlRedactor>();
  auto source_resolver =
      std::make_shared<source::SourceResolver>(registry, redactor);
  auto text_track_loader = internal::CreateTextTrackUrlLoader(
      source_resolver,
      std::static_pointer_cast<base::SequencedTaskRunner>(control), redactor);
  dependencies.resolve_source = internal::CreateSourceResolver(
      source_resolver,
      std::static_pointer_cast<base::SequencedTaskRunner>(control),
      std::move(*http), redactor, text_track_loader, dependencies.capabilities,
      abr::CreateBandwidthEstimator());
  dependencies.load_text_track = std::move(text_track_loader);
  return PlayerAccess::Create(std::move(options), std::move(control),
                              std::move(dependencies));
}

}
