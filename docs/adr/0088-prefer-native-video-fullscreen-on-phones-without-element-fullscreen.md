# 0088 — Prefer native video fullscreen on phones without element fullscreen

- **Status:** Accepted on merge
- **Date:** 2026-12-26
- **Decider:** @LuisAhumadaMartens
- **Issue:** [#2250](https://github.com/LuisAhumadaMartens/Lux/issues/2250)

## Context

[ADR-0040](0040-fullscreen-and-picture-in-picture.md) chose pseudo-fullscreen on iPhone. Safari can keep its
address bar and toolbar around that viewport. The maintainer wants a tap to show content edge to edge and an
interactive ad to keep its skip button, countdown and click-through. Safari owns the controls in native video
fullscreen. A page cannot draw the Lux controls over that surface.

## Considered options

- Keeping the modal dialog for all content preserves Lux controls but leaves Safari in charge of browser chrome.
- Requiring an application to select native video makes each embedder responsible for ad transitions.
- Selecting the surface from the browser capabilities, the visible video output and the current break lets Lux
  keep the entire player together where possible and present content edge to edge elsewhere.

## Decision

This decision supersedes the web fullscreen selection in ADR-0040. Its PiP handoff and native app decisions
still apply. The existing setting `ui.fullscreen.mode` defaults to `auto`.

1. Use element fullscreen when the document enables it and the corresponding element method exists.
2. On a phone with a visible video surface, request native video fullscreen when the video supports it.
3. Use the modal dialog on a phone with a canvas, during a client-side break that needs page controls, or
   when native entry fails. Honour an explicit mode preference when the surface can serve it.

Element fullscreen already includes the ad container. If a client-side break starts in native video, request
native exit and open the dialog once the video confirms exit. When the break ends, try native entry once if
the dialog came from that native session, remains open and native video is still the preferred surface.
Keep the dialog until the video confirms native entry. DAI break
notifications describe a stitched stream and do not request a page overlay.

## Consequences

Native video can hide DOM captions and Lux controls. An application that needs those controls throughout can
select `pseudo`. The player can keep them edge to edge in element fullscreen where available. A standalone
Home Screen web app also gives the dialog a viewport without Safari's bars. A physical iPhone check remains
part of [#2250](https://github.com/LuisAhumadaMartens/Lux/issues/2250).
