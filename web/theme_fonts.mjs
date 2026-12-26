const STYLES = new Set(["normal", "italic"]);
const instance = Array.from(globalThis.crypto.getRandomValues(new Uint32Array(2)), (part) => part.toString(36)).join("");
let registrations = 0;

function decodedBytes(data) {
  if (typeof data !== "string" || data === "") {
    return null;
  }
  try {
    return Uint8Array.from(atob(data), (character) => character.charCodeAt(0));
  } catch {
    return null;
  }
}

function descriptors({ style, weight }) {
  const [lowest, highest] = Array.isArray(weight) ? weight : [];
  const ranged = Number.isFinite(lowest) && Number.isFinite(highest);
  return {
    style: STYLES.has(style) ? style : "normal",
    weight: !ranged ? "normal" : lowest === highest ? `${lowest}` : `${lowest} ${highest}`,
  };
}

export class ThemeFonts {
  #set = null;
  #faces = new Set();
  #families = new Map();

  get families() {
    return this.#families;
  }

  load(document, fonts) {
    this.clear();
    const FontFace = document.defaultView?.FontFace;
    if (FontFace === undefined || document.fonts === undefined) {
      return;
    }
    this.#set = document.fonts;
    registrations += 1;
    for (const [index, [key, family]] of Object.entries(fonts ?? {}).entries()) {
      const name = `lux-theme-font-${instance}-${registrations}-${index}`;
      for (const face of family.faces ?? []) {
        const bytes = decodedBytes(face.data);
        if (bytes !== null) {
          this.#add(new FontFace(name, bytes, descriptors(face)));
          this.#families.set(key, name);
        }
      }
    }
  }

  suspend() {
    for (const face of this.#faces) {
      this.#set.delete(face);
    }
  }

  resume() {
    for (const face of this.#faces) {
      this.#set.add(face);
    }
  }

  clear() {
    this.suspend();
    this.#faces.clear();
    this.#families.clear();
    this.#set = null;
  }

  #add(face) {
    const set = this.#set;
    this.#faces.add(face);
    set.add(face);
    face.loaded.catch(() => {
      set.delete(face);
      this.#faces.delete(face);
    });
  }
}
