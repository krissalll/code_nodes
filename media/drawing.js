'use strict';

const background = '#333333',
  pitch = 1.5,
  width = 0.624 * pitch,
  half = width / 2;
const clearance = 0.99 * pitch - half;
const clamp = (x, lo, hi) => Math.min(hi, Math.max(lo, x));
const { PI, sin, cos, hypot, atan2, abs, min, max, sqrt } = Math;
const wrap = a => a - 2 * PI * Math.round(a / (2 * PI));
const gray = gitColors[''];
const muted = f => (filtering ? !f.match : !!selected && f.depth === Infinity);

// Keep every project hue and Git color at the same brightness for a given hop count.
function depthInk(ink, depth) {
  const target = 0.93 - (0.42 * depth) / max(3, deepest);
  const light = 0.2126 * ink[0] + 0.7152 * ink[1] + 0.0722 * ink[2];
  const base = light < target ? 1 : 0;
  return ink.map(c => base + ((target - base) / (light - base)) * (c - base));
}

function bubble(f) {
  if (selected && !filtering) return f.depth === Infinity ? fade(gray, 0.2) : depthInk(f.ink, f.depth);
  return muted(f) ? fade(f.color, 0.2) : f.color;
}

const wire = (ink, height) => shade(ink, 0.66 + (0.5 * height) / (height + 1.6));
const active = t =>
  filtering ? t.a.match || t.b.match : !!selected && t.a.depth !== Infinity && t.b.depth !== Infinity;
const hidden = t => t.a.hidden || t.b.hidden;
const circle = (ctx, f, r) => {
  ctx.beginPath();
  ctx.arc(f.x, f.y, r, 0, PI * 2);
};

function blend(ctx, a, b, x, y, tx, ty) {
  const gradient = ctx.createLinearGradient(x, y, tx, ty);
  gradient.addColorStop(0, rgb(a));
  gradient.addColorStop(1, rgb(b));
  return gradient;
}

// Lanes arrive from the consumer end. Keep the circular arcs intact down to
// the rim, including the U-turns where a wide bundle exits a small pad.
function outlet(f, lane, start) {
  const dx = start ? lane.dx : -lane.dx,
    dy = start ? lane.dy : -lane.dy;
  const offset = dx * (lane.y - f.y) - dy * (lane.x - f.x);
  const t = abs(offset),
    r = f.r;
  if (t <= 0.6 * r) return;
  const side = Math.sign(offset),
    rear = t > r + 4;
  const x = (rear ? -0.1 : 0.8) * r,
    y = (rear ? 0.86 : 0.6) * r;
  const angle = atan2(dy, dx) + (start ? PI : PI / 2) * side;
  return [
    f.x + dx * x - side * dy * y,
    f.y + dy * x + side * dx * y,
    t - y,
    angle,
    ((start ? -1 : 1) * side * PI) / 2
  ];
}

function pointAt(arc, t) {
  const [x, y, r, a, d] = arc;
  return [x + r * cos(a + d * t), y + r * sin(a + d * t)];
}

