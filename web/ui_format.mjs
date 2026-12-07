import { uiLocaleDirections, uiStrings } from "./generated/ui_strings.mjs";

const parsed = new Map();

function readUntil(pattern, index, characters) {
  let end = index;
  while (end < pattern.length && !characters.includes(pattern[end])) {
    end += 1;
  }
  return [pattern.slice(index, end), end];
}

function parseMessage(pattern, start, nested) {
  const nodes = [];
  let text = "";
  let index = start;
  while (index < pattern.length) {
    const character = pattern[index];
    if (character === "}") {
      if (!nested) {
        throw new SyntaxError("unexpected closing brace");
      }
      if (text !== "") {
        nodes.push({ kind: "text", text });
      }
      return [nodes, index + 1];
    }
    if (character !== "{") {
      text += character;
      index += 1;
      continue;
    }
    if (text !== "") {
      nodes.push({ kind: "text", text });
      text = "";
    }
    const [rawName, afterName] = readUntil(pattern, index + 1, ",}");
    const name = rawName.trim();
    if (name === "" || afterName >= pattern.length) {
      throw new SyntaxError("invalid argument");
    }
    if (pattern[afterName] === "}") {
      nodes.push({ kind: "argument", name });
      index = afterName + 1;
      continue;
    }
    const [rawKind, afterKind] = readUntil(pattern, afterName + 1, ",}");
    const kind = rawKind.trim();
    if ((kind !== "plural" && kind !== "select") || pattern[afterKind] !== ",") {
      throw new SyntaxError("unsupported argument type");
    }
    const branches = new Map();
    index = afterKind + 1;
    for (;;) {
      while (index < pattern.length && /\s/.test(pattern[index])) {
        index += 1;
      }
      if (index >= pattern.length) {
        throw new SyntaxError("unterminated selector");
      }
      if (pattern[index] === "}") {
        index += 1;
        break;
      }
      const [selector, afterSelector] = readUntil(pattern, index, "{");
      if (afterSelector >= pattern.length) {
        throw new SyntaxError("selector branch requires a body");
      }
      const [branch, afterBranch] = parseMessage(pattern, afterSelector + 1, true);
      branches.set(selector.trim(), branch);
      index = afterBranch;
    }
    if (!branches.has("other")) {
      throw new SyntaxError("selectors require an other branch");
    }
    nodes.push({ kind, name, branches });
  }
  if (nested) {
    throw new SyntaxError("unterminated selector branch");
  }
  if (text !== "") {
    nodes.push({ kind: "text", text });
  }
  return [nodes, index];
}

function parsePattern(pattern) {
  let nodes = parsed.get(pattern);
  if (nodes === undefined) {
    [nodes] = parseMessage(pattern, 0, false);
    parsed.set(pattern, nodes);
  }
  return nodes;
}

function render(nodes, args, locale, count) {
  let output = "";
  for (const node of nodes) {
    if (node.kind === "text") {
      output += count === null ? node.text : node.text.replaceAll("#", new Intl.NumberFormat(locale).format(count));
    } else if (node.kind === "argument") {
      output += String(args[node.name] ?? "");
    } else if (node.kind === "plural") {
      const value = Number(args[node.name]);
      const category = new Intl.PluralRules(locale).select(value);
      output += render(node.branches.get(category) ?? node.branches.get("other"), args, locale, value);
    } else {
      const choice = String(args[node.name] ?? "");
      output += render(node.branches.get(choice) ?? node.branches.get("other"), args, locale, count);
    }
  }
  return output;
}

export function formatMessage(pattern, args = {}, locale = "en") {
  return render(parsePattern(pattern), args, locale, null);
}

export function resolveUiLocale(requested) {
  const available = Object.keys(uiLocaleDirections);
  const wanted = String(requested ?? "").trim();
  const exact = available.find((locale) => locale.toLowerCase() === wanted.toLowerCase());
  if (exact !== undefined) {
    return exact;
  }
  const language = wanted.split("-")[0].toLowerCase();
  return available.find((locale) => locale === language) ?? "en";
}

export function uiDirection(locale) {
  return uiLocaleDirections[resolveUiLocale(locale)];
}

export function uiString(key, args = {}, locale = "en") {
  const resolved = resolveUiLocale(locale);
  const patterns = uiStrings[key];
  if (patterns === undefined) {
    throw new RangeError(`Unknown UI string ${key}`);
  }
  return formatMessage(patterns[resolved] ?? patterns.en, args, resolved);
}

export function formatClock(seconds) {
  const whole = Number.isFinite(seconds) && seconds > 0 ? Math.floor(seconds) : 0;
  const hours = Math.floor(whole / 3600);
  const minutes = Math.floor((whole % 3600) / 60);
  const rest = String(whole % 60).padStart(2, "0");
  return hours > 0 ? `${hours}:${String(minutes).padStart(2, "0")}:${rest}` : `${minutes}:${rest}`;
}
