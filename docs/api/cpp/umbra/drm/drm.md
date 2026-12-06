\file umbra/drm/drm.h
Portable, manual EME-shaped key-system access and session lifecycle.

This is a lifecycle contract, not a decryption implementation. No ClearKey, platform CDM, licence transport,
sample decryption or playback integration is provided. The deterministic fake-backed tests exercise this API's
negotiation, state validation, event delivery and backend error propagation only; they are not ClearKey,
platform-CDM or EME conformance tests.

An embedder supplies a `Backend` instance to `KeySystemAccess::Request()`. The instance is retained by the
resulting access object, its `MediaKeys`, and its sessions. There is no backend registry or process-global state.
The backend reports exact capabilities; a request is accepted only when every requested init-data type,
session type and content type is supported. The accepted configuration is the requested configuration, with no
silent widening or substitution.

`CreateSession()` is synchronous because it creates the local session handle. Backend lifecycle operations use
completion callbacks and may complete inline or later, on any backend-selected thread. The API does not post to
an executor or guarantee a callback sequence. A backend must eventually complete each accepted operation once;
the wrapper ignores duplicate completions and supplies `DrmBackendFailure` if a backend reports failure without
detail. Calls that fail API validation report `DrmConfigurationUnsupported` or `DrmSessionInvalidState`, never
`DrmLicenseDenied`. Backend ErrorDetails already in the DRM category pass through unchanged. Non-DRM errors are
wrapped as `DrmBackendOperationFailed`, with the original detail as the cause and its context copied to the
outer detail. Callbacks may be invoked inline for validation failures, and every callback may re-enter this API.
No user callback is invoked while an internal mutex is held. Event handlers may overlap if a backend invokes
events concurrently; applications must synchronise any state shared between their handlers.

Session wrappers and copies share one synchronised session state. The operation completion callback and shared
state remain alive until a pending backend completion is delivered, even if the caller drops its session handle.
The completion closure releases its retained session state and application callback on first delivery, even if a
backend keeps the completed closure. Event handlers are copied under the state lock and called without it;
replacing a handler does not cancel a handler copy already in flight. Register handlers before
`GenerateRequest()` to observe initial events. A backend must retain/copy any event payload or input data it needs
beyond the backend method invocation.

The final session handle triggers `Backend::DestroySession()` unless `Close()` succeeded. Destruction is deferred
while an operation is pending; its completion keeps the state and backend alive, then final state release triggers
cleanup. The backend must make this cleanup safe from any callback thread, invalidate the session immediately,
eventually release its keys/resources, and suppress later events. A successful explicit close is not followed by
another destroy call. The destructor cannot report cleanup errors.

Only temporary sessions are supported. Persistent sessions, `remove()` and the licence-release handshake are
intentionally absent until their complete EME lifecycle is implemented. `GenerateRequest()` accepts a non-empty
init-data buffer once, for a negotiated type. `Update()` requires successful generation, a delivered pending
message and a non-empty response. A message emitted before request generation succeeds is buffered and delivered
only after successful generation and its completion callback. It becomes pending immediately before the message
handler runs, so a `GenerateRequest()` completion handler cannot answer an event that has not yet been delivered.
Messages and statuses emitted by a failed operation are discarded; its event callback is deactivated. Status
callbacks from successful generation/update operations remain live while the session is active, including after
later updates. The wrapper caches the latest accepted statuses. A successful update consumes one delivered
message; a failed update leaves it pending. `Close()` is terminal on success. Backend events received, or queued
but not yet dispatched, while `Close()` is pending are suppressed and discarded; a failed close restores event
delivery for later events, while a successful close suppresses events permanently. Event admission and handler
selection are synchronised with close admission. Starting a close invalidates all queued, undispatched status
events and buffered messages, even if close fails before their queues drain. An event is dispatched when its
handler is selected under the state lock; close cannot cancel a handler already selected for invocation.
Callbacks always run without these locks held. Calls that violate the
lifecycle fail immediately with a DRM ErrorDetail and do not reach the backend.

