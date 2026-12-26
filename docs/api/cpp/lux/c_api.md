\file umbra/c_api/c_api.h

# C ABI

**Stability: experimental.** The C ABI may change in any release before 1.0.

The Linux and macOS debug tests compare the built C ABI archive and the public
header against `tools/ci/c_abi_baseline.json`. Before 1.0, changes to the
baseline are reported without failing the stability check. From 1.0, removing
an entry point or changing its declared signature fails the check; additions
are reported. The release version comes from the CMake project version. The
release pipeline in #273 must retain a reviewed baseline when moving to 1.0.
The check does not prove binary compatibility: it does not inspect structure
layout, constant values, calling conventions, external typedefs or compiled
function types. It compares declaration tokens and typedef chains, so
equivalent type spellings and typedef refactors can also be reported as changes.

After reviewing an intentional ABI change, build the debug archive and run
`python3 tools/ci/check_c_abi.py --library build/debug/umbra/c_api/libumbra_c_api.a --version 0.0.0 --update`.
Use the CMake project version in place of `0.0.0` if it has changed. Commit the
regenerated baseline with the change.

The installed `umbra/c_api/c_api.h` header is valid C11 and C++. Exported names
begin with `lux_`. Call `lux_negotiate_version` before any other entry
point.

Every extensible structure starts with `struct_size`. Set it to the size of the
structure supplied by the caller. A callee checks the fields it uses and does
not read beyond the supplied size. New fields are appended. Initialise
structures to zero before setting fields.

Set `lux_player_config::headless` to 1 to request the existing desktop headless
port, or 0 for normal port selection. Only 0 and 1 are valid. Configurations
that omit the entire field, including older binaries, retain the previous
non-headless behaviour. A partially supplied field is ignored.

Set `lux_player_config::http_transport` to carry the player's HTTP and HTTPS
requests on the application's own network stack
([ADR-0078](../../../adr/0078-let-an-application-supply-the-http-transport-through-the-c-abi.md)).
The player copies the table while it is created. `start`, `cancel`, `pause` and
`resume` are required and `release` is optional. These functions must return
without blocking and must not call a `lux_player_*`, `lux_text_track_*` or
`lux_ui_*` function. They may run on any thread.

`start` receives one request and a handle for it. Everything that the
description points to is valid only until `start` returns, so copy what the
load needs. Answer with `lux_http_request_respond` once, then
`lux_http_request_receive` for each piece of the body as it arrives, then
`lux_http_request_finish`, or end the request at any point with
`lux_http_request_fail`. These four functions may be called from any thread,
including from inside `start`. Deliver the calls of one request in order. A
stack that reads the whole body before it hands it over sets
`lux_http_response::buffered`, so that the player measures the link over the
whole request and not over the hand-over.

A request ends when the application finishes or fails it, or when the player
cancels it through `cancel`. An ended handle returns
`LUX_STATUS_INVALID_HANDLE`, which an application treats as a request to stop
the load. Handles are never reused. `pause` asks the stack to stop reading so
that flow control holds the server back, and `resume` continues.

The stack follows redirects. It honours `max_redirects` and
`allow_https_downgrade`, and reports the URL it ended on in `final_url`. The
player refuses a response that moved an HTTPS request to another scheme when the
request did not allow it. It also sends no request while
`network.tls.post_quantum` is `require`, because it cannot prove what an
application stack negotiated; the request fails with the post-quantum error.

With a transport registered, the Apple port offers no URL player, so
`playback.path` set to `avplayer` fails the load instead of loading through
AVFoundation's own network stack. Protocols other than HTTP and HTTPS are
unaffected. A player with no port rejects the table with
`LUX_STATUS_UNSUPPORTED`.

`release` runs once, after the player has stopped calling the other functions,
and may run on any thread. It is not called when `lux_player_create` fails.

Player handles are unsigned identifiers, not addresses. Their low 32 bits
identify a registry slot and their high 32 bits hold its generation. Destroying
a player advances the slot generation before reuse. Zero and stale handles
return `LUX_STATUS_INVALID_HANDLE`. Each handle has one owner: the thread
that created it. All calls for that handle, including destruction and event
polling, must run on that thread. A wrong-thread call returns
`LUX_STATUS_WRONG_THREAD` without accessing player state.

The player owns its settings store and event queue. The notify hook carries no
payload and may run on any engine thread; it should only schedule a drain on the
owner thread. It runs when events are queued and when work arrives that only a
drain can run, such as a response that the network delivered. Timed work, such as
a retry after a delay, runs during a later drain and does not call the hook, so a
host also drains on a timer while the player is open. Polling dispatches queued C++ player events and returns their C
payloads in order. Event sequence numbers increase for each event. Destroying a
player releases its listeners, settings and queued events.
`lux_player_load` and `lux_player_set_source` also discard undelivered events
already buffered by C polling, while retaining play completions. Events queued
by the new load remain available.

`lux_player_play_with_id` associates a caller-chosen identifier with each play
request. `lux_player_poll_entry` returns its completion in the same FIFO as
events, in native dispatch order. Identifiers need only be unique among
outstanding requests for a player. The notify hook signals native queue
availability, including completion-only work; schedule a drain rather than
polling inline from the hook. Poll until unavailable. Native dispatch may
enqueue a batch before the caller handles the first entry. Destruction discards
undelivered entries and pending callbacks; clients must settle their own
outstanding requests. Use `lux_player_poll_entry_with_detail` to retain the
optional diagnostic snapshot; `lux_player_poll_entry` consumes the same entries
but discards their diagnostic snapshots.

The diagnostic is a UTF-8 JSON object with `mediaCode`, `message`, and `detail`.
The detail contains numeric `code`, `category` and `severity`, Boolean
`retryable`, a `context` array of `[key, value]` string pairs, and `cause` in
the same form or null. Categories are network, manifest, demux, decode, drm,
text, ads and player numbered 0 through 7; severities are recoverable,
degraded and fatal numbered 0 through 2. Context is redacted using the
standard URL and secret redactor. Non-UTF-8 context bytes are replaced during
serialisation. Cause chains are limited to 32 nodes; an omitted
tail is represented by `{"truncated":true}`. Internal authentication
provenance is not exposed.

JavaScript rejects with the HTML exception name and, when a diagnostic is
present, its message, a `LuxMediaError` in `cause`, and the snapshot in
`detail` and `cause.detail`. These are taken from the individual completion,
not the current player error, which may have changed before delivery.
The `LuxMediaError` code is derived from the diagnostic's error catalogue
mapping, independently of the promise outcome.
Adjacent completions are settled together; before dispatching a subsequent
event the binding yields to promise reactions. This is a microtask checkpoint,
not a guarantee that every event is dispatched in a separate browser task.

The original `lux_player_play` remains fire-and-forget and the original
`lux_player_poll_event` returns only events. If mixed with the new API, legacy
polling skips but retains completions and can therefore consume events ahead
of them; use only `lux_player_poll_entry` when cross-kind ordering matters.

The UI group attaches the headless UI state machine to a player and projects
it to a renderer. `lux_ui_create` attaches a UI, and a player has at most one.
UI handles use the same slot and generation layout as player handles, so a
released handle never reaches a later UI. The UI belongs to its player's owner
thread. `lux_ui_destroy` releases it, and so does `lux_player_destroy`. Every
UI function returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released
handle, and `LUX_STATUS_WRONG_THREAD` from any thread other than the owner. A
build without the UI module exports the same functions, and each of them
returns `LUX_STATUS_UNSUPPORTED`.

A renderer sends input with `lux_ui_dispatch` and `lux_ui_dispatch_key`, and
reports the platform's presentation mode with `lux_ui_notify_presentation`, which modes it can enter with
`lux_ui_report_presentation_available`, the widest colour gamut it shows with `lux_ui_report_gamut` and its scheme,
contrast, density, motion and dynamic range with `lux_ui_report_contexts`. A host whose ad provider it runs itself
reports that provider's events with `lux_ui_report_ad_event`. An
application adds its own controls with `lux_ui_register_control` and changes
them with `lux_ui_update_control`.
Output is pulled. `lux_ui_take_frame` pins the latest snapshot,
`lux_ui_read_section` reads one section of it as JSON, and `lux_ui_poll_effect`
takes the requests that only the host can perform. The player's notify hook
also signals that a frame is due. The hook must not call a UI function; it
schedules work on the owner thread, and that work calls. Every function that
takes a UI handle first runs the player's due tasks and dispatches its events,
as the player's poll functions do.

\struct lux_queue_entry
A tagged event or play completion pulled from the ordered player queue.

\typedef lux_queue_entry
The ordered queue entry structure.

\var lux_queue_entry::struct_size
The caller-supplied size, at least `sizeof(lux_queue_entry)`.

\var lux_queue_entry::kind
Either `LUX_QUEUE_EVENT` or `LUX_QUEUE_PLAY_RESULT`.

\var lux_queue_entry::event
The event payload when kind is `LUX_QUEUE_EVENT`.

\var lux_queue_entry::request_id
The caller's request identifier when kind is `LUX_QUEUE_PLAY_RESULT`.

\var lux_queue_entry::play_result
The result code when kind is `LUX_QUEUE_PLAY_RESULT`.

\def LUX_QUEUE_EVENT
An event queue entry.

\def LUX_QUEUE_PLAY_RESULT
A play completion queue entry.

\def LUX_PLAY_OK
Playback was accepted.

\def LUX_PLAY_NOT_ALLOWED
Playback was disallowed.

\def LUX_PLAY_NOT_SUPPORTED
The source is not supported.

\def LUX_PLAY_ABORT
The request was interrupted.

\fn lux_status lux_player_play_with_id(lux_handle player, uint64_t request_id)
Starts a play request whose completion is delivered with the supplied identifier.

\fn lux_status lux_player_poll_entry(lux_handle player, lux_queue_entry* entry, uint8_t* available)
Pumps player work and pulls the next ordered entry if available, discarding any
diagnostic snapshot.

\fn lux_status lux_player_poll_entry_with_detail(lux_handle player, lux_queue_entry* entry, char* detail, size_t* detail_size, uint8_t* available)
Pumps player work and pulls the next ordered entry and its diagnostic snapshot.

Set `*detail_size` to the buffer capacity. A null buffer requires zero
capacity. If the buffer is too small, the function returns
`LUX_STATUS_BUFFER_TOO_SMALL`, sets `*available` to 1 and `*detail_size` to
the required bytes, and leaves the entry queued and the entry output untouched.
Retry without consuming the queue through another poll. On success, the copied
JSON is not zero-terminated. Events and results without details have size zero.
An empty queue sets `*available` and `*detail_size` to zero. The caller owns
the copied bytes; destroying the player discards undelivered snapshots.

Strings are pointer and byte-count pairs. The byte count excludes a trailing
zero byte, and input strings need not be zero terminated. The caller retains
input storage for the duration of the call. Output buffers report the required
byte count through their size pointer and do not append a zero byte. A null
output buffer with zero capacity queries the required size.

Settings are read from the effective value and written to the user layer.
Values use the canonical schema text representation. Unknown keys and invalid
values return `LUX_STATUS_INVALID_ARGUMENT`.

Text-track handles are opaque, generation-checked identifiers owned by their
player. Release each acquired handle with `lux_text_track_release`. A track
handle becomes invalid when its player is destroyed. Media sample bytes remain
owned by the WASM output pipeline; the JavaScript transfer helper passes a view
to browser APIs without making an intermediate copy.

Active-cue reads copy metadata and plain UTF-8 text into caller-owned storage.
They allocate no memory and do not acquire cue handles. Text concatenates styled
runs in order without adding separators or markup; styling and bitmap cues are
not exposed by this slice. Disabled tracks return zero active cues; hidden and
showing tracks use the C++ track's current active set. Calls do not advance the
playhead or dispatch tasks, so count and indexed reads remain consistent until
the owner thread changes the track or pumps player work. Copies remain valid
after track release or player destruction.

An application authors cues on a text track with `lux_text_track_add_cue` and
`lux_text_track_add_bitmap_cue`, and removes them with
`lux_text_track_remove_cue`. Cue identifiers are unsigned 64-bit values scoped
to their track, and text and bitmap cues of one track share one identifier
space. The caller either supplies the identifier or sets the assign flag, in
which case the track picks the next identifier it has not used. The track
copies the cue before the call returns, charges it to the player's text cue
memory budget and applies the same checks as the C++ `TextTrack`. A refused cue
is reported through `added`, not through the status: a cue is refused when its
times are not finite, its start is negative, its end precedes its start, its
identifier is already present, or the budget cannot hold it after cues that have
ended are evicted. A record whose data or pixels alone exceed the budget is
refused in the same way before any of it is read or copied. The player keeps
ownership of the playhead: an added cue becomes active when the media clock reaches it, and the application cannot move
a track's playhead, create a track outside a player or change the list's
membership other than through the player's own entry points.

A styled cue is a flat record in three caller-owned parts: one
`lux_styled_cue`, an array of `lux_styled_run` records and one byte buffer.
Neither structure holds a pointer, so the layout is the same on every platform.
Every string is stored in the byte buffer without a terminator and its size is a
field of the structure that owns it. The buffer holds the cue's strings first,
in the order region, alignment, position alignment, line alignment and ruby
annotation. The strings of each run follow in run order: text, voice, language,
font family and colour, then the run's classes. Each class is a `uint32_t` byte
count in native byte order followed by that many bytes. The sizes must account
for every byte of the buffer. `lux_styled_cue::run_struct_size` is the distance
in bytes between consecutive run records, so a caller built against a larger
`lux_styled_run` keeps working. The record carries every field of the C++
`TextCue` and `StyledTextRun`, so a cue read with `lux_text_track_cue_at` and
added to another track is the same cue. Strings are bytes; the engine expects
UTF-8 but copies them unchanged. A zeroed record is not the C++ default cue.
The default has the snap-to-lines and automatic-line flags set, position 50,
size 100, alignment `center`, position alignment `auto`, line alignment `start`
and, for each run, foreground `0xFFFFFFFF`.

`lux_text_track_cue_count` and `lux_text_track_cue_at` enumerate every text cue
the track holds in start-time order, whatever the track's mode, including cues
the engine parsed from the source. The plain-text active snapshot above is
unchanged. Bitmap cues are not enumerated by this slice.

`lux_player_audio_track_count`, `lux_player_audio_track_at`,
`lux_player_video_track_count` and `lux_player_video_track_at` enumerate the
audio tracks and video renditions as value records. The strings of a record are
written to one buffer without terminators, in the order identifier, label,
language and, for video, codec, and the record reports their sizes. The lists
change when the player dispatches the matching track event, so they are stable
between polls. `lux_player_select_audio_track` and
`lux_player_select_video_track` select by identifier, and
`lux_player_clear_video_track_selection` returns rendition choice to adaptive
selection. Each reports through its output whether the player accepted the
request.

Track list changes arrive as events. `LUX_EVENT_AUDIOTRACKADD`,
`LUX_EVENT_AUDIOTRACKREMOVE`, `LUX_EVENT_VIDEOTRACKADD` and
`LUX_EVENT_VIDEOTRACKREMOVE` carry the track identifier as the entry's detail,
returned as raw bytes by `lux_player_poll_entry_with_detail`. The other poll
functions deliver the same events without the identifier. The change events and
the text track events have no detail. In JavaScript the events are dispatched on
the player as `audiotrackadd`, `audiotrackremove`, `audiotrackschange`,
`videotrackadd`, `videotrackremove`, `videotrackschange`, `texttrackadd`,
`texttrackremove` and `texttrackschange`, and the identifier is the `trackId`
of the event detail.

