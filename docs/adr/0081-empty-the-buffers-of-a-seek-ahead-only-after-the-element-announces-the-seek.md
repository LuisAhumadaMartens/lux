# 0081 — Empty the buffers of a seek ahead only after the element announces the seek

- **Status:** Accepted
- **Date:** 2026-12-25
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #2140

## Context

[ADR-0058](0058-seek-the-element-before-clearing-buffers-that-do-not-hold-the-destination.md) lets a reset of the
MSE driver assign `currentTime` before it empties the source buffers when no old media holds the destination. It
chose that order because WebKit's GStreamer ports keep the pipeline's running time when a removal is followed by a
seek. The driver assigned the position and called `remove` on every buffer in the same turn.

The stamped DASH seek test still failed now and then on Linux WebKit (#2140, and once on #1691). In the log of the
failing run the element played for 185 ms after a forward seek and then sought back to 2.321 s. Its `seeked` event
reported 2.505 s while the element was paused, which is 184 ms ahead, and the first frame the page saw after
resuming was frame 67 where frame 58 was due. That is the fault ADR-0058 describes, with the clock ahead by the
time played since the previous seek, on the order that was meant to avoid it.

The fault was not occasional. On a hosted Linux runner the element's clock at `seeked` was 164 to 191 ms ahead
after that backward seek in 129 of 130 runs of the test. The test passed most of the time because it only looked
at the first frame after the seek, which is right even with the wrong clock, and failed when the page missed the
callback for that frame and saw the first frame that survived the late drops.

The assignment does not seek. In WebKit it sets `seeking` and queues the rest of the seek algorithm as a task on
the media element task source
([`HTMLMediaElement::seekWithTolerance`](https://github.com/WebKit/WebKit/blob/68717c460405b4499a2c9317aa4be7b2ded8bb80/Source/WebCore/html/HTMLMediaElement.cpp#L4171-L4240)).
That task tells the media engine to seek, and only then does the GStreamer source flush its streams with a reset of
the running time. `SourceBuffer.remove` takes another road: it hands the removal to the run loop's dispatcher
([`SourceBuffer::rangeRemoval`](https://github.com/WebKit/WebKit/blob/68717c460405b4499a2c9317aa4be7b2ded8bb80/Source/WebCore/Modules/mediasource/SourceBuffer.cpp#L424-L469)).
The removal reads the current time when it runs, which is already the destination, and flushes a track without a
reset whenever it erased media between that time and the last sample handed to the pipeline
([`TrackBuffer::removeCodedFrames`](https://github.com/WebKit/WebKit/blob/68717c460405b4499a2c9317aa4be7b2ded8bb80/Source/WebCore/platform/graphics/TrackBuffer.cpp#L558-L569)).
A seek backwards always meets that condition. A seek forwards beyond the last sample handed over never does, which
is why only the backward seek of the test failed.

The task and the dispatched removal sit in two queues that WebKit does not order against each other, and in the
build that Playwright ships the removal wins. The removal's flush then clears the flag that the seek's flush
depends on
([`webKitMediaSrcStreamFlush`](https://github.com/WebKit/WebKit/blob/68717c460405b4499a2c9317aa4be7b2ded8bb80/Source/WebCore/platform/graphics/gstreamer/mse/WebKitMediaSourceGStreamer.cpp#L689-L819)):
the seek skips its flush, the running time is not reset, and the new segment starts from zero. The sink then finds
every frame late by the time played since the last seek, drops them, and the decoder skips ahead by about twice
that time. The MSE player never admits the element's position, because it is further from the destination than the
gap tolerance.

The seek task queues the `seeking` event just before it tells the media engine to seek, and WebKit's own comment
there says that a media source is always in a flushed state when `seeking` fires. The HTML seeking algorithm queues
the event in the same place for every engine, before it waits for media at the new position.

## Decision drivers

- A removal must never reach the element before the seek that it belongs to.
- One native seek for each reset, as in ADR-0058.
- No user-agent detection and no delay that is usually long enough. The driver waits for something the element
  says.
- A wait must end. A reset that is replaced or closed while it waits leaves nothing behind, and an element that
  drops the seek without a word does not hold the reset for ever.

## Considered options

1. **Keep the order of ADR-0058.** Assign the position and remove in the same turn.
2. **Wait for the `seeking` event between the assignment and the removals.**
3. **Wait one task between the assignment and the removals.**
4. **Empty first, then seek twice** (option 3 of ADR-0058).

## Decision

Chosen option: **2**, because the event is the only signal an element gives that it has begun the seek, every engine
queues it before it waits for media, and it costs no second seek.

Steps 3 and 4 of the reset in ADR-0058 become three:

3. **Seek ahead, if free.** The driver assigns `currentTime` and checks that the element reports `seeking`.
4. **Wait for the announcement.** The driver leaves every buffer as it is until the element dispatches `seeking`.
   Any other element event, and each tick of the snapshot timer, looks at the element: when it is no longer seeking,
   the wait ends as a seek the element did not take, and the position is assigned again after the removals, as for
   a held destination. An element can drop a seek that way when its seekable ranges change before its seek task
   runs. A newer reset and `close` end the wait and the reset with it.
5. **Empty.** Every track removes its whole buffered range.

The other steps keep their order and their meaning. Snapshots sent during the wait carry the old epoch, as they did
between the assignment and the end of the removals. The rule for a held destination does not change.

A seek that the element announced is the element's from then on. The reset arms the retry of a seek only for a
position it assigned after the removals. An announced seek can be over before the removals end: WebKit's GStreamer
ports sometimes dispatch `seeked` within a few milliseconds, before the media of the destination arrives. The player
then resumes, the position moves on from the destination, and a retry would assign the same position a second time.
The first version of this change armed the retry and did exactly that in 7 of 770 runs on the hosted runner, which
the seek test saw as two seeks of the element for one of the player.

The wait accepts the first `seeking` event after the assignment. After a burst of resets that can be the event of a
seek that a replaced reset issued. That is sound: the element has flushed for that seek, and the driver runs no
append while a reset is open, so nothing has been handed to the pipeline since.

The MSE player, the port contract and `penumbra::kApiVersion` do not change.

## Consequences

**Positive**

- On Linux WebKit a seek to a free destination resets the pipeline's running time, so the clock, the reported
  position and the first frames after the seek are right. The same 130 runs on the hosted runner had no clock
  ahead with the wait in place.
- The driver follows the order MSE applications use: they clear buffers in response to `seeking`.
- The seek test can state the fault directly. It now checks the time the element reports at `seeked` for every free
  destination, so the fault fails the test whenever it happens and not only when frames go missing.

**Negative / costs**

- A reset to a free destination starts its removals one task later.
- A reset replaced during the wait has removed nothing, so the newer reset judges its destination against the old
  media and takes the held order more often than before.
- The limit of ADR-0058 for a held destination on WebKit's GStreamer ports remains.
- WebKit's GStreamer ports still dispatch `seeked` early after some backward seeks, with the last frame of the old
  position on screen, and now and then paint the next frame of the old position before the frame at the
  destination. The wait does not cure that. Whether the old order had it too is not known, because its runs failed
  on the clock first. The evidence checker allows that one frame on those ports
  ([playback evidence](../architecture/playback-evidence.md), `allow.old_frames_after_seeked`).

**Follow-ups**

- The WebKit report from ADR-0058 should name both sequences: a removal before a seek, and a removal that overtakes
  the seek task.
- Find out why those ports end a seek early. The player pauses the element a few milliseconds before each seek, and
  the port suspends its data flow when it is paused (`MediaPlayerPrivateGStreamerMSE::suspendDataFlowIfNeeded`) and
  ends a seek on any preroll (`didPreroll`). If the pause is what opens the window, the player can close it.

## Pros and cons of the options

### Option 1 — Keep the order of ADR-0058

- Good, because nothing changes.
- Bad, because the fault it was chosen to avoid still happens after a backward seek.

### Option 2 — Wait for `seeking`

- Good, because the removal cannot run before the element has begun the seek.
- Good, because it uses one event the driver already listens to.
- Bad, because the reset has one more state to leave cleanly, and a seek that the element drops silently is
  noticed only at the next element event or timer tick.

### Option 3 — Wait one task

- Good, because it is simple.
- Bad, because nothing orders a page task against the element's seek task either, so the race only becomes rarer.

### Option 4 — Empty first, then seek twice

- Good, because the second seek always takes the full flush.
- Bad, because every seek becomes two for the page and for the evidence log, which ADR-0058 already rejected.

## References

- [Seek generations](../architecture/seek-generations.md), [web MSE output path](../architecture/web-mse-player.md)
- [ADR-0058](0058-seek-the-element-before-clearing-buffers-that-do-not-hold-the-destination.md),
  [ADR-0055](0055-make-each-seek-generation-self-describing.md)
- [HTML: seeking](https://html.spec.whatwg.org/multipage/media.html#seeking)
- [WebKit `HTMLMediaElement::seekTask`](https://github.com/WebKit/WebKit/blob/68717c460405b4499a2c9317aa4be7b2ded8bb80/Source/WebCore/html/HTMLMediaElement.cpp#L4241-L4345)