// Trim one end to the shoulder. A bend can begin inside the bubble.
function trim(path, f, gap, reverse) {
  const reach = min(4, 0.5 * f.r, 0.45 * gap);
  if (reach < 0.25 || path.length < 2) return;
  const target = f.r + reach;
  const outside = ([x, y]) => hypot(x - f.x, y - f.y) >= target;
  for (let n = 1; n < path.length; n++) {
    const i = reverse ? path.length - n : n;
    const prev = path[i - 1],
      step = path[i];
    const p = prev.length === 2 ? prev : pointAt(prev, 1);
    const q = step.length === 2 ? step : pointAt(step, 1);
    if (outside(p) !== reverse || outside(q) === reverse) continue;
    const arc = step.length === 5;
    const at = arc ? t => pointAt(step, t) : t => [p[0] + (q[0] - p[0]) * t, p[1] + (q[1] - p[1]) * t];
    let lo = 0,
      hi = 1;
    for (let k = 0; k < 23; ++k) {
      const t = (lo + hi) / 2;
      if (outside(at(t)) === reverse) lo = t;
      else hi = t;
    }
    const t = (lo + hi) / 2;
    const [x, y] = at(t),
      [u, v] = at(t + (reverse ? -0.001 : 0.001));
    const length = hypot(u - x, v - y);
    if (!length) return;
    const dx = (u - x) / length,
      dy = (v - y) / length;
    if (reverse) {
      path.splice(i);
      if (arc) path.push([...step.slice(0, 4), step[4] * t]);
      else path.push([x, y]);
    } else {
      path.splice(0, i, [x, y]);
      if (arc) path[1] = [...step.slice(0, 3), step[3] + step[4] * t, step[4] * (1 - t)];
    }
    const radial = atan2(y - f.y, x - f.x),
      limit = (0.55 * reach) / f.r;
    const angle = atan2(y - f.y - dy * reach, x - f.x - dx * reach);
    const tip = {
      f,
      x,
      y,
      dx,
      dy,
      reach,
      angle: radial + clamp(wrap(angle - radial), -limit, limit),
      before: 0.72 * reach,
      after: 0.72 * reach
    };
    f.tips.push(tip);
    return tip;
  }
}

function buildTrace([from, to, start, end, steps]) {
  const a = files[from],
    b = files[to];
  const trace = { a, b, lanes: [], parts: [] };
  let path = [],
    height = steps[0]?.[7] || 0;
  function finish(h, ramp) {
    trace.parts.push({ path, height: h, trace, ramp, tips: [] });
    path = [];
  }
  for (let i = 0; i < steps.length; ++i) {
    const s = steps[i];
    if (s.length === 5) {
      path.push(pointAt(s, 0), s);
      continue;
    }
    const [x, y, tx, ty, trimA, trimB, lanes, elevation] = s;
    const distance = hypot(tx - x, ty - y);
    if (distance < 0.000001) continue;
    const dx = (tx - x) / distance,
      dy = (ty - y) / distance;
    const lane = {
      x,
      y,
      tx,
      ty,
      dx,
      dy,
      distance,
      trimA,
      trimB,
      lanes: max(1, lanes),
      first: i === 0,
      last: i === steps.length - 1,
      height
    };
    trace.lanes.push(lane);
    const out = lane.first && start && outlet(b, lane, true);
    if (out) path.push(pointAt(out, 0), out);
    path.push([x, y]);
    if (elevation && elevation !== height) {
      const length = distance + trimA + trimB;
      const mid = length / 2 - trimA,
        reach = min(0.5 * (length / 2 - max(trimA, trimB)), 3 * pitch);
      const at = d => [x + d * dx, y + d * dy];
      const p = at(mid - reach + half),
        q = at(mid + reach - half);
      path.push(p);
      finish(height);
      path.push(at(mid - reach), at(mid + reach));
      finish(min(height, elevation), { from: height, to: elevation, p, q });
      height = elevation;
      path.push(q);
    }
    const incoming = lane.last && end && outlet(a, lane, false);
    if (incoming) path.push(pointAt(incoming, 0), incoming, [a.x, a.y]);
    else path.push([tx, ty]);
  }
  finish(height);
  const first = trace.parts[0],
    last = trace.parts.at(-1);
  const gap = hypot(a.x - b.x, a.y - b.y) - a.r - b.r;
  const left = trim(first.path, b, gap, false),
    right = trim(last.path, a, gap, true);
  if (left) first.tips.push(left);
  if (right) last.tips.push(right);
  for (const part of trace.parts) {
    const line = new Path2D();
    for (const s of part.path) {
      if (s.length === 2) line.lineTo(...s);
      else line.arc(s[0], s[1], s[2], s[3], s[3] + s[4], s[4] < 0);
    }
    part.path = line;
  }
  return trace;
}

function joint(a, b) {
  const tip = { joint: true, angle: atan2(b.y - a.y, b.x - a.x), before: PI / 2, after: PI / 2 };
  a.tips.push(tip);
  return tip;
}