`LUX_EVENT_KEYSTATUSCHANGE` and `LUX_EVENT_DRMSESSIONUPDATE` report a DRM
session. Their entry detail is a UTF-8 JSON object with `keySystem`,
`sessionId` and `keyStatuses`, an array of objects with `keyId`, the key
identifier in lowercase hexadecimal, and `status`, one of the EME key status
names `usable`, `expired`, `released`, `output-restricted`,
`output-downscaled`, `status-pending` and `internal-error`. In JavaScript the
events are `keystatuschange` and `drmsessionupdate`, with `keySystem`,
`sessionId` and `keyStatuses` on the event detail.

\struct lux_text_cue
Caller-owned metadata for one active text cue.

\typedef lux_text_cue
The active text cue metadata structure.

\var lux_text_cue::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_text_cue)`.

\var lux_text_cue::reserved
Reserved for future use and written as zero.

\var lux_text_cue::id
The C++ cue's unsigned 64-bit identifier, exposed as a bigint in JavaScript.

\var lux_text_cue::start_time
The cue's inclusive start time in media seconds.

\var lux_text_cue::end_time
The cue's exclusive end time in media seconds.

\def LUX_C_API_VERSION
The current C ABI revision.

\fn lux_status lux_text_track_active_cue_count(lux_track_handle track, size_t* count)
Returns the active text cue count through a non-null output pointer.

\fn lux_status lux_text_track_active_cue_at(lux_track_handle track, size_t index, lux_text_cue* cue, char* text, size_t* text_size)
Copies an indexed active cue's metadata and plain text in start-time order.

Supply a non-null metadata structure with its size set, and a non-null text size
pointer containing the buffer capacity. A null text buffer requires zero
capacity. A size query or insufficient capacity reports the required byte count
and metadata, returning `LUX_STATUS_BUFFER_TOO_SMALL` for non-empty text without
writing any text. Empty text succeeds with a null buffer and zero capacity.
Successful copies do not append a terminator, and preserve embedded zero bytes.
An invalid index or output argument returns `LUX_STATUS_INVALID_ARGUMENT`
without modifying outputs. Invalid or released handles and wrong-thread calls
use the usual handle status codes. Larger structures keep their supplied size
and any trailing storage unchanged.

JavaScript exposes `LuxTextTrack.activeCues` and `getActiveCues()` as independent
arrays of `LuxTextCue` records with `id`, `startTime`, `endTime`, and `text`.
Disabled tracks return an empty array, not null. This is a plain-text snapshot,
not a live browser `TextTrackCueList`.

\typedef lux_handle
An opaque, generation-checked player identifier.

\typedef lux_track_handle
An opaque, generation-checked text-track identifier.

\typedef lux_ui_handle
An opaque, generation-checked UI identifier.

\typedef lux_status
Result codes returned by ABI calls.

\struct lux_version_info
Version negotiation input and output.

\typedef lux_version_info
The version negotiation structure.

\var lux_version_info::struct_size
The size in bytes of the structure supplied by the caller.

\var lux_version_info::requested_version
The ABI revision requested by the caller.

\var lux_version_info::supported_version
The ABI revision implemented by the library.

\struct lux_player_config
Player creation options.

\typedef lux_player_config
The player configuration structure.

\var lux_player_config::struct_size
The size in bytes of the configuration structure.

\var lux_player_config::notify
The payload-free event availability hook.

\var lux_player_config::user_data
The embedder context passed to the notification hook.

\var lux_player_config::headless
Set to 1 to request the desktop headless port, or 0 for normal port selection.

\var lux_player_config::http_transport
The application's HTTP transport, or null for the port's own. The player copies the table while it is created. A
configuration that ends before this field has none.

\typedef lux_http_handle
Identifies one request that the player gave to an application transport. Zero is never a handle and handles are not
reused.

\def LUX_HTTP_METHOD_GET
The request method is GET.

\def LUX_HTTP_METHOD_HEAD
The request method is HEAD.

\def LUX_HTTP_METHOD_POST
The request method is POST.

\def LUX_HTTP_REQUEST_MANIFEST
The request loads a manifest or playlist.

\def LUX_HTTP_REQUEST_LICENCE
The request exchanges a DRM licence.

\def LUX_HTTP_REQUEST_INIT
The request loads an initialisation segment.

\def LUX_HTTP_REQUEST_MEDIA
The request loads media.

\def LUX_HTTP_REQUEST_PREFETCH
The request loads data ahead of need.

\def LUX_HTTP_PRIORITY_LOW
Low scheduling priority.

\def LUX_HTTP_PRIORITY_NORMAL
Normal scheduling priority.

\def LUX_HTTP_PRIORITY_HIGH
High scheduling priority.

\def LUX_HTTP_PROTOCOL_UNKNOWN
The stack does not report the protocol.

\def LUX_HTTP_PROTOCOL_1_0
The response used HTTP/1.0.

\def LUX_HTTP_PROTOCOL_1_1
The response used HTTP/1.1.

\def LUX_HTTP_PROTOCOL_2
The response used HTTP/2.

\def LUX_HTTP_PROTOCOL_3
The response used HTTP/3.

\def LUX_HTTP_FAILURE_CONNECTION
The name lookup or the connection failed, or the connection broke.

\def LUX_HTTP_FAILURE_TIMEOUT
The connection or the transfer timed out.

\def LUX_HTTP_FAILURE_TLS
The TLS handshake or the certificate check failed.

\def LUX_HTTP_FAILURE_REDIRECT
A redirect was refused or the redirect limit was passed.

\def LUX_HTTP_FAILURE_INVALID_REQUEST
The stack cannot make this request, for example because it does not serve the URL.

\struct lux_http_header
One HTTP header as two byte strings.

\typedef lux_http_header
An HTTP header.

\var lux_http_header::name
The header name, not terminated.

\var lux_http_header::name_size
The number of bytes in the name.

\var lux_http_header::value
The header value, not terminated.

\var lux_http_header::value_size
The number of bytes in the value.

\struct lux_http_request
One request that the player asks the application's stack to make. It and everything it points to are valid until
`start` returns.

\typedef lux_http_request
A request description.

\var lux_http_request::struct_size
The size in bytes of the structure.

\var lux_http_request::method
One of the `LUX_HTTP_METHOD_*` values.

\var lux_http_request::request_class
One of the `LUX_HTTP_REQUEST_*` values.

\var lux_http_request::priority
One of the `LUX_HTTP_PRIORITY_*` values.

\var lux_http_request::url
The absolute URL, not terminated.

\var lux_http_request::url_size
The number of bytes in the URL.

\var lux_http_request::headers
The headers to send. Send them as they are; they may carry credentials.

\var lux_http_request::header_count
The number of headers.

\var lux_http_request::body
The body of a POST request.

\var lux_http_request::body_size
The number of bytes in the body.

\var lux_http_request::range_offset
The first byte asked for, when `has_range` is 1.

\var lux_http_request::range_length
The number of bytes asked for, when `has_range_length` is 1.

\var lux_http_request::has_range
1 when the request is for a byte range, which the stack sends as a `Range` header.

\var lux_http_request::has_range_length
1 when the range is bounded.

\var lux_http_request::include_credentials
1 when a browser-like stack may attach its cookies and stored credentials.

\var lux_http_request::allow_https_downgrade
1 when a redirect may move from HTTPS to HTTP.

\var lux_http_request::max_redirects
The most redirects to follow.

\var lux_http_request::connect_timeout_ms
The time to wait for a connection, including the TLS handshake.

\struct lux_http_response
The head of a response, after redirects. The player copies it during the call.

\typedef lux_http_response
A response head.

\var lux_http_response::struct_size
The size in bytes of the structure.

\var lux_http_response::status
The status code, from 200. Do not report interim responses or followed redirects.

\var lux_http_response::protocol
One of the `LUX_HTTP_PROTOCOL_*` values.

\var lux_http_response::buffered
1 when the stack holds the whole body before it delivers it, and 0 when it delivers each piece as it arrives.

\var lux_http_response::final_url
The URL after redirects. An empty value means the request URL.

\var lux_http_response::final_url_size
The number of bytes in the final URL.

\var lux_http_response::headers
The response headers.

\var lux_http_response::header_count
The number of headers.

\struct lux_http_transport
The functions through which the player uses an application's network stack.

\typedef lux_http_transport
An application HTTP transport.

\var lux_http_transport::struct_size
The size in bytes of the structure. It must cover `resume`.

\var lux_http_transport::user_data
The context passed to each function.

\var lux_http_transport::start
Starts one request.

\var lux_http_transport::cancel
Stops a request that the application has not ended. No further delivery is accepted.

\var lux_http_transport::pause
Stops reading the response until `resume`.

\var lux_http_transport::resume
Continues reading a paused response.

\var lux_http_transport::release
Optional. Releases `user_data` once the player no longer uses the table.

\fn lux_status lux_http_request_respond(lux_http_handle request, const lux_http_response* response)
Delivers the head of the response. Returns `LUX_STATUS_INVALID_ARGUMENT` for a malformed record, for a second head,
or for a refused redirect from HTTPS, which also cancels the request. Returns `LUX_STATUS_INVALID_HANDLE` when the
request has ended.

\fn lux_status lux_http_request_receive(lux_http_handle request, const uint8_t* data, size_t size)
Delivers the next piece of the body, which the player copies. Returns `LUX_STATUS_INVALID_ARGUMENT` before the head
and `LUX_STATUS_INVALID_HANDLE` when the request has ended.

\fn lux_status lux_http_request_finish(lux_http_handle request)
Ends a response that arrived in full. Returns `LUX_STATUS_INVALID_ARGUMENT` before the head and
`LUX_STATUS_INVALID_HANDLE` when the request has ended.

\fn lux_status lux_http_request_fail(lux_http_handle request, uint32_t failure)
Ends a request that failed, with one of the `LUX_HTTP_FAILURE_*` values. An HTTP error status is a response, not a
failure. Returns `LUX_STATUS_INVALID_ARGUMENT` for another value and `LUX_STATUS_INVALID_HANDLE` when the request
has ended.

\struct lux_event
One event pulled from a player queue.

\typedef lux_event
The event structure returned by polling.

\var lux_event::struct_size
The size in bytes of the event structure.

\var lux_event::type
The event type identifier.

\var lux_event::sequence
The event ordering sequence number.

\var lux_event::current_time
The playback time captured when the event was queued, in seconds.

\var lux_event::duration
The media duration captured when the event was queued, in seconds.

\var lux_event::error_code
The HTML MediaError code for error and warning events, or zero otherwise.

\struct lux_error_info
The HTML media error code and the message size.

\typedef lux_error_info
The error output structure.

\var lux_error_info::struct_size
The size in bytes of the error structure.

\var lux_error_info::code
The HTML media error code, or zero when no error is present.

\var lux_error_info::message_size
The required message size in bytes, excluding a trailing zero byte.

\struct lux_statistics
The per-player statistics snapshot and its available-value mask.

\typedef lux_statistics
The statistics snapshot structure.

\var lux_statistics::struct_size
The size in bytes of the statistics structure supplied by the caller.

\var lux_statistics::reserved
Reserved for future use and set to zero.

\var lux_statistics::present_mask
The bit mask identifying statistics with available values.

\var lux_statistics::average_initial_startup_time_s
The average initial startup time in seconds.

\var lux_statistics::startup_failures
The number of startup failures.

\var lux_statistics::playback_failure_percentage
The percentage of playback sessions that failed.

\var lux_statistics::average_playback_stalled_count
The average number of stalls per playback session.

\var lux_statistics::average_stalled_time_percentage
The percentage of watched time spent stalled.

\var lux_statistics::average_playback_bitrate_kbps
The average playback bitrate in kilobits per second.

\var lux_statistics::average_segment_bitrate_bps
The average segment bitrate in bits per second.

\var lux_statistics::rendition_switch_count
The number of rendition switches.

\var lux_statistics::dropped_frames
The number of dropped video frames.

\var lux_statistics::live_latency_ms
The latest live latency in milliseconds.

\var lux_statistics::display_width
The width in pixels of the box that shows the video, as the port reports it. Unstable diagnostic value, present when both display values are known.

\var lux_statistics::display_height
The height in pixels of the box that shows the video. Unstable diagnostic value, present when both display values are known.

\var lux_statistics::overload_height
The lowest video height at which the decoder chain overloaded during this load. Unstable diagnostic value, present only after an overload.

\var lux_statistics::rendition_cap_height
The height in pixels of the tallest rendition that the lowest height limit admits at the last automatic decision. Unstable diagnostic value, present only while a limit excludes a rendition.

\var lux_statistics::rendition_cap_reason
The `LUX_RENDITION_CAP_REASON_*` value naming the limit behind `rendition_cap_height`. Unstable diagnostic value, present with it.

\var lux_statistics::reserved_limits
Reserved. Always zero.

\var lux_statistics::playback_path
The `LUX_PLAYBACK_PATH_*` value of the path that the last load took. Unstable diagnostic value, present only after a load that selected a path.

\var lux_statistics::playback_path_reason
The `LUX_PLAYBACK_PATH_REASON_*` value that explains `playback_path`. Unstable diagnostic value, present with it.

\struct lux_ui_config
UI creation options.

\typedef lux_ui_config
The UI configuration structure.

\var lux_ui_config::struct_size
The size in bytes of the configuration structure, covering at least `right_to_left`.

\var lux_ui_config::layout
The layout of the renderer's surface, as a `LUX_UI_LAYOUT_*` value.

\var lux_ui_config::right_to_left
Set to 1 for a right-to-left interface locale or 0 for a left-to-right locale. Menus follow this direction.
The modes section reports the effective control bar direction after applying `ui.controls.rtl_layout`.

\var lux_ui_config::draws_theme_layout
Set to 1 when the renderer places its controls from the layout section. The UI then orders the controls and builds the
focus graph as the theme's layout says. With 0, also the value for a configuration that ends before this field, the
layout section stays inactive and the controls keep their slot arrangement. Only 0 and 1 are valid.

\struct lux_ui_contexts
What a renderer shows, so the theme resolves the matching token overlays. Every member except `struct_size` is zero for
a dark, standard contrast, desktop, full motion, standard dynamic range renderer.

\typedef lux_ui_contexts
The UI contexts structure.

\var lux_ui_contexts::struct_size
The size in bytes of the structure, covering at least `dynamic_range`.

\var lux_ui_contexts::scheme
The colour scheme, as a `LUX_UI_SCHEME_*` value. A theme that does not offer it keeps its default scheme.

\var lux_ui_contexts::contrast
The contrast preference, as a `LUX_UI_CONTRAST_*` value.

\var lux_ui_contexts::density
The device density, as a `LUX_UI_DENSITY_*` value.

\var lux_ui_contexts::motion
The motion preference, as a `LUX_UI_MOTION_*` value. The `ui.motion.reduce` setting overrides it when it is `always` or
`never`.

\var lux_ui_contexts::dynamic_range
The dynamic range of the display, as a `LUX_UI_DYNAMIC_RANGE_*` value.

\struct lux_ui_intent
One input for the UI state machine: a kind and its two scalar operands.

\typedef lux_ui_intent
The UI intent structure.

\var lux_ui_intent::struct_size
The size in bytes of the intent structure, covering at least `value`.

\var lux_ui_intent::kind
The intent kind, as a `LUX_UI_INTENT_*` value.

\var lux_ui_intent::argument
The integer operand, whose meaning and range depend on the kind. A kind that does not use it ignores it.

\var lux_ui_intent::reserved
Reserved for future use. Set it to zero.

\var lux_ui_intent::value
The floating-point operand, which must be finite for a kind that uses it. A kind that does not use it ignores it.

\struct lux_ui_ad_event
One event that the host's ad provider observed, reported so that the UI enters, follows and leaves ad mode.

\typedef lux_ui_ad_event
The UI ad event structure.

\var lux_ui_ad_event::struct_size
The caller-supplied size, at least `sizeof(lux_ui_ad_event)`.

\var lux_ui_ad_event::type
The event, as a `LUX_UI_AD_EVENT_*` value.

\var lux_ui_ad_event::flags
A combination of `LUX_UI_AD_FLAG_*` values. The two provider flags describe the provider and are read when a break or a
creative starts.

\var lux_ui_ad_event::pod_position
The position of the creative in its pod, counted from zero.

\var lux_ui_ad_event::pod_size
The number of creatives in the pod, or zero when the provider does not say.

\var lux_ui_ad_event::reserved
Set to zero.

\var lux_ui_ad_event::position_seconds
The position in the creative, read for `LUX_UI_AD_EVENT_PROGRESS`. A negative or non-finite value means unknown.

\var lux_ui_ad_event::skip_offset_seconds
The position from which the creative can be skipped, read for `LUX_UI_AD_EVENT_AD_START`. A negative or non-finite value
means that it cannot be skipped.

\struct lux_theme_registration
One theme bundle to register with a player, and what the app allows it to replace.

\typedef lux_theme_registration
The theme registration structure.

\var lux_theme_registration::struct_size
The size in bytes of the structure, covering at least `expected_digest_size`.

\var lux_theme_registration::flags
A combination of `LUX_THEME_REGISTRATION_*` values, or zero.

\var lux_theme_registration::bundle
The bytes of a `.lux` theme bundle. The call copies what it keeps, so the buffer can be released when it returns.

\var lux_theme_registration::bundle_size
The number of bytes at `bundle`, which is not zero.

\var lux_theme_registration::expected_digest
The SHA-256 digest that the bundle must have, as 64 hexadecimal digits in either case, or null to accept any bundle.
The bundle is hashed before it is parsed.

\var lux_theme_registration::expected_digest_size
The number of bytes at `expected_digest`, which is zero when that is null and not zero otherwise. An empty digest is
refused, so that a digest the app lost does not turn the check off.

\struct lux_ui_frame
The result of taking a frame: the section versions of the pinned snapshot and the sections that changed.

\typedef lux_ui_frame
The UI frame structure.

\var lux_ui_frame::struct_size
The caller-supplied size. It covers the header and the first `n` entries of `section_versions`, where `n` is at least
`LUX_UI_VIEW_MODEL_SECTION_COUNT` and at most `LUX_UI_SECTION_COUNT`. A renderer built against an earlier section count
passes the size of its own structure.

\var lux_ui_frame::changed_sections
A bit mask in which bit `s` is set when the version of section `s` differs from the previous take. Only the sections that
`struct_size` covers appear. The first take sets the bit of every section.

\var lux_ui_frame::now_us
The UI clock at the take, in microseconds.

\var lux_ui_frame::section_versions
The version of each section in the pinned snapshot, indexed by the `LUX_UI_SECTION_*` values.

\struct lux_caption_frame
The result of taking a caption frame: the version of the pinned caption document and what it holds.

\typedef lux_caption_frame
The caption frame structure.

\var lux_caption_frame::struct_size
The caller-supplied size, at least the offset of `cue_count` plus its size.

\var lux_caption_frame::changed
1 when the version differs from the previous take, otherwise 0. The first take reports 1.

\var lux_caption_frame::version
The version of the pinned document. It starts at 1 and increases whenever the showing cues, their content or the
resolved caption preferences change.

\var lux_caption_frame::showing
The number of text tracks of kind captions or subtitles whose mode is showing.

\var lux_caption_frame::cue_count
The number of text cues in the pinned document.

\struct lux_ui_effect
One host effect: a request from the UI that only the host platform or the app can perform.

\typedef lux_ui_effect
The host effect structure.

\var lux_ui_effect::struct_size
The caller-supplied size, at least `sizeof(lux_ui_effect)`. Polling leaves it unchanged.

\var lux_ui_effect::kind
The effect kind, as a `LUX_UI_EFFECT_*` value.

\var lux_ui_effect::sequence
The sequence number the UI state machine gave the effect. A later effect has a larger number.

\var lux_ui_effect::presentation
The requested `LUX_UI_PRESENTATION_*` mode for `LUX_UI_EFFECT_REQUEST_PRESENTATION`, and zero for the other kinds.

\var lux_ui_effect::enabled
1 to start mirroring captions and 0 to stop when the kind is `LUX_UI_EFFECT_SET_CAPTION_MIRRORING`. Zero for the other
kinds.

\def LUX_STATUS_OK
The call succeeded.

\def LUX_STATUS_INVALID_ARGUMENT
The caller supplied an invalid argument, structure size or setting value.

\def LUX_STATUS_INVALID_HANDLE
The handle is zero, stale or does not identify a live player.

\def LUX_STATUS_UNSUPPORTED
The requested ABI revision or operation is not available.

\def LUX_STATUS_BUFFER_TOO_SMALL
The output buffer does not have the required capacity.

\def LUX_STATUS_WRONG_THREAD
The call was made from a thread other than the player's owner thread.

\def LUX_EVENT_LOADSTART
The media load algorithm started.

\def LUX_EVENT_PROGRESS
The player received media data.

\def LUX_EVENT_SUSPEND
The player suspended resource fetching.

\def LUX_EVENT_ABORT
The media load was aborted.

\def LUX_EVENT_ERROR
A fatal media error occurred.

\def LUX_EVENT_EMPTIED
The media element was emptied.

\def LUX_EVENT_STALLED
Fetching media data stalled.

\def LUX_EVENT_LOADEDMETADATA
Media metadata became available.

\def LUX_EVENT_LOADEDDATA
The first media data became available.

\def LUX_EVENT_CANPLAY
Playback can begin.

\def LUX_EVENT_CANPLAYTHROUGH
Playback can continue to the end without buffering.

\def LUX_EVENT_PLAYING
Playback started or resumed.

\def LUX_EVENT_WAITING
Playback is waiting for media data.

\def LUX_EVENT_SEEKING
A seek started.

\def LUX_EVENT_SEEKED
A seek completed.

\def LUX_EVENT_ENDED
Playback reached the end.

\def LUX_EVENT_DURATIONCHANGE
The media duration changed.

\def LUX_EVENT_TIMEUPDATE
The playback position changed.

\def LUX_EVENT_PLAY
A play request started.

\def LUX_EVENT_PAUSE
Playback was paused.

\def LUX_EVENT_RATECHANGE
The playback rate changed.

\def LUX_EVENT_RESIZE
The video dimensions changed.

\def LUX_EVENT_VOLUMECHANGE
The volume or muted state changed.

\def LUX_EVENT_WARNING
A degraded media error was reported.

\def LUX_EVENT_LIVEEDGECHANGE
The live-edge state reported by `lux_player_is_at_live_edge` changed.

\def LUX_TEXT_TRACK_SUBTITLES
Subtitle text-track kind.

\def LUX_TEXT_TRACK_CAPTIONS
Caption text-track kind.

\def LUX_TEXT_TRACK_DESCRIPTIONS
Audio-description text-track kind.

\def LUX_TEXT_TRACK_CHAPTERS
Chapter text-track kind.

\def LUX_TEXT_TRACK_METADATA
Metadata text-track kind.

\def LUX_TEXT_TRACK_DISABLED
Disabled text-track mode.

\def LUX_TEXT_TRACK_HIDDEN
Hidden text-track mode.

\def LUX_TEXT_TRACK_SHOWING
Showing text-track mode.

\def LUX_PRELOAD_NONE
Do not preload media data.

\def LUX_PRELOAD_METADATA
Preload metadata only.

\def LUX_PRELOAD_AUTO
Allow automatic preloading.

\def LUX_CAN_PLAY_TYPE_NONE
The media type cannot be played. SDKs present it as the empty string of `HTMLMediaElement.canPlayType()`.

\def LUX_CAN_PLAY_TYPE_MAYBE
The media type might be playable. SDKs present it as `"maybe"`.

\def LUX_CAN_PLAY_TYPE_PROBABLY
The media type is probably playable. SDKs present it as `"probably"`.

\def LUX_TIME_RANGES_BUFFERED
Select the buffered time ranges.

\def LUX_TIME_RANGES_SEEKABLE
Select the seekable time ranges.

\def LUX_STATISTIC_AVERAGE_INITIAL_STARTUP_TIME
Select average initial startup time in the statistics presence mask.

\def LUX_STATISTIC_STARTUP_FAILURES
Select startup failures in the statistics presence mask.

\def LUX_STATISTIC_PLAYBACK_FAILURE_PERCENTAGE
Select playback failure percentage in the statistics presence mask.

\def LUX_STATISTIC_AVERAGE_PLAYBACK_STALLED_COUNT
Select average playback stalled count in the statistics presence mask.

\def LUX_STATISTIC_AVERAGE_STALLED_TIME_PERCENTAGE
Select average stalled time percentage in the statistics presence mask.

\def LUX_STATISTIC_AVERAGE_PLAYBACK_BITRATE
Select average playback bitrate in the statistics presence mask.

\def LUX_STATISTIC_AVERAGE_SEGMENT_BITRATE
Select average segment bitrate in the statistics presence mask.

\def LUX_STATISTIC_RENDITION_SWITCH_COUNT
Select rendition switch count in the statistics presence mask.

\def LUX_STATISTIC_DROPPED_FRAMES
Select dropped frames in the statistics presence mask.

\def LUX_STATISTIC_LIVE_LATENCY
Select live latency in the statistics presence mask.

\def LUX_STATISTIC_DISPLAY_WIDTH
Select display width in the statistics presence mask.

\def LUX_STATISTIC_DISPLAY_HEIGHT
Select display height in the statistics presence mask.

\def LUX_STATISTIC_OVERLOAD_HEIGHT
Select overload height in the statistics presence mask.

\def LUX_STATISTIC_RENDITION_CAP_HEIGHT
Select rendition cap height in the statistics presence mask.

\def LUX_STATISTIC_RENDITION_CAP_REASON
Select rendition cap reason in the statistics presence mask.

\def LUX_RENDITION_CAP_REASON_DISPLAY
The display box caps the rendition height.

\def LUX_RENDITION_CAP_REASON_DECODE
A decoder overload caps the rendition height.

\def LUX_RENDITION_CAP_REASON_SETTING
The `abr.max_height` setting caps the rendition height.

\def LUX_STATISTIC_PLAYBACK_PATH
Select playback path in the statistics presence mask.

\def LUX_STATISTIC_PLAYBACK_PATH_REASON
Select playback path reason in the statistics presence mask.

\def LUX_PLAYBACK_PATH_PIPELINE
The sample-buffer pipeline took the load.

\def LUX_PLAYBACK_PATH_URL_PLAYER
The platform URL player took the load.

\def LUX_PLAYBACK_PATH_REASON_DEFAULT
`playback.path` is `auto` and nothing required the URL player.

\def LUX_PLAYBACK_PATH_REASON_REQUESTED
`playback.path` named the path.

\def LUX_PLAYBACK_PATH_REASON_EXTERNAL_PLAYBACK
The load needed external playback.

\def LUX_PLAYBACK_PATH_REASON_INTERSTITIALS
The load needed HLS interstitials.

\def LUX_PLAYBACK_PATH_REASON_NO_URL_PLAYER
The port declares no URL player.

\def LUX_PLAYBACK_PATH_REASON_UNSUPPORTED_SOURCE
The URL player cannot play the source type.

\def LUX_UI_VIEW_MODEL_SECTION_COUNT
The number of view model sections, which are the first entries of `lux_ui_frame::section_versions`. The sections that
the theme adds follow them, then the layout, progress and size sections.

\def LUX_UI_SECTION_COUNT
The number of UI sections, which is the length of `lux_ui_frame::section_versions`. A renderer built against an earlier
count passes a smaller `struct_size` and does not see the sections it does not know.

\def LUX_TIMED_METADATA_EMSG
The `lux_timed_metadata::kind` of an `emsg` box from fragmented MP4 or DASH.

\def LUX_TIMED_METADATA_ID3
The `lux_timed_metadata::kind` of an ID3 tag from MPEG-TS, packed audio or an `emsg` box that carries ID3.

\def LUX_AD_RESTRICTION_SEEK
The `lux_ad_restriction::kind` of a forward seek that a skip-restricted break refused.

\def LUX_AD_RESTRICTION_PLAYBACK_RATE
The `lux_ad_restriction::kind` of a playback rate above 1 that a skip-restricted break refused.

\def LUX_UI_LAYOUT_DESKTOP
Desktop UI layout. A direction seeks or changes the volume while no control is focused.

\def LUX_UI_LAYOUT_MOBILE
Mobile UI layout.

\def LUX_UI_LAYOUT_TV
TV UI layout. A direction shows the controls and focuses one of them while no control is focused.

\def LUX_UI_SECTION_CONTROLS
Select the controls section: the ordered list of controls with their states.

\def LUX_UI_SECTION_MENU
Select the menu section: the menu tree, the open path, and the highlighted item.

\def LUX_UI_SECTION_SEEK_BAR
Select the seek bar section: the playhead, the duration, the seekable window, the buffered ranges, and the scrub.

\def LUX_UI_SECTION_FOCUS
Select the focus section: the focus target, the restore target, and the edges between controls.

\def LUX_UI_SECTION_ANNOUNCEMENTS
Select the announcements section: the queue of announcements with their politeness.

\def LUX_UI_SECTION_MODES
Select the modes section: the playback phase, the spinner, the error, the chrome, ad mode, the presentation mode, the
picture-in-picture state, the layout, and the direction.

\def LUX_UI_SECTION_THEME_PALETTE
Select the theme palette section: the identity of the resolved theme, the palette it was resolved in, the contexts and
the option values.

\def LUX_UI_SECTION_THEME_TOKENS
Select the theme tokens section: the value of every token of the resolved theme, keyed by token name, with every colour
in the selected palette.

\def LUX_UI_SECTION_THEME_ICONS
Select the theme icons section: the path commands and attributes of every replaceable icon and of every decoration of the
theme.

\def LUX_UI_SECTION_THEME_ANIMATIONS
Select the theme animations section: the tracks and keyframes of every animation slot that the theme fills in the active
motion context, with every colour in the selected palette.

\def LUX_UI_SECTION_THEME_SURFACES
Select the theme surfaces section: every surface and filter stack of the theme, with every colour in the selected palette.

\def LUX_UI_SECTION_THEME_FONTS
Select the theme fonts section: the family name and faces of every font the theme ships, with the bytes of each face in
base64. It is numbered after `LUX_UI_SECTION_PROGRESS`, because a section number is only ever appended. It does not
change with the palette or the contexts.

\def LUX_UI_SECTION_LAYOUT
The `layout` section of the view model: the regions, rows and items of the theme layout in use.

\def LUX_UI_SECTION_PROGRESS
The `progress` section of the view model: the track, time display and idle state.

\def LUX_UI_SECTION_SIZE
Select the size section: whether the preferred aspect ratio applies, the sizing mode, whether the ratio is latched from the
picture, and the ratio as two integers. It follows the progress section so that the numbers of the earlier sections stay
as they were.

\def LUX_UI_SECTION_ANIMATION
The `animation` section of the view model: the slot animations that have started and the loops that are running. The
tracks of each slot are in the theme animations section.

\def LUX_UI_GAMUT_SRGB
The renderer shows sRGB only.

\def LUX_UI_GAMUT_DISPLAY_P3
The display and the renderer show Display P3.

\def LUX_UI_GAMUT_REC2020
The display and the renderer show Rec. 2020.

\def LUX_UI_SCHEME_DARK
The dark colour scheme.

\def LUX_UI_SCHEME_LIGHT
The light colour scheme.

\def LUX_UI_CONTRAST_STANDARD
Standard contrast.

\def LUX_UI_CONTRAST_HIGH
High contrast.

\def LUX_UI_DENSITY_DESKTOP
The desktop density.

\def LUX_UI_DENSITY_PHONE
The phone density.

\def LUX_UI_DENSITY_TABLET
The tablet density.

\def LUX_UI_DENSITY_TV
The television density.

\def LUX_UI_MOTION_FULL
Full motion.

\def LUX_UI_MOTION_REDUCED
Reduced motion.

\def LUX_UI_DYNAMIC_RANGE_SDR
A standard dynamic range display.

\def LUX_UI_DYNAMIC_RANGE_HDR
A high dynamic range display.

\def LUX_UI_AD_EVENT_BREAK_START
A linear ad break started and the content is held. The UI enters ad mode.

\def LUX_UI_AD_EVENT_AD_START
A creative of the break started. It carries the pod position and the skip offset.

\def LUX_UI_AD_EVENT_PROGRESS
The creative advanced. It drives the skip countdown.

\def LUX_UI_AD_EVENT_SKIPPABLE_STATE_CHANGE
The creative became skippable, when `LUX_UI_AD_FLAG_SKIPPABLE` is set.

\def LUX_UI_AD_EVENT_PAUSE
The creative paused.

\def LUX_UI_AD_EVENT_RESUME
The creative resumed.

\def LUX_UI_AD_EVENT_BREAK_END
The break ended. The UI leaves ad mode.

\def LUX_UI_AD_FLAG_SKIPPABLE
The creative can be skipped now.

\def LUX_UI_AD_FLAG_PROVIDER_RENDERS_UI
The provider draws its own ad controls, so the UI draws only the ad band.

\def LUX_UI_AD_FLAG_PROVIDER_OWNS_SKIP
The provider draws its own Skip control.

\def LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE
The bundle may replace a registered bundle of the same identifier that has a higher version.

\def LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE
The bundle may replace a theme that the build embeds. Bundles are not signed yet, so one registered bundle may replace
another of the same identifier without this flag.

\def LUX_UI_PRESENTATION_INLINE
Inline presentation mode.

\def LUX_UI_PRESENTATION_FULLSCREEN
Fullscreen presentation mode.

\def LUX_UI_PRESENTATION_PICTURE_IN_PICTURE
Picture-in-picture presentation mode.

\def LUX_UI_DIRECTION_UP
Up direction.

\def LUX_UI_DIRECTION_DOWN
Down direction.

\def LUX_UI_DIRECTION_LEFT
Left direction.

\def LUX_UI_DIRECTION_RIGHT
Right direction.

\def LUX_UI_SLOT_PROGRESS
Places a custom control in the progress row, beside the seek bar.

\def LUX_UI_SLOT_LEADING
Places a custom control in the leading group of the control bar.

\def LUX_UI_SLOT_TRAILING
Places a custom control in the trailing group of the control bar.

\def LUX_UI_TRISTATE_OFF
Turns a custom control's field off: hidden, disabled or not pressed.

\def LUX_UI_TRISTATE_ON
Turns a custom control's field on: visible, enabled or pressed.

\def LUX_UI_TRISTATE_UNCHANGED
Leaves a custom control's field as it is.

\def LUX_UI_EFFECT_REQUEST_PRESENTATION
Asks the host to enter the mode in `lux_ui_effect::presentation`. The host reports the mode the platform reaches with
`lux_ui_notify_presentation`.

\def LUX_UI_EFFECT_BACK_TO_APP
Asks the host to leave the player, as a TV back key does.

\def LUX_UI_EFFECT_CUSTOM_ACTION
Asks the host to run the app's handler for a custom control. The text payload is the control's name.

\def LUX_UI_EFFECT_MENU_CHOICE
Asks the host to handle a menu item that the UI does not apply itself. The text payload is the item identifier.

\def LUX_UI_EFFECT_SKIP_AD
Asks the host to have the ad provider skip the ad.

\def LUX_UI_EFFECT_SET_CAPTION_MIRRORING
Asks the host to mirror captions to native text tracks when `lux_ui_effect::enabled` is 1, or to stop when it is 0.

\def LUX_UI_EFFECT_AD_CLICK_THROUGH
Asks the host to have the ad provider register a click on the ad. The effect carries no URL: the provider's click
event names the page to open.

\def LUX_UI_EFFECT_AD_PAUSE
Asks the ad provider to pause the current creative.

\def LUX_UI_EFFECT_AD_RESUME
Asks the ad provider to resume the current creative.

\def LUX_UI_INTENT_TOGGLE_PLAY
Asks to play when paused, or to pause when playing. It uses no operand.

\def LUX_UI_INTENT_PLAY
Asks to play. It uses no operand.

\def LUX_UI_INTENT_PAUSE
Asks to pause. It uses no operand.

\def LUX_UI_INTENT_SEEK_STEPS
Asks to seek by the signed number of steps in `argument`, where a negative number seeks backwards. A step is the
`ui.controls.seek_step_ms` setting.

\def LUX_UI_INTENT_SEEK_TO_FRACTION
Asks to seek to the fraction of the seek bar in `value`, from 0 to 1. The UI clamps a finite value outside that range.

\def LUX_UI_INTENT_SCRUB_BEGIN
Asks to start a scrub at the fraction of the seek bar in `value`, from 0 to 1. The UI clamps a finite value outside
that range.

\def LUX_UI_INTENT_SCRUB_MOVE
Asks to move the scrub to the fraction of the seek bar in `value`, from 0 to 1. The UI clamps a finite value outside
that range.

\def LUX_UI_INTENT_SCRUB_END
Asks to end the scrub with a precise seek to its position. It uses no operand.

\def LUX_UI_INTENT_SCRUB_CANCEL
Asks to end the scrub without that final seek. It uses no operand.

\def LUX_UI_INTENT_SET_VOLUME
Asks to set the volume to `value`, from 0 to 1. The UI clamps a finite value outside that range.

\def LUX_UI_INTENT_VOLUME_STEPS
Asks to change the volume by the signed number of steps in `argument`, where a negative number lowers it. A step is the
`ui.controls.volume_step` setting.

\def LUX_UI_INTENT_TOGGLE_MUTE
Asks to toggle mute. It uses no operand.

\def LUX_UI_INTENT_TOGGLE_FULLSCREEN
Asks to toggle fullscreen; the UI emits `LUX_UI_EFFECT_REQUEST_PRESENTATION`. It uses no operand.

\def LUX_UI_INTENT_SHOW_CONTROLS
Asks to show the controls. It uses no operand.

\def LUX_UI_INTENT_HIDE_CONTROLS
Asks to hide the controls, which stay shown while the menu is open or a scrub is active. It uses no operand.

\def LUX_UI_INTENT_TOGGLE_CONTROLS
Asks to hide the controls when they are shown, or to show them when they are hidden, as a tap does. It uses no
operand.

\def LUX_UI_INTENT_POINTER_ACTIVITY
Reports pointer activity, which counts as activity for showing and auto-hiding the controls. It uses no operand.

\def LUX_UI_INTENT_POINTER_ENTERED
Reports that the pointer is over the controls, which keeps them shown. It uses no operand.

\def LUX_UI_INTENT_POINTER_LEFT
Reports that the pointer left the controls, which stops keeping them shown. It uses no operand.

\def LUX_UI_INTENT_NAVIGATE
Asks to navigate in the `LUX_UI_DIRECTION_*` direction in `argument`. The UI resolves it from its state to a menu move,
a slider adjustment, a focus move, or a shortcut.

\def LUX_UI_INTENT_BACK
Asks to go back: the UI closes one menu level, or else hides the controls, or else emits `LUX_UI_EFFECT_BACK_TO_APP`.
It uses no operand.

\def LUX_UI_INTENT_ACTIVATE_FOCUSED
Asks to activate the highlighted menu item when the menu is open, or else the focused control. It uses no operand.

\def LUX_UI_INTENT_ACTIVATE
Asks to activate the control whose `control_id` from the controls section is in `argument`, from 1 to 65535.

\def LUX_UI_INTENT_FOCUS_CONTROL
Reports that the platform moved focus to the control whose `control_id` from the controls section is in `argument`,
from 1 to 65535. The UI accepts it for a focusable control and otherwise keeps its own target.

\def LUX_UI_INTENT_FOCUS_TRAVERSE
Asks to move focus through the controls in order. `argument` is 0 for forwards or 1 for backwards.

\def LUX_UI_INTENT_FOCUS_CHROME
Asks to focus the controls: the restore target when it is focusable, or else the primary control. It uses no operand.

\def LUX_UI_INTENT_MOVE_FOCUS
Asks to move focus from the focused control along its edge in the `LUX_UI_DIRECTION_*` direction in `argument`.

\def LUX_UI_INTENT_OPEN_MENU
Asks to open the settings menu. It uses no operand.

\def LUX_UI_INTENT_MENU_NAVIGATE
Asks to move through the open menu in the `LUX_UI_DIRECTION_*` direction in `argument`.

\def LUX_UI_INTENT_MENU_BACK
Asks to leave the open menu level, which closes the menu at its root. It uses no operand.

\def LUX_UI_INTENT_MENU_ACTIVATE
Asks to activate the highlighted menu item. It uses no operand.

\def LUX_UI_INTENT_MENU_PICK
Asks to highlight and activate the item at the index in `argument`, 0 or more, in the open menu level, as a pointer
does. An index past the end of the level changes nothing.

\def LUX_UI_INTENT_SKIP_AD
Asks to skip the ad; the UI emits `LUX_UI_EFFECT_SKIP_AD` when its skip control is enabled. It uses no operand.

\def LUX_UI_INTENT_ACTIVATE_CUSTOM
Asks to activate the custom control whose `control_id` from the controls section is in `argument`, from 1 to 65535.
The UI emits `LUX_UI_EFFECT_CUSTOM_ACTION`.

\def LUX_UI_INTENT_PASS_BACK
Asks to pass a back press to the app; the UI emits `LUX_UI_EFFECT_BACK_TO_APP`. It uses no operand.

\def LUX_UI_INTENT_ENTER_PIP
Asks to enter picture-in-picture. The UI emits `LUX_UI_EFFECT_REQUEST_PRESENTATION`, or holds the request until the end
of an ad break. It uses no operand.

\def LUX_UI_INTENT_EXIT_PIP
Asks to leave picture-in-picture for the mode it interrupted, or to cancel a held request. It uses no operand.

\def LUX_UI_INTENT_TOGGLE_PIP
Asks to leave picture-in-picture when in it, or to cancel a held request, or else to enter. It uses no operand.

\def LUX_UI_INTENT_CANCEL_PIP
Asks to cancel a held picture-in-picture request. It uses no operand.

\def LUX_UI_INTENT_APP_BACKGROUNDED
Reports that the app or tab went to the background. The UI then enters picture-in-picture as
`LUX_UI_INTENT_ENTER_PIP` does when `ui.pip.auto_enter` is on and media is playing. It uses no operand.

\def LUX_UI_INTENT_APP_FOREGROUNDED
Reports that the app or tab returned to the foreground, which drops a held picture-in-picture request that was
automatic. It uses no operand.

\def LUX_UI_INTENT_TOGGLE_CAPTIONS
Asks to hide the showing subtitle or caption track, or to show the one shown last, or the first when none was. It does
nothing when the player has no such track. It uses no operand.

\def LUX_UI_INTENT_SEEK_TO_LIVE
Asks the player to seek to the live edge of a live presentation. The `live` control sends it when it is visible and
enabled. It uses no operand.

\def LUX_UI_INTENT_AD_CLICK_THROUGH
Asks to open the advertiser's page for the ad; the UI emits `LUX_UI_EFFECT_AD_CLICK_THROUGH` when its
`ad_learn_more` control is enabled. It uses no operand.

\def LUX_UI_INTENT_POINTER_TRACK_DISTANCE
Reports the distance in logical pixels from the pointer to the progress track, for a theme whose `ui.progress.wake` is
`hover` or `proximity`. It uses the `value` operand: zero or less means the pointer is over the track. A `POINTER_LEFT`
intent clears it. The value must be finite.

\def LUX_UI_INTENT_CYCLE_TIME_MODE
Asks to advance the time display to the next mode in `ui.time.toggle`, wrapping at the end. It does nothing when that
setting is empty. It uses no operand.

\fn uint32_t lux_c_api_version(void)
Returns the ABI version implemented by the library.

\fn lux_status lux_negotiate_version(lux_version_info* info)
Checks the requested ABI version and reports the supported version.

\fn lux_status lux_player_create(const lux_player_config* config, lux_handle* player)
Creates a player and writes its handle.

\fn lux_status lux_player_destroy(lux_handle player)
Destroys the player and invalidates its handle.

\fn lux_status lux_player_get_source(lux_handle player, char* source, size_t* source_size)
Reads the source URL into a caller-supplied buffer.

\fn lux_status lux_player_set_source(lux_handle player, const char* source, size_t source_size)
Sets the source URL from a pointer and byte count. A zero byte count sets the empty source, with or without a
pointer, and the player then reports `loadstart` and `error` as a media element does for an empty `src`.

\fn lux_status lux_player_load(lux_handle player)
Runs the player's load algorithm.

\fn lux_status lux_player_play(lux_handle player)
Requests playback.

\fn lux_status lux_player_pause(lux_handle player)
Pauses playback.

\fn lux_status lux_player_fast_seek(lux_handle player, double seconds)
Requests a fast seek to the specified time in seconds.

\fn lux_status lux_player_can_play_type(lux_handle player, const char* type, size_t type_size, uint32_t* result)
Writes the support level for a media type to `result` as `LUX_CAN_PLAY_TYPE_NONE`, `LUX_CAN_PLAY_TYPE_MAYBE` or
`LUX_CAN_PLAY_TYPE_PROBABLY`. A caller treats a value it does not know as `LUX_CAN_PLAY_TYPE_NONE`.

\fn lux_status lux_player_get_paused(lux_handle player, uint8_t* paused)
Reads whether playback is paused.

\fn lux_status lux_player_get_ended(lux_handle player, uint8_t* ended)
Reads whether playback reached the end and looping is off.

\fn lux_status lux_player_get_autoplay(lux_handle player, uint8_t* autoplay)
Reads the autoplay flag.

\fn lux_status lux_player_set_autoplay(lux_handle player, uint8_t autoplay)
Sets the autoplay flag.

\fn lux_status lux_player_get_loop(lux_handle player, uint8_t* loop)
Reads the loop flag.

\fn lux_status lux_player_set_loop(lux_handle player, uint8_t loop)
Sets the loop flag.

\fn lux_status lux_player_get_duration(lux_handle player, double* seconds)
Reads the duration in seconds.

\fn lux_status lux_player_get_preload(lux_handle player, uint32_t* preload)
Reads the preload mode.

\fn lux_status lux_player_set_preload(lux_handle player, uint32_t preload)
Sets the preload mode.

\fn lux_status lux_player_get_default_playback_rate(lux_handle player, double* rate)
Reads the default playback rate.

\fn lux_status lux_player_set_default_playback_rate(lux_handle player, double rate)
Sets the default playback rate.

\fn lux_status lux_player_get_preserves_pitch(lux_handle player, uint8_t* preserves_pitch)
Reads whether pitch is preserved during rate changes.

\fn lux_status lux_player_set_preserves_pitch(lux_handle player, uint8_t preserves_pitch)
Sets whether pitch is preserved during rate changes.

\fn lux_status lux_player_get_time_ranges(lux_handle player, uint32_t kind, size_t* count)
Returns the number of buffered or seekable time ranges.

\fn lux_status lux_player_get_time_range(lux_handle player, uint32_t kind, size_t index, double* start, double* end)
Reads a buffered or seekable time range in seconds.

\fn lux_status lux_player_get_start_date(lux_handle player, int64_t* unix_milliseconds, uint8_t* available)
Reads the wall-clock date that `currentTime` zero maps to.

The date is in milliseconds since the Unix epoch, rounded towards earlier times. Both outputs are required. `available`
is 1 when the timeline has a wall-clock mapping and 0 otherwise, and then `unix_milliseconds` is 0. The call succeeds
when no date is available. HTML represents that case as an invalid `Date`.

\fn lux_status lux_player_date_at(lux_handle player, double seconds, int64_t* unix_milliseconds, uint8_t* available)
Reads the wall-clock date of a position on the media timeline.

The position is a `currentTime` value in seconds. The outputs follow `lux_player_get_start_date`. An invalid position
or one outside the loaded timeline reports no date and still returns `LUX_STATUS_OK`.

\fn lux_status lux_player_seek_to_live(lux_handle player, uint8_t* seeked)
Seeks to the live position of a live presentation.

`seeked` is required. It is 1 when a seek to the live position was started and 0 when the presentation is not live,
and the call succeeds in both cases. The playhead moves as for `lux_player_set_current_time`.

\fn lux_status lux_player_is_at_live_edge(lux_handle player, uint8_t* at_live_edge)
Reads whether the playhead is at the live edge as zero or one.

`at_live_edge` is required. It is 0 when the presentation is not live. A change is announced by
`LUX_EVENT_LIVEEDGECHANGE`.

\fn lux_status lux_player_get_live_latency(lux_handle player, double* seconds, uint8_t* available)
Reads the distance in seconds from the playhead to the live edge. For a DASH stream whose segments can be fetched
before they are complete, the distance is measured from the synchronised wall clock.

Both outputs are required. `available` is 1 for a live presentation and 0 otherwise, and then `seconds` is 0. The call
succeeds when no latency is available.

\fn lux_status lux_player_get_target_latency(lux_handle player, double* seconds, uint8_t* available)
Reads the distance in seconds from the live position to the live edge, or to the synchronised wall clock where
`lux_player_get_live_latency` is measured from it.

The outputs follow `lux_player_get_live_latency`. The value is read-only; the `live.target_latency_ms` setting changes
it for the next load.

\fn lux_status lux_player_get_content_time(lux_handle player, double* seconds)
Reads the position in seconds on the content timeline, without inserted ad time.

Without stitched ad breaks, and on a live stream, the value equals the current time, also inside a break. On an
on-demand stream, inside a break it is the content position where the break starts.

\fn lux_status lux_player_seek_to_content_time(lux_handle player, double seconds, uint8_t* seeked)
Seeks to a position on the content timeline, such as a stored resume position.

`seconds` must be finite and `seeked` is required. The player maps the content time to the current time through the
ad breaks, landing after a break that sits at that content time, and then seeks as for `lux_player_set_current_time`,
so a crossed break can play first. `seeked` is 1 when the seek started and 0 when the player refused it, for example
during a break that restricts skipping, and the call succeeds in both cases.

\fn lux_status lux_player_set_stitched_ad_breaks(lux_handle player, const lux_stitched_ad_break* breaks, size_t count, const char* ids, size_t ids_size, uint8_t* accepted)
Replaces the server-stitched ad breaks of the current source.

`breaks` holds `count` records whose identifiers are stored in `ids` back to back, without terminators; the `id_size`
fields must add up to `ids_size`. Every record must have the same `struct_size`; the distance between records is that
size rounded up to the record's alignment, so a size without tail padding also works. A caller built against an older
header that ends the record after `duration` still works, and then the break has no skip control or restrictions. A
zero count clears the breaks. `accepted` receives 1 when the player took the list
and 0 when it rejected it, for example for overlapping breaks or non-finite times, and then the previous breaks stay.
Loading a new source clears the breaks.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output, a null array with a non-zero count, an undersized record,
records of different sizes, a flag other than 0 or 1, identifier sizes that do not add up to `ids_size` or a null
buffer with a non-zero size. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and
`LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_set_server_guided_ad_breaks(lux_handle player, const lux_server_guided_ad_break* breaks, size_t count, const char* ids, size_t ids_size, uint8_t* accepted)
Replaces the server-guided breaks that the current stream plays in place.

