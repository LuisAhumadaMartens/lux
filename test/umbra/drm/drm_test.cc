#include "umbra/drm/drm.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"

namespace umbra::drm {
namespace {

class FakeBackend final : public Backend {
 public:
  [[nodiscard]] std::string GetKeySystem() const override {
    return "org.example.fake";
  }

  [[nodiscard]] BackendCapabilities GetCapabilities() const override {
    return {.init_data_types = {InitDataType::kCenc, InitDataType::kKeyIds},
            .session_types = {SessionType::kTemporary},
            .content_types = {"video/mp4; codecs=\"avc1.640028\""}};
  }

  BackendSessionResult CreateSession(SessionType type) override {
    created_type = type;
    ++create_calls;
    if (create_error.has_value()) {
      return BackendSessionResult::Failure(*create_error);
    }
    return BackendSessionResult::Success("session-1");
  }

  void GenerateRequest(std::string_view session_id, InitDataType init_data_type,
                       std::vector<uint8_t> init_data, MessageCallback message,
                       KeyStatusesCallback key_statuses,
                       CompletionCallback done) override {
    EXPECT_EQ(session_id, "session-1");
    EXPECT_EQ(init_data_type, InitDataType::kCenc);
    EXPECT_EQ(init_data, (std::vector<uint8_t>{1, 2, 3}));
    ++generate_calls;
    message_ = std::move(message);
    generate_statuses_ = std::move(key_statuses);
    generate_status_callbacks_.push_back(generate_statuses_);
    generate_done_ = std::move(done);
    generate_done_copies_.push_back(generate_done_);
    generate_done_copies_.push_back(generate_done_);
  }

  void Update(std::string_view session_id, std::vector<uint8_t> response,
              KeyStatusesCallback key_statuses,
              CompletionCallback done) override {
    EXPECT_EQ(session_id, "session-1");
    EXPECT_EQ(response, (std::vector<uint8_t>{4, 5}));
    ++update_calls;
    update_statuses_ = std::move(key_statuses);
    update_done_ = std::move(done);
    update_done_copies_.push_back(update_done_);
    update_done_copies_.push_back(update_done_);
  }

  void Close(std::string_view session_id, CompletionCallback done) override {
    EXPECT_EQ(session_id, "session-1");
    ++close_calls;
    close_done_ = std::move(done);
    close_done_copies_.push_back(close_done_);
    close_done_copies_.push_back(close_done_);
  }

  void DestroySession(std::string_view session_id) override {
    EXPECT_EQ(session_id, "session-1");
    ++destroy_calls;
  }

  void EmitMessage() const {
    message_({.type = MessageType::kLicenseRequest, .message = {9, 8}});
  }

  void EmitGenerateStatuses(std::vector<KeyInformation> statuses) const {
    generate_statuses_(std::move(statuses));
  }

  void EmitGenerateStatusesAt(std::size_t index,
                              std::vector<KeyInformation> statuses) {
    generate_status_callbacks_.at(index)(std::move(statuses));
  }

  void FinishGenerate(
      OperationResult result = OperationResult::Success()) const {
    generate_done_(std::move(result));
  }

  void ReplayGenerateCompletionCopies() {
    for (CompletionCallback const& done : generate_done_copies_) {
      done(OperationResult::Success());
    }
  }

  void EmitUpdateStatuses(std::vector<KeyInformation> statuses) const {
    update_statuses_(std::move(statuses));
  }

  void FinishUpdate(OperationResult result = OperationResult::Success()) const {
    update_done_(std::move(result));
  }

  void ReplayUpdateCompletionCopies() {
    for (CompletionCallback const& done : update_done_copies_) {
      done(OperationResult::Success());
    }
  }

  void FinishClose(OperationResult result = OperationResult::Success()) const {
    close_done_(std::move(result));
  }

  void ReplayCloseCompletionCopies() {
    for (CompletionCallback const& done : close_done_copies_) {
      done(OperationResult::Success());
    }
  }

