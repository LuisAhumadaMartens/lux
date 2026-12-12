const fs = require("node:fs");
const path = require("node:path");
const imsc = path.resolve(process.argv[2]);
const { fromXML } = require(path.join(imsc, "src/main/js/doc.js"));
const { generateISD } = require(path.join(imsc, "src/main/js/isd.js"));
const { version } = require(path.join(imsc, "package.json"));

if (version !== "1.1.5") {
  throw new Error("Use imscJS 1.1.5 to regenerate the snapshots");
}

function style(element, property) {
  return element.styleAttrs[`http://www.w3.org/ns/ttml#styling ${property}`];
}

function* paragraphs(element) {
  if (element.kind === "p") {
    yield element;
  } else {
    for (const child of element.contents ?? []) {
      yield* paragraphs(child);
    }
  }
}

function appendRuns(element, runs) {
  if (element.kind === "br") {
    runs.push({ key: "break", text: "" });
  } else if (element.text) {
    const flags = [
      style(element, "fontWeight") === "bold" ? "b" : "-",
      ["italic", "oblique"].includes(style(element, "fontStyle")) ? "i" : "-",
      style(element, "textDecoration")?.includes("underline") ? "u" : "-",
    ].join("");
    const key = `text ${flags}`;
    if (runs.at(-1)?.key === key) {
      runs.at(-1).text += element.text;
    } else {
      runs.push({ key, text: element.text });
    }
  }
  for (const child of element.contents ?? []) {
    appendRuns(child, runs);
  }
}

function quote(text) {
  return `"${text.replaceAll("\\", "\\\\").replaceAll('"', '\\"')}"`;
}

function snapshot(isd) {
  const regions = [...isd.contents].sort((a, b) =>
    Buffer.compare(Buffer.from(a.id ?? ""), Buffer.from(b.id ?? "")),
  );
  const lines = [];
  for (const region of regions) {
    const mode = style(region, "writingMode");
    const orientation = ["tb", "tblr", "tbrl"].includes(mode) ? "v" : "h";
    for (const paragraph of paragraphs(region)) {
      const runs = [];
      appendRuns(paragraph, runs);
      if (runs.length === 0) {
        continue;
      }
      const direction = style(paragraph, "direction") === "rtl" ? "rtl" : "ltr";
      lines.push(`paragraph ${quote(region.id ?? "")} ${orientation} ${direction}\n`);
      const origin = style(region, "origin");
      const x = (origin.w.rw + origin.w.rh) * 100;
      const y = (origin.h.rw + origin.h.rh) * 100;
      if (x !== 0 || y !== 0) {
        lines.push(`origin ${x.toFixed(6)} ${y.toFixed(6)}\n`);
      }
      for (const { key, text } of runs) {
        lines.push(key === "break" ? "break\n" : `${key} ${quote(text)}\n`);
      }
    }
  }
  return lines.join("");
}

for (const name of fs.readdirSync(__dirname).filter((name) => name.endsWith(".ttml"))) {
  const input = fs.readFileSync(path.join(__dirname, name), "utf8");
  const doc = fromXML(input);
  const events = new Set([0, ...doc.getMediaTimeEvents().filter(Number.isFinite)]);
  let previous;
  let result = "";
  for (const time of [...events].sort((a, b) => a - b)) {
    const active = snapshot(generateISD(doc, time));
    if (active !== previous) {
      result += `at ${time}\n${active}`;
      previous = active;
    }
  }
  fs.writeFileSync(path.join(__dirname, name.replace(/\.ttml$/, ".isd")), result);
}