The records and identifiers follow the layout of lux_player_set_stitched_ad_breaks(). While breaks are set, the
current time, duration, seekable range and event state report content time, and a seek takes content time
([ADR-0048](../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md)). `accepted`
receives 1 when the player took the list and 0 when it rejected it, for example for a negative or non-finite time or a
break inside content an earlier one replaces, and then the previous breaks stay. A zero count clears the breaks.
Setting breaks of one ad model replaces those of the others, and loading a new source clears them.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output, a null array with a non-zero count, an undersized record,
records of different sizes, a flag other than 0 or 1, identifier sizes that do not add up to `ids_size` or a null buffer with a
non-zero size. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off
the owner thread.

\fn lux_status lux_player_set_client_side_ad_breaks(lux_handle player, const lux_client_side_ad_break* breaks, size_t count, const char* ids, size_t ids_size, uint8_t* accepted)
Replaces the client-side breaks of the current source, such as the breaks of a VMAP schedule.

The records and identifiers follow the layout of lux_player_set_stitched_ad_breaks(). The breaks appear in
lux_player_ad_break_at() for seek bar markers, and the current time, duration and seeks are unchanged, because
client-side ads play outside the content. `accepted` receives 1 when the player took the list and 0 when it rejected
it, for a negative or NaN time or a repeated identifier, and then the previous breaks stay. A zero count clears the
breaks. Setting breaks ends the reported break, replaces the breaks of the other ad models, and loading a new source
clears them.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output, a null array with a non-zero count, an undersized record,
identifier sizes that do not add up to `ids_size` or a null buffer with a non-zero size. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_report_client_side_ad_break(lux_handle player, const char* id, size_t id_size, double time, uint8_t* accepted)
Reports the client-side break that the ad integration plays and the seconds since its start.

