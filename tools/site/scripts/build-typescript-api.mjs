import { createHash } from "node:crypto";
import { mkdir, readFile, writeFile } from "node:fs/promises";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import ts from "@typescript/typescript6";
import { settingsPanelDescriptors } from "../../../web/generated/settings_panel.mjs";

const root = fileURLToPath(new URL("../../..", import.meta.url));
const sdk = "web/lux.d.ts";
const settings = "web/generated/settings.d.mts";

export function readSidecar(markdown) {
  const entries = new Map();
  const sections = markdown.split(/^## /m).slice(1);
  for (const section of sections) {
    const endOfHeading = section.indexOf("\n");
    const name = section.slice(0, endOfHeading).trim().replace(/^`(.*)`$/, "$1");
    const description = section.slice(endOfHeading + 1).trim();
    if (!name || !description || description.includes("*/")) {
      throw new Error(`Invalid TypeScript API documentation for ${name}`);
    }
    if (entries.has(name)) {
      throw new Error(`Duplicate TypeScript API documentation for ${name}`);
    }
    entries.set(name, description);
  }
  return entries;
}

function sharedDocumentation(abiDocs) {
  const entries = new Map();
  for (const [, name, summary] of abiDocs.matchAll(/^\\def LUX_EVENT_(\w+)\n([^\n]+)/gm)) {
    entries.set(`LuxPlayerEventMap.${name.toLowerCase()}`, summary);
  }
  for (const [, name, summary] of abiDocs.matchAll(/^\\fn \w+ (lux_\w+)\([^\n]*\n([^\n]+)/gm)) {
    entries.set(`LuxModule._${name}`, summary);
  }
  for (const { key, description } of settingsPanelDescriptors) {
    entries.set(`LuxSettingValues.${key}`, description);
  }
  return entries;
}

function isPublicDeclaration(node) {
  return !node.modifiers?.some(({ kind }) =>
    kind === ts.SyntaxKind.PrivateKeyword || kind === ts.SyntaxKind.ProtectedKeyword);
}

function memberName(node, ast) {
  return node.name && ts.isStringLiteral(node.name) ? node.name.text : node.name.getText(ast);
}

export function documentDeclarations(filename, source, entries, shared, used) {
  const ast = ts.createSourceFile(filename, source, ts.ScriptTarget.Latest, true);
  const additions = [];
  const missing = new Set();
  const add = (node, name, optional = false) => {
    const description = entries.get(name) ?? shared.get(name);
    if (!description) {
      if (!optional) {
        missing.add(name);
      }
      return;
    }
    if (entries.has(name)) {
      used.add(name);
    }
    const start = node.getStart(ast);
    const lineStart = source.lastIndexOf("\n", start - 1) + 1;
    const indent = source.slice(lineStart, start).match(/^\s*/)[0];
    const lines = description.replaceAll("*/", "*&#47;").split("\n");
    additions.push([start, ["/**", ...lines.map((line) => ` * ${line}`), " */", ""].join(`\n${indent}`)]);
  };

  const addNested = (node, path) => {
    ts.forEachChild(node, (child) => {
      if (ts.isTypeLiteralNode(child)) {
        for (const member of child.members) {
          if (member.name) {
            const name = `${path}.${memberName(member, ast)}`;
            add(member, name, true);
            addNested(member, name);
          }
        }
      } else if (ts.isParameter(child)) {
        addNested(child, `${path}.${child.name.getText(ast)}`);
      } else {
        addNested(child, path);
      }
    });
  };

  for (const statement of ast.statements) {
    if (!statement.modifiers?.some(({ kind }) => kind === ts.SyntaxKind.ExportKeyword)) {
      continue;
    }
    if (ts.isVariableStatement(statement)) {
      for (const declaration of statement.declarationList.declarations) {
        if (declaration.name.getText(ast) !== "settingKinds") {
          add(statement, declaration.name.getText(ast));
        }
      }
      continue;
    }
    const name = statement.name?.getText(ast);
    if (!name) {
      throw new Error(`Unnamed exported declaration in ${filename}`);
    }
    add(statement, name);
    if (!statement.members) {
      addNested(statement, name);
    }
    for (const member of statement.members ?? []) {
      if (isPublicDeclaration(member)) {
        const qualified = `${name}.${member.name ? memberName(member, ast) : "constructor"}`;
        add(member, qualified);
        addNested(member, qualified);
      }
    }
  }

  if (missing.size) {
    throw new Error(`Missing TypeScript API documentation in ${filename}:\n${[...missing].join("\n")}`);
  }
  for (const [start, comment] of additions.reverse()) {
    source = source.slice(0, start) + comment + source.slice(start);
  }
  return source;
}

const categories = new Map([
  [ts.SyntaxKind.ClassDeclaration, ["classes", "Classes"]],
  [ts.SyntaxKind.InterfaceDeclaration, ["interfaces", "Interfaces"]],
  [ts.SyntaxKind.FunctionDeclaration, ["functions", "Functions"]],
  [ts.SyntaxKind.TypeAliasDeclaration, ["type-aliases", "Type aliases"]],
  [ts.SyntaxKind.EnumDeclaration, ["enums", "Enumerations"]],
  [ts.SyntaxKind.VariableStatement, ["variables", "Variables"]],
]);

export function escapeHtml(text) {
  return text.replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;").replaceAll('"', "&quot;");
}

export function renderDescription(text) {
  return text
    .split(/\n\s*\n/)
    .filter((paragraph) => paragraph.trim())
    .map((paragraph) => `<p>${escapeHtml(paragraph.trim()).replace(/`([^`]+)`/g, "<code>$1</code>")}</p>`)
    .join("\n");
}

function descriptionOf(node) {
  const comment = node.jsDoc?.at(-1)?.comment;
  return comment ? ts.getTextOfJSDocComment(comment) ?? "" : "";
}

function firstSentence(text) {
  return text.split(/\n\s*\n/)[0].replace(/\s+/g, " ").trim();
}

export function collectExports(filename, source) {
  const ast = ts.createSourceFile(filename, source, ts.ScriptTarget.Latest, true);
  const exports = [];
  for (const statement of ast.statements) {
    if (!statement.modifiers?.some(({ kind }) => kind === ts.SyntaxKind.ExportKeyword)) {
      continue;
    }
    const category = categories.get(statement.kind);
    if (!category) {
      throw new Error(`Unsupported exported declaration in ${filename}: ${ts.SyntaxKind[statement.kind]}`);
    }
    const names = ts.isVariableStatement(statement)
      ? statement.declarationList.declarations.map((declaration) => declaration.name.getText(ast))
      : [statement.name.getText(ast)];
    const members = [];
    for (const member of statement.members ?? []) {
      if (isPublicDeclaration(member)) {
        members.push({
          name: member.name ? memberName(member, ast) : "constructor",
          description: descriptionOf(member),
          declaration: member.getText(ast),
        });
      }
    }
    for (const name of names) {
      exports.push({
        name,
        directory: category[0],
        heading: category[1],
        description: descriptionOf(statement),
        declaration: statement.getText(ast),
        members,
      });
    }
  }
  return exports;
}

const stylesheet = [
  "body{font-family:system-ui,sans-serif;max-width:60rem;margin:2rem auto;padding:0 1rem;line-height:1.5}",
  "pre{background:#f4f4f4;padding:1rem;overflow:auto}",
  "code{font-family:ui-monospace,monospace}",
  "dt{margin-top:1rem;font-weight:600}",
  "dd{margin-left:1.5rem}",
].join("");

const policy = [
  "default-src 'none'",
  "img-src 'self'",
  `style-src 'sha256-${createHash("sha256").update(stylesheet).digest("base64")}'`,
  "base-uri 'none'",
  "form-action 'none'",
].join("; ");

function page(title, root, body) {
  return [
    "<!doctype html>",
    '<html lang="en">',
    "<head>",
    '<meta charset="utf-8">',
    `<meta http-equiv="Content-Security-Policy" content="${policy}">`,
    '<meta name="viewport" content="width=device-width, initial-scale=1">',
    `<title>${escapeHtml(title)}</title>`,
    `<style>${stylesheet}</style>`,
    "</head>",
    "<body>",
    `<nav><a href="${root}index.html">Lux TypeScript SDK</a></nav>`,
    body,
    "</body>",
    "</html>",
    "",
  ].join("\n");
}

export function renderReference(exports) {
  const pages = new Map();
  const groups = new Map();
  for (const item of exports) {
    const key = item.directory;
    if (!groups.has(key)) {
      groups.set(key, { heading: item.heading, items: [] });
    }
    groups.get(key).items.push(item);
    const path = `${item.directory}/${item.name}.html`;
    if (pages.has(path)) {
      throw new Error(`Duplicate TypeScript export ${item.name}`);
    }
    const members = item.members.length
      ? [
        "<h2>Members</h2>",
        "<dl>",
        ...item.members.flatMap((member) => [
          `<dt id="${escapeHtml(member.name)}"><code>${escapeHtml(member.name)}</code></dt>`,
          `<dd>${renderDescription(member.description)}<pre><code>${escapeHtml(member.declaration)}</code></pre></dd>`,
        ]),
        "</dl>",
      ]
      : [];
    pages.set(path, page(`${item.name} | Lux TypeScript SDK`, "../", [
      `<h1>${escapeHtml(item.name)}</h1>`,
      renderDescription(item.description),
      "<h2>Declaration</h2>",
      `<pre><code>${escapeHtml(item.declaration)}</code></pre>`,
      ...members,
    ].join("\n")));
  }
  const sections = [...groups.values()].flatMap(({ heading, items }) => [
    `<h2>${escapeHtml(heading)}</h2>`,
    "<ul>",
    ...items
      .toSorted((left, right) => left.name.localeCompare(right.name))
      .map((item) => {
        const link = `<a href="${item.directory}/${escapeHtml(item.name)}.html"><code>${escapeHtml(item.name)}</code></a>`;
        return `<li>${link}: ${escapeHtml(firstSentence(item.description))}</li>`;
      }),
    "</ul>",
  ]);
  pages.set("index.html", page("Lux TypeScript SDK", "", ["<h1>Lux TypeScript SDK</h1>", ...sections].join("\n")));
  return pages;
}

export async function buildReference(output) {
  const [sidecar, abiDocs, sdkSource, settingSource] = await Promise.all([
    readFile(join(root, "docs/api/typescript/sdk.md"), "utf8"),
    readFile(join(root, "docs/api/cpp/lux/c_api.md"), "utf8"),
    readFile(join(root, sdk), "utf8"),
    readFile(join(root, settings), "utf8"),
  ]);
  const entries = readSidecar(sidecar);
  const shared = sharedDocumentation(abiDocs);
  const used = new Set();
  const sdkWithDocs = documentDeclarations(sdk, sdkSource, entries, shared, used);
  const settingsWithDocs = documentDeclarations(settings, settingSource, entries, shared, used);
  const stale = [...entries.keys()].filter((name) => !used.has(name));
  if (stale.length) {
    throw new Error(`Stale TypeScript API documentation:\n${stale.join("\n")}`);
  }
  const pages = renderReference([
    ...collectExports(sdk, sdkWithDocs),
    ...collectExports(settings, settingsWithDocs),
  ]);
  for (const [path, html] of pages) {
    const target = join(output, path);
    await mkdir(dirname(target), { recursive: true });
    await writeFile(target, html);
  }
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  const [output] = process.argv.slice(2);
  if (!output) {
    throw new Error("Usage: pnpm run build:typescript-api <output directory>");
  }
  await buildReference(resolve(output));
}
