import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { buildDemo, repositoryRoot } from "../demo/build.mjs";
import { buildPlayground } from "../playground/build.mjs";
import { assemble } from "./assemble.mjs";

test("publishes the playground and its assets beside the demo under a project base path", (t) => {
  const work = mkdtempSync(join(tmpdir(), "lux-playground-build-"));
  t.after(() => rmSync(work, { recursive: true, force: true }));
  const site = join(work, "site");
  mkdirSync(site);
  writeFileSync(join(site, "index.html"), "Docs");
  const demo = join(work, "demo");
  buildDemo({ output: demo });
  const playground = join(work, "playground");
  buildPlayground({ output: playground });

  const { artefact } = assemble({
    site,
    output: join(work, "out"),
    base: "/lux/",
    subtrees: [{ route: "demo", source: demo }, { route: "playground", source: playground }],
  });
  const page = join(artefact, "playground");
  assert.equal(artefact, join(work, "out", "lux"));
  const html = readFileSync(join(page, "index.html"), "utf8");
  assert.match(html, /href="\.\.\/demo\/design-tokens\.css"/);
  assert.match(html, /src="\.\/main\.mjs"/);
  assert.match(html, /src="\.\/theme-check-panel\.mjs"/);
  const importMap = html.split('<script type="importmap">')[1].split("</script>")[0];
  const importMapHash = createHash("sha256").update(importMap).digest("base64");
  assert.ok(html.includes(`script-src 'self' 'wasm-unsafe-eval' 'sha256-${importMapHash}';`));
  assert.equal(readFileSync(join(page, "checker/theme_check.mjs"), "utf8"),
    readFileSync(join(repositoryRoot, "web/theme_check.mjs"), "utf8"));
  assert.match(readFileSync(join(page, "preview.vtt"), "utf8"), /^WEBVTT/);
  assert.match(readFileSync(join(page, "export.mjs"), "utf8"), /export function exportOverrides/);
  assert.deepEqual(readFileSync(join(page, "preview.mp4")),
    readFileSync(join(repositoryRoot, "test/umbra/demux/fixtures/abr_baseline_160x90.mp4")));
  for (const path of ["primitives.tokens.json", "semantic.tokens.json", "components.tokens.json", "scheme-light.tokens.json"]) {
    assert.equal(readFileSync(join(page, "tokens", path), "utf8"),
      readFileSync(join(repositoryRoot, "themes/classic/tokens", path), "utf8"));
  }
  assert.equal(readFileSync(join(page, "tokens/contract.json"), "utf8"),
    readFileSync(join(repositoryRoot, "design/contract/contract.json"), "utf8"));
  assert.match(readFileSync(join(page, "../demo/design-tokens.css"), "utf8"), /--lux-player-/);
});

test("copies the theme checker module when a build provides one", (t) => {
  const work = mkdtempSync(join(tmpdir(), "lux-playground-checker-"));
  t.after(() => rmSync(work, { recursive: true, force: true }));
  const checker = join(work, "checker");
  mkdirSync(checker);
  for (const name of ["lux_theme_check.mjs", "lux_theme_check.wasm"]) {
    writeFileSync(join(checker, name), name);
  }
  const playground = join(work, "playground");
  buildPlayground({ output: playground, checker });

  for (const name of ["lux_theme_check.mjs", "lux_theme_check.wasm"]) {
    assert.equal(readFileSync(join(playground, "checker", name), "utf8"), name);
  }
});
