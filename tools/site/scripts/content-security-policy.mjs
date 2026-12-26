import { createHash } from "node:crypto";
import { readdir, readFile, writeFile } from "node:fs/promises";
import { join } from "node:path";

const markup = /<!--[\s\S]*?--!?>|<([a-zA-Z][^\s/>]*)((?:[^>"']|"[^"]*"|'[^']*')*)>/g;
const attributeName = /([^\s"'=/>]+)(?:\s*=\s*(?:"[^"]*"|'[^']*'|[^\s"'>]+))?/g;
const rawText = new Set(["script", "style", "textarea", "title"]);

export const documentationPolicy = Object.freeze({
  "default-src": ["'none'"],
  "script-src": ["'self'", "'wasm-unsafe-eval'"],
  "style-src": ["'self'", "'unsafe-inline'"],
  "img-src": ["'self'", "data:"],
  "font-src": ["'self'", "data:"],
  "connect-src": ["'self'"],
  "worker-src": ["'self'", "blob:"],
  "manifest-src": ["'self'"],
  "base-uri": ["'none'"],
  "form-action": ["'self'"],
});

export const playgroundPolicy = Object.freeze({
  ...documentationPolicy,
  "img-src": ["'self'", "data:", "blob:"],
  "font-src": ["'self'", "data:", "blob:"],
  "connect-src": ["'self'", "data:", "blob:"],
  "media-src": ["'self'", "blob:"],
  "form-action": ["'none'"],
});

function parse(html) {
  const elements = [];
  const pattern = new RegExp(markup);
  for (let match = pattern.exec(html); match !== null; match = pattern.exec(html)) {
    if (match[1] === undefined) continue;
    const name = match[1].toLowerCase();
    const attributes = [...match[2].matchAll(attributeName)].map((found) => found[1].toLowerCase());
    const element = { name, attributes, source: match[0], end: pattern.lastIndex, text: "" };
    if (rawText.has(name)) {
      const close = new RegExp(`</${name}(?=[\\s/>])`, "ig");
      close.lastIndex = pattern.lastIndex;
      const closing = close.exec(html);
      const stop = closing ? closing.index : html.length;
      element.text = html.slice(pattern.lastIndex, stop);
      pattern.lastIndex = stop;
    }
    elements.push(element);
  }
  return elements;
}

export function hasPolicy(html) {
  return parse(html).some((element) => element.name === "meta"
    && /http-equiv\s*=\s*["']?content-security-policy/i.test(element.source));
}

export function inlineScriptHashes(html) {
  const hashes = parse(html)
    .filter((element) => element.name === "script" && !element.attributes.includes("src"))
    .map((element) => {
      const text = element.text.replace(/\r\n?/g, "\n");
      return `'sha256-${createHash("sha256").update(text).digest("base64")}'`;
    });
  return [...new Set(hashes)];
}

export function withPolicy(html, policy) {
  const elements = parse(html);
  const handler = elements.find((element) => element.attributes.some((name) => /^on[a-z]+$/.test(name)));
  if (handler) throw new Error(`Inline event handlers are blocked by the policy: ${handler.source}`);
  const anchor = elements.find((element) => element.name === "meta" && element.attributes.includes("charset"))
    ?? elements.find((element) => element.name === "head");
  if (!anchor) throw new Error("The page has no head to carry a Content Security Policy");
  const directives = { ...policy, "script-src": [...policy["script-src"], ...inlineScriptHashes(html)] };
  const content = Object.entries(directives).map(([name, values]) => `${name} ${values.join(" ")}`).join("; ");
  return `${html.slice(0, anchor.end)}<meta http-equiv="Content-Security-Policy" content="${content}">`
    + html.slice(anchor.end);
}

export async function applyPolicy(directory, policy) {
  let applied = 0;
  for (const entry of await readdir(directory, { withFileTypes: true, recursive: true })) {
    if (!entry.isFile() || !entry.name.endsWith(".html")) continue;
    const file = join(entry.parentPath, entry.name);
    const html = await readFile(file, "utf8");
    if (hasPolicy(html)) continue;
    await writeFile(file, withPolicy(html, policy));
    applied += 1;
  }
  return applied;
}
