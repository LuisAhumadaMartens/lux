#include "umbra/drm/drm.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"

namespace umbra::drm {
namespace {

base::ErrorDetail DrmError(base::ErrorCode code, std::string reason) {
  return {code,  base::ErrorCategory::kDrm,       base::ErrorSeverity::kFatal,
          false, {{"reason", std::move(reason)}}, nullptr};
}

base::ErrorDetail WrapBackendError(base::ErrorDetail error) {
  if (error.category == base::ErrorCategory::kDrm) {
    return error;
  }
  auto cause = std::make_shared<const base::ErrorDetail>(std::move(error));
  return {base::ErrorCode::kDrmBackendOperationFailed,
          base::ErrorCategory::kDrm,
          cause->severity,
          cause->retryable,
          cause->context,
          std::move(cause)};
}

OperationResult Normalize(OperationResult result) {
  if (!result.Succeeded()) {
    result.code = OperationResult::Code::kFailure;
    if (!result.error.has_value()) {
      result.error = DrmError(base::ErrorCode::kDrmBackendFailure,
                              "backend operation failed without detail");
    } else {
      result.error = WrapBackendError(std::move(*result.error));
    }
  }
  return result;
}

bool Contains(const std::vector<InitDataType>& values, InitDataType value) {
  return std::ranges::find(values, value) != values.end();
}

bool Contains(const std::vector<SessionType>& values, SessionType value) {
  return std::ranges::find(values, value) != values.end();
}

bool Contains(const std::vector<std::string>& values, std::string_view value) {
  return std::ranges::find(values, value) != values.end();
}

void Complete(CompletionCallback& done, OperationResult result) {
  if (done) {
    done(std::move(result));
  }
}

template <typename State>
struct CompletionDelivery {
  CompletionDelivery(std::shared_ptr<State> session_state,
                     CompletionCallback callback)
      : state(std::move(session_state)), done(std::move(callback)) {}

  bool Take(std::shared_ptr<State>& session_state,
            CompletionCallback& callback) {
    std::scoped_lock const lock(mutex);
    if (delivered) {
      return false;
    }
    delivered = true;
    session_state = std::move(state);
    callback = std::move(done);
    return true;
  }

  std::mutex mutex;
  std::shared_ptr<State> state;
  CompletionCallback done;
  bool delivered = false;
};

}

bool OperationResult::Succeeded() const {
  return code == Code::kSuccess && !error.has_value();
}

OperationResult OperationResult::Success() {
  return {.code = Code::kSuccess, .error = std::nullopt};
}

OperationResult OperationResult::Failure(base::ErrorDetail error) {
  return {.code = Code::kFailure, .error = std::move(error)};
}

bool BackendSessionResult::Succeeded() const {
  return !session_id.empty() && !error.has_value();
}

BackendSessionResult BackendSessionResult::Success(std::string session_id) {
  return {.session_id = std::move(session_id), .error = std::nullopt};
}

BackendSessionResult BackendSessionResult::Failure(base::ErrorDetail error) {
  return {.session_id = {}, .error = std::move(error)};
}

Backend::~Backend() = default;

KeySystemAccess::KeySystemAccess(std::string key_system,
                                 KeySystemConfiguration configuration,
                                 std::shared_ptr<Backend> backend)
    : key_system_(std::move(key_system)),
      configuration_(std::move(configuration)),
      backend_(std::move(backend)) {}

AccessResult KeySystemAccess::Request(std::string key_system,
                                      KeySystemConfiguration requested,
                                      std::shared_ptr<Backend> backend) {
  if (key_system.empty() || !backend) {
    return {.access = std::nullopt,
            .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                              "key system and backend are required")};
  }
  if (backend->GetKeySystem() != key_system) {
    return {.access = std::nullopt,
            .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                              "backend key system does not match request")};
  }
  if (requested.init_data_types.empty() || requested.session_types.empty()) {
    return {.access = std::nullopt,
            .error = DrmError(
                base::ErrorCode::kDrmConfigurationUnsupported,
                "at least one init data type and session type are required")};
  }

  const BackendCapabilities supported = backend->GetCapabilities();
  for (const InitDataType type : requested.init_data_types) {
    if (!Contains(supported.init_data_types, type)) {
      return {.access = std::nullopt,
              .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                                "unsupported init data type")};
    }
  }
  for (const SessionType type : requested.session_types) {
    if (!Contains(supported.session_types, type)) {
      return {.access = std::nullopt,
              .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                                "unsupported session type")};
    }
  }
  for (const std::string& content_type : requested.content_types) {
    if (content_type.empty() ||
        !Contains(supported.content_types, content_type)) {
      return {.access = std::nullopt,
              .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                                "unsupported content type")};
    }
  }
  return {.access = KeySystemAccess(std::move(key_system), std::move(requested),
                                    std::move(backend)),
          .error = std::nullopt};
}

