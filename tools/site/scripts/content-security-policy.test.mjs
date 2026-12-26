import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";

import {
  applyPolicy, documentationPolicy, hasPolicy, inlineScriptHashes, playgroundPolicy, withPolicy,
} from "./content-security-policy.mjs";

const hash = (text) => `'sha256-${createHash("sha256").update(text).digest("base64")}'`;
const page = (body, head = "") => `<!doctype html><html><head><meta charset="utf-8">${head}</head><body>${body}</body></html>`;
const scriptSources = (html) => /script-src ([^;]+)/.exec(html)[1].split(" ");

test("hashes each inline script once and ignores external ones", () => {
  const html = page('<script>a()</script><script type="module">b()</script><script>a()</script>'
    + '<script src="c.js"></script><script data-src="x">d()</script>');
  assert.deepEqual(inlineScriptHashes(html), [hash("a()"), hash("b()"), hash("d()")]);
});

test("reads script text the way the HTML parser does", () => {
  assert.deepEqual(inlineScriptHashes(page('<script>\r\nif (1 < 2) s = "<b>";\r\n</script>')),
    [hash('\nif (1 < 2) s = "<b>";\n')]);
});

test("does not mistake attribute values, comments or other raw text for scripts", () => {
  const html = page('<button data-code="<script>copied()</script>" title=\'<script>\'>Copy</button>'
    + "<!-- <script>commented()</script> --><textarea><script>typed()</script></textarea>"
    + "<style>a::after{content:'<script>'}</style><script>real()</script>");
  assert.deepEqual(inlineScriptHashes(html), [hash("real()")]);
});

test("places the policy after the character encoding and before every script", () => {
  const html = withPolicy(page("", "<script>early()</script>"), documentationPolicy);
  assert.match(html, /<meta charset="utf-8"><meta http-equiv="Content-Security-Policy" content="default-src 'none'; /);
  assert.deepEqual(scriptSources(html), ["'self'", "'wasm-unsafe-eval'", hash("early()")]);
  assert.ok(hasPolicy(html));
});

test("uses the head when a page declares no character encoding", () => {
  assert.match(withPolicy("<head></head>", documentationPolicy), /^<head><meta http-equiv="Content-Security-Policy"/);
});

test("never allows evaluated or inline script without a hash", () => {
  for (const policy of [documentationPolicy, playgroundPolicy]) {
    assert.ok(!policy["script-src"].includes("'unsafe-inline'"));
    assert.ok(!policy["script-src"].includes("'unsafe-eval'"));
    assert.deepEqual(policy["default-src"], ["'none'"]);
    assert.deepEqual(policy["base-uri"], ["'none'"]);
  }
});

test("rejects pages the policy would silently break", () => {
  assert.throws(() => withPolicy(page('<img src="a.png" onerror="retry()">'), documentationPolicy), /event handlers/);
  assert.throws(() => withPolicy("<p>fragment</p>", documentationPolicy), /no head/);
});

test("adds a policy to nested pages and leaves declared ones alone", async (t) => {
  const work = mkdtempSync(join(tmpdir(), "lux-content-security-policy-"));
  t.after(() => rmSync(work, { recursive: true, force: true }));
  mkdirSync(join(work, "guides"));
  const declared = page("", '<meta http-equiv="Content-Security-Policy" content="default-src \'self\'">');
  writeFileSync(join(work, "index.html"), declared);
  writeFileSync(join(work, "guides/web.html"), page("<script>a()</script>"));
  writeFileSync(join(work, "guides/web.txt"), "<head></head>");

  assert.equal(await applyPolicy(work, documentationPolicy), 1);
  assert.equal(readFileSync(join(work, "index.html"), "utf8"), declared);
  assert.ok(hasPolicy(readFileSync(join(work, "guides/web.html"), "utf8")));
  assert.equal(readFileSync(join(work, "guides/web.txt"), "utf8"), "<head></head>");
  assert.equal(await applyPolicy(work, documentationPolicy), 0);
});
