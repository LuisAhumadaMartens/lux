const REGIONS = Object.freeze(["top", "centre", "bottom", "edge"]);

export function layoutKey(regions) {
  return JSON.stringify(regions.map((region) => [
    region.region,
    region.rows.map((row) => row.map((item) => [item.item, item.slot ?? "", item.grow === true])),
  ]));
}

export function growingItem(row) {
  const flagged = row.findIndex((item) => item.grow === true);
  return flagged >= 0 ? flagged : row.findIndex((item) => item.item === "progress");
}

function centreNames(section) {
  return section.regions.filter((region) => region.region === "centre")
    .flatMap((region) => region.rows.flat().flatMap((item) => item.controls ?? []));
}

function crowdsCentre({ height, band, centre, above }) {
  return height > 0 && centre > 0 && (height / 2 + centre > height - band || (height - centre) / 2 < above);
}

function mainRegion(regions) {
  const holdsRows = (name) => regions.some((region) => region.region === name && region.rows.length > 0);
  return !holdsRows("bottom") && holdsRows("edge") ? "edge" : "bottom";
}

export class ThemeLayout {
  #element;
  #hosts;
  #fixed;
  #key = null;
  #regions = new Map();
  #rows = [];
  #slots = [];
  #parked;
  #combinedTime = true;
  #timeInSecondary = false;
  #folded = false;
  #section = null;
  #nodes = null;

  constructor({ element, hosts, fixed }) {
    this.#element = element;
    this.#hosts = hosts;
    this.#fixed = fixed;
    this.#parked = element("div", { class: "parked", hidden: "" });
  }

  get active() {
    return this.#key !== null;
  }

  get combinedTime() {
    return this.#combinedTime;
  }

  get timeInSecondary() {
    return this.#timeInSecondary;
  }

  region(name) {
    return this.#regions.get(name) ?? null;
  }

