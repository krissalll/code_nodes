'use strict';

const canvas = document.querySelector('canvas[tabindex]'),
  ctx = canvas.getContext('2d');
const overview = el('overview'),
  detail = el('detail');
const openButton = el('open'),
  openSize = parseFloat(getComputedStyle(openButton).width);
let drawing, press, camera, wheel, frame, painter, pendingImage;
let layout = 0,
  generation = 0,
  rendering = false,
  dragging = false;
let w,
  h,
  density,
  fit = true,
  moved = new Set(),
  message = '',
  signature = '';
const legend = '◎  Entry point　　 Headers use a darker shade';

// VS Code webviews load workers from blobs. Bundle only the extension's
// local scripts, and load the same typeface for canvas text in the worker.
async function start(base) {
  const resource = async name => {
    const response = await fetch(new URL(name, base));
    if (!response.ok) throw new Error('Cannot load ' + name);
    return response;
  };
  const [common, drawing, raster, bytes] = await Promise.all([
    ...['common.js', 'drawing.js', 'raster.js'].map(async name => (await resource(name)).text()),
    resource('goeist-mono-bold.ttf').then(r => r.arrayBuffer())
  ]);
  const url = URL.createObjectURL(
    new Blob([common, '\n', drawing, '\n', raster], { type: 'text/javascript' })
  );
  painter = new Worker(url);
  URL.revokeObjectURL(url);
  painter.onmessage = rendered;
  painter.onerror = fail;
  painter.postMessage({ type: 'font', bytes }, [bytes]);
}

function fail(error) {
  el('empty').hidden = false;
  el('message').textContent = 'Could not draw Code Nodes. ' + error.message;
}

function rendered({ data }) {
  if (data.type === 'error') return fail(data);
  if (data.type === 'ready') {
    window.onmessage = ({ data }) => receive(data);
    send('ready');
    return;
  }
  if (data.type === 'layout') {
    if (data.layout !== layout) return;
    const edge = ([a, b, lanes]) => ({ a: files[a], b: files[b], lanes });
    data.metrics.forEach((metrics, i) => Object.assign(files[i], metrics));
    for (const label of data.labels) label.members = [files[label.members[0]]];
    drawing = { traces: data.traces.map(edge), contacts: data.contacts.map(edge), labels: data.labels };
  } else pendingImage = data;
  request();
}

// Swap the image and its camera transform in the same animation frame.
function swapImage() {
  const { view, image } = pendingImage;
  pendingImage = null;
  rendering = false;
  if (view.generation !== generation) return image.close();
  const layer = el(view.id);
  if (layer.width !== image.width) layer.width = image.width;
  if (layer.height !== image.height) layer.height = image.height;
  layer.getContext('bitmaprenderer').transferFromImageBitmap(image);
  layer.view = view;
}

function invalidate() {
  generation++;
  request();
}

function request() {
  if (!frame) frame = requestAnimationFrame(draw);
}

function stopZoom() {
  wheel = null;
}

function wholeMap() {
  const { x0, y0, x1, y1 } = bounds();
  const ratio = min(1.7, max(w - 98, w * 0.76) / (x1 - x0), max(h - 86, h * 0.76) / (y1 - y0));
  const scale = max(1, Math.floor(ratio * 256 * density)) / (256 * density);
  return { scale, x: (w - (x0 + x1) * scale) / 2, y: (h - (y0 + y1) * scale) / 2 };
}

function fitMap() {
  stopZoom();
  fit = true;
  if (!files.length || !w || !h) return;
  camera = wholeMap();
  request();
}

function resize() {
  w = canvas.clientWidth;
  h = canvas.clientHeight;
  density = devicePixelRatio;
  canvas.width = Math.round(w * density);
  canvas.height = Math.round(h * density);
  if (fit) fitMap();
  invalidate();
}

function zoom(scale, x = w / 2, y = h / 2) {
  if (!camera) return;
  fit = false;
  const ratio = scale / camera.scale;
  camera.x = x - (x - camera.x) * ratio;
  camera.y = y - (y - camera.y) * ratio;
  camera.scale = scale;
  request();
}