function spaceTips(f) {
  f.tips.sort((a, b) => a.angle - b.angle);
  f.tips.forEach((a, i, tips) => {
    const b = tips[(i + 1) % tips.length];
    const angle = b.angle - a.angle + (b === tips[0] ? 2 * PI : 0);
    if (a.joint && b.joint) {
      a.after = b.before = min(PI / 2, angle / 2);
    } else if (a.joint || b.joint) {
      const room = max(half, 0.33 * f.r * angle);
      if (a.joint) {
        b.before = min(b.before, room);
        a.after = min(a.after, max(0, angle - b.before / f.r));
      } else {
        a.after = min(a.after, room);
        b.before = min(b.before, max(0, angle - a.after / f.r));
      }
    } else {
      const room = max(half, 0.5 * f.r * angle);
      a.after = min(a.after, room);
      b.before = min(b.before, room);
    }
  });
}

function shoulder(ctx, tip, ink) {
  const { f, x, y, dx, dy, reach, angle } = tip;
  ctx.beginPath();
  for (const side of [-1, 1]) {
    const w = side < 0 ? tip.before : tip.after;
    const u = cos(angle + (side * w) / f.r),
      v = sin(angle + (side * w) / f.r);
    const bx = f.x + f.r * u,
      by = f.y + f.r * v,
      tx = x - side * half * dy,
      ty = y + side * half * dx;
    const root = side * w * 0.59,
      end = reach * 0.64;
    const ax = bx + root * v,
      ay = by - root * u,
      cx = tx - end * dx,
      cy = ty - end * dy;
    if (side < 0) {
      ctx.moveTo(bx, by);
      ctx.bezierCurveTo(ax, ay, cx, cy, tx, ty);
      ctx.lineTo(x + half * dx, y + half * dy);
    } else {
      ctx.lineTo(tx, ty);
      ctx.bezierCurveTo(cx, cy, ax, ay, bx, by);
    }
  }
  ctx.lineTo(f.x + (f.r - 1) * cos(angle), f.y + (f.r - 1) * sin(angle));
  const k = f.r / (f.r + reach);
  ctx.fillStyle = blend(ctx, bubble(f), ink, f.x + (x - f.x) * k, f.y + (y - f.y) * k, x, y);
  ctx.fill();
}

function waist(ctx, origin, r, mid, neck, side, room) {
  const reach = abs(mid - origin),
    radius = (reach * reach + neck * neck - r * r) / (2 * (r - neck));
  let angle = atan2(neck + radius, reach);
  const h = (4 / 3) * radius * Math.tan(0.25 * (PI / 2 - angle));
  angle = min(angle, room);
  const dx = Math.sign(mid - origin),
    x = origin + dx * r * cos(angle),
    y = side * r * sin(angle);
  const root = min(h, max(0.1, (abs(y) - neck) / cos(angle)));
  const ax = x + dx * root * sin(angle),
    ay = y - side * root * cos(angle);
  const bx = mid - dx * min(h, 0.65 * abs(mid - x));
  if (dx * side < 0) {
    ctx.lineTo(x, y);
    ctx.bezierCurveTo(ax, ay, bx, side * neck, mid, side * neck);
  } else ctx.bezierCurveTo(bx, side * neck, ax, ay, x, y);
}

function contact(ctx, { a, b, pair, left, right }) {
  const length = hypot(b.x - a.x, b.y - a.y),
    gap = length - a.r - b.r;
  if (gap <= 0) return;
  const mid = a.r + gap / 2,
    neck = pair ? min(2.4, 0.16 * min(a.r, b.r)) : half;
  ctx.save();
  ctx.translate(a.x, a.y);
  ctx.rotate(atan2(b.y - a.y, b.x - a.x));
  ctx.beginPath();
  waist(ctx, 0, a.r, mid, neck, -1, left.before);
  waist(ctx, length, b.r, mid, neck, -1, right.after);
  waist(ctx, length, b.r, mid, neck, 1, right.before);
  waist(ctx, 0, a.r, mid, neck, 1, left.after);
  ctx.closePath();
  ctx.fillStyle = blend(ctx, bubble(a), bubble(b), a.r, 0, a.r + gap, 0);
  ctx.fill();
  ctx.restore();
}