  int create_calls = 0;
  int generate_calls = 0;
  int update_calls = 0;
  int close_calls = 0;
  int destroy_calls = 0;
  SessionType created_type = SessionType::kTemporary;
  std::optional<base::ErrorDetail> create_error;
  MessageCallback message_;
  KeyStatusesCallback generate_statuses_;
  std::vector<KeyStatusesCallback> generate_status_callbacks_;
  KeyStatusesCallback update_statuses_;
  CompletionCallback generate_done_;
  std::vector<CompletionCallback> generate_done_copies_;
  CompletionCallback update_done_;
  std::vector<CompletionCallback> update_done_copies_;
  CompletionCallback close_done_;
  std::vector<CompletionCallback> close_done_copies_;
};

KeySystemConfiguration Configuration() {
  return {.init_data_types = {InitDataType::kCenc},
          .session_types = {SessionType::kTemporary},
          .content_types = {"video/mp4; codecs=\"avc1.640028\""}};
}

AccessResult RequestAccess(const std::shared_ptr<FakeBackend>& backend) {
  return KeySystemAccess::Request("org.example.fake", Configuration(), backend);
}

TEST(DrmAccessTest, NegotiatesRequestedCapabilitiesAndRejectsMismatches) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult success = RequestAccess(backend);
  ASSERT_TRUE(success.Succeeded());
  EXPECT_EQ(success.access->GetKeySystem(), "org.example.fake");
  EXPECT_EQ(success.access->GetConfiguration().init_data_types,
            (std::vector<InitDataType>{InitDataType::kCenc}));

  const AccessResult key_system_mismatch =
      KeySystemAccess::Request("org.example.other", Configuration(), backend);
  EXPECT_FALSE(key_system_mismatch.Succeeded());
  ASSERT_TRUE(key_system_mismatch.error.has_value());
  EXPECT_EQ(key_system_mismatch.error->code,
            base::ErrorCode::kDrmConfigurationUnsupported);
  auto unsupported = Configuration();
  unsupported.content_types = {"audio/webm"};
  EXPECT_FALSE(KeySystemAccess::Request("org.example.fake",
                                        std::move(unsupported), backend)
                   .Succeeded());
  auto incomplete = Configuration();
  incomplete.init_data_types.clear();
  EXPECT_FALSE(KeySystemAccess::Request("org.example.fake",
                                        std::move(incomplete), backend)
                   .Succeeded());
}

TEST(DrmAccessTest, BackendSessionCreationErrorIsWrappedAsDrm) {
  const auto backend = std::make_shared<FakeBackend>();
  base::ErrorDetail backend_error;
  backend_error.code = base::ErrorCode::kNetworkTimeout;
  backend_error.category = base::ErrorCategory::kNetwork;
  backend_error.severity = base::ErrorSeverity::kRecoverable;
  backend_error.retryable = true;
  backend_error.context.emplace("platform_error_code", "12");
  backend->create_error = std::move(backend_error);
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());

  const SessionCreateResult result =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  EXPECT_FALSE(result.Succeeded());
  ASSERT_TRUE(result.error.has_value());
  EXPECT_EQ(result.error->code, base::ErrorCode::kDrmBackendOperationFailed);
  EXPECT_EQ(result.error->category, base::ErrorCategory::kDrm);
  EXPECT_TRUE(result.error->retryable);
  EXPECT_EQ(result.error->context.at("platform_error_code"), "12");
  ASSERT_NE(result.error->cause, nullptr);
  EXPECT_EQ(result.error->cause->code, base::ErrorCode::kNetworkTimeout);
  EXPECT_EQ(result.error->cause->category, base::ErrorCategory::kNetwork);
}

