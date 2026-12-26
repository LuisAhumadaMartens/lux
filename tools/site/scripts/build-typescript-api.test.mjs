import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "node:test";
import { buildReference, collectExports, documentDeclarations, readSidecar, renderReference } from "./build-typescript-api.mjs";

test("reads one description per heading", () => {
  const entries = readSidecar("# Title\n\nIntro.\n\n## `First`\n\nOne.\n\n## `First.member`\n\nTwo\nlines.\n");
  assert.deepEqual([...entries], [["First", "One."], ["First.member", "Two\nlines."]]);
});

test("rejects duplicate, empty and comment-closing entries", () => {
  assert.throws(() => readSidecar("## A\n\nOne.\n\n## A\n\nTwo.\n"), /Duplicate/);
  assert.throws(() => readSidecar("## A\n\n"), /Invalid/);
  assert.throws(() => readSidecar("## A\n\nEnds */ here.\n"), /Invalid/);
});

test("adds descriptions to exports, members and nested literal members", () => {
  const source = [
    "export interface Box {",
    "  readonly size: number;",
    "  readonly cause: Box | { readonly truncated: true } | null;",
    "}",
    "export declare function open(box: Box): void;",
    "",
  ].join("\n");
  const entries = new Map([
    ["Box", "A box."],
    ["Box.size", "Width."],
    ["Box.cause", "Cause."],
    ["Box.cause.truncated", "Cut short."],
    ["open", "Opens it."],
  ]);
  const used = new Set();
  const output = documentDeclarations("box.d.ts", source, entries, new Map(), used);
  for (const text of ["A box.", "Width.", "Cause.", "Cut short.", "Opens it."]) {
    assert.ok(output.includes(text), text);
  }
  assert.deepEqual([...used].sort(), [...entries.keys()].sort());
});

test("reports exported declarations without a description", () => {
  const source = "export interface Box {\n  readonly size: number;\n}\n";
  assert.throws(
    () => documentDeclarations("box.d.ts", source, new Map([["Box", "A box."]]), new Map(), new Set()),
    /Missing TypeScript API documentation[\s\S]*Box\.size/,
  );
});

test("does not require descriptions for private members", () => {
  const source = "export class Box {\n  private secret: number;\n  readonly size: number;\n}\n";
  const output = documentDeclarations(
    "box.d.ts", source, new Map([["Box", "A box."], ["Box.size", "Width."]]), new Map(), new Set());
  assert.ok(output.includes("Width."));
});

test("collects exports with descriptions, members and declarations", () => {
  const source = [
    "/** A box. */",
    "export interface Box {",
    "  /** Width. */",
    "  readonly size: number;",
    "}",
    "/** Opens it. */",
    "export declare function open(box: Box): void;",
    "/** Mode. */",
    "export type Mode = 'a' | 'b';",
    "/** Limit. */",
    "export declare const limit: number;",
    "export class Crate {",
    "  private secret: number;",
    "  /** Count. */",
    "  count: number;",
    "}",
    "",
  ].join("\n");
  const exports = collectExports("box.d.ts", source);
  assert.deepEqual(exports.map(({ name, directory }) => [name, directory]), [
    ["Box", "interfaces"], ["open", "functions"], ["Mode", "type-aliases"], ["limit", "variables"], ["Crate", "classes"],
  ]);
  const box = exports[0];
  assert.equal(box.description, "A box.");
  assert.deepEqual(box.members.map(({ name, description }) => [name, description]), [["size", "Width."]]);
  assert.equal(box.members[0].declaration, "readonly size: number;");
  assert.deepEqual(exports[4].members.map(({ name }) => name), ["count"]);
});

test("rejects exports of an unsupported kind", () => {
  assert.throws(() => collectExports("box.d.ts", "export declare namespace Box {}\n"), /Unsupported/);
});

test("renders an index and one escaped page per export", () => {
  const pages = renderReference(collectExports("box.d.ts", [
    "/** A `Box<T>` & more.\n *\n * Second paragraph. */",
    "export interface Box<T> {",
    "  /** Width. */",
    "  readonly size: T;",
    "}",
    "",
  ].join("\n")));
  assert.deepEqual([...pages.keys()].sort(), ["index.html", "interfaces/Box.html"]);
  const box = pages.get("interfaces/Box.html");
  const stylesheet = box.split("<style>")[1].split("</style>")[0];
  const stylesheetHash = createHash("sha256").update(stylesheet).digest("base64");
  assert.ok(box.includes(`content="default-src 'none'; img-src 'self'; style-src 'sha256-${stylesheetHash}'; base-uri 'none'; form-action 'none'"`));
  assert.match(box, /<code>Box&lt;T&gt;<\/code> &amp; more\./);
  assert.match(box, /<p>Second paragraph\.<\/p>/);
  assert.match(box, /<dt id="size"><code>size<\/code><\/dt>/);
  assert.match(pages.get("index.html"), /<a href="interfaces\/Box\.html"><code>Box<\/code><\/a>/);
});

test("builds the reference for the public declarations", async () => {
  const output = mkdtempSync(join(tmpdir(), "lux-typescript-api-test-"));
  try {
    await buildReference(output);
    assert.ok(existsSync(join(output, "index.html")));
    const page = readFileSync(join(output, "classes", "LuxPlayer.html"), "utf8");
    assert.match(page, /Playback controller shaped like an HTML media element/);
    assert.match(readFileSync(join(output, "interfaces", "LuxTextCue.html"), "utf8"), /Cue start on the media timeline/);
  } finally {
    rmSync(output, { recursive: true, force: true });
  }
});