function arrowHead(t, focused, heads) {
  if (!focused && !filtering && (t.a.busy || t.b.busy)) return;
  let best = 0,
    head;
  for (const l of t.lanes) {
    const inset = focused ? 2 : 5.5;
    const first = (l.first ? t.b.r + inset : 0) - (focused ? min(3, l.trimA) : 0);
    const last = (l.last ? t.a.r + inset : 0) - (focused ? min(3, l.trimB) : 0);
    const target = focused ? 7 : l.lanes > 1 ? 1.15 * pitch : 4;
    const space = l.distance - first - last,
      size = min(target, space - 0.8);
    const score = size / sqrt(l.lanes);
    if (score <= best || size < min(target, 3)) continue;
    const room = space - size;
    for (let pos = min(2, room / 2); pos <= room; pos += 9) {
      const center = first + pos + 0.6 * size,
        x = l.x + l.dx * center,
        y = l.y + l.dy * center;
      const option = { x, y, dx: -l.dx * size, dy: -l.dy * size, ink: wire(t.ink, l.height) };
      const near = f => hypot(x - f.x, y - f.y) < f.r + 4.5 + 0.6 * size;
      if (near(t.a) || near(t.b) || (focused && heads.some(p => hypot(x - p.x, y - p.y) < 9))) {
        if (focused && !head) head = option;
        continue;
      }
      head = option;
      best = score;
      break;
    }
    if (best && (!focused || best >= target)) break;
  }
  if (head) heads.push(head);
}

function arrow(ctx, { x, y, dx, dy, ink }, focused) {
  const bx = x - 0.4 * dx,
    by = y - 0.4 * dy;
  ctx.beginPath();
  ctx.moveTo(bx + dx, by + dy);
  ctx.lineTo(bx + dy * 0.42, by - dx * 0.42);
  ctx.lineTo(bx - dy * 0.42, by + dx * 0.42);
  ctx.closePath();
  if (focused) {
    ctx.lineWidth = 1.4;
    ctx.strokeStyle = background;
    ctx.stroke();
  }
  ctx.fillStyle = rgb(ink);
  ctx.fill();
}

function bridge(ctx, part) {
  const { path, trace, height, ramp } = part;
  const ink = wire(trace.ink, height);
  ctx.lineWidth = 2 * clearance;
  ctx.lineCap = 'butt';
  ctx.strokeStyle = background;
  ctx.stroke(path);
  ctx.lineCap = 'round';
  ctx.lineWidth = width;
  ctx.strokeStyle = ramp
    ? blend(ctx, wire(trace.ink, ramp.from), wire(trace.ink, ramp.to), ...ramp.p, ...ramp.q)
    : rgb(ink);
  ctx.stroke(path);
  for (const tip of part.tips) shoulder(ctx, tip, ink);
}

function shadow(ctx, [a, b, c, d, x, y]) {
  ctx.save();
  ctx.transform(a, b, c, d, x, y);
  const shade = ctx.createRadialGradient(0, 0, 0.28, 0, 0, 1);
  shade.addColorStop(0, '#33333340');
  shade.addColorStop(0.5, '#33333320');
  shade.addColorStop(1, '#33333300');
  ctx.fillStyle = shade;
  ctx.fillRect(-1, -1, 2, 2);
  ctx.restore();
}

function previewLine(ctx, { a, b, ink }) {
  const dx = a.x - b.x,
    dy = a.y - b.y,
    bevel = min(abs(dx), abs(dy));
  ctx.beginPath();
  ctx.moveTo(b.x, b.y);
  ctx.lineTo(b.x + Math.sign(dx) * bevel, b.y + Math.sign(dy) * bevel);
  ctx.lineTo(a.x, a.y);
  ctx.strokeStyle = rgb(ink || a.ink);
  ctx.lineWidth = width;
  ctx.stroke();
}

