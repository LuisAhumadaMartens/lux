# Adaptive source

`umbra::pipeline::AdaptiveSource` adapts an immutable HLS or DASH presentation
to the pipeline's `SampleSource` interface. Manifest probing and parsing happen
before construction; the source receives the parsed presentation, its final
manifest URL, the port's HTTP transport and the task runner.

The source selects the first video switching set in the first available
period. For audio it applies the player's configured preferred-language list
using RFC 4647 basic filtering and truncation. When the initial HLS video
specifies an audio group, only renditions in that group are candidates. For
that group, or a single HLS audio group, it then prefers the default over an
autoselect rendition. Otherwise it takes the first default, autoselect or main
role, or the first playable set.
An enabled audio-description preference selects a description role in the
selected language, including when the manifest default is used. It passes the
selected tracks to `SegmentFetcher`, which resolves
relative segment URLs, fetches initialisation and media segments, observes byte
budgets and keeps delivery ordered. Its default load policy uses the supplied
buffer forward goal and audio/video byte limits; an embedder may supply a
`LoadPolicy` that also accounts for current port budgets and buffered samples.
When a DASH manifest declares no base URL, relative segment references use the
manifest URL, including when recovery is enabled. Static DASH manifests resolve
relative base URLs against the manifest URL before constructing segment indexes.
Dynamic manifests retain their existing relative URL identities across refreshes
and redirects. Resolving their base URLs and alternative-base recovery remain
follow-up work.
Static presentations report their declared duration. Dynamic presentations
report an infinite duration.

The source can select another track from the active switching set. When a
switch preserves requests already in flight, the fetcher also keeps queued
segments that precede them on the old track. It delivers the old track's
segments in order before delivering the new track's initialisation and media.
Every sample the source delivers states the
configuration in effect for it in `config_change`, so no sample depends on an
earlier one that a seek, an overlap trim or a stale ticket discarded (see
[seek generations](seek-generations.md)). A demuxer announces its configuration
again whenever it re-reads an initialisation segment, for example after a seek.
The source records each announcement before it decides whether to keep the
sample, and compares it with the configuration in effect for that stream type.
When codec, codec string, decoder configuration, framing, time base, language
and video or audio format are all identical, the configuration in effect stays
as it is and the samples keep stating it. The sample store tells the port a
configuration only on the first sample that needs another one, so a port is
asked to reconfigure only when something changed.

HLS audio recovery retains the selected track identity, including for
content-steering clones when a pathway ID and resolved index are available.
Manual audio selection checks the selected video's allowed audio switching
sets. A muxed track also belongs to a specific audio group. When a manual or
automatic quality switch changes groups, the source looks for a muxed track
with matching declarations in the destination group. The parser groups named
renditions by name, language and characteristics. A match keeps audio on the
video fetch and updates the enabled track ID. A quality without a matching
muxed track is ineligible. For external audio, the source checks the video's
allowed switching sets and keeps the current audio fetch.

A single URI-less audio rendition in a group supplies the name and language
of the embedded audio track. When several renditions in the group lack a URI,
the menu offers one entry labelled ‘Embedded audio’. The source routes the
first audio stream exposed by the demuxer, including in an audio-only
variant. The manifest supplies no mapping from its stream ID to the rendition
names. Each group has its own track ID and switching set for this unnamed
selection. Two such tracks match when their URI-less declarations agree on
name, language, associated language, channels, in-stream ID and
characteristics, in any declaration order. Each group keeps its own default
and autoselect flags. A quality switch enables the destination track ID.
When the embedded rendition is the group default, a matching language
preference chooses it ahead of an alternate in the same language. A
preference that matches only an external rendition selects that rendition.
Apple's Bip Bop 16:9 playlist has both forms in one group.

### Muxed audio in HLS segments

The first audio stream in a muxed video segment supplies pipeline track 2.
A standalone media playlist can carry audio this way without declaring an
audio menu entry. The audio follows video fetches through seeks and ends
with the video stream.

When a group offers a choice between muxed and external audio, the source
retains encoded muxed audio ahead of the playhead, bounded by the audio byte
budget. Choosing external audio starts the audio fetcher at the handover.
Choosing the muxed rendition again takes audio from the video segments
already fetched and continues with incoming segments. In both paths the first
packet must start at or after the audio handover time. The normal sample-store
splice uses the audio track's replacement window. Video keeps
its position, buffered samples and outstanding requests.

