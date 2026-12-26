const square = (x, y, side) => [["M", x, y], ["L", x + side, y], ["L", x + side, y + side], ["L", x, y + side], ["Z"]];

export const drawings = {
  play: {
    view_box: [0, 0, 24, 24],
    nodes: [{ element: "svg", parent: null, attributes: {} }, { element: "path", parent: 0, attributes: { id: "body" }, commands: square(2, 2, 8) }],
  },
  pause: {
    view_box: [0, 0, 24, 24],
    nodes: [{ element: "svg", parent: null, attributes: {} }, { element: "path", parent: 0, attributes: { id: "body" }, commands: square(8, 6, 12) }],
  },
  line: {
    view_box: [0, 0, 24, 24],
    nodes: [
      { element: "svg", parent: null, attributes: {} },
      { element: "linearGradient", parent: 0, attributes: { id: "shade" } },
      { element: "stop", parent: 1, attributes: { offset: "0", "stop-color": "#000000" } },
      { element: "stop", parent: 1, attributes: { offset: "1", "stop-color": "#ffffff" } },
      {
        element: "path", parent: 0, attributes: { id: "arc", fill: "none", stroke: "#000000", "stroke-width": "2" },
        commands: [["M", 2, 12], ["L", 22, 12]],
      },
      { element: "path", parent: 0, attributes: { id: "box", fill: "url(#shade)" }, commands: square(4, 4, 16) },
    ],
  },
  clip_small: { view_box: [0, 0, 24, 24], nodes: [{ element: "svg", parent: null, attributes: {} }, { element: "path", parent: 0, attributes: {}, commands: square(10, 10, 4) }] },
  clip_large: { view_box: [0, 0, 24, 24], nodes: [{ element: "svg", parent: null, attributes: {} }, { element: "path", parent: 0, attributes: {}, commands: square(0, 0, 24) }] },
};
