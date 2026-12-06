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

Player handles are unsigned identifiers, not addresses. Their low 32 bits
identify a registry slot and their high 32 bits hold its generation. Destroying
a player advances the slot generation before reuse. Zero and stale handles
return `LUX_STATUS_INVALID_HANDLE`. Each handle has one owner: the thread
that created it. All calls for that handle, including destruction and event
polling, must run on that thread. A wrong-thread call returns
`LUX_STATUS_WRONG_THREAD` without accessing player state.

The player owns its settings store and event queue. The notify hook carries no
payload and may run on any engine thread; it should only schedule a drain on the
owner thread. Polling dispatches queued C++ player events and returns their C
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
Sets the source URL from a pointer and byte count.

\fn lux_status lux_player_load(lux_handle player)
Runs the player's load algorithm.

\fn lux_status lux_player_play(lux_handle player)
Requests playback.

\fn lux_status lux_player_pause(lux_handle player)
Pauses playback.

\fn lux_status lux_player_fast_seek(lux_handle player, double seconds)
Requests a fast seek to the specified time in seconds.

\fn lux_status lux_player_can_play_type(lux_handle player, const char* type, size_t type_size, uint32_t* result)
Returns the support level for a media type.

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

\fn lux_status lux_player_get_current_time(lux_handle player, double* seconds)
Reads the current playback time in seconds.

\fn lux_status lux_player_set_current_time(lux_handle player, double seconds)
Requests a seek to the specified time in seconds.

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

\fn lux_status lux_player_get_playback_rate(lux_handle player, double* rate)
Reads the playback rate.

\fn lux_status lux_player_set_playback_rate(lux_handle player, double rate)
Sets a finite, non-negative playback rate.

\fn lux_status lux_player_get_ready_state(lux_handle player, uint32_t* state)
Reads the HTML ready state value from zero to four.

\fn lux_status lux_player_get_network_state(lux_handle player, uint32_t* state)
Reads the HTML network state value from zero to three.

\fn lux_status lux_player_get_statistics(lux_handle player, lux_statistics* statistics)
Reads the statistics snapshot and identifies populated values in its presence mask.

\fn lux_status lux_player_get_error(lux_handle player, lux_error_info* error, char* message, size_t* message_size)
Reads the current media error and copies its message when a buffer is supplied.

\fn lux_status lux_player_poll_event(lux_handle player, lux_event* event, uint8_t* available)
Dispatches and pulls the next event, setting `available` to zero when the queue is empty.

\fn lux_status lux_settings_get(lux_handle player, const char* key, size_t key_size, char* value, size_t* value_size)
Reads an effective setting into a caller-supplied buffer.

\fn lux_status lux_settings_set(lux_handle player, const char* key, size_t key_size, const char* value, size_t value_size)
Sets a user-layer setting from a pointer and byte count.

\fn lux_status lux_player_text_track_count(lux_handle player, size_t* count)
Returns the number of text tracks on a player.

\fn lux_status lux_player_text_track_at(lux_handle player, size_t index, lux_track_handle* track)
Acquires a generation-checked handle for the text track at an index.

\fn lux_status lux_player_add_text_track(lux_handle player, uint32_t kind, const char* label, size_t label_size, const char* language, size_t language_size, lux_track_handle* track)
Adds a text track and returns its handle.

\fn lux_status lux_text_track_release(lux_track_handle track)
Releases a text-track handle.

\fn lux_status lux_text_track_get_kind(lux_track_handle track, uint32_t* kind)
Reads the text-track kind.

\fn lux_status lux_text_track_get_mode(lux_track_handle track, uint32_t* mode)
Reads the text-track mode.

\fn lux_status lux_text_track_set_mode(lux_track_handle track, uint32_t mode)
Sets the text-track mode.

\fn lux_status lux_text_track_get_id(lux_track_handle track, char* id, size_t* id_size)
Copies the text-track identifier to a caller-supplied buffer.

\fn lux_status lux_text_track_get_label(lux_track_handle track, char* label, size_t* label_size)
Copies the text-track label to a caller-supplied buffer.

\fn lux_status lux_text_track_get_language(lux_track_handle track, char* language, size_t* language_size)
Copies the text-track language to a caller-supplied buffer.