Until lux_player_end_client_side_ad_break(), lux_player_get_current_ad_break() returns that break and
lux_player_get_current_ad_break_time() returns `time`. `accepted` receives 1 when the player took the report and 0
when no client-side break has the identifier or `time` is negative or not finite.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output or a null identifier with a non-zero size. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_end_client_side_ad_break(lux_handle player)
Reports that the client-side break has finished, so lux_player_get_current_ad_break() reports no break again.

Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_set_ad_time_mapping(lux_handle player, const lux_ad_time_mapping* mapping)
Sets the time mapping of an ad provider that maps the stream itself, such as the IMA DAI stream manager, or removes
it when `mapping` is null.

While `has_mapping` returns 1, the mapping's content times and previous break win over the stitched break table for
lux_player_get_content_time(), lux_player_get_current_ad_break() and lux_player_get_current_ad_break_time(). The
player copies the record and calls the functions on the owner thread, during the lux_player_* call that needs them.
They must not call into the player. Replacing the mapping, removing it, loading a new source or destroying the player
ends its use, and the player then calls `release`, when it is set, once.

Returns `LUX_STATUS_INVALID_ARGUMENT` for an undersized record or a missing function other than `release`, without
calling `release`. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and
`LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_set_timed_metadata_enabled(lux_handle player, uint8_t enabled)
Starts or stops collecting the `emsg` boxes and ID3 tags that the player delivers when playback reaches their stream
time, for lux_player_poll_timed_metadata().

Items that the player delivers while collection is off are not kept, and turning it off drops the items not yet
polled. At most 256 items wait; past that, the oldest is dropped. Enabling it twice has no further effect.

Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_poll_timed_metadata(lux_handle player, lux_timed_metadata* metadata, uint8_t* data, size_t* data_size, uint8_t* available)
Delivers the queued events as lux_player_poll_entry() does, then takes the oldest collected timed metadata item.

`*data_size` holds the capacity of `data`; a null buffer requires zero capacity. The call writes the item's scheme,
value and payload one after another into `data`, their sizes into the record, and the total size into `*data_size`.
When the capacity is too small it returns `LUX_STATUS_BUFFER_TOO_SMALL`, sets `available` to 1 and keeps the item for
the next call. When nothing waits, `available` is 0 and `*data_size` is 0.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized record, a null size or availability pointer, or a null
buffer with a non-zero capacity. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and
`LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_set_ad_restrictions_enabled(lux_handle player, uint8_t enabled)
Starts or stops collecting the seeks and playback rate changes that a skip-restricted ad break refused, for
lux_player_poll_ad_restriction().

