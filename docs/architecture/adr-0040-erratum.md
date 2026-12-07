# ADR-0040 erratum: picture-in-picture requests during ad breaks

This page records an editorial erratum to
[ADR-0040](../adr/0040-fullscreen-and-picture-in-picture.md), which decides fullscreen and the picture-in-picture
(PiP) handoff. Two passages of the ADR describe a PiP request made during an ad break in different words, and one of
them can be read as a different behaviour. The [process](../process.md#architecture-decision-records) makes ADRs
immutable once accepted, so the accepted ADR remains unchanged. This page does not amend or supersede the decision.
It states which passage is authoritative and how to read the other one, in the same way as the
[reference correction for ADR-0019](adr-0017-0019-implementation-contract.md#reference-correction).

## The two passages

| Where in ADR-0040 | Text | Reading |
|-------------------|------|---------|
| Decision, under "Picture-in-picture handoff" | "**During ad breaks, PiP waits until the break finishes.** A request made during a break is held, then entered when the break ends, if the user still wants it." | The request is deferred, not lost. |
| Consequences, in the "Follow-ups" list | "#178 (M5) applies the ad rules: no PiP entry during breaks, `adsManager.resize`, and click-through checks." | Read alone, "no PiP entry during breaks" suggests that the request is dropped. |

The follow-up entry shortens the Decision and leaves out what happens to the request. It was never meant to change
the behaviour.

## Intended behaviour

The Decision is authoritative: **a PiP request made during an ad break is held and entered when the break ends, if
the user still wants it.**

- The player does not request PiP entry while an ad break is active. The platform may enter PiP independently,
  and the player records that entry.
- A request made during the break is held until the break ends or it is dropped.
- When the break ends, the player requests PiP once if the request is still held.
- The request is dropped if it is no longer wanted, playback becomes unavailable, or the platform enters PiP
  independently. A request dropped when playback becomes unavailable is not restored when playback returns.

The other consequences of ADR-0040 already agree with this reading. One of them is that a deferred PiP during ads
can surprise a user who tapped the button, which can only happen when the request is held.

## Corrected follow-up wording

Read the #178 entry in the follow-up list of ADR-0040 as:

> #178 (M5) applies the ad rules: no player-requested PiP entry during breaks; a request made during a break is held
> and requested after it if still held. It also applies `adsManager.resize` and the click-through checks.

## Where the wording is used

Each place that implements or plans this rule was checked against the intended behaviour.

| Place | Covers | Wording |
|-------|--------|---------|
| [#155](https://github.com/LuisAhumadaMartens/lux/issues/155) | Web fullscreen and PiP | Its ADR-0040 section says that a PiP request during an ad break is held and entered after the break. |
| [#178](https://github.com/LuisAhumadaMartens/lux/issues/178) | Styled fullscreen during ad breaks | Its ADR-0040 section says that the request is held and entered when the break ends, if the user still wants it, and that there is no PiP entry while an ad plays. |
| [#353](https://github.com/LuisAhumadaMartens/lux/issues/353) | PiP transitions in the headless machine | A request made during an ad break is held and entered after the break ends, and a cancelled request is dropped. |
| [Headless UI](ui.md#picture-in-picture) | Notes on the headless state machine | The machine keeps the request as `Held`, exposes it as `pip.held`, emits nothing during the break and emits one PiP request when the break ends. The same section lists the cases in which a held request is dropped. |

New text about PiP during ad breaks uses the same wording: held during the break, then entered after it.
