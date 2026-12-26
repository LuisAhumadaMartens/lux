# 0083 — Register native video effects per renderer and draw them as the final pass

- **Status:** Accepted
- **Date:** 2026-12-25
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #1747

## Context

[ADR-0070](0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md)
chose a hybrid for filters: declarative stacks of built-in operations, plus named effects that an app ships as native
code. A theme names an effect as `{"op": "effect", "name": ..., "parameters": {...}, "fallback": [...]}`, and the
fallback is a mandatory built-in stack. That ADR fixed the theme grammar and the cost limits, and left the
registration interface as a follow-up.

When this was written, the theme layer already validated and resolved an effect, and the projection that the web
element reads already carried its name and parameters. Three things were missing:

- The port contract carried only the fallback, so a native presenter never learnt that a stack named an effect.
- No renderer had a way to receive effect code.
- Nothing said what an effect's code receives, what it returns, or when the fallback draws instead.

The decision covers the desktop presenters and the web element. Apple and Android follow in their renderer issues
and must fit the same shape.

## Decision drivers

- A theme stays portable: the same `theme.json` must give a defined picture with or without the effect.
- The cost limits of ADR-0070 hold whatever code the app registers: one optional leading blur chain, one final pass,
  nothing larger than the ambient working image.
- An API belongs to an instance. Two players on one page or in one process must not share registrations.
- A port that ignores effects stays correct without new code.
- The interface is `experimental`, so it should be small enough to change.

## Considered options

1. **A — Resolve the effect in Umbra.** Umbra keeps the registry, resolves parameters to slots and sends a presenter
   an opaque handle.
2. **B — Carry the reference to the renderer.** The port contract carries the effect's name and named parameters
   beside the fallback stack. Each renderer keeps its own registry and decides, for each sample, whether the effect
   or the fallback draws.
3. **C — Give an effect a pass graph.** The registration declares its own passes and intermediates.

## Decision

Chosen option: **B**, because the code and the decision to run it belong to the renderer that compiles it, and the
port contract only needs to say what the theme asked for.

### Registration

An app registers an effect with one renderer instance: `DesktopWindow::RegisterVideoEffect` on desktop and
`registerVideoEffect` on a `<lux-player>` element. Both are `experimental`. A registration holds:

| Field | Meaning |
|-------|---------|
| `name` | The name a theme uses, in the theme format's reverse-DNS form |
| `parameters` | At most sixteen declared parameters, each a name and the value used when a theme does not set it |
| `blur` | Whether the effect reads the picture after the stack's leading blur; off by default |
| `passes` | How many final passes the effect needs; one by default, and one is the only count a renderer draws |
| code | SPIR-V and MSL fragment shaders compiled from HLSL on desktop, a GLSL ES 3.00 fragment shader on the web |

The call returns a status: registered, invalid name, invalid parameters, unsupported passes or missing shader. A
refused registration changes nothing, so stacks that name it draw their fallback. Registering a name again replaces
the earlier registration. A registration takes effect with the next sample, also while the picture is paused.

### What reaches the renderer

`VideoFilterStack` gains `effect`, a `VideoFilterEffect` with the name and the theme's parameters as named
numbers. The built-in members of the stack are then the effect's fallback. The name is empty for a stack of built-ins.
This changes the port contract and bumps `penumbra::kApiVersion`. The web element reads the same data from the
`theme_surfaces` projection.

### When the effect draws

For each sample, a renderer draws the effect when all of these hold, and the stack's built-in operations otherwise:

- the name is registered with this renderer;
- every parameter the theme sets is one the registration declares;
- the shader builds on this renderer's backend.

A theme parameter that the registration does not declare means the theme was written for another version of the
effect. The fallback is the defined result, so the renderer uses it and does not guess.

### What the effect receives

The effect is the stack's final pass and replaces the pass that runs the built-in operations. It reads the working
image through a linear sampler that clamps at the edges, and writes one image of the working size. With `blur` set it
reads the image after the leading blur of the stack, which is the blur at the head of its fallback. A stack therefore
has one leading blur whichever final pass draws, and an effect can never blur more than the theme checker accepted.

Parameters reach the shader by position, in the order the registration declares them, as sixteen floats in four
four-component vectors. A theme's value replaces the declared value by name. The shader also receives the size of the
working image, and on desktop the fill colour.

An effect returns a non-linear sRGB colour with straight alpha. On the web the element stores it premultiplied, and
the fill colour shows through where alpha is below one. On desktop the result is stored as returned, so an effect that
returns a translucent colour lays it over the fill colour itself, as the built-in pass does.

### Targets

Effects draw on the ambient fill. A glass surface draws the fallback of a stack that names an effect: the web draws
glass with `backdrop-filter`, which cannot run a WebGL program, and the desktop renderer does not draw glass yet.

## Consequences

**Positive**
- A theme that names an effect has one defined result on every renderer, registered or not.
- The cost of an effect is bounded by the renderer, not by the app's code: the renderer owns every target and runs
  the effect once.
- A port without the ambient pass ignores the new member and stays correct.
- Registrations are per instance, so two players never see each other's effects.

**Negative / costs**
- The shader interface is positional and differs between HLSL and GLSL, so an app writes the effect once for each
  renderer.
- `VideoFilterStack` now holds strings, so it is no longer trivially copyable.
- A desktop app compiles its HLSL to SPIR-V and MSL in its own build. Lux does not ship a shader compiler.
- An effect cannot yet be removed without registering another under its name.

**Follow-ups**
- Register effects in the Apple and Android renderers when they draw ambient fill.
- Let a glass surface on desktop draw a registered effect once desktop glass exists.
- Decide whether to ship an HLSL header that declares the effect interface.

## Pros and cons of the options

### A — Resolve the effect in Umbra
- Good, because parameter mapping would exist once.
- Bad, because Umbra would hold platform shader code or handles to it, which the layering forbids.
- Bad, because the web element does not draw through the port.

### B — Carry the reference to the renderer
- Good, because each renderer decides with what it alone knows: whether the shader built.
- Good, because the fallback travels with the reference, so every failure has the same answer.
- Bad, because each renderer repeats the small mapping from names to slots.

### C — Give an effect a pass graph
- Good, because more effects are possible.
- Bad, because the cost would depend on app code, against the budget of ADR-0070.

## References

- [ADR-0070](0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md),
  "Filters" and "Budget"
- [ADR-0030](0030-desktop-graphics-audio-and-ui-renderer.md), the desktop shader pipeline
- [Port contract: filter stacks](../architecture/port-contract.md#filter-stacks)
- [Desktop video: registered effects](../architecture/desktop-video.md#registered-effects)
- [Web player element](../architecture/web-player-element.md)