Refusals while collection is off are not kept, and turning it off drops the refusals not yet polled. At most 64
refusals wait; past that, the oldest is dropped. Enabling it twice has no further effect.

Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_poll_ad_restriction(lux_handle player, lux_ad_restriction* restriction, char* break_id, size_t* break_id_size, uint8_t* available)
Delivers the queued events as lux_player_poll_entry() does, then takes the oldest collected refusal.

`*break_id_size` holds the capacity of `break_id`; a null buffer requires zero capacity. The call writes the
identifier of the break that refused the request into `break_id` and its size into `*break_id_size`. When the capacity
is too small it returns `LUX_STATUS_BUFFER_TOO_SMALL`, sets `available` to 1 and keeps the refusal for the next call.
When nothing waits, `available` is 0 and `*break_id_size` is 0.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized record, a null size or availability pointer, or a null
buffer with a non-zero capacity. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and
`LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_ad_break_count(lux_handle player, size_t* count)
Returns the number of ad breaks on the timeline through a non-null output pointer.

\fn lux_status lux_player_ad_break_at(lux_handle player, size_t index, lux_ad_break* ad_break, char* id, size_t* id_size)
Copies an indexed ad break's record and identifier.

`*id_size` holds the capacity of `id`; a null buffer requires zero capacity. The call writes the record and the
required byte count. When the capacity is too small it returns `LUX_STATUS_BUFFER_TOO_SMALL` without writing `id`.
A record whose `struct_size` ends after `content_resume`, from a caller built against an older header, receives the
fields up to there and keeps its `struct_size`.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized structure, a null size pointer, a null buffer with a
non-zero capacity or an index past the end. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and
`LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_get_current_ad_break(lux_handle player, lux_ad_break* ad_break, char* id, size_t* id_size, uint8_t* available)
Copies the ad break that contains the playhead.

The buffers behave as for `lux_player_ad_break_at`. `available` is 1 inside a break and 0 otherwise, and then the
record is left unchanged and `*id_size` is 0.

\fn lux_status lux_player_get_current_ad_break_time(lux_handle player, double* seconds)
Reads the time in seconds since the current ad break started, or NaN outside a break.

