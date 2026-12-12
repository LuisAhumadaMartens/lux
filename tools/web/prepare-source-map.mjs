import { readFile, writeFile } from "node:fs/promises";
import { basename, dirname, relative, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = fileURLToPath(new URL("../..", import.meta.url));
const filename = process.argv[2];
const map = JSON.parse(await readFile(filename, "utf8"));
const sources = await Promise.all(map.sources.map(async (source, index) => {
  const path = resolve(dirname(filename), source);
  const repoPath = relative(root, path);
  if (/^(antumbra|penumbra|umbra|web)\//.test(repoPath)) {
    const name = repoPath.split("/").map(encodeURIComponent).join("/");
    return { url: `lux://source/${name}`, content: await readFile(path, "utf8") };
  }
  return { url: `lux://external/${index}/${encodeURIComponent(basename(source))}`, content: null };
}));
map.sources = sources.map(({ url }) => url);
map.sourcesContent = sources.map(({ content }) => content);
await writeFile(filename, JSON.stringify(map));
