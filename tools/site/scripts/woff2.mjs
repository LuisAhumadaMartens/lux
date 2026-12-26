import { brotliCompressSync, constants } from "node:zlib";

export const knownTags = Object.freeze([
  "cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post", "cvt ", "fpgm", "glyf", "loca", "prep", "CFF ",
  "VORG", "EBDT", "EBLC", "gasp", "hdmx", "kern", "LTSH", "PCLT", "VDMX", "vhea", "vmtx", "BASE", "GDEF", "GPOS",
  "GSUB", "EBSC", "JSTF", "MATH", "CBDT", "CBLC", "COLR", "CPAL", "SVG ", "sbix", "acnt", "avar", "bdat", "bloc",
  "bsln", "cvar", "fdsc", "feat", "fmtx", "fvar", "gvar", "hsty", "just", "lcar", "mort", "morx", "opbd", "prop",
  "trak", "Zapf", "Silf", "Glat", "Gloc", "Feat", "Sill",
]);

const sfntHeaderSize = 12;
const sfntEntrySize = 16;
const headerSize = 48;
const losslessTransformFlag = 0x0800;
const trueTypeFlavours = new Set([0x00010000, 0x74727565, 0x4f54544f]);

const padded = (length) => Math.ceil(length / 4) * 4;

function base128(value) {
  const bytes = [value % 128];
  for (let rest = Math.floor(value / 128); rest > 0; rest = Math.floor(rest / 128)) {
    bytes.unshift((rest % 128) | 0x80);
  }
  return bytes;
}

function readTables(font) {
  if (font.length < sfntHeaderSize || !trueTypeFlavours.has(font.readUInt32BE(0))) {
    throw new Error("Not a TrueType or OpenType font");
  }
  const tables = [];
  for (let index = 0; index < font.readUInt16BE(4); index += 1) {
    const entry = sfntHeaderSize + index * sfntEntrySize;
    const tag = font.toString("latin1", entry, entry + 4);
    const offset = font.readUInt32BE(entry + 8);
    const length = font.readUInt32BE(entry + 12);
    if (offset + length > font.length) throw new Error(`Table ${tag} runs past the end of the font`);
    tables.push({ tag, data: font.subarray(offset, offset + length) });
  }
  return tables;
}

export function encodeWoff2(font) {
  const tables = readTables(font).filter(({ tag }) => tag !== "DSIG");
  const loca = tables.findIndex(({ tag }) => tag === "loca");
  if (loca !== -1) {
    const [table] = tables.splice(loca, 1);
    tables.splice(tables.findIndex(({ tag }) => tag === "glyf") + 1, 0, table);
  }
  const head = tables.find(({ tag }) => tag === "head");
  if (head) {
    head.data = Buffer.from(head.data);
    head.data.writeUInt16BE(head.data.readUInt16BE(16) | losslessTransformFlag, 16);
  }

  const directory = [];
  for (const { tag, data } of tables) {
    const known = knownTags.indexOf(tag);
    const untransformed = tag === "glyf" || tag === "loca" ? 3 : 0;
    directory.push((untransformed << 6) | (known === -1 ? 63 : known));
    if (known === -1) directory.push(...Buffer.from(tag, "latin1"));
    directory.push(...base128(data.length));
  }

  const stream = Buffer.concat(tables.map(({ data }) => data));
  const compressed = brotliCompressSync(stream, {
    params: {
      [constants.BROTLI_PARAM_MODE]: constants.BROTLI_MODE_FONT,
      [constants.BROTLI_PARAM_QUALITY]: constants.BROTLI_MAX_QUALITY,
      [constants.BROTLI_PARAM_SIZE_HINT]: stream.length,
    },
  });
  const length = padded(headerSize + directory.length + compressed.length);
  const output = Buffer.alloc(length);
  output.write("wOF2", 0, "latin1");
  output.writeUInt32BE(font.readUInt32BE(0), 4);
  output.writeUInt32BE(length, 8);
  output.writeUInt16BE(tables.length, 12);
  output.writeUInt32BE(tables.reduce((total, { data }) => total + padded(data.length),
    sfntHeaderSize + tables.length * sfntEntrySize), 16);
  output.writeUInt32BE(compressed.length, 20);
  output.writeUInt16BE(1, 24);
  Buffer.from(directory).copy(output, headerSize);
  compressed.copy(output, headerSize + directory.length);
  return output;
}