\fn lux_status lux_player_can_skip_ad_break(lux_handle player, uint8_t* can_skip)
Reads 1 while the skip control of the current stitched or server-guided break is open and 0 otherwise, including
outside a break and for a client-side break.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output, `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle
and `LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_skip_ad_break(lux_handle player, uint8_t* skipped)
Skips the current break when its skip control is open: the break counts as watched and playback moves to its end.
`skipped` receives 1 when the player skipped the break and 0 when the control was closed.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null output, `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle
and `LUX_STATUS_WRONG_THREAD` off the owner thread.

\fn lux_status lux_player_get_current_time(lux_handle player, double* seconds)
Reads the current playback time in seconds.

\fn lux_status lux_player_set_current_time(lux_handle player, double seconds)
Requests a seek to the specified time in seconds.

Returns `LUX_STATUS_INVALID_ARGUMENT` when the player refuses the seek, which includes a forward seek inside a
skip-restricted ad break; lux_player_poll_ad_restriction() then reports the refusal.

\fn lux_status lux_player_get_seeking(lux_handle player, uint8_t* seeking)
Reads whether the player is seeking as zero or one.

\fn lux_status lux_player_get_volume(lux_handle player, double* volume)
Reads the volume in the range zero to one.

\fn lux_status lux_player_set_volume(lux_handle player, double volume)
Sets the volume in the range zero to one.

\fn lux_status lux_player_get_muted(lux_handle player, uint8_t* muted)
Reads the muted state as zero or one.

\fn lux_status lux_player_set_muted(lux_handle player, uint8_t muted)
Sets the muted state from zero or one.

\fn lux_status lux_player_set_video_output(lux_handle player, void* native_window)
Gives the player the native window to draw video into, or detaches the current
one when the pointer is null. On Android the pointer is an `ANativeWindow*`; on
Apple platforms it is a `CALayer*` that hosts the video layer. The
player takes its own reference before it returns, so the caller may release its
reference straight away. After the call returns, whatever the status, the player
no longer draws into the previous window. The window stays attached across loads
and source changes, and `lux_player_destroy` detaches it. Returns
`LUX_STATUS_UNSUPPORTED` when the port does not take a window and
`LUX_STATUS_INVALID_ARGUMENT` when the port refuses it, in which case no window
is attached. See [ADR-0076](../../../adr/0076-draw-android-video-into-the-application-window.md).

\fn lux_status lux_player_get_playback_rate(lux_handle player, double* rate)
Reads the playback rate.

\fn lux_status lux_player_set_playback_rate(lux_handle player, double rate)
Sets a finite, non-negative playback rate.

Inside a skip-restricted ad break a rate above 1 is refused with `LUX_STATUS_INVALID_ARGUMENT`, and
lux_player_poll_ad_restriction() reports it.

\fn lux_status lux_player_get_ready_state(lux_handle player, uint32_t* state)
Reads the HTML ready state value from zero to four.

\fn lux_status lux_player_get_network_state(lux_handle player, uint32_t* state)
Reads the HTML network state value from zero to three.

\fn lux_status lux_player_get_statistics(lux_handle player, lux_statistics* statistics)
Reads the statistics snapshot and identifies populated values in its presence mask. A caller built against an earlier header may pass a smaller `struct_size`, and only the fields that fit are written.

\fn lux_status lux_player_get_error(lux_handle player, lux_error_info* error, char* message, size_t* message_size)
Reads the current media error and copies its message when a buffer is supplied.

\fn lux_status lux_player_poll_event(lux_handle player, lux_event* event, uint8_t* available)
Dispatches and pulls the next event, setting `available` to zero when the queue is empty.

\fn lux_status lux_settings_get(lux_handle player, const char* key, size_t key_size, char* value, size_t* value_size)
Reads an effective setting into a caller-supplied buffer.

\fn lux_status lux_settings_set(lux_handle player, const char* key, size_t key_size, const char* value, size_t value_size)
Sets a user-layer setting from a pointer and byte count.

The value is parsed as text in the type of the key. A user value outranks the app value for the same key and persists until
`lux_settings_reset_user` clears it. The app owns persistence: the engine only receives values.

\fn lux_status lux_settings_set_app(lux_handle player, const char* key, size_t key_size, const char* value, size_t value_size)
Sets an app-layer setting, the integrator configuration, from a pointer and byte count.

The value follows the text rules of `lux_settings_set`. It applies when no user value is set for the key and stays below
a user value when one is, so a later `lux_settings_reset_user` reveals the latest app value. Observers are told about
every accepted write with the effective value. An unknown key or an invalid value returns `LUX_STATUS_INVALID_ARGUMENT`.

\fn lux_status lux_settings_reset_user(lux_handle player, const char* key, size_t key_size)
Clears the user-layer value of a setting so that the app value, the port default or the compiled default applies again.

An explicit user value that equals the default is cleared too, and caption styling then falls back to the lower layers.
Clearing a key that has no user value succeeds. An unknown key returns `LUX_STATUS_INVALID_ARGUMENT`.

\fn lux_status lux_player_text_track_count(lux_handle player, size_t* count)
Returns the number of text tracks on a player.

The call first runs the player's pending tasks, so a track that a finished
download has just removed is not counted, and indexed reads that follow the count
see the same list until the next task runs.

\fn lux_status lux_player_text_track_at(lux_handle player, size_t index, lux_track_handle* track)
Acquires a generation-checked handle for the text track at an index.

\fn lux_status lux_player_add_text_track(lux_handle player, uint32_t kind, const char* label, size_t label_size, const char* language, size_t language_size, lux_track_handle* track)
Adds a text track and returns its handle.

\fn lux_status lux_player_add_text_track_from_url(lux_handle player, uint32_t kind, const char* url, size_t url_size, const char* label, size_t label_size, const char* language, size_t language_size, lux_track_handle* track)
Adds a text track that the player fills from a subtitle URL and returns its handle.

The track exists at once with no cues. The player downloads the URL in the
background through its HTTP transport, honouring `text.sideload.max_bytes`,
detects the format from the payload, and decodes SubRip, WebVTT, TTML, and ASS text
with the `text.srt.fallback_encoding` and `text.charset.auto_detect` settings.
When the download or the parse fails, the player removes the track from its list
again, so a caller that needs to know watches the track list. Supply a non-null
URL with a non-zero byte count, non-null label and language pointers (empty
strings use a zero count), and a non-null output pointer. A kind beyond
`LUX_TEXT_TRACK_METADATA` or any other invalid argument returns
`LUX_STATUS_INVALID_ARGUMENT` without modifying the output.
`LUX_STATUS_UNSUPPORTED` means the player has no way to load URLs. JavaScript
exposes it as `LuxPlayer.addTextTrackFromUrl(url, kind, label, language)`.

\fn lux_status lux_text_track_release(lux_track_handle track)
Releases a text-track handle.

\fn lux_status lux_text_track_get_kind(lux_track_handle track, uint32_t* kind)
Reads the text-track kind.

\fn lux_status lux_text_track_get_mode(lux_track_handle track, uint32_t* mode)
Reads the text-track mode.

\fn lux_status lux_text_track_set_mode(lux_track_handle track, uint32_t mode)
Sets the text-track mode. A different mode queues one `LUX_EVENT_TEXTTRACKSCHANGE`; setting the current mode again queues nothing.

\fn lux_status lux_text_track_get_id(lux_track_handle track, char* id, size_t* id_size)
Copies the text-track identifier to a caller-supplied buffer.

\fn lux_status lux_text_track_get_label(lux_track_handle track, char* label, size_t* label_size)
Copies the text-track label to a caller-supplied buffer.

\fn lux_status lux_text_track_get_language(lux_track_handle track, char* language, size_t* language_size)
Copies the text-track language to a caller-supplied buffer.

\fn lux_status lux_ui_create(lux_handle player, const lux_ui_config* config, lux_ui_handle* ui)
Attaches a UI to a player and writes its handle.

`player` is the player to attach to, in any state: the UI starts from what the player is doing at the time. `config`
gives the layout and the direction of the renderer's surface. The other UI settings are read once, during the call,
from the player's `ui.*` and `ads.ui.*` settings and from `playback.seek.default_mode`. The UI starts with the theme that
`ui.theme.id` names among the themes embedded in the build, or with the build's first theme when the setting is empty,
resolved with the entries of `ui.theme.options`. `ui` receives the handle, and is set to zero when the call fails.

The call installs the theme's settings in the player's theme layer, so `lux_settings_get` returns them until the UI is
destroyed. A value that the application or the user set still wins. A theme with a setting value that the player rejects
leaves no theme layer, and the call still succeeds.

Returns `LUX_STATUS_INVALID_HANDLE` when `player` does not identify a live player, and `LUX_STATUS_WRONG_THREAD` off
the player's owner thread. Returns `LUX_STATUS_INVALID_ARGUMENT` when `config` or `ui` is null, when `struct_size` does
not cover `right_to_left`, when `layout` is not a `LUX_UI_LAYOUT_*` value, when `right_to_left` is neither 0 nor 1, when
the player already has a UI, or when the build embeds no theme with the identifier in `ui.theme.id` or the theme cannot be
resolved with `ui.theme.options`. Returns `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_destroy(lux_ui_handle ui)
Detaches the UI from its player and invalidates its handle.

The player keeps playing, and can be given a new UI. Host effects that were not polled are discarded, and the settings
of the theme are removed from the player's theme layer.
`lux_player_destroy` releases a UI that is still attached, so a renderer need not call this function first.

Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's
owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_dispatch(lux_ui_handle ui, const lux_ui_intent* intent)
Sends one intent to the UI state machine.

`intent` holds the kind and its operands. The entry for each `LUX_UI_INTENT_*` value names the operand it uses, and an
operand that a kind does not use is ignored. The UI ignores an intent that its state does not allow, and the call still
succeeds, so a renderer need not know whether a control is enabled before it dispatches. When the call returns, the
player has received the commands the intent caused, the tasks those commands posted with no delay have run, the events
they raised have reached the UI, and the host effects the intent caused are ready for `lux_ui_poll_effect`.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `intent` is null, when `struct_size` does not cover `value`, when `kind` is
unknown, when `argument` is outside the range of the kind, or when a `value` that the kind uses is not finite. Such an
intent changes nothing. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle,
`LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_dispatch_key(lux_ui_handle ui, const char* key, size_t key_size, uint8_t* handled)
Maps a key name to an intent with the shared keyboard map and sends that intent.

`key` and `key_size` give the name as a pointer and a byte count. The map knows `Space`, the letters `k`, `j`, `l`, `m`
and `f`, `ArrowLeft`, `ArrowRight`, `ArrowUp`, `ArrowDown`, `Enter`, `Escape`, `Tab`, `Shift+Tab`, `MediaPlayPause`,
`MediaPlay` and `MediaPause`. `handled` is set to 1 when the map knows the key and to 0 when it does not. A key the map
does not know is not an error. During an ad break the `ads.ui.keyboard_shortcuts_during_ads` setting limits which
shortcuts act, and `handled` still reports only whether the map knows the key. A key that acts is complete when the
call returns, as an intent sent with `lux_ui_dispatch` is. A build without the UI module sets `handled` to 0.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `handled` is null, or when `key` is null and `key_size` is not zero. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner
thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_notify_presentation(lux_ui_handle ui, uint32_t presentation)
Reports the presentation mode that the platform is in.

`presentation` is a `LUX_UI_PRESENTATION_*` value. The UI changes its presentation mode only when this function reports
one. Report every change of the platform, whether `LUX_UI_EFFECT_REQUEST_PRESENTATION` asked for it or the platform
made it by itself. A request that the platform refuses needs no report.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `presentation` is not a `LUX_UI_PRESENTATION_*` value. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner
thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame)
Takes the latest UI snapshot, pins it, and reports the sections that changed.

`frame` is a non-null structure with its size set. The function writes the version of each section, the mask of the
sections whose version differs from the previous take, and the UI clock. A renderer built against an earlier section
count sets `struct_size` to the size of its own structure: the function writes only the versions that fit, sets only the
mask bits of those sections, and the renderer ignores the newer sections. The snapshot stays pinned until the next take,
so the sections read after one take come from one snapshot, whatever is dispatched in between. Taking a frame marks its
announcements as delivered, so each announcement appears in exactly one changed announcements section. A renderer takes
a frame at the start of its next display frame after the notify hook fires, and after each of its own dispatches.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `frame` is null or `struct_size` does not cover the header and the six view
model section versions.
Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's
owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json, size_t* json_size)
Copies one section of the pinned snapshot as a UTF-8 JSON object.

`section` is a `LUX_UI_SECTION_*` value. Set `*json_size` to the buffer capacity. A null buffer requires zero capacity
and queries the size. If the buffer is null or too small, the function sets `*json_size` to the required bytes, copies
nothing and returns `LUX_STATUS_BUFFER_TOO_SMALL`. Retry with a buffer of that size; the section does not change until
the next `lux_ui_take_frame`. On success `*json_size` is the number of bytes copied, and the JSON is not
zero-terminated. The first member of the object is `version`, the same number as the section's entry in
`lux_ui_frame::section_versions`. The theme sections follow it with `schema`, the number of the section's document
format. The size section holds `active`, `mode`, `latched` and `aspect_ratio`, which is `{width, height}`.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `section` is not a `LUX_UI_SECTION_*` value, when `json_size` is null, when
`json` is null and the capacity is not zero, or when no frame has been taken yet. Returns `LUX_STATUS_INVALID_HANDLE`
for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and
`LUX_STATUS_UNSUPPORTED` in a build without the UI module, which also sets `*json_size` to zero.

\fn lux_status lux_ui_report_contexts(lux_ui_handle ui, const lux_ui_contexts* contexts)
Reports what the renderer shows.

The theme sections resolve again with the overlays of the reported contexts, so take a frame after the call. A report
made while the UI has no theme applies when the theme attaches. The `motion` member is the preference of the platform:
later slot starts and running loops of the animation section follow it unless `ui.motion.reduce` overrides it.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or short structure or a value outside its set. Returns
`LUX_STATUS_UNSUPPORTED` when the attached theme cannot be resolved for the contexts, which keeps the previous ones.

\fn lux_status lux_ui_report_gamut(lux_ui_handle ui, uint32_t gamut)
Reports the widest colour gamut that both the display and the renderer support.

`gamut` is a `LUX_UI_GAMUT_*` value. The UI publishes one palette for the whole theme: sRGB, Display P3 or Rec. 2020.
Report the widest gamut that the display and the renderer show, and report again when the display or the renderer
changes. A UI starts in sRGB, which every renderer supports. The change reaches the renderer in the theme sections of the
next frame, all in one snapshot, so a renderer takes a frame after the call. A call that changes nothing publishes
nothing.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `gamut` is not a `LUX_UI_GAMUT_*` value. Returns
`LUX_STATUS_UNSUPPORTED` when the theme cannot be resolved in the palette, in which case the previous palette stays.
Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's
owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_report_presentation_available(lux_ui_handle ui, uint32_t presentation, uint32_t available)
Reports whether the host can put the video into one presentation mode.

`presentation` is `LUX_UI_PRESENTATION_FULLSCREEN` or `LUX_UI_PRESENTATION_PICTURE_IN_PICTURE`, and `available` is 1
or 0. Where `lux_ui_notify_presentation` says which mode the platform is in, this call says which modes it can enter.
Each mode keeps its own answer, and the answer describes the host and not the media, so it outlives a change of source.
Report again when the answer changes.

A UI starts with fullscreen available and picture-in-picture unavailable. The `fullscreen` control is hidden while
fullscreen is unavailable, unless the platform is in fullscreen, where the control stays so that the viewer can leave.
The `pip` control is shown only while picture-in-picture is available and `ui.pip.enabled` is on, and it is hidden
during an ad break, so a renderer that never reports it shows no button. The report decides what the built-in controls
offer and nothing else: an intent the host dispatches itself still raises `LUX_UI_EFFECT_REQUEST_PRESENTATION`, which
the host answers and then confirms with `lux_ui_notify_presentation`.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `presentation` is `LUX_UI_PRESENTATION_INLINE`, which is always available,
or not a `LUX_UI_PRESENTATION_*` value, and when `available` is neither 0 nor 1. Returns `LUX_STATUS_INVALID_HANDLE` for an
unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED` in
a build without the UI module.

\fn lux_status lux_ui_report_ad_event(lux_ui_handle ui, const lux_ui_ad_event* event)
Reports one event of the host's ad provider to the UI.

Report the events of linear breaks only, in the order the provider raised them, from
`LUX_UI_AD_EVENT_BREAK_START` to `LUX_UI_AD_EVENT_BREAK_END`. A creative that plays beside the content must not be
reported. While the UI is in ad mode, play and pause requests arrive from `lux_ui_poll_effect` as
`LUX_UI_EFFECT_AD_PAUSE` and `LUX_UI_EFFECT_AD_RESUME` and do not reach the player, and the host applies them to its
provider. Pause and resume events confirm the change. A progress, skippable, pause, resume or end event outside a break
changes nothing.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `event` is null, its size is too small, or its type or flags are unknown.
Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's
owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_poll_effect(lux_ui_handle ui, lux_ui_effect* effect, char* text, size_t* text_size, uint8_t* available)
Takes the oldest host effect from the UI's queue, with its text payload.

`effect` is a non-null structure with its size set. Set `*text_size` to the capacity of `text`. A null buffer requires
zero capacity. An empty queue sets `*available` and `*text_size` to zero and leaves `effect` untouched. Otherwise the
function sets `*available` to 1, fills `effect`, copies the payload, sets `*text_size` to the number of bytes copied
and removes the effect from the queue. Only `LUX_UI_EFFECT_CUSTOM_ACTION` and `LUX_UI_EFFECT_MENU_CHOICE` carry a
payload. The other kinds have size zero and succeed with a null buffer. The copied text is not zero-terminated.

If the buffer is null or too small for a payload that is not empty, the function returns `LUX_STATUS_BUFFER_TOO_SMALL`,
sets `*available` to 1 and `*text_size` to the required bytes, and leaves the effect queued and `effect` untouched.
Retry with a buffer of that size.

The effects of a dispatch are in the queue when that dispatch returns. Poll until unavailable after every dispatch,
inside the same input handler, because a browser allows fullscreen and picture-in-picture requests only while it
handles the user's gesture. The queue holds 64 effects. A new effect beyond that drops the oldest one.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `effect` or `available` is null, when `text_size` is null, when `text` is
null and the capacity is not zero, or when `struct_size` is less than `sizeof(lux_ui_effect)`. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner
thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module, which also sets `*available` and `*text_size`
to zero.