This portion deliberately omits server certificates, expiration, declarative licence servers and filters,
managed mode, asynchronous access negotiation, encrypted-sample integration, ABR status caps, platform
capability discovery, persistent sessions and licence release. It does not claim support for ClearKey or any
commercial key system.

\namespace umbra::drm
The public DRM key-system negotiation, MediaKeys, session, event and pluggable backend contract.

\enum umbra::drm::InitDataType
Supported initialisation-data registry names.

\var umbra::drm::InitDataType::kCenc
The EME `cenc` initialisation-data type.

\var umbra::drm::InitDataType::kKeyIds
The EME `keyids` initialisation-data type.

\var umbra::drm::InitDataType::kSkd
The EME `skd` initialisation-data type.

\enum umbra::drm::SessionType
The session lifetimes currently modelled by the API.

\var umbra::drm::SessionType::kTemporary
A non-persistent session.

\enum umbra::drm::MessageType
EME-shaped licence message types emitted by a backend.

\var umbra::drm::MessageType::kLicenseRequest
A message requesting an initial licence.

\var umbra::drm::MessageType::kLicenseRenewal
A message requesting licence renewal.

\var umbra::drm::MessageType::kIndividualizationRequest
A message requesting individualisation data.

\enum umbra::drm::KeyStatus
Key usability and output restriction statuses reported by the backend.

\var umbra::drm::KeyStatus::kUsable
The key is usable.

\var umbra::drm::KeyStatus::kExpired
The key has expired.

\var umbra::drm::KeyStatus::kReleased
The key has been released.

\var umbra::drm::KeyStatus::kOutputRestricted
Output is restricted for the key.

\var umbra::drm::KeyStatus::kOutputDownscaled
Output is downscaled for the key.

\var umbra::drm::KeyStatus::kStatusPending
The backend has not finished determining the key status.

\var umbra::drm::KeyStatus::kInternalError
The backend encountered an internal key-status error.

\enum umbra::drm::SessionState
Observable session lifecycle states. Failed operations do not advance this state.

\var umbra::drm::SessionState::kCreated
The session exists and may accept valid operations.

\var umbra::drm::SessionState::kClosed
The backend successfully closed the session.

\struct umbra::drm::KeySystemConfiguration
Exact requested and negotiated key-system capabilities.

\var umbra::drm::KeySystemConfiguration::init_data_types
Required init-data types; negotiation fails if any are unsupported.

\var umbra::drm::KeySystemConfiguration::session_types
Required session types; negotiation fails if any are unsupported.

\var umbra::drm::KeySystemConfiguration::content_types
Required content-type strings; matching is exact and case-sensitive.

\struct umbra::drm::BackendCapabilities
Capabilities advertised by one backend instance.

\var umbra::drm::BackendCapabilities::init_data_types
Init-data types accepted by the backend.

\var umbra::drm::BackendCapabilities::session_types
Session types accepted by the backend.

\var umbra::drm::BackendCapabilities::content_types
Exact content-type strings accepted by the backend.

\struct umbra::drm::MessageEvent
A backend message and its EME message type.

\var umbra::drm::MessageEvent::type
The licence message type.

\var umbra::drm::MessageEvent::message
Opaque message bytes for the application or its licence hook.

\struct umbra::drm::KeyInformation
One key identifier and its latest backend-reported status.

\var umbra::drm::KeyInformation::key_id
Opaque key identifier bytes.

\var umbra::drm::KeyInformation::status
The current key status.

\struct umbra::drm::OperationResult
Completion outcome for an asynchronous backend operation. Default construction is failure, not success.

\enum umbra::drm::OperationResult::Code
Whether the operation succeeded.

\var umbra::drm::OperationResult::Code::kFailure
The operation failed.

\var umbra::drm::OperationResult::Code::kSuccess
The operation succeeded.

\var umbra::drm::OperationResult::code
Outcome code, defaulting to failure.

\var umbra::drm::OperationResult::error
Backend or lifecycle error, when available.

\fn bool umbra::drm::OperationResult::Succeeded() const
Returns true only for a success code with no error detail.

\fn static OperationResult umbra::drm::OperationResult::Success()
Creates a successful operation result.

