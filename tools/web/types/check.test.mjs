import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { existsSync, readdirSync } from "node:fs";
import { dirname, join } from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const tsc = join(here, "node_modules", "typescript", "bin", "tsc");
const available = existsSync(tsc);

const flags = [
  "--ignoreConfig", "--noEmit", "--strict", "--exactOptionalPropertyTypes",
  "--target", "es2023", "--lib", "es2023,dom", "--module", "esnext",
  "--moduleResolution", "bundler", "--allowImportingTsExtensions",
  "--verbatimModuleSyntax", "--types", "", "--pretty", "false"
];

const rejected = [
  ["misspelt-event-name.ts", "TS2345"],
  ["misspelt-removed-event-name.ts", "TS2345"],
  ["listener-for-another-event.ts", "TS2345"],
  ["misspelt-setting-key.ts", "TS2345"],
  ["string-for-integer-setting.ts", "TS2345"],
  ["number-for-boolean-setting.ts", "TS2345"],
  ["string-for-list-setting.ts", "TS2345"],
  ["unknown-enum-value.ts", "TS2345"],
  ["boolean-setting-read-as-string.ts", "TS2322"],
  ["misspelt-ui-intent.ts", "TS2345"],
  ["misspelt-ui-section.ts", "TS2769"]
];

function compile(arguments_) {
  const result = spawnSync(process.execPath, [tsc, ...arguments_], { cwd: here, encoding: "utf8" });
  assert.equal(result.error, undefined);
  return result;
}

function diagnostics(output) {
  return output.split("\n").filter((line) => /: error TS\d+:/.test(line));
}

test("the declaration file and a typed consumer compile cleanly", { skip: !available && "run npm ci in tools/web/types" }, () => {
  const result = compile(["--project", "tsconfig.json", "--pretty", "false"]);
  assert.equal(result.status, 0, result.stdout + result.stderr);
});

for (const [name, code] of rejected) {
  test(`${name} fails to compile with ${code}`, { skip: !available && "run npm ci in tools/web/types" }, () => {
    const file = join("negative", name);
    const result = compile([...flags, file]);
    assert.notEqual(result.status, 0);
    const found = diagnostics(result.stdout);
    assert.equal(found.length, 1, result.stdout);
    assert.ok(found[0].startsWith(`${file.split("\\").join("/")}(`), found[0]);
    assert.ok(found[0].includes(`error ${code}:`), found[0]);
  });
}

test("every negative fixture is listed", () => {
  const listed = new Set(rejected.map(([name]) => name));
  const files = readdirSync(join(here, "negative"));
  assert.deepEqual(new Set(files), listed);
});