const std::string& KeySystemAccess::GetKeySystem() const { return key_system_; }

const KeySystemConfiguration& KeySystemAccess::GetConfiguration() const {
  return configuration_;
}

MediaKeys KeySystemAccess::CreateMediaKeys() const {
  return {configuration_, backend_};
}

bool AccessResult::Succeeded() const {
  return access.has_value() && !error.has_value();
}

MediaKeys::MediaKeys(KeySystemConfiguration configuration,
                     std::shared_ptr<Backend> backend)
    : configuration_(std::move(configuration)), backend_(std::move(backend)) {}

struct MediaKeySession::State {
  State() = default;
  State(const State&) = delete;
  State& operator=(const State&) = delete;
  State(State&&) = delete;
  State& operator=(State&&) = delete;

  struct StatusSink {
    struct PendingStatuses {
      uint64_t close_epoch = 0;
      uint64_t receipt_serial = 0;
      std::vector<KeyInformation> statuses;
    };

    std::mutex mutex;
    bool resolved = false;
    bool active = false;
    bool draining = false;
    std::deque<PendingStatuses> events;
  };

  struct PendingMessages {
    uint64_t close_epoch = 0;
    std::vector<MessageEvent> messages;
  };

  std::shared_ptr<Backend> backend;
  std::string session_id;
  SessionType session_type = SessionType::kTemporary;
  KeySystemConfiguration configuration;
  mutable std::mutex mutex;
  SessionState session_state = SessionState::kCreated;
  bool operation_in_flight = false;
  bool close_in_flight = false;
  bool request_generated = false;
  std::size_t pending_messages = 0;
  uint64_t operation_serial = 0;
  uint64_t generation_serial = 0;
  uint64_t close_epoch = 0;
  uint64_t status_receipt_serial = 0;
  uint64_t published_status_serial = 0;
  std::vector<MessageEvent> messages_before_generation;
  std::vector<KeyInformation> statuses;
  MessageHandler message_handler;
  KeyStatusesHandler statuses_handler;

  ~State() {
    if (session_state == SessionState::kCreated) {
      backend->DestroySession(session_id);
    }
  }

  void ReceiveMessage(uint64_t serial, MessageEvent event) {
    MessageHandler handler;
    {
      const std::scoped_lock lock(mutex);
      if (session_state != SessionState::kCreated || close_in_flight ||
          generation_serial != serial) {
        return;
      }
      if (!request_generated) {
        if (operation_in_flight && operation_serial == serial) {
          messages_before_generation.push_back(std::move(event));
        }
        return;
      }
      handler = message_handler;
      if (handler) {
        ++pending_messages;
      }
    }
    if (handler) {
      handler(event);
    }
  }

  PendingMessages FinishGeneration(uint64_t serial, bool success) {
    const std::scoped_lock lock(mutex);
    if (operation_serial != serial) {
      return {};
    }
    operation_in_flight = false;
    if (!success) {
      messages_before_generation.clear();
      return {};
    }
    request_generated = true;
    return {.close_epoch = close_epoch,
            .messages = std::move(messages_before_generation)};
  }

  void DispatchMessages(const PendingMessages& pending) {
    for (const MessageEvent& event : pending.messages) {
      MessageHandler handler;
      {
        const std::scoped_lock lock(mutex);
        if (session_state == SessionState::kCreated && !close_in_flight &&
            pending.close_epoch == close_epoch) {
          handler = message_handler;
          if (handler) {
            ++pending_messages;
          }
        }
      }
      if (handler) {
        handler(event);
      }
    }
  }

  void QueueStatuses(const std::shared_ptr<StatusSink>& sink,
                     std::vector<KeyInformation> reported) {
    bool drain = false;
    {
      std::scoped_lock const lock(mutex, sink->mutex);
      if (session_state != SessionState::kCreated || close_in_flight ||
          (sink->resolved && !sink->active)) {
        return;
      }
      sink->events.push_back({.close_epoch = close_epoch,
                              .receipt_serial = ++status_receipt_serial,
                              .statuses = std::move(reported)});
      if (sink->resolved && sink->active && !sink->draining) {
        sink->draining = true;
        drain = true;
      }
    }
    if (drain) {
      DrainStatuses(sink);
    }
  }