function spring(time) {
  const dt = wheel.time ? max(0, time - wheel.time) / 1000 : 0.012;
  wheel.time = time;
  const current = 100 * Math.log(camera.scale);
  const gap = current - wheel.target;
  if (gap * wheel.v > 0) wheel.v = 0;
  const decay = Math.exp(-58 * dt),
    delta = (wheel.v + 58 * gap) * dt;
  wheel.v = (wheel.v - 58 * delta) * decay;
  const remaining = (gap + delta) * decay;
  const done = abs(remaining) < 0.02;
  const next = wheel.target + (done ? 0 : remaining);
  zoom(Math.exp(next / 100), wheel.x, wheel.y);
  const ahead = clamp(5 * (next - current), min(0, wheel.target - next), max(0, wheel.target - next));
  wheel.ahead = camera.scale * clamp(Math.exp(ahead / 100), 0.7, 1.1);
  if (done) wheel = null;
}

const margin = size => min(size / 4, 480 / density);

// Keep at most one raster in flight. Its completion schedules a frame using
// the latest camera, so wheel and pointer events never queue obsolete paints.
function raster(layer, { x, y, scale }) {
  const dx = margin(w),
    dy = margin(h);
  x += Math.round(dx * density) / density;
  y += Math.round(dy * density) / density;
  // Shift by whole device pixels within the same zoom level. Thin lines
  // then have the same subpixel coverage on either side of a cache swap.
  if (layer === detail && layer.view?.scale === scale && layer.view.density === density) {
    x += clamp(x - layer.view.x, -dx / 4, dx / 4);
    y += clamp(y - layer.view.y, -dy / 4, dy / 4);
    x = layer.view.x + Math.round((x - layer.view.x) * density) / density;
    y = layer.view.y + Math.round((y - layer.view.y) * density) / density;
  }
  const width = Math.ceil((w + 2 * dx) * density);
  const height = Math.ceil((h + 2 * dy) * density);
  const view = { id: layer.id, generation, scale, x, y, width, height, density };
  const positions = Array.from(moved, f => [f.id, f.x, f.y]);
  rendering = true;
  painter.postMessage({ type: 'frame', view, positions, held: press?.moving ? press.file?.id : undefined });
}

// Move existing textures with fractional CSS transforms. The fitted overview
// remains underneath a partially exposed detail image during a fast pan.
function project(layer) {
  const view = layer.view;
  const ratio = camera.scale / view.scale;
  const k = ratio / view.density;
  const x = camera.x - ratio * view.x,
    y = camera.y - ratio * view.y;
  layer.style.transform = `translate3d(${x}px,${y}px,0) scale(${k})`;
  const dx = min(-x, x + k * view.width - w),
    dy = min(-y, y + k * view.height - h);
  return { exposed: dx < 0 || dy < 0, near: dx < (margin(w) * 2) / 3 || dy < (margin(h) * 2) / 3 };
}

function compose() {
  const base = overview.view,
    sharp = detail.view;
  const ready = base?.generation === generation;
  const useDetail =
    !!sharp &&
    sharp.generation === base?.generation &&
    abs(Math.log(camera.scale / sharp.scale)) < abs(Math.log(camera.scale / base.scale));
  const edge = useDetail ? project(detail) : null;
  detail.hidden = !useDetail;
  overview.hidden = !base || (useDetail && !edge.exposed);
  if (!overview.hidden) project(overview);
  if (rendering || !drawing) return;
  if (!ready) return raster(overview, wholeMap());
  const scale = wheel?.ahead ?? camera.scale;
  const ratio = scale / (useDetail ? sharp : base).scale;
  const cached =
    abs(scale - base.scale) < 1e-8 || (sharp?.generation === generation && abs(scale - sharp.scale) < 1e-8);
  if (!edge?.near && (cached || (wheel && ratio >= 0.82 && ratio <= 1.22))) return;
  const k = scale / camera.scale;
  const x = camera.x * k + (wheel?.x ?? 0) * (1 - k);
  const y = camera.y * k + (wheel?.y ?? 0) * (1 - k);
  raster(detail, { scale, x, y });
}