\fn static OperationResult umbra::drm::OperationResult::Failure(base::ErrorDetail error)
Creates a failed operation result with its structured detail.

\struct umbra::drm::BackendSessionResult
Result of creating the backend-owned session handle.

\var umbra::drm::BackendSessionResult::session_id
Opaque backend session identifier; success requires it to be non-empty.

\var umbra::drm::BackendSessionResult::error
Creation error, when available.

\fn bool umbra::drm::BackendSessionResult::Succeeded() const
Returns true only when the identifier is non-empty and there is no error.

\fn static BackendSessionResult umbra::drm::BackendSessionResult::Success(std::string session_id)
Creates a session result with an opaque identifier.

\fn static BackendSessionResult umbra::drm::BackendSessionResult::Failure(base::ErrorDetail error)
Creates a failed creation result with its structured detail.

\typedef umbra::drm::CompletionCallback
Receives an operation result once per accepted operation. It can run inline or on the backend's callback thread.

\typedef umbra::drm::MessageCallback
Receives an owned message event emitted by a backend.

\typedef umbra::drm::KeyStatusesCallback
Receives an owned snapshot of key statuses emitted by a backend.

\class umbra::drm::Backend
Per-instance backend contract supplied by an embedder. Implement every operation; there are no successful
default implementations. Callback methods may complete inline or asynchronously. A backend must not block a
control sequence and must eventually invoke each accepted completion callback. A completion may be delivered
more than once by a faulty backend; the wrapper invokes the application's completion at most once. ErrorDetails already in the DRM category pass through;
non-DRM backend details are wrapped in `DrmBackendOperationFailed` while retaining the original detail as the
cause and preserving its context (including platform codes). Details for failed session creation follow the
same classification.

\fn virtual umbra::drm::Backend::~Backend()
Destroys the backend after its last access, keys and session owner releases it.

\fn virtual std::string umbra::drm::Backend::GetKeySystem() const
Returns the exact registered key-system string for this backend instance.

\fn virtual BackendCapabilities umbra::drm::Backend::GetCapabilities() const
Returns capabilities used to validate access negotiation.

\fn virtual BackendSessionResult umbra::drm::Backend::CreateSession(SessionType type)
Creates a backend session handle synchronously and must not perform blocking CDM or network work. An empty
identifier is failure.

\fn virtual void umbra::drm::Backend::GenerateRequest(std::string_view session_id, InitDataType init_data_type, std::vector<uint8_t> init_data, MessageCallback message, KeyStatusesCallback key_statuses, CompletionCallback done)
Generates a message from non-empty initialisation data. The backend owns the input buffer for the duration of this call only and must copy it if needed later. Messages emitted before operation success are buffered. Status events are exposed only if this operation succeeds; after success this callback remains live for the active session.

\fn virtual void umbra::drm::Backend::Update(std::string_view session_id, std::vector<uint8_t> response, KeyStatusesCallback key_statuses, CompletionCallback done)
Applies a non-empty licence response. The backend owns the response buffer for the duration of this call only and must copy it if needed later.

\fn virtual void umbra::drm::Backend::Close(std::string_view session_id, CompletionCallback done)
Closes the backend session. Report backend errors through the completion result.

\fn virtual void umbra::drm::Backend::DestroySession(std::string_view session_id)
Invalidates a session abandoned by its final C++ handle. This method has no completion callback: it must be safe
on any thread, including re-entrantly from a backend completion callback, return without blocking, stop accepting
operations/events for the identifier, and schedule or perform eventual release of its keys and native resources.
It is called exactly once for each session not
successfully closed.

\class umbra::drm::KeySystemAccess
An access result retaining the negotiated configuration and its specific backend.

\fn static AccessResult umbra::drm::KeySystemAccess::Request(std::string key_system, KeySystemConfiguration requested, std::shared_ptr<Backend> backend)
Negotiates against the supplied backend only. Fails when arguments are missing, the backend key-system string differs, a required list is empty, or any requested capability is absent.

\fn const std::string& umbra::drm::KeySystemAccess::GetKeySystem() const
Returns the key-system string that was negotiated.

