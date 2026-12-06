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

The source can select another track from the active switching set. The fetcher
finishes requests already in flight, then fetches the new initialisation
segment before its media segment. Decoder configuration changes are carried on
the first affected sample.

HLS audio recovery retains the selected track identity, including for
content-steering clones when a pathway ID and resolved index are available.
Manual audio selection rejects switching sets outside the selected HLS video
track's nonempty allowed-audio list. Manual video selection likewise rejects
tracks whose nonempty allowed-audio list excludes the current audio switching
set. Automatic video selection filters candidates by the same compatibility
check when audio is selected, preserving the selected audio. These checks do
not distinguish renditions from different groups within the same switching
set, nor reconcile audio across groups. Empty lists are not restricted by
these checks. If the current video is incompatible, automatic selection can
switch to an eligible compatible candidate; if none is eligible, it retains
the current video and audio.
For a muxed-only HLS audio group, the source does not select an unrelated
audio rendition; playback of the muxed audio remains unsupported. Changing
video between muxed-only and external-audio groups does not reconcile audio.
Audio recovery uses the first track with the selected ID and does not add other
same-ID period tracks as alternatives; lookup itself is not period-scoped. It
does not switch to a corresponding rendition in another audio group because
compatibility with the selected video is not yet established. HLS video
recovery still searches across periods. Parsed audio renditions do not carry
pathway IDs, so network failover between alternatives with empty pathway IDs is
unavailable. Deferred HLS media-playlist indexes also have no default resolver.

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

The source holds one demuxer per selected stream. MPEG-TS segments use the TS
demuxer, while ISO-BMFF initialisation and media segments use the MP4 demuxer.
The initialisation segment establishes stream configuration; each media segment
is reset to offset zero, parsed and converted to encoded samples. Stream ids are
mapped to the pipeline's video and audio ids. The presentation's timeline
mapping is applied to sample timestamps.

Seeking uses each selected track's segment index. Accurate mode keeps the
requested decode position so the playback state machine can discard frames
until the target. Fast mode starts decoding at the preceding segment boundary,
or at the nearest boundary when requested.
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
so audio can enter the next period before video. The fetcher then loads the
new period's initialisation data and segments from the end of the previous
period, and sample timestamps use the new track's timeline mapping. The active
period, which scopes automatic rendition selection and recovery alternatives,
follows the video stream. The end-of-stream notification is withheld until no
later period carries the stream. A dynamic presentation withholds it until a
refresh supplies the next period or turns static, because the presentation can
still grow. The fetcher reports the end of a dynamic period only when the
selected track's period has a finite end.

Decoder reconfiguration across periods relies on the first sample after a new
initialisation segment carrying its configuration, as for a rendition switch.
Period continuity and connectivity descriptors are not yet read, so a boundary
that signals continuity is treated as an ordinary change. Prefetching the next
period's initialisation data before the boundary, and updating the player's
published track list after a seek, are not yet implemented. Streams absent when
the source first opens cannot be added to the existing player merely by seeking
to a later period. Untimed early-available DASH periods at the end of a dynamic
MPD are omitted until their timing becomes known.
When adjacent segments overlap in presentation time, video samples before the
previous segment end are discarded and audio samples are trimmed at that
boundary. A discontinuity starts a new overlap range.

`test/umbra/pipeline/adaptive_source_test.cc` covers accurate and fast segment
lookup, live duration, and a scripted HLS TS segment fetched through the fake
transport and delivered through `SampleSink`.