Audio recovery uses the first track with the selected ID and does not add other
same-ID period tracks as alternatives; lookup itself is not period-scoped. It
does not switch to a corresponding rendition in another audio group because
compatibility with the selected video is not yet established. HLS video
recovery still searches across periods. Parsed audio renditions do not carry
pathway IDs, so network failover between alternatives with empty pathway IDs is
unavailable.

The parser builds one Period for each discontinuity sequence of a media
playlist, and each Period holds a track whose index covers only that sequence.
The source plays HLS from one index per track, as it does for a multivariant
playlist, so `manifest::JoinHlsMediaPeriods` replaces those tracks before the
source reads the presentation, at creation and on every update. Each Period
keeps its identifier, start and duration and receives the same track, named
`hls/media`, whose index holds every segment of the playlist with its
discontinuity sequence. A presentation that is not a media playlist with
several Periods is returned unchanged. The track identifier no longer depends
on the discontinuity sequence of the first segment, so a live window that slides
past a discontinuity keeps its selection. Without the join the source ended
after the first sequence.

A multivariant HLS presentation defers the segment index of every variant and
rendition to its media playlist. Unless the configuration supplies an index
resolver, the source uses the default HLS resolver
(`umbra/pipeline/hls_index_resolver.h`). It parses the fetched playlist with
`manifest::ParseHlsMediaPlaylist`, resolving segment, initialisation-section
and key URIs against the final playlist URL, and returns one index for the
whole playlist. Segments keep their discontinuity sequence in that index, so
the rebasing rules below apply unchanged. A multivariant playlist, or a
playlist that does not parse, fails the stream. The index is not cached: a
playlist is fetched again each time its track is selected, and the presentation
type of a multivariant playlist is not updated from the media playlists it
loads.

Each automatic decision first asks the sink for the adaptation limits of the current ticket (see
[adaptation limits](adaptation-limits.md)). The source keeps the selected rendition when automatic selection is off,
and otherwise builds the filter policy from the settings snapshot of the load (`abr.max_height`,
`abr.max_bitrate_bps`), adds the display and overload caps for the shapes of its candidates, and then applies the CMSD
cap and the policy. A limit that changes between two decisions applies to the next request; media already buffered
plays out. The first segment of a presentation is chosen before any limit exists and is not capped by the display.

When a presentation refresh replaces the automatic video rendition while a
manual quality is selected, the source retains the refreshed rendition for
returning to automatic selection. If that rendition disappears or leaves the
selected switching set, it resumes automatic selection from the still-selected
manual rendition instead.

For a dynamic DASH presentation, the source resolves UTC timing before it
starts the segment fetcher. It then refreshes the MPD at its minimum update
period, applies stable presentation snapshots to the selected streams and
stops refreshing when an update changes the presentation to static. See the
[live DASH architecture](dash-live.md) for timing and refresh rules.

For a dynamic HLS presentation, the source publishes a new seekable range to the sink each time a refresh changes the
live window, through `SampleSink::OnSeekableRangeChanged`. The playback state machine clamps seeks against the latest
range, so a sliding window stays seekable and expired positions are no longer offered. Playlist timelines start at
zero, but the timestamps inside live segments are arbitrary. The source measures the offset between the first demuxed
sample and the start of its segment once, applies it to every selected stream, and so places samples on the playlist
timeline that the seekable range describes. Static HLS keeps its container timestamps.

The source holds one demuxer per selected stream. MPEG-TS segments use the TS
demuxer, ISO-BMFF initialisation and media segments use the MP4 demuxer, and
packed AAC, MP3, AC-3 and E-AC-3 segments use the packed-audio demuxers. The
extension chooses the demuxer, case-insensitively, and the content is probed
after any ID3 tags when the extension is unknown.

An HLS media playlist has no way to say that it carries only audio, so every
variant and every standalone playlist is a video track. When the segments of
the selected video track demux to audio and no video, and no separate audio
rendition is selected, the source publishes that audio as the stream of the
audio pipeline track and ends it with the playlist. Packed-audio playlists and
audio-only TS variants open this way.
The initialisation segment establishes stream configuration; each media segment
is reset to offset zero, parsed and converted to encoded samples. Stream ids are
mapped to the pipeline's video and audio ids. The presentation's timeline
mapping is applied to sample timestamps.