function traceInk(t) {
  let ink = gitMode && (!t.a.change || t.b.deleted) ? t.b.ink : t.a.ink;
  if (selected && !filtering) return active(t) ? depthInk(ink, max(t.a.depth, t.b.depth)) : fade(gray, 0.1);
  if (gitMode && !t.a.change && !t.b.change) ink = fade(ink, 0.45);
  return (selected || filtering) && !active(t) ? fade(ink, 0.1) : ink;
}

function paintWires(ctx, drawing, moved, held) {
  const heads = [],
    directHeads = [],
    focus = !!selected && !filtering,
    highlight = focus || filtering;
  const preview = [];
  for (const t of drawing.traces) {
    t.skip = hidden(t) || moved.has(t.a) || moved.has(t.b);
    t.front = active(t);
    t.ink = traceInk(t);
    if (hidden(t)) continue;
    if (held && (t.a === held || t.b === held)) continue;
    if (t.skip) preview.push(t);
    else if (!highlight || t.front) {
      const direct = focus && (t.a === selected || t.b === selected);
      arrowHead(t, direct, direct ? directHeads : heads);
    }
  }
  ctx.lineJoin = 'round';
  let i = 0;
  for (let pass = 0; pass <= Number(highlight); ++pass) {
    for (const part of drawing.parts) {
      if (part.trace.skip || part.trace.front !== !!pass) continue;
      while (!pass && i < drawing.shadows.length && drawing.shadows[i][6] <= part.height) {
        shadow(ctx, drawing.shadows[i++]);
      }
      bridge(ctx, part);
    }
  }
  for (const t of drawing.contacts) {
    if (hidden(t)) continue;
    if (held && (t.a === held || t.b === held)) continue;
    const gap = hypot(t.a.x - t.b.x, t.a.y - t.b.y) - t.a.r - t.b.r;
    if (gap > (t.pair ? 37.5 : 9)) {
      t.ink = traceInk(t);
      preview.push(t);
    } else contact(ctx, t);
  }
  for (const t of preview) previewLine(ctx, t);
  for (const h of heads) arrow(ctx, h, false);
  for (const h of directHeads) arrow(ctx, h, true);
}

function bounds() {
  let x0 = Infinity,
    y0 = Infinity,
    x1 = -Infinity,
    y1 = -Infinity;
  for (const f of files) {
    x0 = min(x0, f.x - f.radius);
    y0 = min(y0, f.y - f.radius);
    x1 = max(x1, f.x + f.radius);
    y1 = max(y1, f.y + f.radius);
  }
  return { x0, y0, x1, y1 };
}

// A bounded occupancy mask makes placement independent of the current zoom.
// Wires cost a fraction of their coverage, pads and prior labels block a slot.
function labelMask(drawing) {
  const box = bounds();
  const x = box.x0 - 280,
    y = box.y0 - 280,
    w = box.x1 - x + 280,
    h = box.y1 - y + 280;
  const scale = min(1, sqrt(12000000 / (w * h)), 30000 / max(w, h));
  const cols = Math.ceil(w * scale),
    rows = Math.ceil(h * scale);
  const mask = new OffscreenCanvas(cols, rows);
  const c = mask.getContext('2d', { willReadFrequently: true });
  c.scale(scale, scale);
  c.translate(-x, -y);
  c.lineWidth = 2;
  c.strokeStyle = '#404040';
  for (const part of drawing.parts) c.stroke(part.path);
  c.strokeStyle = c.fillStyle = '#fff';
  c.lineWidth = 6;
  c.beginPath();
  for (const { a, b } of drawing.contacts) {
    c.moveTo(a.x, a.y);
    c.lineTo(b.x, b.y);
  }
  c.stroke();
  for (const f of files) {
    circle(c, f, f.r + (f.entry ? 2 : 0.5));
    c.fill();
  }
  const pixels = c.getImageData(0, 0, cols, rows).data;
  return (left, top, width, height, reserve = false) => {
    const x0 = Math.floor((left - x) * scale),
      x1 = Math.ceil((left + width - x) * scale);
    const y0 = Math.floor((top - y) * scale),
      y1 = Math.ceil((top + height - y) * scale);
    if (x0 < 0 || y0 < 0 || x1 > cols || y1 > rows) return 1;
    let ink = 0;
    for (let j = y0; j < y1; j++) {
      for (let i = (j * cols + x0) * 4; i < (j * cols + x1) * 4; i += 4) {
        if (reserve) pixels[i] = 255;
        else if (pixels[i] > 64) return 1;
        else ink += (pixels[i] * pixels[i + 3]) / 255;
      }
    }
    return ink / (64 * (x1 - x0) * (y1 - y0));
  };
}

