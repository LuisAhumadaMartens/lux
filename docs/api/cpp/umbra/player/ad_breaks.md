\file umbra/player/ad_breaks.h
Ad breaks on the presentation timeline.

These types carry the ad-break table that
[ADR-0048](../../../../adr/0048-map-ad-timelines-explicitly-and-split-current-time-by-ad-model.md) introduces. Times
are in seconds. They are experimental extensions with no HTML counterpart.

\struct umbra::player::StitchedAdBreak
An ad break stitched into the stream, as an SSAI provider such as IMA DAI or the app's cue points describe it.

\var umbra::player::StitchedAdBreak::id
The identifier of the break, as the provider or the cue point names it.

\var umbra::player::StitchedAdBreak::start
The start of the break in stream time, which is the time `currentTime` reports for a stitched stream.

\var umbra::player::StitchedAdBreak::duration
The length of the break in seconds.

\var umbra::player::StitchedAdBreak::skip_control_offset
How far into the break, in seconds, the skip control opens, as the HLS `X-SKIP-CONTROL-OFFSET` attribute gives it. Empty means the break has no skip
control. Negative or non-finite values are rejected.

\var umbra::player::StitchedAdBreak::skip_control_duration
How long the skip control stays open, in seconds, as the HLS `X-SKIP-CONTROL-DURATION` attribute gives it. Empty means it stays open to the end of the
break. It needs an offset and must be positive.

\var umbra::player::StitchedAdBreak::restrict_skip
Whether the break may not be skipped, as the HLS `X-RESTRICT` attribute's `SKIP` value says. While it plays, forward
seeks and rates above 1 are rejected.

\var umbra::player::StitchedAdBreak::restrict_jump
Whether a seek may not pass the break without playing it, as the HLS `X-RESTRICT` attribute's `JUMP` value or DASH
`noJump` says.

\struct umbra::player::ServerGuidedAdBreak
A server-guided break, such as an HLS interstitial that plays in place on the same pipeline, placed by content time.

\var umbra::player::ServerGuidedAdBreak::id
The identifier of the break, as the `ID` attribute of the interstitial names it.

\var umbra::player::ServerGuidedAdBreak::content_start
The content time at which the break starts, which is the time `currentTime` reports for server-guided breaks.

\var umbra::player::ServerGuidedAdBreak::duration
The length of the ad media the stream plays for the break, in seconds.

\var umbra::player::ServerGuidedAdBreak::resume_offset
How far content moves on while the break plays, in seconds, as `X-RESUME-OFFSET` gives it. Empty means the break
replaces its own duration of content, and 0 means it is inserted without replacing any.

\var umbra::player::ServerGuidedAdBreak::skip_control_offset
How far into the break, in seconds, the skip control opens, as the `X-SKIP-CONTROL-OFFSET` attribute gives it. Empty means the break has no skip
control. Negative or non-finite values are rejected.

\var umbra::player::ServerGuidedAdBreak::skip_control_duration
How long the skip control stays open, in seconds, as the `X-SKIP-CONTROL-DURATION` attribute gives it. Empty means it stays open to the end of the
break. It needs an offset and must be positive.

\var umbra::player::ServerGuidedAdBreak::restrict_skip
Whether the break may not be skipped, as the `X-RESTRICT` attribute's `SKIP` value says. While it plays, forward seeks
and rates above 1 are rejected.

\var umbra::player::ServerGuidedAdBreak::restrict_jump
Whether a seek may not pass the break without playing it, as the `X-RESTRICT` attribute's `JUMP` value says.

\struct umbra::player::ClientSideAdBreak
A client-side break, such as a VMAP break, which the ad integration plays outside the content, placed by content time.

\var umbra::player::ClientSideAdBreak::id
The identifier of the break, as the ad schedule names it.

\var umbra::player::ClientSideAdBreak::content_start
The content time at which the break plays. 0 is a pre-roll and infinity is a post-roll.

\struct umbra::player::AdBreakInfo
An ad break as Player::ad_breaks() and Player::current_ad_break() report it.

\var umbra::player::AdBreakInfo::id
The identifier of the break.

\var umbra::player::AdBreakInfo::start
The start of the break in presentation time. For server-guided breaks that is the stream's time, not `currentTime`,
which reports content time. A client-side break takes no presentation time, so its start, end, content start and
content resume are all the content time at which it plays.

\var umbra::player::AdBreakInfo::end
The end of the break in presentation time.

\var umbra::player::AdBreakInfo::content_start
The content time reported while the break plays. Content time stays there until the break ends.

\var umbra::player::AdBreakInfo::content_resume
The content time at which content continues after the break. It equals `content_start` for a stitched break and for an
inserted server-guided break.

\var umbra::player::AdBreakInfo::skip_control_offset
How far into the break the skip control opens, in seconds, or empty when the break has none.

\var umbra::player::AdBreakInfo::skip_control_duration
How long the skip control stays open, in seconds, or empty when it stays open to the end of the break.

\var umbra::player::AdBreakInfo::restrict_skip
Whether the break may not be skipped. A client-side break and a break from a provider mapping report false.

\var umbra::player::AdBreakInfo::restrict_jump
Whether a seek may not pass the break without playing it. A client-side break and a break from a provider mapping
report false.

\fn bool umbra::player::AdBreakInfo::operator==(const AdBreakInfo&, const AdBreakInfo&)
Compares every member.

\enum umbra::player::AdRestrictionKind
What an ad break that restricts skipping stopped.

\var umbra::player::AdRestrictionKind::kSeek
A forward seek, through Player::set_current_time() or Player::FastSeek().

\var umbra::player::AdRestrictionKind::kPlaybackRate
A playback rate above 1, through Player::set_playback_rate().

\struct umbra::player::AdRestriction
A seek or rate change that an ad break stopped, as Player::AddAdRestrictionListener() reports it.

\var umbra::player::AdRestriction::kind
What was stopped.

\var umbra::player::AdRestriction::break_id
The identifier of the break that stopped it.

\var umbra::player::AdRestriction::requested
The position in seconds, as the seek asked for it, or the rate that was asked for.

\class umbra::player::AdTimeMapping
The time mapping of a provider that maps the stream itself, such as the IMA DAI stream manager.

Under D-25 the provider owns the mapping, so while HasMapping() is true its answers win over the stitched break table.
Set it with Player::SetAdTimeMapping(). The player calls it on the thread that reads the player, and expects each call
to return at once.

\fn umbra::player::AdTimeMapping::~AdTimeMapping()
Destroys the mapping.

\fn bool umbra::player::AdTimeMapping::HasMapping() const
Returns whether the provider can map times yet. Before it has its cue points, the break table answers.

\fn double umbra::player::AdTimeMapping::ContentTimeForStreamTime(double stream_time) const
Returns the content time for a stream time, in seconds. NaN means the time is unknown.

\fn double umbra::player::AdTimeMapping::StreamTimeForContentTime(double content_time) const
Returns the stream time for a content time, in seconds. NaN means the time is unknown.

\fn std::optional<AdBreakInfo> umbra::player::AdTimeMapping::PreviousBreakForStreamTime(double stream_time) const
Returns the last break that starts at or before a stream time, or nothing. A break with a non-finite time, or one
that ends before it starts, is ignored.
