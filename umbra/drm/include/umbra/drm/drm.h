#ifndef UMBRA_DRM_DRM_H_
#define UMBRA_DRM_DRM_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/base/error_detail.h"

namespace umbra::drm {

enum class InitDataType : uint8_t { kCenc, kKeyIds, kSkd };

enum class SessionType : uint8_t { kTemporary };

enum class MessageType : uint8_t {
  kLicenseRequest,
  kLicenseRenewal,
  kIndividualizationRequest,
};

enum class KeyStatus : uint8_t {
  kUsable,
  kExpired,
  kReleased,
  kOutputRestricted,
  kOutputDownscaled,
  kStatusPending,
  kInternalError,
};

enum class SessionState : uint8_t { kCreated, kClosed };

struct KeySystemConfiguration {
  std::vector<InitDataType> init_data_types;
  std::vector<SessionType> session_types;
  std::vector<std::string> content_types;
};

struct BackendCapabilities {
  std::vector<InitDataType> init_data_types;
  std::vector<SessionType> session_types;
  std::vector<std::string> content_types;
};

struct MessageEvent {
  MessageType type = MessageType::kLicenseRequest;
  std::vector<uint8_t> message;
};

struct KeyInformation {
  std::vector<uint8_t> key_id;
  KeyStatus status = KeyStatus::kStatusPending;
};

struct OperationResult {
  enum class Code : uint8_t { kFailure, kSuccess };

  Code code = Code::kFailure;
  std::optional<base::ErrorDetail> error;

  [[nodiscard]] bool Succeeded() const;
  static OperationResult Success();
  static OperationResult Failure(base::ErrorDetail error);
};

struct BackendSessionResult {
  std::string session_id;
  std::optional<base::ErrorDetail> error;

  [[nodiscard]] bool Succeeded() const;
  static BackendSessionResult Success(std::string session_id);
  static BackendSessionResult Failure(base::ErrorDetail error);
};

using CompletionCallback = std::function<void(OperationResult)>;
using MessageCallback = std::function<void(MessageEvent)>;
using KeyStatusesCallback = std::function<void(std::vector<KeyInformation>)>;

class Backend {
 public:
  virtual ~Backend();

  [[nodiscard]] virtual std::string GetKeySystem() const = 0;
  [[nodiscard]] virtual BackendCapabilities GetCapabilities() const = 0;
  [[nodiscard]] virtual BackendSessionResult CreateSession(
      SessionType type) = 0;
  virtual void GenerateRequest(std::string_view session_id,
                               InitDataType init_data_type,
                               std::vector<uint8_t> init_data,
                               MessageCallback message,
                               KeyStatusesCallback key_statuses,
                               CompletionCallback done) = 0;
  virtual void Update(std::string_view session_id,
                      std::vector<uint8_t> response,
                      KeyStatusesCallback key_statuses,
                      CompletionCallback done) = 0;
  virtual void Close(std::string_view session_id, CompletionCallback done) = 0;
  virtual void DestroySession(std::string_view session_id) = 0;
};

class MediaKeys;
class MediaKeySession;
struct AccessResult;
struct SessionCreateResult;

class KeySystemAccess {
 public:
  [[nodiscard]] static AccessResult Request(std::string key_system,
                                            KeySystemConfiguration requested,
                                            std::shared_ptr<Backend> backend);
  [[nodiscard]] const std::string& GetKeySystem() const;
  [[nodiscard]] const KeySystemConfiguration& GetConfiguration() const;
  [[nodiscard]] MediaKeys CreateMediaKeys() const;

 private:
  KeySystemAccess(std::string key_system, KeySystemConfiguration configuration,
                  std::shared_ptr<Backend> backend);

  std::string key_system_;
  KeySystemConfiguration configuration_;
  std::shared_ptr<Backend> backend_;
};

struct AccessResult {
  std::optional<KeySystemAccess> access;
  std::optional<base::ErrorDetail> error;

  [[nodiscard]] bool Succeeded() const;
};

class MediaKeys {
 public:
  [[nodiscard]] SessionCreateResult CreateSession(SessionType type) const;

 private:
  friend class KeySystemAccess;
  MediaKeys(KeySystemConfiguration configuration,
            std::shared_ptr<Backend> backend);

  KeySystemConfiguration configuration_;
  std::shared_ptr<Backend> backend_;
};

class MediaKeySession {
 public:
  using MessageHandler = std::function<void(const MessageEvent&)>;
  using KeyStatusesHandler =
      std::function<void(const std::vector<KeyInformation>&)>;

  MediaKeySession(const MediaKeySession&) = default;
  MediaKeySession& operator=(const MediaKeySession&) = default;
  MediaKeySession(MediaKeySession&&) noexcept = default;
  MediaKeySession& operator=(MediaKeySession&&) noexcept = default;
  ~MediaKeySession();

  [[nodiscard]] const std::string& GetSessionId() const;
  [[nodiscard]] SessionType GetSessionType() const;
  [[nodiscard]] SessionState GetState() const;
  [[nodiscard]] std::vector<KeyInformation> GetKeyStatuses() const;
  void SetMessageHandler(MessageHandler handler);
  void SetKeyStatusesHandler(KeyStatusesHandler handler);
  void GenerateRequest(InitDataType init_data_type,
                       std::vector<uint8_t> init_data, CompletionCallback done);
  void Update(std::vector<uint8_t> response, CompletionCallback done);
  void Close(CompletionCallback done);

 private:
  struct State;
  friend class MediaKeys;
  explicit MediaKeySession(std::shared_ptr<State> state);
  std::shared_ptr<State> state_;
};

struct SessionCreateResult {
  std::optional<MediaKeySession> session;
  std::optional<base::ErrorDetail> error;

  [[nodiscard]] bool Succeeded() const;
};

}

#endif
