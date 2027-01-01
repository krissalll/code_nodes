const { parentPort } = require('node:worker_threads');
const fs = require('node:fs');
const path = require('node:path');

const engine = new WebAssembly.Module(fs.readFileSync(path.join(__dirname, 'nodes.wasm')));

// Chalk ranks entry points before libraries, then by dependents and nonblank lines.
// Rows are already sorted by the UTF-8 path, the final tie breaker.
function index(rows) {
  const count = new Uint32Array(rows.length);
  for (const row of rows) for (const [provider] of row[3]) count[provider]++;
  const main = rows.map(([name, , entry]) => entry && /(^|\/)main\./.test(name));
  const order = rows.map((_, i) => i);
  order.sort(
    (i, j) =>
      !!rows[j][2] - !!rows[i][2] ||
      main[j] - main[i] ||
      count[j] - count[i] ||
      rows[j][1] - rows[i][1] ||
      i - j
  );
  let largest = 200,
    busiest = 12;
  const degree = rows.map((row, i) => row[3].length + count[i]);
  rows.forEach((row, i) => {
    largest = Math.max(largest, row[1]);
    busiest = Math.max(busiest, degree[i]);
  });
  const radii = rows.map((row, i) =>
    Math.sqrt(42 + 1050 * (row[1] / largest) + 1250 * (degree[i] / busiest))
  );
  return { rows, order, radii };
}

// Compare to the last routed radii so even small edits accumulate. Include
// line numbers and Git status can change without disturbing a single wire.
function sameLayout(last, next) {
  if (!last || last.rows.length !== next.rows.length) return false;
  return next.rows.every(([name, , entry, links, project], i) => {
    const old = last.rows[i];
    if (name !== old[0] || !!entry !== !!old[2] || project !== old[4]) return false;
    if (Math.abs(last.radii[i] - next.radii[i]) * 0.84 > 0.5 * 0.624 * 1.5) return false;
    if (links.length !== old[3].length) return false;
    return links.every(([id, , pair], j) => id === old[3][j][0] && pair === old[3][j][2]);
  });
}

function layout({ rows, order, radii }, positions) {
  const pads = [],
    folders = [],
    traces = [],
    contacts = [],
    shadows = [];
  let segments;
  const env = {
    pad(...point) {
      pads.push(point);
    },
    folder(ptr, first, count) {
      const bytes = Buffer.from(wasm.memory.buffer);
      folders.push([bytes.toString('utf8', ptr, bytes.indexOf(0, ptr)), first, count]);
    },
    trace(from, to, start, end) {
      segments = [];
      traces.push([from, to, start, end, segments]);
    },
    arc(...args) {
      segments.push(args);
    },
    lane(...args) {
      segments.push(args);
    },
    contact(...joint) {
      contacts.push(joint);
    },
    shadow(...args) {
      shadows.push(args);
    }
  };
  // Each job owns a fresh instance. No graph pointers survive a rescan or a drag.
  const wasm = new WebAssembly.Instance(engine, { env }).exports;
  wasm._initialize();
  const names = Buffer.from(rows.map(row => row[0]).join('\0') + '\0');
  const ptr = wasm.begin(rows.length, names.length);
  new Uint8Array(wasm.memory.buffer, ptr, names.length).set(names);
  const ranks = new Uint32Array(rows.length);
  order.forEach((id, i) => {
    ranks[id] = i;
  });
  rows.forEach(([, , entry], id) => {
    const [x, y, radius, busy] = positions?.[id] || [0, 0, radii[id], 0];
    wasm.file(id, ranks[id], entry, x, y, radius, busy);
  });
  rows.forEach((row, id) => {
    for (const [target, , pair] of row[3]) wasm.link(id, target, pair);
  });
  const incomplete = !!wasm.run(!!positions);
  return { pads, folders, traces, contacts, shadows, incomplete };
}

let routed;
parentPort.on('message', ({ data, positions, version }) => {
  if (positions) {
    parentPort.postMessage({ version, scene: layout(routed, positions) });
    return;
  }
  const next = index(data);
  const scene = sameLayout(routed, next) ? null : layout(next);
  if (scene) routed = next;
  parentPort.postMessage({ version, scene, order: next.order });
});