// Keep the button at two o'clock on the rim, clear of the label above the file.
function positionOpen() {
  if (!selected || filtering) {
    openButton.hidden = true;
    return;
  }
  const { scale } = camera;
  const radius = selected.r * scale;
  const offset = radius + 2.1 * scale + 0.62 * openSize;
  const x = Math.round(camera.x + selected.x * scale + offset * cos(PI / 6) - openSize / 2);
  const y = Math.round(camera.y + selected.y * scale - offset / 2 - openSize / 2);
  openButton.hidden = 2 * radius <= openSize || x < 0 || y < 0 || x + openSize > w || y + openSize > h;
  if (openButton.hidden) return;
  openButton.style.transform = `translate3d(${x}px,${y}px,0)`;
  openButton.style.opacity = min(1, 3 * ((2 * radius) / openSize - 1));
}

function draw(time) {
  frame = 0;
  if (pendingImage) swapImage();
  if (dragging) ctx.clearRect(0, 0, canvas.width, canvas.height);
  dragging = false;
  if (!camera || !w || !h || !files.length) {
    openButton.hidden = detail.hidden = overview.hidden = true;
    return;
  }
  if (wheel) spring(time);
  compose();
  positionOpen();
  if (drawing && press?.moving && press.file) {
    dragging = true;
    const k = density * camera.scale;
    ctx.setTransform(k, 0, 0, k, density * camera.x, density * camera.y);
    paintDrag(ctx, drawing, press.file);
    ctx.resetTransform();
  }
  const percent = Math.round(camera.scale * 100) + '%';
  if (el('percent').textContent !== percent) el('percent').textContent = percent;
}

canvas.onwheel = e => {
  e.preventDefault();
  if (!camera || press || !e.deltaY) return;
  const delta = e.deltaMode === 1 ? e.deltaY / 3 : e.deltaMode === 2 ? e.deltaY : e.deltaY / 100;
  wheel ??= { target: 100 * Math.log(camera.scale), v: 0 };
  wheel.x = e.offsetX;
  wheel.y = e.offsetY;
  wheel.target = clamp(
    wheel.target - delta * 100 * Math.log(1.14),
    100 * Math.log(0.005),
    100 * Math.log(64)
  );
  request();
};

let hover;

function fileHint(hint, file) {
  const { path, lines, total, change, deleted } = file;
  const size = lines + (lines === 1 ? ' line' : ' lines');
  if (!gitMode) {
    const imports = count(file.imports),
      users = count(file.users);
    const label = imports + users === 1 ? 'connection' : 'connections';
    hint.textContent = `${path}   ·   ${size}   ·   ${imports} in, ${users} out ${label}`;
    return;
  }
  const added = change === 'A' || change === 'U';
  const plus = added || (change === 'M' && file.added);
  const minus = deleted || (change === 'M' && file.removed);
  hint.textContent = path + '   ·   ';
  function delta(color, value, sign) {
    const span = document.createElement('span');
    span.className = color;
    span.textContent = value + ' (' + sign + ')';
    hint.append(span);
  }
  if (plus) delta('added', added ? total : file.added, '+');
  if (plus && minus) hint.append(', ');
  if (minus) delta('deleted', deleted ? total : file.removed, '-');
  if (!plus && !minus) hint.append(size);
}

function inspect(f, lanes) {
  hover = f;
  const hint = el('hint');
  canvas.style.cursor = f ? 'pointer' : 'grab';
  if (f) fileHint(hint, f);
  else if (lanes > 1) hint.textContent = lanes + ' connections share this route';
  else if (selected && !filtering)
    hint.textContent = 'Direct connections　　 ·　　 Click empty space to clear';
  else if (message) hint.textContent = message;
  else if (gitMode)
    hint.innerHTML =
      '<span class="added">●  Added or untracked</span>　　 <span class="modified">●  Modified</span>　　 <span class="deleted">●  Deleted</span>　　 <span class="unchanged">●  Unchanged</span>';
  else hint.textContent = legend;
}

function hit(x, y) {
  let nearest,
    best = Infinity;
  for (const f of files) {
    if (f.hidden) continue;
    const d = (x - camera.x - f.x * camera.scale) ** 2 + (y - camera.y - f.y * camera.scale) ** 2;
    if (d >= best || d > max(6, (f.r + 2) * camera.scale) ** 2) continue;
    best = d;
    nearest = f;
  }
  return nearest;
}

