# The web

**Package and product names may change before 1.0.0.** No npm package is published before then, and the `lux`
specifier is an import-map name, not a registry name; see
[ADR-0041](../adr/0041-releases-and-package-publication.md). Until then you build the engine from a checkout and
serve the SDK modules next to it.

This guide takes you from a checkout to a page that plays a stream in a `<lux-player>` element.
For presentation modes and iPhone Safari limits, see [ads and fullscreen](ads.md#ads-in-fullscreen-and-picture-in-picture).

## Build the engine and the SDK folder

Install the prerequisites in the [contributing guide](https://github.com/LuisAhumadaMartens/Lux/blob/main/CONTRIBUTING.md)
and the Emscripten SDK that the repository pins, then build the single-threaded release engine and assemble a folder
with the engine, the SDK modules, the icons and the design tokens. The demo build script does the assembly:

```sh
cmake --workflow --preset wasm-release
node tools/site/demo/build.mjs --output my-site --engine build/wasm-release/web
```

The folder has this layout, which the sample below relies on:

| Path | Holds |
|------|-------|
| `engine/lux_web_bindings.mjs`, `engine/lux_web_bindings.wasm` | The engine |
| `lux/` | The SDK modules from `web/` and the icons |
| `design-tokens.css` | The design tokens that the player element reads |

The script also copies the demo page and its modules next to the SDK. Delete those files if you want the folder to
hold only your page: `index.html`, `main.mjs`, `demo.mjs`, `engine.mjs`, `state.mjs`, `presets.mjs`, `presets.json`
and `demo.css`. Your page needs only `engine/`, `lux/` and `design-tokens.css`.

## The page

The page maps the SDK specifiers to the files in `lux/`, loads the design tokens and declares the element:

```html title="test/consumer/examples/web/embed.html"
<!doctype html>
<html lang="en-GB">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Play a stream with Lux</title>
  <link rel="stylesheet" href="./design-tokens.css">
  <script type="importmap">
  {
    "imports": {
      "lux": "./lux/lux.mjs",
      "lux/fetch-transport": "./lux/fetch_transport.mjs",
      "lux/player-element": "./lux/lux_player_element.mjs",
      "lux/wasm-loader": "./lux/wasm-loader.mjs"
    }
  }
  </script>
  <script type="module" src="./embed.mjs"></script>
</head>
<body>
  <lux-player id="player" controls></lux-player>
</body>
</html>
```

The import map lists only the specifiers that the script imports. The SDK has more entry points, which the
[web demo](../apps/web-demo.md) lists; map one when you use it.

## The script

The script loads the engine, creates a `LuxPlayer` over it and attaches that player to the element. Pass the element's
own `videoElement` so that the engine presents through the media surface that the element draws its controls over:

```js title="test/consumer/examples/web/embed.mjs"
import { LuxPlayer } from "lux";
import "lux/fetch-transport";
import { defineLuxPlayer } from "lux/player-element";
import { loadWasm } from "lux/wasm-loader";

const localHosts = new Set(["localhost", "127.0.0.1", "[::1]"]);

export function playableAddress(value, base) {
  let url;
  try {
    url = new URL(value, base);
  } catch {
    return null;
  }
  if (url.protocol === "https:" || (url.protocol === "http:" && localHosts.has(url.hostname))) {
    return url.href;
  }
  return null;
}

export async function embed({ element, source, engineUrl }) {
  const address = playableAddress(source, location.href);
  if (address === null) {
    throw new Error("Lux plays https addresses, and http addresses only on localhost");
  }
  defineLuxPlayer();
  const loaded = await loadWasm({
    artifacts: { "lux-single.js": engineUrl },
    settings: { threading: "single" },
    instantiate: async (url, variant) => {
      const { default: create } = await import(url);
      return { module: await create(), variant };
    },
  });
  const player = LuxPlayer.create(loaded.module, { video: element.videoElement });
  element.attachPlayer(player);
  element.src = address;
  return player;
}

const element = document.querySelector("lux-player");
if (element !== null) {
  const source = new URL(location.href).searchParams.get("src");
  if (source !== null) {
    const engineUrl = new URL("./engine/lux_web_bindings.mjs", import.meta.url).href;
    embed({ element, source, engineUrl }).catch((error) => {
      console.error("Lux could not start", error);
    });
  }
}
```

Serve the folder over HTTP with any static server and open `embed.html?src=<address of an HLS playlist, a DASH
manifest or a media file>`. The server that hosts the media must allow cross-origin requests, and an `https` page cannot
load `http` media; see the [web demo](../apps/web-demo.md) for the details.

The steps in the script are the whole integration:

1. `playableAddress` checks the address first, because a page that takes `src` from its own address would otherwise
   let a link choose any scheme. It accepts `https` addresses, and `http` only for `localhost`, and refuses the rest.
2. `defineLuxPlayer()` registers `<lux-player>`. It is idempotent and does not run on import.
3. `loadWasm` chooses the engine variant. With `threading: "single"` it loads the single-threaded build, which needs no
   special response headers. The threaded build needs a cross-origin isolated page; see
   [ADR-0037](../adr/0037-wasm-threading-and-cross-origin-isolation.md).
4. `LuxPlayer.create` makes the player over the engine module.
5. `attachPlayer` hands the player to the element, which creates its controls and listens to the player's events.
   `src` then starts the load. The element never creates or disposes a player.

## Next

- The element's attributes, events and parts: [the `<lux-player>` element](../architecture/web-player-element.md).
- Output path selection and the MSE and WebCodecs paths: [output selection](../architecture/web-output-selection.md).
- Settings: the [settings reference](../reference/settings/README.md), or the generated panel in the
  [web demo](../apps/web-demo.md).
- Types for the SDK: [the typed SDK](../architecture/web-typed-sdk.md).

## How this guide is checked

The page and script above are the files named in the fences, and `tools/ci/check_guide_samples.py` fails when a fence
differs from its file. `tools/site/scripts/web-guide.test.mjs` runs the script against the real `wasm-loader.mjs` with
the other SDK modules replaced by recording fakes, and checks that every import-map target is a file under `web/`.
The Pages workflow runs it with the other site tests. A browser run of the guide against a built engine is not part
of CI yet.