  build(section) {
    const regions = section.regions.filter((region) => REGIONS.includes(region.region));
    const key = layoutKey(regions);
    if (key === this.#key) {
      return;
    }
    this.reset();
    this.#key = key;
    const present = new Set(regions.flatMap((region) => region.rows.flat().map((item) => item.item)));
    this.#combinedTime = !present.has("time_primary") || !present.has("time_secondary");
    this.#timeInSecondary = !present.has("time_primary") && present.has("time_secondary");
    for (const name of REGIONS) {
      const region = regions.find((candidate) => candidate.region === name);
      if (region === undefined) {
        continue;
      }
      const node = this.#element("div", { class: "region", part: `region region-${name}`, "data-region": name });
      region.rows.forEach((row, index) => node.append(this.#buildRow(name, index, row)));
      this.#regions.set(name, node);
      this.#hosts[name].append(node);
    }
    this.#hosts.bottom.append(this.#parked);
  }

  #buildRow(region, index, row) {
    const node = this.#element("div", { class: "row bar", part: "row" });
    const grows = growingItem(row);
    const slots = [];
    row.forEach((item, position) => {
      let child = null;
      if (item.item === "progress") {
        child = this.#element("div", { class: "progress item" });
        slots.push({ region, row: index, position, node: child });
      } else if (item.item === "slot") {
        child = this.#element("div", { class: `${item.slot} item slot`, "data-slot": item.slot });
        slots.push({ region, row: index, position, node: child, slot: item.slot });
      } else if (item.item === "time_primary") {
        child = this.#fixed.time;
      } else if (item.item === "time_secondary") {
        child = this.#fixed.timeSecondary;
      } else if (item.item === "title") {
        child = this.#element("div", { class: "title item", part: "title" }, [this.#element("slot", { name: "title" })]);
      } else if (item.item === "spacer") {
        child = this.#element("span", { class: "spacer" });
      }
      if (child !== null) {
        child.classList.toggle("grow", position === grows);
        node.append(child);
      }
    });
    this.#slots.push(...slots);
    this.#rows.push({ region, row: index, node });
    return node;
  }

  place(section, nodes) {
    this.#section = section;
    this.#nodes = nodes;
    const placed = new Set();
    const main = mainRegion(section.regions);
    const last = this.#rows.filter((row) => row.region === main).at(-1) ?? this.#rows.at(-1);
    const folded = this.#folded && last !== undefined
      ? centreNames(section).map((name) => nodes.get(name)).filter((node) => node !== undefined)
      : [];
    folded.forEach((node, index) => {
      placed.add(node);
      if (last.node.children[index] !== node) {
        last.node.insertBefore(node, last.node.children[index] ?? null);
      }
    });
    for (const slot of this.#slots) {
      if (folded.length > 0 && slot.region === "centre") {
        continue;
      }
      const item = section.regions.find((region) => region.region === slot.region)?.rows[slot.row]?.[slot.position];
      const wanted = (item?.controls ?? []).map((name) => nodes.get(name)).filter((node) => node !== undefined);
      wanted.forEach((node, index) => {
        placed.add(node);
        if (slot.node.children[index] !== node) {
          slot.node.insertBefore(node, slot.node.children[index] ?? null);
        }
      });
    }
    if (last !== undefined) {
      this.#placeChrome(last.node);
      const [learnMore, skip] = ["ad_learn_more", "skip_ad"].map((name) =>
        section.ad_band.includes(name) ? nodes.get(name) : undefined);
      if (learnMore !== undefined && !placed.has(learnMore)) {
        placed.add(learnMore);
        if (last.node.children[folded.length] !== learnMore) {
          last.node.insertBefore(learnMore, last.node.children[folded.length] ?? null);
        }
      }
      if (skip !== undefined && !placed.has(skip)) {
        placed.add(skip);
        if (last.node.lastElementChild !== skip) {
          last.node.append(skip);
        }
      }
    }
    for (const node of nodes.values()) {
      if (!placed.has(node) && node.parentNode !== this.#parked) {
        this.#parked.append(node);
      }
    }
  }

  fit(root, controls, height) {
    root.removeAttribute("data-tight");
    if (this.#folded) {
      this.#folded = false;
      this.place(this.#section, this.#nodes);
    }
    this.#wrapRows();
    if (this.#crowded(height, controls)) {
      this.#folded = true;
      this.place(this.#section, this.#nodes);
      this.#wrapRows();
    }
    const margin = Number.parseFloat(globalThis.getComputedStyle?.(controls)?.marginTop) || 0;
    if (controls.offsetHeight + Math.max(margin, this.#heightAbove()) > height) {
      root.setAttribute("data-tight", "");
    }
  }

  #wrapRows() {
    for (const { node } of this.#rows) {
      node.removeAttribute("data-wrapped");
      if (node.scrollWidth > node.clientWidth) {
        node.setAttribute("data-wrapped", "");
      }
    }
  }

  #crowded(height, controls) {
    if (this.#section === null || centreNames(this.#section).length === 0) {
      return false;
    }
    const rows = this.#rows.filter(({ region, node }) => region === "centre" && node.offsetHeight > 0);
    const first = rows[0]?.node;
    const last = rows.at(-1)?.node;
    return crowdsCentre({
      height,
      band: controls.offsetHeight,
      centre: first === undefined ? 0 : last.offsetTop + last.offsetHeight - first.offsetTop,
      above: this.#heightAbove(),
    });
  }

  #heightAbove() {
    const top = this.#rows.filter((row) => row.region === "top").at(-1)?.node;
    return top === undefined ? 0 : top.offsetTop + top.offsetHeight;
  }

  #placeChrome(fallback) {
    const chrome = this.#fixed.chrome;
    const trailing = this.#slots.filter((slot) => slot.slot === "trailing").at(-1)?.node;
    if (trailing !== undefined) {
      if (chrome.nextElementSibling !== trailing) {
        trailing.before(chrome);
      }
    } else if (chrome.parentNode !== fallback) {
      fallback.append(chrome);
    }
  }

  reset() {
    for (const node of this.#regions.values()) {
      node.remove();
    }
    this.#parked.remove();
    this.#parked.replaceChildren();
    for (const node of [this.#fixed.time, this.#fixed.timeSecondary]) {
      node.classList.remove("grow");
    }
    this.#regions.clear();
    this.#rows = [];
    this.#slots = [];
    this.#key = null;
    this.#folded = false;
    this.#section = null;
    this.#nodes = null;
    this.#combinedTime = true;
    this.#timeInSecondary = false;
  }
}