TEST(DrmSessionTest, ManualExchangeReportsEventsAndValidatesLifecycle) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;
  EXPECT_EQ(session.GetSessionId(), "session-1");
  EXPECT_EQ(session.GetState(), SessionState::kCreated);

  bool message_seen = false;
  bool statuses_seen = false;
  session.SetMessageHandler([&](const MessageEvent& event) {
    message_seen = event.type == MessageType::kLicenseRequest &&
                   event.message == std::vector<uint8_t>{9, 8};
    EXPECT_EQ(session.GetState(), SessionState::kCreated);
  });
  session.SetKeyStatusesHandler([&](const auto& statuses) {
    const auto current = session.GetKeyStatuses();
    statuses_seen = statuses.size() == 1 && current.size() == 1 &&
                    current[0].key_id == statuses[0].key_id &&
                    current[0].status == statuses[0].status;
  });

  bool rejected_update = false;
  session.Update({4, 5}, [&](const OperationResult& result) {
    rejected_update =
        !result.Succeeded() &&
        result.error->category == base::ErrorCategory::kDrm &&
        result.error->code == base::ErrorCode::kDrmSessionInvalidState;
  });
  EXPECT_TRUE(rejected_update);
  EXPECT_EQ(backend->update_calls, 0);

  bool generated = false;
  session.GenerateRequest(
      InitDataType::kCenc, {1, 2, 3},
      [&](const OperationResult& result) { generated = result.Succeeded(); });
  EXPECT_FALSE(generated);
  EXPECT_EQ(backend->generate_calls, 1);
  backend->EmitMessage();
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kUsable}});
  backend->FinishGenerate();
  EXPECT_TRUE(generated);
  EXPECT_TRUE(message_seen);
  EXPECT_TRUE(statuses_seen);
  ASSERT_EQ(session.GetKeyStatuses().size(), 1U);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);

  bool updated = false;
  session.Update({4, 5}, [&](const OperationResult& result) {
    updated = result.Succeeded();
  });
  EXPECT_FALSE(updated);
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kOutputRestricted}});
  backend->FinishUpdate();
  EXPECT_TRUE(updated);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kOutputRestricted);

  bool closed = false;
  session.Close(
      [&](const OperationResult& result) { closed = result.Succeeded(); });
  EXPECT_EQ(session.GetState(), SessionState::kCreated);
  backend->FinishClose();
  EXPECT_TRUE(closed);
  EXPECT_EQ(session.GetState(), SessionState::kClosed);

  bool second_close_failed = false;
  session.Close([&](const OperationResult& result) {
    second_close_failed = !result.Succeeded();
  });
  EXPECT_TRUE(second_close_failed);
  EXPECT_EQ(backend->close_calls, 1);
}

TEST(DrmSessionTest, FailedOperationsDiscardAndDeactivateTheirStatusCallbacks) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;

  int status_events = 0;
  session.SetKeyStatusesHandler([&](const auto&) { ++status_events; });
  bool generate_failed = false;
  session.GenerateRequest(
      InitDataType::kCenc, {1, 2, 3}, [&](const OperationResult& result) {
        generate_failed =
            !result.Succeeded() && result.error.has_value() &&
            result.error->code == base::ErrorCode::kDrmBackendFailure;
      });
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kUsable}});
  backend->FinishGenerate({});
  EXPECT_TRUE(generate_failed);
  EXPECT_EQ(status_events, 0);
  EXPECT_TRUE(session.GetKeyStatuses().empty());
  backend->EmitGenerateStatusesAt(0, {{{7, 6}, KeyStatus::kUsable}});
  EXPECT_EQ(status_events, 0);
  EXPECT_TRUE(session.GetKeyStatuses().empty());
  EXPECT_EQ(session.GetState(), SessionState::kCreated);

  bool generated = false;
  int messages = 0;
  session.SetMessageHandler([&](const MessageEvent&) { ++messages; });
  session.GenerateRequest(
      InitDataType::kCenc, {1, 2, 3},
      [&](const OperationResult& result) { generated = result.Succeeded(); });
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kUsable}});
  backend->EmitMessage();
  backend->FinishGenerate();
  EXPECT_TRUE(generated);
  ASSERT_EQ(messages, 1);
  EXPECT_EQ(status_events, 1);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);

  bool update_failed = false;
  session.Update({4, 5}, [&](const OperationResult& result) {
    update_failed =
        !result.Succeeded() && result.error.has_value() &&
        result.error->code == base::ErrorCode::kDrmBackendOperationFailed &&
        result.error->category == base::ErrorCategory::kDrm &&
        result.error->cause != nullptr &&
        result.error->cause->code == base::ErrorCode::kNetworkTimeout;
  });
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kExpired}});
  base::ErrorDetail update_error;
  update_error.code = base::ErrorCode::kNetworkTimeout;
  update_error.category = base::ErrorCategory::kNetwork;
  update_error.severity = base::ErrorSeverity::kRecoverable;
  update_error.retryable = true;
  backend->FinishUpdate(OperationResult::Failure(std::move(update_error)));
  EXPECT_TRUE(update_failed);
  EXPECT_EQ(status_events, 1);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kExpired}});
  EXPECT_EQ(status_events, 1);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);

  bool updated = false;
  session.Update({4, 5}, [&](const OperationResult& result) {
    updated = result.Succeeded();
  });
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kOutputRestricted}});
  backend->FinishUpdate();
  EXPECT_TRUE(updated);
  EXPECT_EQ(status_events, 2);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kOutputRestricted);

  backend->EmitGenerateStatusesAt(1, {{{7, 6}, KeyStatus::kOutputDownscaled}});
  EXPECT_EQ(status_events, 3);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kOutputDownscaled);
}