const slots = [
  [0, 1, 0],
  [0, -1, 0],
  [1, 0, 0],
  [-1, 0, 0],
  [0, 1, 0.32],
  [0, -1, 0.32],
  [0, 1, -0.32],
  [0, -1, -0.32],
  [1, 1, 0],
  [-1, 1, 0],
  [1, -1, 0],
  [-1, -1, 0]
];

function placeLabels(drawing) {
  if (!files.length) return;
  const coverage = labelMask(drawing);
  const measure = new OffscreenCanvas(1, 1).getContext('2d');
  function place(text, members, folder) {
    const file = members[0],
      units = (folder ? 1 : 3.2) / 1.1;
    const size = folder ? 20 : 16,
      limit = folder ? 384 : 248;
    measure.font = 'bold ' + size + 'px Goeist, monospace';
    const ink = measure.measureText(text);
    const w = (min(limit, ink.width) + 8) / units,
      h = (size * 1.35 + 4) / units;
    const inside = !folder && ink.width <= limit && 0.85 * hypot(w, h) <= 2 * file.r;
    const label = { text, members, folder, w, h, font: size / units };
    if (!folder) {
      const diagonal = hypot(
        ink.actualBoundingBoxLeft + ink.actualBoundingBoxRight,
        ink.actualBoundingBoxAscent + ink.actualBoundingBoxDescent
      );
      file.font = (size * 1.8 * file.r) / max(1, diagonal);
      file.inside = inside;
      file.label = false;
      if (inside) return;
    }
    let score = folder || file.entry ? 0.8 : 0.48,
      best;
    const cx = members.reduce((n, f) => n + f.x, 0) / members.length;
    const cy = members.reduce((n, f) => n + f.y, 0) / members.length;
    for (const f of members) {
      const distance = hypot(f.x - cx, f.y - cy),
        bias = (0.32 * distance) / (distance + 100);
      if (bias >= score) continue;
      for (let k = 0; k < (folder ? 4 : slots.length); ++k) {
        const [dx, dy, shift] = slots[k];
        const gap = (f.r + (folder ? 12 : 2.5)) / (dx && dy ? Math.SQRT2 : 1);
        const x = f.x + dx * (gap + w / 2) + (shift - 0.5) * w,
          y = f.y + dy * (gap + h / 2) - h / 2;
        const margin = folder ? 6 : 0;
        const ink = coverage(x - margin, y - margin, w + 2 * margin, h + 2 * margin);
        const cost = ink + k * 0.006 + bias;
        if (cost >= score) continue;
        score = cost;
        best = { x, y, ink };
        if (!ink) break;
      }
    }
    if (!best) return;
    coverage(best.x, best.y, w, h, true);
    if (!folder) file.label = true;
    drawing.labels.push({ ...label, ...best });
  }
  drawing.labels = [];
  for (const [name, first, n] of drawing.folders) place(name, files.slice(first, first + n), true);
  for (const i of order) place(files[i].name, [files[i]], false);
}

function placeFiles(scene) {
  files.forEach((f, i) => {
    const [x, y, radius, busy] = scene.pads[i];
    Object.assign(f, { x, y, radius, busy, r: radius * 0.84, initialX: x, initialY: y, tips: [] });
  });
}