canvas.onpointerdown = e => {
  if (press || !camera || !files.length || e.button > 1) return;
  canvas.focus();
  stopZoom();
  const file = hit(e.offsetX, e.offsetY);
  if (file && e.button === 1) return openFile(file.id);
  canvas.setPointerCapture(e.pointerId);
  const { x, y } = file || camera;
  press = { file, x, y, startX: e.offsetX, startY: e.offsetY, pointer: e.pointerId };
};
canvas.ondblclick = e => {
  const f = camera && hit(e.offsetX, e.offsetY);
  if (f) openFile(f.id);
};
canvas.onpointermove = e => {
  if (!camera || wheel || (press && press.pointer !== e.pointerId)) return;
  const x = e.offsetX,
    y = e.offsetY;
  if (!press) {
    if (!drawing) return;
    const f = hit(x, y),
      k = camera.scale;
    const lanes = f ? 0 : lanesAt(drawing, (x - camera.x) / k, (y - camera.y) / k, max(4 / k, half));
    inspect(f, lanes);
    return;
  }
  const dx = x - press.startX,
    dy = y - press.startY;
  if (!press.moving) {
    if (press.file ? hypot(dx, dy) < 4 : !dx && !dy) return;
    if (press.file) invalidate();
    press.moving = true;
    fit = false;
    canvas.style.cursor = 'grabbing';
  }
  if (press.file) {
    press.file.x = press.x + dx / camera.scale;
    press.file.y = press.y + dy / camera.scale;
    moved.add(press.file);
  } else {
    camera.x = press.x + dx;
    camera.y = press.y + dy;
  }
  request();
};
canvas.onpointerleave = () => {
  if (!press) inspect();
};
canvas.onlostpointercapture =
  canvas.onpointercancel =
  canvas.onpointerup =
    e => {
      if (!press || press.pointer !== e.pointerId) return;
      if (e.type === 'pointerup' && press.moving) canvas.onpointermove(e);
      const { file, x, y, moving, pending } = press;
      press = null;
      inspect();
      if (!moving && e.type === 'pointerup') return selectFile(file?.id ?? -1);
      if (!file) return request();
      file.x = Math.round(file.x / 12.5) * 12.5;
      file.y = Math.round(file.y / 12.5) * 12.5;
      const overlap = files.some(f => f !== file && hypot(f.x - file.x, f.y - file.y) < f.r + file.r + 9);
      if (overlap || e.type !== 'pointerup') Object.assign(file, { x, y });
      if (file.x !== x || file.y !== y) send('move', { id: file.id, x: file.x, y: file.y });
      else if (pending) return receive(pending);
      if (file.x === file.initialX && file.y === file.initialY) moved.delete(file);
      invalidate();
    };

el('locate').onclick = () => send('locate');
el('refresh').onclick = () => send('refresh');
function openSelected() {
  if (selected) openFile(selected.id);
}
openButton.onclick = openSelected;
el('reset').onclick = () => send('reset');
el('git').onclick = () => send('git');
el('percent').onclick = el('fit').onclick = fitMap;
document.addEventListener('keydown', e => {
  if (e.isComposing) return;
  const key = e.key;
  if (e.altKey && ['ArrowLeft', 'ArrowRight'].includes(key)) {
    send('navigate', { step: key === 'ArrowLeft' ? -1 : 1 });
  } else if ((e.ctrlKey || e.metaKey) && key.toLowerCase() === 'f') {
    query.focus();
    query.select();
  } else if (e.target === query || e.ctrlKey || e.metaKey || e.altKey) return;
  else if (key === 'Escape' && query.value) {
    clearSearch();
    updateFilter();
    canvas.focus();
  } else if (key === 'Enter' && e.target.tagName === 'BUTTON') return;
  else if (key === 'Escape') send('leave');
  else if (key === 'Enter' || key === 'F12') openSelected();
  else if (!camera) return;
  else if (key === '0' || key === 'Home') fitMap();
  else if (['+', '=', '-'].includes(key)) {
    stopZoom();
    zoom(clamp(camera.scale * (key === '-' ? 1 / 1.16 : 1.16), 0.005, 64));
  } else if (key.startsWith('Arrow')) {
    stopZoom();
    fit = false;
    camera.x += 60 * ((key === 'ArrowLeft') - (key === 'ArrowRight'));
    camera.y += 60 * ((key === 'ArrowUp') - (key === 'ArrowDown'));
    request();
  } else return;
  e.preventDefault();
  e.stopPropagation();
});

