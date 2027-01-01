'use strict';

const vscode = globalThis.acquireVsCodeApi?.();
const el = id => document.getElementById(id);
const send = (type, params) => vscode.postMessage({ type, revision, ...params });
const nameOf = path => path.slice(path.lastIndexOf('/') + 1);
const palette = [
  [0.718, 0.748, 0.557],
  [0.567, 0.755, 0.583],
  [0.684, 0.675, 0.806],
  [0.593, 0.712, 0.819],
  [0.905, 0.674, 0.513],
  [0.77, 0.59, 0.7],
  [0.744, 0.654, 0.828],
  [0.829, 0.543, 0.596],
  [0.872, 0.649, 0.496],
  [0.793, 0.778, 0.513],
  [0.817, 0.519, 0.401],
  [0.56, 0.803, 0.697]
];
const gitColors = {
  A: [129, 184, 139],
  U: [115, 201, 145],
  R: [115, 201, 145],
  M: [226, 192, 141],
  D: [199, 78, 57],
  '!': [228, 103, 107],
  '': [204, 204, 204]
};
for (const state in gitColors) gitColors[state] = gitColors[state].map(byte => byte / 255);
const colors = new Map();
const rgb = ink => 'rgb(' + ink.map(c => Math.round(c * 255)).join(',') + ')';
const shade = (ink, amount) => ink.map(c => c * amount);
const fade = (ink, amount) => ink.map(c => 0.2 + amount * (c - 0.2));

function projectColor(project) {
  if (colors.has(project)) return colors.get(project);
  let hash = 5381;
  for (const byte of new Int8Array(new TextEncoder().encode(project).buffer)) {
    hash = (Math.imul(hash, 33) + byte) >>> 0;
  }
  const key = (hash ^ (hash >>> 12) ^ (hash << 10)) >>> 0;
  const ink = palette[key % 12].map((c, i) => c + (((key >>> (8 * i)) & 255) / 255 - 0.5) * 0.07);
  const gray = 0.2126 * ink[0] + 0.7152 * ink[1] + 0.0722 * ink[2];
  const color = ink.map(c => Math.min(1, 1.26 * (0.85 * c + 0.15 * gray)));
  colors.set(project, color);
  return color;
}

let files = [],
  order = [],
  revision = 0,
  selected,
  filtering,
  gitMode,
  deepest = 0;
function index(graph) {
  ({ revision, order } = graph);
  const old = files;
  files = graph.rows.map(([path, lines, entry, imports, project, deleted], id) => {
    const name = nameOf(path);
    const header = /\.(h|hh|hpp|hxx|cuh)$/.test(name);
    const file = graph.type === 'metadata' ? old[id] : {};
    return Object.assign(file, {
      id,
      path,
      name,
      lines,
      entry,
      imports,
      users: [],
      project,
      deleted,
      header,
      search: path.toLowerCase()
    });
  });
  for (const file of files) {
    for (const [provider, line, pair] of file.imports) files[provider].users.push([file.id, line, pair]);
  }
}

function applyState(state) {
  gitMode = state.gitMode;
  selected = files[state.focus];
  const query = state.query.trim().toLowerCase();
  filtering = !!query;
  for (const f of files) {
    f.hidden = f.deleted && !gitMode;
    f.match = !f.hidden && filtering && f.search.includes(query);
    f.change = f.deleted ? 'D' : state.changes[f.id] || '';
    f.ink = gitMode ? gitColors[f.change] : projectColor(f.project);
    f.color = f.header && !gitMode ? shade(f.ink, 0.66) : f.ink;
    f.depth = Infinity;
  }
  if (selected?.hidden) selected = undefined;
  if (selected && !filtering) highlight();
}

// Traverse each direction separately. A shared import must not light up
// other consumers unless the selection also reaches them directly.
function highlight() {
  const queue = new Uint32Array(files.length);
  const distance = new Int32Array(files.length);
  queue[0] = selected.id;
  for (const direction of ['imports', 'users']) {
    distance.fill(-1);
    distance[selected.id] = 0;
    let end = 1;
    for (let i = 0; i < end; i++) {
      const file = files[queue[i]];
      file.depth = Math.min(file.depth, distance[file.id]);
      for (const [id] of file[direction]) {
        if (files[id].hidden || distance[id] !== -1) continue;
        distance[id] = distance[file.id] + 1;
        queue[end++] = id;
      }
    }
  }
  deepest = 0;
  for (const file of files) {
    if (file.depth !== Infinity) deepest = Math.max(deepest, file.depth);
  }
}

const visible = ([id]) => !files[id].hidden;
const count = links => links.reduce((n, link) => n + Number(visible(link)), 0);
const selectFile = (id, center = false) => send('select', { id, center });
const openFile = id => send('open', { id });