function buildDrawing(scene) {
  placeFiles(scene);
  const traces = scene.traces.map(buildTrace);
  const contacts = scene.contacts.map(([from, to, pair]) => {
    const a = files[from],
      b = files[to];
    return { a, b, pair, left: joint(a, b), right: joint(b, a) };
  });
  for (const f of files) spaceTips(f);
  const parts = traces.flatMap(t => t.parts);
  parts.sort((p, q) => p.height - q.height || !!p.ramp - !!q.ramp);
  const drawing = { traces, contacts, parts, shadows: scene.shadows, folders: scene.folders, labels: [] };
  placeLabels(drawing);
  return drawing;
}

function paintNode(ctx, f, focus) {
  if (f.hidden) return;
  circle(ctx, f, f.r);
  ctx.fillStyle = rgb(bubble(f));
  ctx.fill();
  const active = filtering ? f.match : f === focus;
  if (active || f.entry) {
    ctx.strokeStyle = active ? '#e6e6e6' : ctx.fillStyle;
    ctx.lineWidth = active ? 0.9 : 0.65;
    circle(ctx, f, f.r + 1.65);
    ctx.stroke();
  }
  if (f.inside || (f === focus && !f.label)) {
    ctx.fillStyle = background;
    ctx.font = 'bold ' + f.font + 'px Goeist, monospace';
    ctx.fillText(f.name, f.x, f.y, 1.8 * f.r);
  }
}

function paint(ctx, drawing, moved, held) {
  paintWires(ctx, drawing, moved, held);
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  const focus = filtering ? null : selected;
  for (let i = order.length - 1; i >= 0; i--) {
    const f = files[order[i]];
    if (f !== focus && f !== held) paintNode(ctx, f, focus);
  }
  if (focus && focus !== held) paintNode(ctx, focus, focus);
  captions(ctx, drawing, focus, held, false);
}

function captions(ctx, drawing, focus, held, dragging) {
  for (const label of drawing.labels) {
    const { folder, members, w, h, font, ink } = label;
    const f = members.find(f => !f.hidden);
    if (!f || (!folder && f === held) !== dragging) continue;
    const x = label.x + (folder ? 0 : f.x - f.initialX);
    const y = label.y + (folder ? 0 : f.y - f.initialY);
    const dim = folder ? filtering || (focus && !members.includes(focus)) : muted(f);
    if (ink && !dim) {
      ctx.fillStyle = '#333333b2';
      ctx.beginPath();
      ctx.roundRect(x, y, w, h, min(7.5, font * 0.47));
      ctx.fill();
    }
    let color = f.ink;
    if (folder && gitMode) color = gitColors[''];
    if (!folder && focus) color = bubble(f);
    else if (!folder && !gitMode && f.header) color = shade(color, 0.88);
    if (focus && dim) color = gray;
    ctx.fillStyle = rgb(dim ? fade(color, 0.24) : color);
    ctx.font = 'bold ' + font + 'px Goeist, monospace';
    ctx.fillText(label.text, x + w / 2, y + h / 2, w);
  }
}

// During a drag only the held bubble and its incident links change.
// Reuse the stationary background until the worker returns the new routes.
function paintDrag(ctx, drawing, held) {
  const focus = filtering ? null : selected;
  for (const group of [drawing.traces, drawing.contacts]) {
    for (const t of group) {
      if ((t.a !== held && t.b !== held) || hidden(t)) continue;
      t.ink = traceInk(t);
      previewLine(ctx, t);
    }
  }
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  paintNode(ctx, held, focus);
  captions(ctx, drawing, focus, held, true);
}

function lanesAt(drawing, x, y, room) {
  let best = room * room,
    lanes = 0;
  for (const t of drawing.traces) {
    if (hidden(t) || ((selected || filtering) && !active(t))) continue;
    for (const l of t.lanes) {
      const dx = x - l.x,
        dy = y - l.y;
      const along = clamp(dx * l.dx + dy * l.dy, -l.trimA, l.distance + l.trimB);
      const dist = (dx - along * l.dx) ** 2 + (dy - along * l.dy) ** 2;
      if (dist >= best) continue;
      best = dist;
      lanes = l.lanes;
    }
  }
  return lanes;
}