let currentState;

function updateFilter() {
  if (!currentState) return;
  const state = { ...currentState, query: query.value };
  painter.postMessage(state);
  display(state);
}

function display(state) {
  const previous = selected,
    searching = filtering;
  applyState(state);
  if (previous !== selected || searching !== filtering) stopZoom();
  message = state.message;
  el('title').textContent = selected?.name || '';
  el('title').title = selected?.path || '';
  el('git').textContent = gitMode ? 'git' : 'main';
  if (selected) openButton.style.backgroundColor = rgb(selected.color);
  el('git').setAttribute('aria-pressed', String(gitMode));
  el('git').title = gitMode ? 'Show project colors' : 'Show Git changes';
  el('empty').hidden = !!files.length;
  el('message').textContent = message || 'No C or Python files found in this folder.';
  const keepHover = previous === selected && !state.center && hover && !hover.hidden;
  if (!press) inspect(keepHover ? hover : undefined);
  if (state.center && selected && camera) {
    stopZoom();
    fit = false;
    camera.scale = max(camera.scale, min(3, 40 / selected.r));
    camera.x = w / 2 - selected.x * camera.scale;
    camera.y = h / 2 - selected.y * camera.scale;
    request();
  } else if (previous !== selected && selected && !filtering && !fit && camera) {
    const x = selected.x * camera.scale + camera.x,
      y = selected.y * camera.scale + camera.y;
    const r = max(6, (selected.r + 2) * camera.scale);
    if (x + r <= 0 || y + r <= 0 || x - r >= w || y - r >= h) {
      camera.x += w / 2 - x;
      camera.y += h / 2 - y;
    }
  }
  const key = JSON.stringify([state.focus, state.query, gitMode, gitMode && state.changes]);
  if (signature !== key) invalidate();
  signature = key;
}

// A structural edit can move every group. Keep the surviving file nearest
// the center at the same screen position when rebuilding a zoomed map.
function anchor(data) {
  const index = new Map(data.rows.map((row, i) => [row[0], i]));
  let best = Infinity,
    dx = 0,
    dy = 0;
  for (const f of files) {
    const id = index.get(f.path);
    if (f.hidden || id == null || (!gitMode && data.rows[id][5])) continue;
    const d = hypot(camera.x + f.x * camera.scale - w / 2, camera.y + f.y * camera.scale - h / 2);
    if (d >= best) continue;
    best = d;
    dx = f.x - data.scene.pads[id][0];
    dy = f.y - data.scene.pads[id][1];
  }
  if (!Number.isFinite(best)) fit = true;
  camera.x += dx * camera.scale;
  camera.y += dy * camera.scale;
}

function receive(data) {
  if (data.type === 'clear') {
    files = [];
    order = [];
    currentState = selected = null;
    clearSearch();
    layout++;
    moved.clear();
    stopZoom();
    drawing = camera = press = null;
    fit = true;
    invalidate();
  }
  if (data.type === 'routes' && press?.moving && press.file && !data.fit) {
    press.pending = data;
    return;
  }
  const hasState = ['graph', 'metadata', 'state'].includes(data.type);
  if (hasState) {
    if (data.clearSearch || data.center) {
      clearSearch();
      canvas.focus();
    }
    const { focus, gitMode, changes, message } = data;
    currentState = { type: 'state', focus, gitMode, changes, message };
    data.query = query.value;
  }
  if (data.scene) layout++;
  painter.postMessage({ ...data, layout });
  if (data.type === 'metadata') {
    if (data.rows.some((row, i) => files[i].deleted !== row[5])) invalidate();
    index(data);
  }
  if (data.type === 'graph' || data.type === 'routes') {
    if (data.type === 'graph') {
      hover = undefined;
      if (!fit && camera) anchor(data);
      index(data);
      const path = selected?.path;
      selected = files.find(f => f.path === path);
    }
    moved.clear();
    press = null;
    drawing = null;
    placeFiles(data.scene);
    if ((data.type === 'graph' && fit) || data.fit) fitMap();
    invalidate();
  }
  if (hasState) {
    display(data);
    if (query.value) findFiles();
  }
}

new ResizeObserver(resize).observe(canvas, { box: 'device-pixel-content-box' });
start(document.currentScript.src).catch(fail);
