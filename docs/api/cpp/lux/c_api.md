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
reports the platform's presentation mode with `lux_ui_notify_presentation`.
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

\struct lux_ui_config
UI creation options.

\typedef lux_ui_config
The UI configuration structure.

\var lux_ui_config::struct_size
The size in bytes of the configuration structure, covering at least `right_to_left`.

\var lux_ui_config::layout
The layout of the renderer's surface, as a `LUX_UI_LAYOUT_*` value.

\var lux_ui_config::right_to_left
Set to 1 when the renderer's surface is right-to-left, or 0 otherwise. Only 0 and 1 are valid.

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

\struct lux_ui_frame
The result of taking a frame: the section versions of the pinned snapshot and the sections that changed.

\typedef lux_ui_frame
The UI frame structure.

\var lux_ui_frame::struct_size
The caller-supplied size, at least `sizeof(lux_ui_frame)`.

\var lux_ui_frame::changed_sections
A bit mask in which bit `s` is set when the version of section `s` differs from the previous take. The first take sets
all six bits.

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

\def LUX_UI_SECTION_COUNT
The number of UI sections, which is the length of `lux_ui_frame::section_versions`.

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
Reads the statistics snapshot and identifies populated values in its presence mask. A caller built against an earlier header may pass a smaller `struct_size`, and only the fields that fit are written.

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
Sets the text-track mode.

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
from the player's `ui.*` and `ads.ui.*` settings and from `playback.seek.default_mode`. `ui` receives the handle, and
is set to zero when the call fails.

Returns `LUX_STATUS_INVALID_HANDLE` when `player` does not identify a live player, and `LUX_STATUS_WRONG_THREAD` off
the player's owner thread. Returns `LUX_STATUS_INVALID_ARGUMENT` when `config` or `ui` is null, when `struct_size` does
not cover `right_to_left`, when `layout` is not a `LUX_UI_LAYOUT_*` value, when `right_to_left` is neither 0 nor 1, or
when the player already has a UI. Returns `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_destroy(lux_ui_handle ui)
Detaches the UI from its player and invalidates its handle.

The player keeps playing, and can be given a new UI. Host effects that were not polled are discarded.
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
sections whose version differs from the previous take, and the UI clock. The snapshot stays pinned until the next take,
so the sections read after one take come from one snapshot, whatever is dispatched in between. Taking a frame marks its
announcements as delivered, so each announcement appears in exactly one changed announcements section. A renderer takes
a frame at the start of its next display frame after the notify hook fires, and after each of its own dispatches.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `frame` is null or `struct_size` is less than `sizeof(lux_ui_frame)`.
Returns `LUX_STATUS_INVALID_HANDLE` for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's
owner thread, and `LUX_STATUS_UNSUPPORTED` in a build without the UI module.

\fn lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json, size_t* json_size)
Copies one section of the pinned snapshot as a UTF-8 JSON object.

`section` is a `LUX_UI_SECTION_*` value. Set `*json_size` to the buffer capacity. A null buffer requires zero capacity
and queries the size. If the buffer is null or too small, the function sets `*json_size` to the required bytes, copies
nothing and returns `LUX_STATUS_BUFFER_TOO_SMALL`. Retry with a buffer of that size; the section does not change until
the next `lux_ui_take_frame`. On success `*json_size` is the number of bytes copied, and the JSON is not
zero-terminated. The first member of the object is `version`, the same number as the section's entry in
`lux_ui_frame::section_versions`.

Returns `LUX_STATUS_INVALID_ARGUMENT` when `section` is not a `LUX_UI_SECTION_*` value, when `json_size` is null, when
`json` is null and the capacity is not zero, or when no frame has been taken yet. Returns `LUX_STATUS_INVALID_HANDLE`
for an unknown or released UI handle, `LUX_STATUS_WRONG_THREAD` off the player's owner thread, and
`LUX_STATUS_UNSUPPORTED` in a build without the UI module, which also sets `*json_size` to zero.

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
