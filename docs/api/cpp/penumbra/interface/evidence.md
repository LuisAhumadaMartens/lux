\file penumbra/interface/evidence.h
Records of what a player presented, the recorder that a port writes them to, and the frame stamp word.

A port that is given a recorder in PlayerConfig::evidence writes one EvidenceRecord for each frame it presents or
drops, each span of audio that its device reads, each change of its clock and each state it reports. Umbra adds the
element's events, seeks and rendition changes to the same recorder.
[Playback evidence](https://github.com/LuisAhumadaMartens/lux/blob/main/docs/architecture/playback-evidence.md)
lists the fields that each kind uses, the recording rules and the wire format.

\var penumbra::kEvidenceUnknown
Value of a record field that carries no measurement.

\enum penumbra::EvidenceKind
What a record reports.

\var penumbra::EvidenceKind::kPortAttached
A port created a player that records. It is the first record of that player, and `value` is the port's contract
version.

\var penumbra::EvidenceKind::kPlayerState
The port reported a PlayerState, held in `detail`. `count` is 1 when the event names the track in `track_id`.

\var penumbra::EvidenceKind::kClock
The media clock started, stopped, changed rate or jumped. `clock_time_us` is its position and `value` its rate in
millionths, zero when held.

\var penumbra::EvidenceKind::kVideoPresented
The sink took a frame for display. `media_time_us` is its presentation time, `duration_us` its duration,
`clock_time_us` the clock at that moment and `value` its frame stamp word.

\var penumbra::EvidenceKind::kVideoDropped
The port dropped a frame for the VideoDropReason in `detail`. The other fields are those of kVideoPresented.

\var penumbra::EvidenceKind::kVideoDisplayed
A presenter reported that a frame reached the display. `monotonic_ns` is that instant.

\var penumbra::EvidenceKind::kAudioRendered
The audio device read a span of media. `media_time_us` is its first frame, `duration_us` the media duration it
covers, `count` the frames read and `value` their sample rate. The device thread does not read the media clock, so
`clock_time_us` is unknown.

\var penumbra::EvidenceKind::kAudioSilence
The audio device played silence while the player was presenting, for the AudioSilenceReason in `detail`. `count`
is the number of silent frames.

\var penumbra::EvidenceKind::kAudioSkipped
The port discarded decoded audio that overlapped what it had already queued. `count` is the number of frames.

\var penumbra::EvidenceKind::kAudioLatency
The output latency of the audio route, in `duration_us`.

\var penumbra::EvidenceKind::kMediaEvent
Umbra queued an element event. `detail` identifies the event and `media_time_us` is `currentTime`.

\var penumbra::EvidenceKind::kSeek
Umbra sent a seek to the port. `ticket` is the new ticket, `detail` the EvidenceSeekMode, `media_time_us` the
position that was asked for and `value` the position that was sent, which differs for a fast seek.

\var penumbra::EvidenceKind::kRendition
A source delivered the first sample of a rendition: the first of a track under `ticket`, or the first after a
switch. `media_time_us` is that sample's time, `count` the index of the rendition and `value` its bit rate.

\var penumbra::EvidenceKind::kLost
The recorder refused records because it was full. `count` is how many.

\enum penumbra::VideoDropReason
Why a port dropped a decoded frame.

\var penumbra::VideoDropReason::kLate
The clock had passed the frame before the sink could take it.

\var penumbra::VideoDropReason::kSkippedToKeyframe
The port skipped the frame to resynchronise at a later key frame.

\var penumbra::VideoDropReason::kRefused
The presenter could not accept the frame's surface.

\enum penumbra::AudioSilenceReason
Why the audio device played silence while the player was presenting.

\var penumbra::AudioSilenceReason::kUnderrun
The device asked for audio that was due and the port had none.

\var penumbra::AudioSilenceReason::kGap
The stream has a gap in its timestamps, which the port filled.

\enum penumbra::EvidenceSeekMode
How a recorded seek chose its position.

\var penumbra::EvidenceSeekMode::kAccurate
The seek presents the frame at the target.

\var penumbra::EvidenceSeekMode::kFast
The seek presents a key frame near the target.

\struct penumbra::EvidenceRecord
One fixed-size observation. A field that a kind does not use holds kEvidenceUnknown, or zero for `count` and
`detail`.

\var penumbra::EvidenceRecord::kind
What the record reports.

\var penumbra::EvidenceRecord::detail
Enumerator that belongs to the kind, as an integer.

\var penumbra::EvidenceRecord::track_id
Stream that the record is about, for kinds about one stream.

\var penumbra::EvidenceRecord::ticket
Ticket of the generation that the record belongs to.

\var penumbra::EvidenceRecord::monotonic_ns
Instant of the observation on the recorder's monotonic clock, in nanoseconds. The recorder fills it when the
producer leaves it unknown.

\var penumbra::EvidenceRecord::media_time_us
Position on the presentation timeline, in microseconds.

\var penumbra::EvidenceRecord::clock_time_us
Position of the media clock when the record was written, in microseconds.

\var penumbra::EvidenceRecord::duration_us
Media duration that belongs to the kind, in microseconds.

\var penumbra::EvidenceRecord::count
Number of units that belongs to the kind.

\var penumbra::EvidenceRecord::value
One number that belongs to the kind.

\struct penumbra::FrameStamp
Identity that a generated test clip carries in its picture.

\var penumbra::FrameStamp::stream
Number of the stream, rendition or encode that the frame belongs to, from 0 to kFrameStampMaxStream.

\var penumbra::FrameStamp::frame
Index of the frame in presentation order, from 0 to kFrameStampMaxFrame.

\fn constexpr bool penumbra::FrameStamp::operator==(const FrameStamp&, const FrameStamp&)
Whether two stamps name the same frame of the same stream.

\var penumbra::kFrameStampMaxStream
Largest stream number that a stamp can carry.

\var penumbra::kFrameStampMaxFrame
Largest frame index that a stamp can carry.

\var penumbra::kFrameStampMarker
Bits that every stamp word carries above the stream number, so that an arbitrary number is not read as a stamp.

\fn constexpr std::optional<uint32_t> penumbra::PackFrameStamp(FrameStamp stamp) noexcept
Returns the 32-bit word of a stamp: the marker, the stream number and the frame index. Returns no value when the
stream number or the frame index does not fit.

\fn constexpr std::optional<FrameStamp> penumbra::UnpackFrameStamp(int64_t word) noexcept
Returns the stamp that a word carries, or no value when the word is unknown, out of range or lacks the marker. It
accepts the `value` of a video record directly.

\class penumbra::EvidenceRecorder
Destination of evidence records.

Umbra implements it and hands it to a port in PlayerConfig::evidence. A port may call it from any thread,
including the audio device thread.

\fn virtual void penumbra::EvidenceRecorder::Record(const EvidenceRecord& record) noexcept
Stores a copy of the record. It takes no lock, allocates nothing and never calls back into the caller. A record
whose `monotonic_ns` is unknown receives the current time. A recorder that is full refuses the record and counts
it.

\fn virtual int64_t penumbra::EvidenceRecorder::NowNs() const noexcept
Returns the current time on the monotonic clock that stamps the records, in nanoseconds. A port that measured an
instant on another clock, such as the time a frame reached the display, reads both clocks together and subtracts
the age of the instant to fill `monotonic_ns`. It takes no lock and allocates nothing, like Record.