TEST(DrmSessionTest, EarlyMessageWaitsForGenerationAndCanReenterWithUpdate) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;

  bool update_completed = false;
  bool message_seen = false;
  session.SetMessageHandler([&](const MessageEvent&) {
    message_seen = true;
    session.Update({4, 5}, [&](const OperationResult& result) {
      update_completed = result.Succeeded();
    });
  });
  bool completion_update_rejected = false;
  session.GenerateRequest(
      InitDataType::kCenc, {1, 2, 3}, [&](const OperationResult& result) {
        EXPECT_TRUE(result.Succeeded());
        session.Update({4, 5}, [&](const OperationResult& update) {
          completion_update_rejected =
              !update.Succeeded() &&
              update.error->code == base::ErrorCode::kDrmSessionInvalidState;
        });
      });
  backend->EmitMessage();
  EXPECT_FALSE(message_seen);
  EXPECT_EQ(backend->update_calls, 0);

  backend->FinishGenerate();
  EXPECT_TRUE(completion_update_rejected);
  EXPECT_TRUE(message_seen);
  EXPECT_EQ(backend->update_calls, 1);
  backend->FinishUpdate();
  EXPECT_TRUE(update_completed);
}

TEST(DrmSessionTest, UndeliveredMessagesDoNotPermitUpdates) {
  for (const bool early : {false, true}) {
    SCOPED_TRACE(early);
    const auto backend = std::make_shared<FakeBackend>();
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.GenerateRequest(InitDataType::kCenc, {1, 2, 3}, {});
    if (early) {
      backend->EmitMessage();
    }
    backend->FinishGenerate();
    if (!early) {
      backend->EmitMessage();
    }
    bool rejected = false;
    session.Update({4, 5}, [&](const OperationResult& result) {
      rejected = !result.Succeeded() && result.error.has_value() &&
                 result.error->code == base::ErrorCode::kDrmSessionInvalidState;
    });
    EXPECT_TRUE(rejected);
    EXPECT_EQ(backend->update_calls, 0);
  }
}

TEST(DrmSessionTest, BufferedStatusesDoNotReplaceNewerSnapshots) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;
  session.SetMessageHandler([](const MessageEvent&) {});
  std::vector<KeyStatus> delivered;
  session.SetKeyStatusesHandler([&](const auto& statuses) {
    ASSERT_EQ(statuses.size(), 1U);
    delivered.push_back(statuses[0].status);
  });
  session.GenerateRequest(InitDataType::kCenc, {1, 2, 3}, {});
  backend->FinishGenerate();
  backend->EmitMessage();
  session.Update({4, 5}, {});
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kUsable}});
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kExpired}});
  backend->FinishUpdate();
  ASSERT_EQ(session.GetKeyStatuses().size(), 1U);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kExpired);
  EXPECT_EQ(delivered, (std::vector<KeyStatus>{KeyStatus::kExpired}));
  backend->EmitUpdateStatuses({{{7, 6}, KeyStatus::kOutputRestricted}});
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kOutputRestricted);
}

TEST(DrmSessionTest, ReplacedHandlerCaptureCanReenterSession) {
  for (const bool statuses : {false, true}) {
    SCOPED_TRACE(statuses);
    const auto backend = std::make_shared<FakeBackend>();
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    bool destroyed = false;
    auto resource = std::shared_ptr<void>(nullptr, [&](void*) {
      EXPECT_EQ(session.GetState(), SessionState::kCreated);
      destroyed = true;
    });
    if (statuses) {
      session.SetKeyStatusesHandler([resource](const auto&) {});
      resource.reset();
      session.SetKeyStatusesHandler({});
    } else {
      session.SetMessageHandler([resource](const MessageEvent&) {});
      resource.reset();
      session.SetMessageHandler({});
    }
    EXPECT_TRUE(destroyed);
  }
}

TEST(DrmSessionTest, CompletionIsOnceOnlyAndSafeToReenterFromAnotherThread) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;

  std::atomic_int completions = 0;
  session.GenerateRequest(
      InitDataType::kCenc, {1, 2, 3}, [&](const OperationResult& result) {
        ++completions;
        EXPECT_TRUE(result.Succeeded());
        EXPECT_EQ(session.GetState(), SessionState::kCreated);
      });
  std::thread backend_thread([&] {
    backend->FinishGenerate();
    backend->FinishGenerate();
  });
  backend_thread.join();
  backend->ReplayGenerateCompletionCopies();
  EXPECT_EQ(completions.load(), 1);
}