\fn lux_status lux_ui_get_time(lux_ui_handle ui, int64_t* now_us)
Reads the UI clock in microseconds through a non-null output pointer.

The playhead anchor in the seek bar section and `lux_ui_frame::now_us` are on this clock. A renderer reads it once,
beside its own frame clock, and keeps the difference to extrapolate the playhead between frames.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `now_us` is null. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or
released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED` in a build
without the UI module.

\fn lux_status lux_ui_register_control(lux_ui_handle ui, const char* name, size_t name_size, const char* label_key, size_t label_key_size, const char* icon_token, size_t icon_token_size, uint32_t slot, uint32_t* control_id)
Adds an application control to the controls section and writes its control identifier.

Each text is a pointer and a byte count, and a null pointer with a zero count is an empty text. `name` identifies the
control in `lux_ui_update_control` and is the text of the `LUX_UI_EFFECT_CUSTOM_ACTION` effect that activating it
raises. `label_key` is the string key a renderer resolves for the accessible name, and `icon_token` names its icon.
`slot` is a `LUX_UI_SLOT_*` value. The control starts visible and enabled, with no pressed state, and is hidden during
an ad break whatever its own visibility. `control_id` receives the identifier to pass with
`LUX_UI_INTENT_ACTIVATE_CUSTOM` and the focus intents. Identifiers start at 64 and follow the order of registration.

Texts are UTF-8, and names are compared byte for byte. A name belongs to one control: it cannot be the name of
another custom control or of a built-in control (`seek_bar`, `play_pause`, `mute`, `volume`, `settings`, `pip`, `fullscreen`
or `skip_ad`), whether or not that control is hidden by `ui.controls.hidden`. A UI holds at most 64 custom controls,
so identifiers are 64 to 127. A control cannot be removed; hide it with `lux_ui_update_control`. Controls belong to
the UI handle, and a UI created later starts with none.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `name` is empty, when a pointer is null with a non-zero count, when
`control_id` is null, when `slot` is not a `LUX_UI_SLOT_*` value, when the name is already registered or is the name
of a built-in control, or when 64 controls are already registered. Such a call changes nothing and leaves
`control_id` as it was. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle,
`LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.
A build without the UI module sets `control_id` to 0.

\fn lux_status lux_ui_update_control(lux_ui_handle ui, const char* name, size_t name_size, uint32_t visible, uint32_t enabled, uint32_t pressed)
Changes the visibility, enabled state or pressed state of a registered control.

`name` and `name_size` give the name the control was registered with. `visible`, `enabled` and `pressed` are each a
`LUX_UI_TRISTATE_*` value, and `LUX_UI_TRISTATE_UNCHANGED` leaves that field as it is. A control that has been given a
pressed state keeps one: it can be turned off but not removed.

Returns `LUX_STATUS_INVALID_ARGUMENT` when no control has that name, when `name` is null with a non-zero count, or when
a field is not a `LUX_UI_TRISTATE_*` value. Such a call changes nothing. Returns `LUX_STATUS_INVALID_HANDLE` for an
unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED`
in a build without the UI module.

\fn lux_status lux_theme_register(lux_handle player, const lux_theme_registration* registration, uint8_t* registered)
Registers a theme bundle with the player, beside the themes that the build embeds.

The bundle is validated and its default options are resolved in every context combination before the player holds it.
A player holds one bundle for each identifier: a bundle replaces a registered one when its version is not lower, and
needs a `LUX_THEME_REGISTRATION_*` flag to replace a higher version or a theme of the build. With `ui.theme.signature`
set to `required` every bundle is refused, because signatures are not verified yet.

`registered` receives 1 when the player now holds the bundle and 0 when it was refused, which changes nothing.
`lux_theme_read_report` gives the reasons. The setting `ui.theme.id` selects a registered theme by its identifier,
before or after `lux_ui_create`. When the player's UI already selects that identifier, the UI selects the bundle before
the call returns and, if that selection succeeds, its next frame carries the changed theme sections. The `applied` and
`diagnostics` members of the report say whether it did.

Returns `LUX_STATUS_OK` when the bundle was examined, whether or not it was registered. Returns
`LUX_STATUS_INVALID_ARGUMENT` for a null or short structure, an unknown flag, a null or empty bundle, a null digest with
a non-zero count, a digest with a count of zero, or a null `registered`. Returns `LUX_STATUS_UNSUPPORTED` in a build
without the runtime theme loader, after writing a report that carries the rule `theme.registry.unavailable`, and in a
build without the UI module, which writes none. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or destroyed player and `LUX_STATUS_WRONG_THREAD` off the
player's owner thread. Every return but `LUX_STATUS_OK` leaves `registered` at 0 when it is not null.

\fn lux_status lux_theme_read_report(lux_handle player, char* json, size_t* json_size)
Reads the report of the player's latest theme registration or selection as JSON.

A selection happens in `lux_ui_create` and whenever `ui.theme.id`, `ui.theme.options` or `ui.theme.signature` changes
while the player has a UI. The report is an object with `operation` (`registration` or `selection`), `applied` (whether
this operation attached the theme to the UI), `id` and `diagnostics`, an array of objects with `severity`, `rule`,
`file`, `member` and `message`. A registration adds `registered` and `version`. A selection that fails keeps the
previous theme. A bundle that is refused for its version or its publisher still gives its `id` and `version`, and a
bundle that is refused before its manifest is read gives neither.

`json_size` holds the capacity on entry and receives the number of bytes of the report, which is zero before the first
registration or selection. The text is not null-terminated. Returns `LUX_STATUS_BUFFER_TOO_SMALL` when the capacity is
too small, which leaves the buffer untouched, and `LUX_STATUS_INVALID_ARGUMENT` when `json_size` is null or `json` is
null with a non-zero capacity. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or destroyed player,
`LUX_STATUS_WRONG_THREAD` off the player's owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module,
which also sets `*json_size` to zero.

\fn lux_status lux_player_take_caption_frame(lux_handle player, lux_caption_frame* frame)
Reads the showing caption cues and the resolved caption preferences, pins the result and reports its version.

The pinned document stays the same until the next take. Reading the cues is cheap while no text track is showing, and
a renderer that knows none is showing does not call. The call first runs the player's due tasks and dispatches its
events, like the UI functions. It needs no UI handle.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `frame` is null or `struct_size` is too small. Returns
`LUX_STATUS_INVALID_HANDLE` for an unknown player, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and
`LUX_STATUS_UNSUPPORTED` in a build without the UI module, in which case the outputs are zeroed.

\fn lux_status lux_player_read_caption_frame(lux_handle player, char* json, size_t* json_size)
Copies the pinned caption document as one JSON object without a terminator.

The caller passes the capacity in `*json_size`, with a null buffer only when the capacity is 0. When the capacity is
too small the call writes the needed size and returns `LUX_STATUS_BUFFER_TOO_SMALL`.

Returns `LUX_STATUS_INVALID_ARGUMENT` before the first take, or when `json_size` is null, or when `json` is null with a
non-zero capacity. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown player, `LUX_STATUS_WRONG_THREAD` off the
player's owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\def LUX_EVENT_AUDIOTRACKADD
An audio track was added to the player's list. The entry detail is the track identifier.

\def LUX_EVENT_AUDIOTRACKREMOVE
An audio track was removed from the player's list. The entry detail is the track identifier.

\def LUX_EVENT_AUDIOTRACKSCHANGE
The enabled audio track changed.

\def LUX_EVENT_VIDEOTRACKADD
A video rendition was added to the player's list. The entry detail is the track identifier.

\def LUX_EVENT_VIDEOTRACKREMOVE
A video rendition was removed from the player's list. The entry detail is the track identifier.

\def LUX_EVENT_VIDEOTRACKSCHANGE
The selected video rendition changed.

\def LUX_EVENT_TEXTTRACKADD
A text track was added to the player's list.

\def LUX_EVENT_TEXTTRACKREMOVE
A text track was removed from the player's list.

\def LUX_EVENT_TEXTTRACKSCHANGE
A text track's mode changed, or the list's membership changed.

\def LUX_EVENT_KEYSTATUSCHANGE
The status of a key in a DRM session changed. The entry detail is the session as JSON.

\def LUX_EVENT_DRMSESSIONUPDATE
A DRM session was created or updated with a licence. The entry detail is the session as JSON.

\def LUX_AUDIO_TRACK_MAIN
Main audio track kind.

\def LUX_AUDIO_TRACK_ALTERNATIVE
Alternative audio track kind.

\def LUX_AUDIO_TRACK_DESCRIPTIONS
Audio-description audio track kind.

\def LUX_AUDIO_TRACK_COMMENTARY
Commentary audio track kind.

\def LUX_AUDIO_TRACK_DUB
Dubbed audio track kind.

\def LUX_AUDIO_TRACK_SIGN
Sign-language audio track kind.

\def LUX_AUDIO_TRACK_EMERGENCY
Emergency audio track kind.

\def LUX_AUDIO_TRACK_CAPTIONS
Captions audio track kind.

\def LUX_AUDIO_TRACK_SUBTITLES
Subtitles audio track kind.

\def LUX_AUDIO_TRACK_METADATA
Metadata audio track kind.

\def LUX_VIDEO_TRACK_MAIN
Main video track kind.

\def LUX_VIDEO_TRACK_ALTERNATIVE
Alternative video track kind.

\def LUX_VIDEO_TRACK_DESCRIPTIONS
Descriptions video track kind.

\def LUX_VIDEO_TRACK_COMMENTARY
Commentary video track kind.

\def LUX_VIDEO_TRACK_EMERGENCY
Emergency video track kind.

\def LUX_VIDEO_TRACK_CAPTIONS
Captions video track kind.

\def LUX_VIDEO_TRACK_SUBTITLES
Subtitles video track kind.

\def LUX_VIDEO_TRACK_SIGN
Sign-language video track kind.

\def LUX_VIDEO_TRACK_METADATA
Metadata video track kind.

\def LUX_STYLED_CUE_SNAP_TO_LINES
Styled cue flag: the line value counts lines instead of a percentage.

\def LUX_STYLED_CUE_LINE_AUTO
Styled cue flag: the line position is chosen automatically.

\def LUX_STYLED_CUE_VERTICAL
Styled cue flag: the text is laid out vertically.

\def LUX_STYLED_CUE_SIZE_IS_REGION_EXTENT
Styled cue flag: the size is the extent of the cue's region.

\def LUX_STYLED_CUE_RIGHT_TO_LEFT
Styled cue flag: the base direction is right to left.

\def LUX_STYLED_CUE_CONSTRAIN_SIZE_TO_ANCHOR
Styled cue flag: the size is limited to the space beside the anchor.

\def LUX_STYLED_CUE_ASSIGN_ID
Styled cue flag, input only: the track assigns the identifier and ignores `lux_styled_cue::id`.

\def LUX_STYLED_CUE_VERTICAL_GROWING_RIGHT
Styled cue flag: the lines of a vertical cue progress from left to right. Without it they progress from right to
left. It has no effect unless `LUX_STYLED_CUE_VERTICAL` is set.

\def LUX_STYLED_RUN_HAS_TIMESTAMP
Styled run flag: `lux_styled_run::timestamp` is set.

\def LUX_STYLED_RUN_BOLD
Styled run flag: bold text.

\def LUX_STYLED_RUN_ITALIC
Styled run flag: italic text.

\def LUX_STYLED_RUN_UNDERLINE
Styled run flag: underlined text.

\def LUX_STYLED_RUN_HAS_FOREGROUND_COLOR
Styled run flag: `lux_styled_run::foreground_argb` is set.

\def LUX_STYLED_RUN_HAS_BACKGROUND_COLOR
Styled run flag: `lux_styled_run::background_argb` is set; a transparent background counts.

\def LUX_BITMAP_CUE_HAS_REGION
Bitmap cue flag: the region fields place the bitmap.

\def LUX_BITMAP_CUE_ASSIGN_ID
Bitmap cue flag: the track assigns the identifier and ignores `lux_bitmap_cue::id`.

\def LUX_ASS_CUE_PLACEMENT_NOT_ASS
The cue does not use ASS placement.

\def LUX_ASS_CUE_PLACEMENT_ALIGNED
The cue uses ASS alignment placement.

\def LUX_ASS_CUE_PLACEMENT_POSITIONED
The cue uses ASS absolute positioning.

\struct lux_audio_track
Caller-owned description of one audio track.

\typedef lux_audio_track
The audio track record structure.

\var lux_audio_track::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_audio_track)`.

\var lux_audio_track::kind
The track's kind, one of the `LUX_AUDIO_TRACK_` values.

\var lux_audio_track::enabled
1 when the track is the enabled audio track, otherwise 0.

\var lux_audio_track::id_size
The identifier's size in bytes.

\var lux_audio_track::label_size
The label's size in bytes.

\var lux_audio_track::language_size
The language tag's size in bytes.

\struct lux_video_track
Caller-owned description of one video rendition.

\typedef lux_video_track
The video track record structure.

\var lux_video_track::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_video_track)`.

\var lux_video_track::kind
The track's kind, one of the `LUX_VIDEO_TRACK_` values.

\var lux_video_track::selected
1 when the rendition is the selected one, otherwise 0.

\var lux_video_track::height
The rendition's height in pixels, or 0 when unknown.

\var lux_video_track::bitrate_bps
The rendition's declared bitrate in bits per second, or 0 when unknown.

\var lux_video_track::id_size
The identifier's size in bytes.

\var lux_video_track::label_size
The label's size in bytes.

\var lux_video_track::language_size
The language tag's size in bytes.

\var lux_video_track::codec_size
The codec string's size in bytes.

\struct lux_stitched_ad_break
Caller-owned description of one server-stitched ad break. Its identifier is stored in a separate byte buffer.

\typedef lux_stitched_ad_break
The stitched ad break record structure.

\var lux_stitched_ad_break::struct_size
The caller-supplied structure size in bytes, at least `offsetof(lux_stitched_ad_break, skip_control_offset)`.

\var lux_stitched_ad_break::id_size
The identifier's size in bytes.

\var lux_stitched_ad_break::start
The break's start in seconds on the stream timeline.

\var lux_stitched_ad_break::duration
The break's duration in seconds.

\var lux_stitched_ad_break::skip_control_offset
Seconds into the break at which the skip control opens. Read only when `has_skip_control_offset` is 1.

\var lux_stitched_ad_break::skip_control_duration
How many seconds the skip control stays open. Read only when `has_skip_control_duration` is 1; without it the control
stays open until the break ends.

\var lux_stitched_ad_break::has_skip_control_offset
1 when the break has a skip control, 0 otherwise. Any other value is invalid.

\var lux_stitched_ad_break::has_skip_control_duration
1 when `skip_control_duration` is set, 0 otherwise. Any other value is invalid.

\var lux_stitched_ad_break::restrict_skip
1 when the viewer may not seek forward or play faster than normal speed inside the break, 0 otherwise.

\var lux_stitched_ad_break::restrict_jump
1 when the break plays even when a seek would jump over it, 0 otherwise.

\struct lux_server_guided_ad_break
Caller-owned description of one server-guided break, such as an HLS interstitial that plays in place. Its identifier
is stored in a separate byte buffer.

\typedef lux_server_guided_ad_break
The server-guided ad break record structure.

\var lux_server_guided_ad_break::struct_size
The caller-supplied structure size in bytes, at least `offsetof(lux_server_guided_ad_break, skip_control_offset)`.

\var lux_server_guided_ad_break::id_size
The identifier's size in bytes.

\var lux_server_guided_ad_break::content_start
The content time in seconds at which the break starts.

\var lux_server_guided_ad_break::duration
The length in seconds of the ad media the stream plays for the break.

\var lux_server_guided_ad_break::resume_offset
How far content moves on while the break plays, in seconds. Read only when `has_resume_offset` is 1.

\var lux_server_guided_ad_break::has_resume_offset
1 when `resume_offset` is set, 0 when the break replaces its own duration of content. Any other value is invalid.

\var lux_server_guided_ad_break::skip_control_offset
Seconds into the break at which the skip control opens. Read only when `has_skip_control_offset` is 1.

\var lux_server_guided_ad_break::skip_control_duration
How many seconds the skip control stays open. Read only when `has_skip_control_duration` is 1; without it the control
stays open until the break ends.

\var lux_server_guided_ad_break::has_skip_control_offset
1 when the break has a skip control, 0 otherwise. Any other value is invalid.

\var lux_server_guided_ad_break::has_skip_control_duration
1 when `skip_control_duration` is set, 0 otherwise. Any other value is invalid.

\var lux_server_guided_ad_break::restrict_skip
1 when the viewer may not seek forward or play faster than normal speed inside the break, 0 otherwise.

\var lux_server_guided_ad_break::restrict_jump
1 when the break plays even when a seek would jump over it, 0 otherwise.

\struct lux_client_side_ad_break
Caller-owned description of one client-side break, which the ad integration plays outside the content. Its identifier
is stored in a separate byte buffer.

\typedef lux_client_side_ad_break
The client-side ad break record structure.

\var lux_client_side_ad_break::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_client_side_ad_break)`.