  void ResolveStatuses(const std::shared_ptr<StatusSink>& sink, bool success) {
    bool drain = false;
    {
      std::scoped_lock const lock(sink->mutex);
      if (sink->resolved) {
        return;
      }
      sink->resolved = true;
      sink->active = success;
      if (!success) {
        sink->events.clear();
      } else if (!sink->events.empty() && !sink->draining) {
        sink->draining = true;
        drain = true;
      }
    }
    if (drain) {
      DrainStatuses(sink);
    }
  }

  void DrainStatuses(const std::shared_ptr<StatusSink>& sink) {
    for (;;) {
      std::vector<KeyInformation> reported;
      KeyStatusesHandler handler;
      {
        std::scoped_lock const lock(mutex, sink->mutex);
        if (!sink->active || sink->events.empty()) {
          sink->draining = false;
          return;
        }
        const uint64_t event_epoch = sink->events.front().close_epoch;
        const uint64_t receipt_serial = sink->events.front().receipt_serial;
        reported = std::move(sink->events.front().statuses);
        sink->events.pop_front();

        if (session_state != SessionState::kCreated || close_in_flight ||
            event_epoch != close_epoch ||
            receipt_serial < published_status_serial) {
          continue;
        }
        published_status_serial = receipt_serial;
        statuses = reported;
        handler = statuses_handler;
      }
      if (handler) {
        handler(reported);
      }
    }
  }
};

SessionCreateResult MediaKeys::CreateSession(SessionType type) const {
  if (!Contains(configuration_.session_types, type)) {
    return {.session = std::nullopt,
            .error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                              "session type was not negotiated")};
  }
  BackendSessionResult created = backend_->CreateSession(type);
  if (!created.Succeeded()) {
    return {.session = std::nullopt,
            .error = created.error.has_value()
                         ? std::optional<base::ErrorDetail>(
                               WrapBackendError(std::move(*created.error)))
                         : std::optional<base::ErrorDetail>(
                               DrmError(base::ErrorCode::kDrmBackendFailure,
                                        "backend failed to create a session"))};
  }
  auto state = std::make_shared<MediaKeySession::State>();
  state->backend = backend_;
  state->session_id = std::move(created.session_id);
  state->session_type = type;
  state->configuration = configuration_;
  return {.session = MediaKeySession(std::move(state)), .error = std::nullopt};
}

bool SessionCreateResult::Succeeded() const {
  return session.has_value() && !error.has_value();
}

MediaKeySession::MediaKeySession(std::shared_ptr<State> state)
    : state_(std::move(state)) {}

MediaKeySession::~MediaKeySession() = default;

const std::string& MediaKeySession::GetSessionId() const {
  return state_->session_id;
}

SessionType MediaKeySession::GetSessionType() const {
  return state_->session_type;
}

SessionState MediaKeySession::GetState() const {
  std::scoped_lock const lock(state_->mutex);
  return state_->session_state;
}

std::vector<KeyInformation> MediaKeySession::GetKeyStatuses() const {
  std::scoped_lock const lock(state_->mutex);
  return state_->statuses;
}

void MediaKeySession::SetMessageHandler(MessageHandler handler) {
  std::shared_ptr<State> const state = state_;
  {
    std::scoped_lock const lock(state->mutex);
    state->message_handler.swap(handler);
  }
  handler = {};
}

void MediaKeySession::SetKeyStatusesHandler(KeyStatusesHandler handler) {
  std::shared_ptr<State> const state = state_;
  {
    std::scoped_lock const lock(state->mutex);
    state->statuses_handler.swap(handler);
  }
  handler = {};
}

void MediaKeySession::GenerateRequest(InitDataType init_data_type,
                                      std::vector<uint8_t> init_data,
                                      CompletionCallback done) {
  std::shared_ptr<State> const state = state_;
  uint64_t operation_serial = 0;
  std::optional<base::ErrorDetail> validation_error;
  {
    std::scoped_lock const lock(state->mutex);
    if (state->session_state != SessionState::kCreated ||
        state->operation_in_flight || state->request_generated) {
      validation_error = DrmError(base::ErrorCode::kDrmSessionInvalidState,
                                  "generate request is invalid in this state");
    } else if (!Contains(state->configuration.init_data_types,
                         init_data_type) ||
               init_data.empty()) {
      validation_error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                                  "init data type or data is unsupported");
    } else {
      state->operation_in_flight = true;
      operation_serial = ++state->operation_serial;
      state->generation_serial = operation_serial;
      state->messages_before_generation.clear();
    }
  }
  if (validation_error.has_value()) {
    Complete(done, OperationResult::Failure(std::move(*validation_error)));
    return;
  }

  const std::weak_ptr<State> weak_state = state;
  const auto status_sink = std::make_shared<State::StatusSink>();
  auto delivery =
      std::make_shared<CompletionDelivery<State>>(state, std::move(done));
  state->backend->GenerateRequest(
      state->session_id, init_data_type, std::move(init_data),
      [weak_state, operation_serial](MessageEvent event) {
        const std::shared_ptr<State> current = weak_state.lock();
        if (!current) {
          return;
        }
        current->ReceiveMessage(operation_serial, std::move(event));
      },
      [weak_state, status_sink](std::vector<KeyInformation> statuses) {
        const std::shared_ptr<State> current = weak_state.lock();
        if (!current) {
          return;
        }
        current->QueueStatuses(status_sink, std::move(statuses));
      },
      [delivery, operation_serial,
       status_sink](OperationResult result) mutable {
        std::shared_ptr<State> current_state;
        CompletionCallback completion;
        if (!delivery->Take(current_state, completion)) {
          return;
        }
        result = Normalize(std::move(result));
        const State::PendingMessages messages = current_state->FinishGeneration(
            operation_serial, result.Succeeded());
        current_state->ResolveStatuses(status_sink, result.Succeeded());
        Complete(completion, std::move(result));
        current_state->DispatchMessages(messages);
      });
}