Seeking uses each selected track's segment index. Accurate mode keeps the
requested decode position so the playback state machine can discard frames
until the target. Fast mode starts decoding at the preceding segment boundary,
or at the nearest boundary when requested.

A segment is not always an access point. Without `EXT-X-INDEPENDENT-SEGMENTS`, a segment may start in the middle of a
group of pictures. Apple's Bip Bop 16:9 vector has segments whose first access unit is a P frame, because its key
frames fall a few frames into the segment. Decoding from that sample is harmless when the decoder already holds the
references, and wrong when it does not. After a seek, after a switch to another rendition and after a discontinuity,
the decoder holds the old stream's references and parameter sets, so FFmpeg's H.264 decoder reads slices of the new
stream against the old picture size and reports `first_mb_in_slice overflow`, `mb_type too large` and `concealing ...
errors in P frame` for every frame-thread context (#994). The source therefore drops the video samples of the first
segment after one of those events until the first key frame. The first sample it keeps carries the discontinuity flag
of the samples it dropped; its configuration is stated like every other sample's. A segment that has no key frame at
all is dropped, and the rule ends at the next segment, so a stream whose key frames are not flagged still plays, with
the old behaviour. Audio is not affected. A seek into such a segment presents video from its first key frame, up to one group of pictures after
the requested position, while the audio starts at the requested position. Fetching the preceding segment to decode from
the real access point stays open work.

Two faults produced the decoder errors of #994, and both are covered. A configuration announced on one sample was lost
with that sample, so the rendition after a seek during a switch reached the decoder labelled with the previous one
([ADR-0055](../adr/0055-make-each-seek-generation-self-describing.md)); every sample now states its configuration. A
segment that starts in the middle of a group of pictures is dropped until its first key frame, as described above.
With both in place, Apple's Bip Bop 16:9 master plays from 1,770 s to the end, and from the start for 150 s with
adaptation enabled, with no decoder error. The FFmpeg decoder tests `DecodesASwitchWhoseEverySampleStatesItsConfiguration`
and `DecodesASeekIntoALargerRenditionOnADecoderOpenedSmaller` decode every frame of a 160x90 to 320x180 switch
bit-exactly, including a landing in the larger rendition on a decoder opened for the smaller one.

For DASH, a seek selects tracks from the destination period, preferring the
selected audio language and role where they are available, and retaining that
preference across periods without audio. Language alone is preferred if the
role is unavailable, with the previous adaptation set ID breaking ties among
same-language sets. Language tags are compared case-insensitively in both
cases. An exact role match is preferred; if none exists, a set containing all
selected roles is preferred over a language-only match. Otherwise the first
available set is used. Track lookup
and refresh remain scoped to the owning period even when representation
identifiers are reused. Seeking to a gap fails; a missing previously published
stream ends for that seek. An initial position at the presentation end may
fetch a segment to discover stream information.
Seeks requested from demux callbacks are deferred until the current callback
unwinds; a newer seek supersedes a pending one, and sample requests for the
pending ticket are retained. The default fetch window does not move before the
initial or seek decode position when a sample request arrives before samples.
The window ends one forward goal after the playhead. The playhead is the sink's `PlaybackPosition` for the current
ticket, else the last position it reported in this generation, else the seek or start position. The source refreshes
the window whenever it is asked for samples, after each delivery and after each automatic decision. While a stream
waits for the window to open, with a grant outstanding and nothing queued, the source polls the playhead every 250 ms
so that the window follows playback even when no other event arrives. The poll keeps running while the loader is
busy with the last in-window request, so a grant that outlasts that request still sees the window open afterwards. A window that followed the demuxed end would
advance by a goal at every grant, and a fast network would then download the whole presentation, which exhausted
the 512 MiB of a WebAssembly module on a 10-minute stream. A window that followed the delivered end would run a
forward goal ahead of what the port has consumed and delay every automatic decision by that much.
The buffer level given to the ABR policy is the contiguous video media the source holds from the playhead: the end of
the buffered range that contains the playhead, minus the playhead, or 0 when the playhead lies in a hole or outside
every range. Gaps of up to 100 ms between samples do not split a range. Media beyond a DASH period gap or a dropped
section in a rendition switch therefore does not count. A track restart discards samples still in the source queue.
The source retains the ranges it has already delivered up to the earliest replacement time. Holes in those ranges
remain holes. The level is −1 while the playhead is unknown, and the
decision is still made. The segment duration in the snapshot is the duration of the next video segment that the
fetcher will request, taken from its effective index, so a SegmentBase index resolved from the media file and an
explicit index with holes both give the duration of the segment that comes next; it is 4000 ms when none is known.
Presentation updates superseded by a synchronous seek are retried against the
selected tracks after that seek. Pending updates are coalesced to the newest
snapshot rather than being treated as fatal refresh failures. Each queued
snapshot retains its final manifest URL. Pending seeks use the committed URL;
refresh fetches use the update's URL, and the snapshot and recovery URL are
committed together after the selected streams have been updated.

When a DASH stream reaches the end of its period, the source moves that
stream to the following period without a seek. It applies the same track
preference as a seek, so the selected audio language and role carry over, and
it skips periods that lack that stream type. Each stream moves independently,
so audio can enter the next period before video.

The handover is per stream and coherent. The source publishes the new track
and the new owning period before it asks the fetcher to select the track, so a
successor that is already exhausted advances again from its own state. The
selection carries the period start, and the fetcher restarts that stream at
the boundary instead of at the end of the last outgoing segment. Selecting a
track whose identifier repeats from the previous period is a handover, not an
in-period update, so the initialisation data is delivered again. Outgoing
samples at or after the period end are dropped when a later period follows, and
the overlap trim of the next period is measured against the clipped end, so a
segment that overhangs the boundary neither skips nor duplicates media. The
default fetch window measures playable time across a period boundary. Once
the window reaches beyond the outgoing stream's last segment, it skips the
gap to the incoming period and spends the remaining forward goal there.
For example, with the playhead at 4 s, a 2 s goal and a gap from 4 s to 8 s,
the stream can fetch segments starting before 10 s. Audio and video account
for their own gaps. A seek clears both streams' gap history. A caller-supplied
load policy sets its own window.

Sample timestamps use the selected track's timeline mapping. The active period,
which scopes automatic rendition selection, follows the video stream. Recovery
alternatives and manual audio selection use the period that owns the stream in
question, so an audio failure never picks an alternative from the period that
video is still playing.

The end-of-stream notification is withheld until no later period carries the
stream. A dynamic presentation withholds it until a refresh supplies the next
period or turns static, because the presentation can still grow. The fetcher
reports the end of a dynamic period when its frontier reaches a finite period
end. It also reports it when the index is exhausted and the period is closed,
meaning that a later period exists and the live edge has passed that period's
end, so an explicit timeline that stops short of its period cannot stall. A
refresh drops any deferred completion for a stream and lets the fetcher report
the end again at the refreshed period end, so a period that a refresh extends
is fetched in full before the stream advances. When a sliding refresh removes
the period of a stream that has already finished, the stream continues with the
first later period of the new presentation.

Decoder reconfiguration across periods relies on the samples after a new
initialisation segment stating their configuration, as for a rendition switch.
The configuration in effect changes only when an announcement differs from it,
so a boundary between identical configurations causes no reconfiguration. The parser reads the `urn:mpeg:dash:period-continuity:2015`
and `urn:mpeg:dash:period-connectivity:2015` descriptors of a Period into
`Period::continuous_with` and `Period::connected_with`, and continuity implies
connectivity. When a stream hands over to a Period that signals continuity with
the outgoing one, the first sample's configuration is compared without the codec
string, the time base and the language, so those differences announce nothing.
The codec, the codec configuration bytes, the framing, the picture size, the
colour description and the sample rate or channel layout must still match,
otherwise the source announces the change as for any other boundary. Connectivity
alone changes nothing: timestamps already continue across Periods, because the
period timeline mapping places every Period at its start.

The source gives the fetcher the track that follows each selected stream, found
with the rules above, after every selection and every committed presentation
update. The fetcher prefetches that track's initialisation data once the
outgoing stream has queued its last segment ([segment
fetching](segment-fetching.md)), so a handover with a new initialisation segment
waits for no request. A dynamic presentation without the next Period has no
successor.

The player's track lists follow the active Period. After the source has opened,
each automatic Period transition, and each seek that reopens a DASH presentation
at a later position, gives the sink the audio and video tracks of the Period that
now plays through `SampleSink::OnTracksChanged`. The state machine replaces its
copy of the lists and wakes the event queue. On the next dispatch the player
compares the new lists with the published ones, queues `addtrack` and
`removetrack` events for the differences and one `change` event when the selected
track differs. An outgoing track whose identifier does not exist in the
successor Period disappears from the list. The list changes when the source
enters the Period, which can precede its presentation by the buffered amount.
Streams absent when the source first opens cannot be added to the existing player
merely by seeking to a later period. Untimed early-available DASH periods at the
end of a dynamic MPD are omitted until their timing becomes known.
When adjacent segments overlap in presentation time, video samples before the
previous segment end are discarded and audio samples are trimmed at that
boundary. A discontinuity starts a new overlap range.

An HLS stream may reset its media timestamps at `EXT-X-DISCONTINUITY`, and the
two sides of the tag may use unrelated timestamp bases. The source keeps the
discontinuity sequence of the first segment that it fetches, from either kind,
as the anchor.
Segments of the anchor sequence keep the container timestamps, and the first
sample of the first such segment records its offset from the segment start (the
skew, for example the 1.4 s that FFmpeg's MPEG-TS muxer adds). The first sample
of the first segment of any other sequence is placed at the segment start plus
that skew, using the DTS when it is present. The resulting shift is remembered
for the sequence, so later segments of the same sequence, and segments fetched
again after a seek, use it unchanged. Timed metadata and text samples use the
shift but never establish it. DASH presentations are not rebased, because
their period timeline mapping already does this.

The skew is measured on the timestamp that the container states, not on the
one the demuxer delivers. The MP4 demuxer shifts every sample of a track by the
track's edit list: an initial empty edit delays the track, and a start offset
such as AAC priming moves it earlier (see [demuxers](demuxers.md#timestamps)).
Those shifts are the packager's statement about how the tracks of a segment sit
against each other, so they must survive the rebase. Measured on the delivered
timestamp, a video track with a 21.354 ms empty edit that arrives first would
record that delay as skew, and the shift would remove it from every track: the
video would then play 21 ms early against its audio, and the same ladder
packaged as MPEG-TS and as fMP4 would present a frame at different times. The
source therefore asks the demuxer for the container timestamp of the sample
(`Demuxer::ContainerTimestamp`, the delivered one by default) before it measures
the skew or places the first sample after a discontinuity. A media
playlist of type `VOD` keeps the container timestamps of its anchor sequence,
but a multivariant playlist is dynamic until its media playlists are known, so
the rule matters for VOD streams reached through one.

The skew and the shifts are shared by the video and audio fetches. Whichever
kind first reaches a sequence establishes its shift, and the other kind applies
the same one, so a packed-audio rendition, whose ID3 timestamps share the
timeline of the video, keeps the offset that the new timestamp base gives it
from the video instead of collapsing to the offset it had before the tag.

A seek clears the stream information of each kind and waits for the demuxer to
announce its streams again, which an MP4 demuxer does when the initialisation
segment is replayed. A static presentation keeps the stream information of a
selected track when the seek lands at or after the end of that track's segment
index, because no segment will announce it. This happens when an audio
rendition is shorter than the video (the Bip Bop alternate audio is 1,790.2 s
and the video 1,800.0 s). Without it the source would never open again after
the seek, and no kind would deliver samples. The fetcher reports the end of
such a track, so the audio ends without samples while the video plays to its
own end. The MPEG-TS demuxer keeps its stream description across
`Reset` and announces nothing, so the source keeps the stream information of
every kind that uses an MPEG-TS demuxer, as long as the seek does not change the
selected tracks, and offers the description to the sink again once the seek has
started. A seek within an HLS MPEG-TS stream therefore delivers samples for the
new ticket, flags the first one as a discontinuity and keeps the timestamp
shift of the discontinuity sequence that it lands in.

`test/umbra/pipeline/adaptive_source_test.cc` covers accurate and fast segment
lookup, live duration, and a scripted HLS TS segment fetched through the fake
transport and delivered through `SampleSink`. The discontinuity tests parse
their playlists with `ParseHlsPlaylist`, so the source sees the presentation
that the parser builds, and one of them checks that every segment is requested.
Two tests serve an fMP4 segment whose video track starts with an empty edit and
whose audio track has none, once from a media playlist and once through a
multivariant playlist, and check that the first video sample keeps its 21 ms delay
and the first audio sample does not.
Four tests join the TS fixture with a copy whose timestamps are an hour later
(`h264_aac_rebased.ts`) across
`EXT-X-DISCONTINUITY` and check that video decode times stay contiguous, that a
later segment of the same sequence reuses the shift, that sequences after the
anchor are each rebased, and that a playlist without the tag keeps the
container timestamps. Two more tests serve a TS video with an alternate packed
audio rendition: one seeks to 8 s and checks that the audio segment requested
is the third and that both streams resume at 8 s, and one seeks past the end of
a shorter audio rendition and checks that the audio ends, the video still
delivers its segment and no audio segment is requested. A further test checks
alignment with FFmpeg-generated media. `generate_ts.sh` writes two 0.64 s TS
video segments that start at 10 s and two packed AAC segments, and the test
precedes each AAC segment with a `com.apple.streaming.transportStreamTimestamp`
tag that is 20 ms later than its video segment. The video presentation times
must stay on the 40 ms frame grid, every AAC frame must sit within one
microsecond of the grid that its first frame and the 1024-sample frame duration
define, and the audio of each segment must start exactly 20 ms after its video.

A rendition selection takes effect for the first segment requested after the
request that is in flight when it is made, and a segment that has not yet been
requested uses the newest selection. Media that is already buffered is replaced
by a separate step, `SampleSource::RestartTrack`, whose contract is in
[track switching](track-switching.md#source-restarttrack). The section
"Restarting one track" below describes how the adaptive source implements it. The same file forces a switch at every
segment boundary of a DASH presentation with a 160x90 Constrained Baseline and a
320x180 High rendition, both generated by FFmpeg
(`test/umbra/demux/fixtures/generate.sh`) and served as separate initialisation
and media segments. Through the playback state machine and the fake port, the
test checks that the delivered video samples keep a continuous 40 ms timeline
whose sizes and key flags match the `ffprobe` goldens of the rendition each
segment came from, that every switch carries a configuration change with the new
dimensions on the first sample of the segment, and that no `waiting` event
follows the first `playing` event. A second test runs the same renditions as an
HLS fMP4 presentation: a multivariant playlist, one media playlist per variant
with `EXT-X-MAP`, and the default HLS index resolver. It expects the same media
requests, one initialisation segment per rendition, one playlist request each
time a variant is selected, and the same samples and events. A third test runs
the same two renditions as MPEG-TS (`test/umbra/demux/fixtures/generate_ts.sh`
cuts each into four keyframe-aligned two-second files with the FFmpeg segment
muxer): the media playlists have no `EXT-X-MAP`, no initialisation segment is
requested, and the samples are compared with `ffprobe` goldens of the
concatenated segments. A static HLS presentation keeps the container timestamps,
so the timeline starts at the muxer's 1.4 s offset and stays contiguous across
every switch, and each switch still carries the configuration change that the
transport stream demuxer derives from the in-band parameter sets. This is the
Umbra half of the forced-switch acceptance criterion of issue 104. The desktop
decoder has a matching test (`ConfigChangeTest` in
`penumbra/desktop/ffmpeg_decoder_test.cc`): it demuxes every transport stream
segment on its own, forces the same low, high, low, high order with a
configuration change on the first sample of each switched segment, decodes the
200 samples in one FFmpeg session through three resolution and profile changes,
and requires every frame digest to equal the digest from decoding the whole
rendition. A golden frame log driven through the full player and the Apple and
DASH-IF conformance sets remain open.

The same file switches the audio language of a DASH presentation while playing.
One 160x90 video representation and two stereo AAC language sets (English with
the `main` role, Spanish with the `alternate` role, generated by the same script
as 94-frame fragments) are served as separate initialisation and media segments.
The test selects the Spanish track after the second segment has been fetched and
checks, through the playback state machine and the fake port, that segments two
and three come from the Spanish set after its own initialisation segment, that
no audio sample carries a configuration change, because both language sets share
one AAC configuration, and that the audio timeline stays contiguous. It also checks that the video samples keep their
40 ms timeline with no configuration change, that no `waiting` event follows the
first `playing` event, and that the video track selection is unchanged. This is
the Umbra half of the audio-switch acceptance criterion of issue 125.

The desktop evidence test starts the synthetic DASH clip in English and selects
Spanish at three seconds. The loopback server must receive requests for the
opening English segment and the Spanish segment at the four-second splice.
The evidence checker requires all 300 stamped video frames in order, with the
expected media timestamps and within the frame lateness limit. It also checks
the joins between recorded audio spans, normal playback completion and no
`waiting` events after startup. Identifying the new language at the DASH audio
sink remains open under issue 980.

The Apple `bipbop_16x9` conformance run switches from muxed tones to alternate
speech, changes video quality while retaining the speech, then switches back to
tones. The run checks the decoded audio and requires continuous video with no
playback restart. The local verification recorded zero dropped frames.

## Restarting one track

`RestartTrack(ticket, track_id, window)` repositions the video track (pipeline track 1) or the audio track (pipeline
track 2) without a seek. The source asks `SegmentFetcher::RestartStream` to reposition that stream kind, drops what it
holds for the track and resumes with the rendition that is selected at that time, so a caller selects first and
restarts second.

| Step | What the source does |
|------|----------------------|
| Check | Returns false and changes nothing when the checks under "Limits" fail |
| Rendition | For video without a manual choice the source runs its automatic decision and validates the restart window for the chosen rendition before it changes anything. When the rendition changes, the selection and the restart are installed under one `SegmentFetcher::HoldScheduling` hold, so no request is planned between them |
| Fetcher | Cancels every request of the kind, discards its queue, chooses the first segment from the window and returns a new generation. The other kind keeps its requests, its generation, the initialisation cache and the recovery state |
| Floor | The source keeps one generation floor per stream kind. Callbacks of the kind with an older generation are ignored, so no segment fetched for the earlier position is demuxed. A seek raises both floors |
| Queue | The kind's sample queue and its outstanding grant are dropped and its demuxer is reset, as a seek does. The ticket does not change. The caller requests samples again |
| Configuration | Every sample carries the configuration in effect, so the first sample after the restart states the complete configuration of the stream whether or not it equals the one delivered before, and a configuration announced by a sample the source dropped still reaches the first sample it keeps |
| Supersession | A later restart of the track replaces an earlier one. A seek clears every restart |

The fetcher chooses the first segment by the kind of stream. Audio starts at the segment that contains `earliest`,
because every audio sample is an access point. Video starts at the first segment that begins at or after `earliest`
and never after the segment that contains `latest`, because segments of a video stream start at an access point. When
no segment begins after `earliest`, the last one is used. An `earliest` beyond the end of the index ends the track.
When the index of the new rendition is not loaded, as for an HLS media playlist or a DASH `SegmentBase`, the
fetcher keeps the window, fetches the index and chooses the segment when it resolves. A restart is dropped when a
selection of another rendition replaces the stream before that, and the stream then continues from `earliest`.

Samples that precede the first access point of a segment that does not start at one are not removed by the source. The
sample store drops them when it splices (ADR-0053, invariant T1).

### Limits

The source refuses, so the selection applies to the next fetch, when:

- The ticket is not the source's current one, the source is not open, a seek is pending, or the call comes from inside
  a delivery of samples or a presentation update.
- The track is unknown, has no selected rendition, or the window is reversed or not finite.
- An audio-only video-kind playlist supplies track 2, or restarting video would also reposition muxed audio.
  A declared muxed audio rendition can restart on its own when a retained audio access point lies in the window.
- A DASH window starts before the period of the selected rendition or ends after it, so a window never crosses a
  period boundary.
- The presentation is dynamic and the window is not inside the available range: the DASH availability window at the
  wall clock, or the live window of an HLS playlist.

`ProgressiveSource` and every source that does not override the call refuse.

`AdaptiveSourceRestartTest` in `test/umbra/pipeline/adaptive_source_test.cc` runs the contract of
`RestartContractTest` against the adaptive source. It restarts a video track from the 160x90 rendition to the 320x180
one for DASH, HLS fMP4 and HLS MPEG-TS, and an audio track from English to Spanish, and compares the delivered
samples with the `ffprobe` goldens. It checks the request log, including that the request in flight at the restart
is cancelled and delivers nothing, that the other track keeps its requests and samples, that a second restart and a
seek each supersede the earlier restart, that a live window outside the available range is refused, and that each
refusal changes nothing.