\var lux_client_side_ad_break::id_size
The identifier's size in bytes.

\var lux_client_side_ad_break::content_start
The content time in seconds at which the break plays. 0 is a pre-roll and infinity is a post-roll.

\struct lux_timed_metadata
Caller-owned record of one `emsg` box or ID3 tag. Its scheme, value and payload are written to a separate byte buffer.

\typedef lux_timed_metadata
The timed metadata record structure.

\var lux_timed_metadata::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_timed_metadata)`.

\var lux_timed_metadata::kind
`LUX_TIMED_METADATA_EMSG` or `LUX_TIMED_METADATA_ID3`.

\var lux_timed_metadata::id
The `emsg` event identifier, or 0 for an ID3 tag.

\var lux_timed_metadata::scheme_size
The size in bytes of the `emsg` scheme URI at the start of the buffer. 0 for an ID3 tag from MPEG-TS or packed audio.

\var lux_timed_metadata::value_size
The size in bytes of the `emsg` value, which follows the scheme.

\var lux_timed_metadata::payload_size
The size in bytes of the message data or ID3 tag, which follows the value.

\var lux_timed_metadata::start_time
The stream time in seconds at which the item applies, or NaN when the media gives none.

\var lux_timed_metadata::duration
The item's duration in seconds, or NaN when the media gives none.

\struct lux_ad_break
Caller-owned description of one ad break on the player's timeline.

\typedef lux_ad_break
The ad break record structure.

\var lux_ad_break::struct_size
The caller-supplied structure size in bytes, at least `offsetof(lux_ad_break, skip_control_offset)`.

\var lux_ad_break::id_size
The identifier's size in bytes.

\var lux_ad_break::start
The break's start in seconds on the stream timeline.

\var lux_ad_break::end
The break's end in seconds on the stream timeline.

\var lux_ad_break::content_start
The content position in seconds where the break is inserted.

\var lux_ad_break::content_resume
The content position in seconds where playback resumes after the break.

\var lux_ad_break::skip_control_offset
Seconds into the break at which the skip control opens, or 0 when `has_skip_control_offset` is 0.

\var lux_ad_break::skip_control_duration
How many seconds the skip control stays open, or 0 when `has_skip_control_duration` is 0.

\var lux_ad_break::has_skip_control_offset
1 when the break has a skip control, 0 otherwise.

\var lux_ad_break::has_skip_control_duration
1 when the skip control closes before the break ends, 0 otherwise.

\var lux_ad_break::restrict_skip
1 when the break refuses forward seeks and playback rates above 1, 0 otherwise.

\var lux_ad_break::restrict_jump
1 when the break plays even when a seek would jump over it, 0 otherwise.

\struct lux_ad_time_mapping
Caller-owned functions through which an ad provider maps stream time to content time.

\typedef lux_ad_time_mapping
The ad time mapping structure.

\var lux_ad_time_mapping::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_ad_time_mapping)`.

\var lux_ad_time_mapping::user_data
The value passed to each function.

\var lux_ad_time_mapping::has_mapping
Returns 1 while the provider maps the stream, and 0 while the player keeps its own mapping.

\var lux_ad_time_mapping::content_time_for_stream_time
Returns the content time in seconds for a stream time, or NaN when it is unknown.

\var lux_ad_time_mapping::stream_time_for_content_time
Returns the stream time in seconds for a content time, or NaN when it is unknown.

\var lux_ad_time_mapping::previous_break_for_stream_time
Returns 1 and fills `ad_break` with the last break that starts at or before the stream time, writing at most
`id_capacity` identifier bytes to `id` and their count to `lux_ad_break::id_size`, or returns 0 when there is none.
Only the identifier, the start, the end, the content start and the content resume are read. A break with a
non-finite time, an end before its start or an identifier longer than `id_capacity` counts as none.

\var lux_ad_time_mapping::release
Called once when the player no longer uses the mapping, or null.

\struct lux_ad_restriction
Caller-owned record of one request that a skip-restricted ad break refused. The break's identifier is written to a
separate byte buffer.

\typedef lux_ad_restriction
The ad restriction record structure.

\var lux_ad_restriction::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_ad_restriction)`.

\var lux_ad_restriction::kind
`LUX_AD_RESTRICTION_SEEK` or `LUX_AD_RESTRICTION_PLAYBACK_RATE`.

\var lux_ad_restriction::break_id_size
The size in bytes of the identifier of the break that refused the request.

\var lux_ad_restriction::requested
The seek target in seconds or the playback rate that was asked for.

\struct lux_styled_run
One run of a styled cue. Its strings are stored in the cue's byte buffer.

\typedef lux_styled_run
The styled run record structure.

\var lux_styled_run::flags
A combination of the `LUX_STYLED_RUN_` flags. Other bits are rejected on input.

\var lux_styled_run::foreground_argb
The foreground colour as ARGB, used when the foreground flag is set.

\var lux_styled_run::timestamp
The run's karaoke timestamp in media seconds, used when the timestamp flag is set.

\var lux_styled_run::font_size
The font size multiplier, or 0 for the default.

\var lux_styled_run::text_size
The text's size in bytes.

\var lux_styled_run::voice_size
The voice name's size in bytes.

\var lux_styled_run::language_size
The language tag's size in bytes.

\var lux_styled_run::font_family_size
The font family's size in bytes.

\var lux_styled_run::color_size
The authored colour string's size in bytes.

\var lux_styled_run::class_count
The number of length-prefixed classes that follow the run's strings.

\var lux_styled_run::background_argb
The background colour as ARGB, used when the background flag is set.

\var lux_styled_run::reserved
Reserved. It must be zero on input and is written as zero.

\struct lux_styled_cue
The fixed part of a styled text cue.

\typedef lux_styled_cue
The styled cue record structure.

\var lux_styled_cue::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_styled_cue)`.

\var lux_styled_cue::flags
A combination of the `LUX_STYLED_CUE_` flags. Other bits are rejected on input.

\var lux_styled_cue::id
The cue's identifier within its track.

\var lux_styled_cue::start_time
The cue's inclusive start time in media seconds.

\var lux_styled_cue::end_time
The cue's exclusive end time in media seconds.

\var lux_styled_cue::line
The line position, in lines or as a percentage according to the snap-to-lines flag.

\var lux_styled_cue::position
The text position as a percentage.

\var lux_styled_cue::size
The cue box size as a percentage.

\var lux_styled_cue::fade_in_seconds
The fade-in duration in seconds.

\var lux_styled_cue::fade_out_seconds
The fade-out duration in seconds.

\var lux_styled_cue::ass_script_height
The ASS script's vertical resolution, or 0.

\var lux_styled_cue::ass_placement
One of the `LUX_ASS_CUE_PLACEMENT_` values.

\var lux_styled_cue::run_struct_size
The distance in bytes between consecutive run records, at least `sizeof(lux_styled_run)` when runs are supplied.

\var lux_styled_cue::run_count
The number of runs.

\var lux_styled_cue::region_size
The region name's size in bytes.

\var lux_styled_cue::alignment_size
The text alignment's size in bytes.

\var lux_styled_cue::position_alignment_size
The position alignment's size in bytes.

\var lux_styled_cue::line_alignment_size
The line alignment's size in bytes.

\var lux_styled_cue::ruby_annotation_size
The ruby annotation's size in bytes.

\struct lux_bitmap_cue
The fixed part of a bitmap cue. Its pixels are passed beside it.

\typedef lux_bitmap_cue
The bitmap cue record structure.

\var lux_bitmap_cue::struct_size
The caller-supplied structure size in bytes, at least `sizeof(lux_bitmap_cue)`.

\var lux_bitmap_cue::flags
A combination of the `LUX_BITMAP_CUE_` flags. Other bits are rejected.

\var lux_bitmap_cue::id
The cue's identifier within its track.

\var lux_bitmap_cue::start_time
The cue's inclusive start time in media seconds.

\var lux_bitmap_cue::end_time
The cue's exclusive end time in media seconds.

\var lux_bitmap_cue::region_x_percent
The region's left edge as a percentage of the video width.

\var lux_bitmap_cue::region_y_percent
The region's top edge as a percentage of the video height.

\var lux_bitmap_cue::region_width_percent
The region's width as a percentage of the video width.

\var lux_bitmap_cue::region_height_percent
The region's height as a percentage of the video height.

\var lux_bitmap_cue::width
The bitmap's width in pixels.

\var lux_bitmap_cue::height
The bitmap's height in pixels.

\fn lux_status lux_text_track_cue_count(lux_track_handle track, size_t* count)
Returns the number of text cues the track holds through a non-null output pointer.

The count covers every text cue, active or not, whatever the track's mode. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_text_track_cue_at(lux_track_handle track, size_t index, lux_styled_cue* cue, lux_styled_run* runs, size_t* run_capacity, uint8_t* data, size_t* data_size)
Copies an indexed text cue, in start-time order, as a styled cue record.

Set `cue->struct_size`, and set `cue->run_struct_size` when supplying runs. `*run_capacity` holds the number of run
records `runs` can take and `*data_size` the capacity of `data` in bytes; a null buffer requires zero capacity. The call
always writes the cue's fixed fields, the run count to `*run_capacity` and the byte count to `*data_size`. When either
buffer is too small it returns `LUX_STATUS_BUFFER_TOO_SMALL` and writes neither buffer. It leaves `struct_size`,
`run_struct_size` and the bytes of each run record beyond `sizeof(lux_styled_run)` unchanged, and never sets the
assign flag.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized structure, a null size pointer, a null buffer with a
non-zero capacity, a run stride below `sizeof(lux_styled_run)` or an index past the end, and
`LUX_STATUS_UNSUPPORTED` when a string of the cue is too large for its size field. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_text_track_add_cue(lux_track_handle track, const lux_styled_cue* cue, const lux_styled_run* runs, const uint8_t* data, size_t data_size, uint64_t* id, uint8_t* added)
Copies a styled cue record into the track.

`added` receives 1 when the track accepted the cue and 0 when it refused it. `id`, which may be null, receives the
cue's identifier, or 0 when the cue was refused. With `LUX_STYLED_CUE_ASSIGN_ID` the track assigns the identifier.
The caller keeps ownership of every buffer.

Returns `LUX_STATUS_INVALID_ARGUMENT`, without changing the track or the outputs, when a required pointer is null, a
structure size or the run stride is too small, a flag or the placement is unknown, or the sizes in the record do not
account for exactly `data_size` bytes. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_text_track_add_bitmap_cue(lux_track_handle track, const lux_bitmap_cue* cue, const uint8_t* rgba, size_t rgba_size, uint64_t* id, uint8_t* added)
Copies a bitmap cue and its pixels into the track.

`rgba` holds `width` × `height` pixels of four bytes each, in row order, and `rgba_size` must equal that byte count.
`added` and `id` report the outcome as for `lux_text_track_add_cue`, and `LUX_BITMAP_CUE_ASSIGN_ID` makes the track
assign the identifier.

Returns `LUX_STATUS_INVALID_ARGUMENT`, without changing the track or the outputs, when a required pointer is null,
the structure size is too small, a flag is unknown, a dimension is zero or `rgba_size` does not match the
dimensions. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_text_track_remove_cue(lux_track_handle track, uint64_t id)
Removes the text or bitmap cue with the given identifier from the track.

Removing an identifier the track does not hold succeeds and changes nothing. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_audio_track_count(lux_handle player, size_t* count)
Returns the number of audio tracks through a non-null output pointer.

The call first runs the player's due tasks. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_audio_track_at(lux_handle player, size_t index, lux_audio_track* track, char* strings, size_t* strings_size)
Copies an indexed audio track's record and strings.

`*strings_size` holds the capacity of `strings`; a null buffer requires zero capacity. The call writes the record and
the required byte count. When the capacity is too small it returns `LUX_STATUS_BUFFER_TOO_SMALL` without writing
`strings`. The strings are the identifier, label and language, in that order, without terminators.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized structure, a null size pointer, a null buffer with a
non-zero capacity or an index past the end. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_select_audio_track(lux_handle player, const char* id, size_t id_size, uint8_t* selected)
Enables the audio track with the given identifier.

`selected` receives 1 when the player accepted the request and 0 when no such track exists or the source refused.
A null `id` requires a zero size. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_video_track_count(lux_handle player, size_t* count)
Returns the number of video renditions through a non-null output pointer.

The call first runs the player's due tasks. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_video_track_at(lux_handle player, size_t index, lux_video_track* track, char* strings, size_t* strings_size)
Copies an indexed video rendition's record and strings.

The buffers behave as for `lux_player_audio_track_at`. The strings are the identifier, label, language and codec, in
that order, without terminators.

Returns `LUX_STATUS_INVALID_ARGUMENT` for a null or undersized structure, a null size pointer, a null buffer with a
non-zero capacity or an index past the end. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_select_video_track(lux_handle player, const char* id, size_t id_size, uint8_t* selected)
Pins playback to the video rendition with the given identifier.

`selected` receives 1 when the player accepted the request and 0 when no such rendition exists or the source refused.
The pin holds until `lux_player_clear_video_track_selection`. A null `id` requires a zero size. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.

\fn lux_status lux_player_clear_video_track_selection(lux_handle player, uint8_t* cleared)
Releases a rendition pin and returns the choice of rendition to adaptive selection.

`cleared` receives 1 when the player accepted the request, otherwise 0. Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released handle and `LUX_STATUS_WRONG_THREAD` off the owner
thread.