TEST(DrmSessionTest, RetainedCompletionReleasesStateAndBackendAfterDelivery) {
  auto backend = std::make_shared<FakeBackend>();
  const std::weak_ptr<Backend> weak_backend = backend;
  bool completed = false;
  {
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.GenerateRequest(
        InitDataType::kCenc, {1, 2, 3},
        [&](const OperationResult& result) { completed = result.Succeeded(); });
  }

  backend->FinishGenerate();
  EXPECT_TRUE(completed);
  EXPECT_EQ(backend.use_count(), 1);
  backend.reset();
  EXPECT_TRUE(weak_backend.expired());
}

TEST(DrmSessionTest, FinalHandleDestructionDestroysSessionExactlyOnce) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const MediaKeys keys = access.access->CreateMediaKeys();
  {
    SessionCreateResult created = keys.CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    std::optional<MediaKeySession> copied;
    {
      const MediaKeySession first = *created.session;
      copied.emplace(first);
      created.session.reset();
      EXPECT_EQ(backend->destroy_calls, 0);
    }
    EXPECT_EQ(backend->destroy_calls, 0);
    EXPECT_EQ(copied->GetSessionId(), "session-1");
    copied.reset();
    EXPECT_EQ(backend->destroy_calls, 1);
  }
  EXPECT_EQ(backend->destroy_calls, 1);
}

TEST(DrmSessionTest,
     PendingOperationDefersAutomaticDestructionUntilCompletion) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const MediaKeys keys = access.access->CreateMediaKeys();
  bool completed = false;
  {
    SessionCreateResult created = keys.CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.GenerateRequest(
        InitDataType::kCenc, {1, 2, 3},
        [&](const OperationResult& result) { completed = result.Succeeded(); });
  }
  EXPECT_EQ(backend->destroy_calls, 0);
  backend->FinishGenerate();
  EXPECT_TRUE(completed);
  EXPECT_EQ(backend->destroy_calls, 1);

  {
    SessionCreateResult created = keys.CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.Close({});
  }
  EXPECT_EQ(backend->destroy_calls, 1);
  backend->FinishClose();
  EXPECT_EQ(backend->destroy_calls, 1);

  {
    SessionCreateResult created = keys.CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.Close({});
  }
  backend->FinishClose(OperationResult::Failure(base::ErrorDetail()));
  EXPECT_EQ(backend->destroy_calls, 2);
}

TEST(DrmSessionTest, CompletedOperationClosuresDoNotRetainTheBackend) {
  auto backend = std::make_shared<FakeBackend>();
  const std::weak_ptr<Backend> weak_backend = backend;
  {
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;

    session.GenerateRequest(InitDataType::kCenc, {1, 2, 3}, {});
    backend->FinishGenerate();
    int messages = 0;
    session.SetMessageHandler([&](const MessageEvent&) { ++messages; });
    backend->EmitMessage();
    ASSERT_EQ(messages, 1);
    session.Update({4, 5}, {});
    backend->FinishUpdate();
    session.Close({});
    backend->FinishClose();
  }

  EXPECT_EQ(backend.use_count(), 1);
  backend.reset();
  EXPECT_TRUE(weak_backend.expired());
}

TEST(DrmSessionTest, BackendEventsAreSuppressedWhileCloseIsPending) {
  const auto backend = std::make_shared<FakeBackend>();
  const AccessResult access = RequestAccess(backend);
  ASSERT_TRUE(access.Succeeded());
  const SessionCreateResult created =
      access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
  ASSERT_TRUE(created.Succeeded());
  MediaKeySession session = *created.session;

  int messages = 0;
  int status_events = 0;
  session.SetMessageHandler([&](const MessageEvent&) { ++messages; });
  session.SetKeyStatusesHandler([&](const auto&) { ++status_events; });
  session.GenerateRequest(InitDataType::kCenc, {1, 2, 3}, {});
  backend->EmitMessage();
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kUsable}});
  backend->FinishGenerate();
  EXPECT_EQ(messages, 1);
  EXPECT_EQ(status_events, 1);

  bool close_failed = false;
  session.Close([&](const OperationResult& result) {
    close_failed = !result.Succeeded();
  });
  backend->EmitMessage();
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kExpired}});
  EXPECT_EQ(messages, 1);
  EXPECT_EQ(status_events, 1);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);
  backend->FinishClose(OperationResult::Failure(base::ErrorDetail()));
  EXPECT_TRUE(close_failed);

  backend->EmitMessage();
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kExpired}});
  EXPECT_EQ(messages, 2);
  EXPECT_EQ(status_events, 2);
  EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kExpired);

  session.Close({});
  backend->FinishClose();
  const int messages_after_close = messages;
  const int statuses_after_close = status_events;
  backend->EmitMessage();
  backend->EmitGenerateStatuses({{{7, 6}, KeyStatus::kUsable}});
  EXPECT_EQ(messages, messages_after_close);
  EXPECT_EQ(status_events, statuses_after_close);
}

