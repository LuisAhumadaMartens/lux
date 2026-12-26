import { propertyName } from "./theme_values.mjs";

const SVG_NAMESPACE = "http://www.w3.org/2000/svg";

const ELEMENTS = new Set([
  "svg", "g", "path", "rect", "circle", "ellipse", "line", "polyline", "polygon", "defs",
  "linearGradient", "radialGradient", "stop", "clipPath",
]);

const ATTRIBUTES = new Set([
  "viewBox", "gradientUnits", "spreadMethod", "clipPathUnits", "x1", "y1", "x2", "y2", "cx", "cy", "r", "fx",
  "fy", "fr", "offset", "stop-color", "stop-opacity", "fill", "fill-rule", "fill-opacity", "clip-path",
  "clip-rule", "stroke", "stroke-width", "stroke-linecap", "stroke-linejoin", "stroke-miterlimit",
  "stroke-dasharray", "stroke-dashoffset", "stroke-opacity", "opacity",
]);

const REFERENCE = /^url\(#([A-Za-z0-9_.-]+)\)$/;
const TOKEN_NAME = /^[A-Za-z0-9_.-]+$/;

let instances = 0;

function pathData(commands) {
  return commands.map(([command, ...numbers]) => `${command}${numbers.join(" ")}`).join("");
}

function attributeValue(value, prefix) {
  if (!/url\(|\\/i.test(value)) {
    return value;
  }
  const reference = value.match(REFERENCE);
  return reference === null ? null : `url(#${prefix}${reference[1]})`;
}

function paintFromToken(node, element, token) {
  const colour = `var(${propertyName(token)})`;
  if (element === "stop") {
    node.style.setProperty("stop-color", colour);
    return;
  }
  const stroke = node.getAttribute("stroke");
  if (stroke !== null && stroke !== "none") {
    node.style.setProperty("stroke", colour);
  }
  if (node.getAttribute("fill") !== "none") {
    node.style.setProperty("fill", colour);
  }
}

export function themeIcon(document, drawing) {
  if (drawing === undefined || !Array.isArray(drawing.nodes) || drawing.nodes.length === 0) {
    return null;
  }
  instances += 1;
  const prefix = `lux-icon-${instances}-`;
  const built = [];
  let parts = 0;
  for (const { element, parent, attributes, commands } of drawing.nodes) {
    const container = parent === null ? null : built[parent];
    if (!ELEMENTS.has(element) || container === undefined) {
      built.push(undefined);
      continue;
    }
    const geometry = Array.isArray(commands) && commands.length > 0;
    const node = document.createElementNS(SVG_NAMESPACE, geometry ? "path" : element);
    for (const [name, value] of Object.entries(attributes ?? {})) {
      const written = name === "id" ? `${prefix}${value}` : ATTRIBUTES.has(name) ? attributeValue(value, prefix) : null;
      if (written !== null) {
        node.setAttribute(name, written);
      }
    }
    if (geometry) {
      node.setAttribute("d", pathData(commands));
      node.setAttribute("data-part", attributes?.id ?? `#${parts}`);
      parts += 1;
    }
    if (typeof attributes?.["data-token"] === "string" && TOKEN_NAME.test(attributes["data-token"])) {
      paintFromToken(node, element, attributes["data-token"]);
    }
    container?.append(node);
    built.push(node);
  }
  const root = built[0];
  if (root === undefined) {
    return null;
  }
  root.setAttribute("viewBox", drawing.view_box.join(" "));
  root.setAttribute("aria-hidden", "true");
  root.setAttribute("focusable", "false");
  return root;
}