void MediaKeySession::Update(std::vector<uint8_t> response,
                             CompletionCallback done) {
  std::shared_ptr<State> const state = state_;
  uint64_t operation_serial = 0;
  std::optional<base::ErrorDetail> validation_error;
  {
    std::scoped_lock const lock(state->mutex);
    if (state->session_state != SessionState::kCreated ||
        state->operation_in_flight || !state->request_generated ||
        state->pending_messages == 0) {
      validation_error = DrmError(base::ErrorCode::kDrmSessionInvalidState,
                                  "update is invalid in this state");
    } else if (response.empty()) {
      validation_error = DrmError(base::ErrorCode::kDrmConfigurationUnsupported,
                                  "licence response must not be empty");
    } else {
      state->operation_in_flight = true;
      operation_serial = ++state->operation_serial;
    }
  }
  if (validation_error.has_value()) {
    Complete(done, OperationResult::Failure(std::move(*validation_error)));
    return;
  }

  const auto status_sink = std::make_shared<State::StatusSink>();
  auto delivery =
      std::make_shared<CompletionDelivery<State>>(state, std::move(done));
  state->backend->Update(
      state->session_id, std::move(response),
      [weak_state = std::weak_ptr<State>(state),
       status_sink](std::vector<KeyInformation> statuses) {
        const std::shared_ptr<State> current = weak_state.lock();
        if (!current) {
          return;
        }
        current->QueueStatuses(status_sink, std::move(statuses));
      },
      [delivery, operation_serial,
       status_sink](OperationResult result) mutable {
        std::shared_ptr<State> current_state;
        CompletionCallback completion;
        if (!delivery->Take(current_state, completion)) {
          return;
        }
        result = Normalize(std::move(result));
        {
          std::scoped_lock const lock(current_state->mutex);
          if (current_state->operation_serial == operation_serial) {
            current_state->operation_in_flight = false;
            if (result.Succeeded() && current_state->pending_messages > 0) {
              --current_state->pending_messages;
            }
          }
        }
        current_state->ResolveStatuses(status_sink, result.Succeeded());
        Complete(completion, std::move(result));
      });
}

void MediaKeySession::Close(CompletionCallback done) {
  std::shared_ptr<State> const state = state_;
  uint64_t operation_serial = 0;
  bool valid = false;
  {
    std::scoped_lock const lock(state->mutex);
    valid = state->session_state == SessionState::kCreated &&
            !state->operation_in_flight;
    if (valid) {
      state->operation_in_flight = true;
      state->close_in_flight = true;
      ++state->close_epoch;
      operation_serial = ++state->operation_serial;
    }
  }
  if (!valid) {
    Complete(done, OperationResult::Failure(
                       DrmError(base::ErrorCode::kDrmSessionInvalidState,
                                "close is invalid in this state")));
    return;
  }
  auto delivery =
      std::make_shared<CompletionDelivery<State>>(state, std::move(done));
  state->backend->Close(state->session_id, [delivery, operation_serial](
                                               OperationResult result) mutable {
    std::shared_ptr<State> current_state;
    CompletionCallback completion;
    if (!delivery->Take(current_state, completion)) {
      return;
    }
    result = Normalize(std::move(result));
    {
      std::scoped_lock const lock(current_state->mutex);
      if (current_state->operation_serial == operation_serial) {
        current_state->operation_in_flight = false;
        current_state->close_in_flight = false;
        if (result.Succeeded()) {
          current_state->session_state = SessionState::kClosed;
        }
      }
    }
    Complete(completion, std::move(result));
  });
}

}