TEST(DrmSessionTest, FailedCloseDoesNotReviveQueuedStatusEvents) {
  for (const bool from_update : {false, true}) {
    SCOPED_TRACE(from_update);
    const auto backend = std::make_shared<FakeBackend>();
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    session.GenerateRequest(InitDataType::kCenc, {1, 2, 3}, {});
    backend->FinishGenerate();
    int messages = 0;
    session.SetMessageHandler([&](const MessageEvent&) { ++messages; });
    backend->EmitMessage();
    ASSERT_EQ(messages, 1);
    session.Update({4, 5}, {});
    backend->FinishUpdate();

    const auto emit = [&](KeyStatus status) {
      if (from_update) {
        backend->EmitUpdateStatuses({{{7, 6}, status}});
      } else {
        backend->EmitGenerateStatuses({{{7, 6}, status}});
      }
    };
    std::vector<KeyStatus> delivered;
    bool close_failed = false;
    session.SetKeyStatusesHandler([&](const auto& statuses) {
      ASSERT_EQ(statuses.size(), 1U);
      delivered.push_back(statuses[0].status);
      if (statuses[0].status == KeyStatus::kUsable) {
        emit(KeyStatus::kOutputRestricted);
        session.Close([&](const OperationResult& result) {
          close_failed = !result.Succeeded();
        });
        emit(KeyStatus::kExpired);
        backend->FinishClose(OperationResult::Failure(base::ErrorDetail()));
      }
    });

    emit(KeyStatus::kUsable);
    EXPECT_TRUE(close_failed);
    EXPECT_EQ(delivered, (std::vector<KeyStatus>{KeyStatus::kUsable}));
    ASSERT_EQ(session.GetKeyStatuses().size(), 1U);
    EXPECT_EQ(session.GetKeyStatuses()[0].status, KeyStatus::kUsable);
    emit(KeyStatus::kOutputDownscaled);
    EXPECT_EQ(delivered,
              (std::vector<KeyStatus>{KeyStatus::kUsable,
                                      KeyStatus::kOutputDownscaled}));
  }
}

TEST(DrmSessionTest, FailedCloseDoesNotReviveBufferedMessages) {
  for (const bool close_from_completion : {false, true}) {
    SCOPED_TRACE(close_from_completion);
    const auto backend = std::make_shared<FakeBackend>();
    const AccessResult access = RequestAccess(backend);
    ASSERT_TRUE(access.Succeeded());
    const SessionCreateResult created =
        access.access->CreateMediaKeys().CreateSession(SessionType::kTemporary);
    ASSERT_TRUE(created.Succeeded());
    MediaKeySession session = *created.session;
    bool close_failed = false;
    const auto fail_close = [&] {
      session.Close([&](const OperationResult& result) {
        close_failed = !result.Succeeded();
      });
      backend->EmitMessage();
      backend->FinishClose(OperationResult::Failure(base::ErrorDetail()));
    };
    int messages = 0;
    session.SetMessageHandler([&](const MessageEvent&) {
      ++messages;
      if (!close_from_completion && messages == 1) {
        fail_close();
      }
    });
    session.GenerateRequest(InitDataType::kCenc, {1, 2, 3},
                            [&](const OperationResult& result) {
                              EXPECT_TRUE(result.Succeeded());
                              if (close_from_completion) {
                                fail_close();
                              }
                            });
    backend->EmitMessage();
    backend->EmitMessage();
    backend->FinishGenerate();
    EXPECT_TRUE(close_failed);
    const int expected = close_from_completion ? 0 : 1;
    EXPECT_EQ(messages, expected);
    backend->EmitMessage();
    EXPECT_EQ(messages, expected + 1);
  }
}

}
}