\fn const KeySystemConfiguration& umbra::drm::KeySystemAccess::GetConfiguration() const
Returns the exact accepted request.

\fn MediaKeys umbra::drm::KeySystemAccess::CreateMediaKeys() const
Creates keys bound to this access object's backend and configuration.

\struct umbra::drm::AccessResult
Outcome of key-system negotiation.

\var umbra::drm::AccessResult::access
Negotiated access on success.

\var umbra::drm::AccessResult::error
DRM-category validation error on failure.

\fn bool umbra::drm::AccessResult::Succeeded() const
Returns true only when access exists and error is absent.

\class umbra::drm::MediaKeys
Facade for creating sessions tied to one negotiated backend instance.

\fn SessionCreateResult umbra::drm::MediaKeys::CreateSession(SessionType type) const
Creates a local and backend session synchronously. A type not included in the negotiated configuration or a
backend creation failure returns an error; no session is returned.

\class umbra::drm::MediaKeySession
A shared-state session with explicit request, update, close and remove transitions.

\typedef umbra::drm::MediaKeySession::MessageHandler
Receives a message event. Invoked without the session lock, so it may call back into the session.

\typedef umbra::drm::MediaKeySession::KeyStatusesHandler
Receives a key-status snapshot. Invoked without the session lock, so it may query current statuses or replace
handlers.

\fn umbra::drm::MediaKeySession::MediaKeySession(const MediaKeySession&)
Copies a handle to the same synchronised session state.

\fn umbra::drm::MediaKeySession& umbra::drm::MediaKeySession::operator=(const MediaKeySession&)
Assigns a handle to the same synchronised session state.

\fn umbra::drm::MediaKeySession::MediaKeySession(MediaKeySession&&) noexcept
Moves a session handle.

\fn umbra::drm::MediaKeySession& umbra::drm::MediaKeySession::operator=(MediaKeySession&&) noexcept
Move-assigns a session handle.

\fn umbra::drm::MediaKeySession::~MediaKeySession()
Releases this handle. When the final handle is released, pending operations finish first and then an unclosed
session is passed to Backend::DestroySession().

\fn const std::string& umbra::drm::MediaKeySession::GetSessionId() const
Returns the immutable backend session identifier.

\fn SessionType umbra::drm::MediaKeySession::GetSessionType() const
Returns the immutable type selected at creation.

\fn SessionState umbra::drm::MediaKeySession::GetState() const
Returns a synchronised snapshot of lifecycle state.

\fn std::vector<KeyInformation> umbra::drm::MediaKeySession::GetKeyStatuses() const
Returns a copy of the latest statuses received from the backend.
Buffered snapshots older than a published snapshot are discarded.

\fn void umbra::drm::MediaKeySession::SetMessageHandler(MessageHandler handler)
Replaces the per-session message handler. A copied handler already in flight may still run.

\fn void umbra::drm::MediaKeySession::SetKeyStatusesHandler(KeyStatusesHandler handler)
Replaces the per-session key-status handler. A copied handler already in flight may still run.

\fn void umbra::drm::MediaKeySession::GenerateRequest(InitDataType init_data_type, std::vector<uint8_t> init_data, CompletionCallback done)
Starts request generation once for a created session, only for negotiated init data and non-empty bytes. On
success the session accepts an update; on failure generation can be retried.

\fn void umbra::drm::MediaKeySession::Update(std::vector<uint8_t> response, CompletionCallback done)
Applies one non-empty response after successful generation and a message. Success consumes that pending message;
failure preserves it for retry.

\fn void umbra::drm::MediaKeySession::Close(CompletionCallback done)
Closes a created session. State becomes closed only after backend success; failure leaves the session retryable.

\struct umbra::drm::SessionCreateResult
Outcome of MediaKeys::CreateSession().

\var umbra::drm::SessionCreateResult::session
Created session on success.

\var umbra::drm::SessionCreateResult::error
Creation or lifecycle error on failure.

\fn bool umbra::drm::SessionCreateResult::Succeeded() const
Returns true only when a session exists and error is absent.
