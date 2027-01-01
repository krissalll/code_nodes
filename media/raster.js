'use strict';

// This worker owns the paths, label placement and all full-map painting.
// Only the geometry needed to hit-test and drag a file goes back to the view.
let drawing;
const surface = new OffscreenCanvas(1, 1);
const ctx = surface.getContext('2d', { alpha: false });

function interactions(layout) {
  const edge = ({ a, b, lanes }) => [a.id, b.id, lanes];
  postMessage({
    type: 'layout',
    layout,
    traces: drawing.traces.map(edge),
    contacts: drawing.contacts.map(edge),
    labels: drawing.labels.filter(l => !l.folder).map(l => ({ ...l, members: [l.members[0].id] })),
    metrics: files.map(({ inside, font, label }) => ({ inside, font, label }))
  });
}

function render({ view, positions, held }) {
  const moved = new Set();
  for (const [id, x, y] of positions) {
    Object.assign(files[id], { x, y });
    moved.add(files[id]);
  }
  const { width, height, density, scale, x, y } = view;
  if (surface.width !== width) surface.width = width;
  if (surface.height !== height) surface.height = height;
  ctx.resetTransform();
  ctx.fillStyle = background;
  ctx.fillRect(0, 0, width, height);
  ctx.setTransform(scale * density, 0, 0, scale * density, x * density, y * density);
  paint(ctx, drawing, moved, files[held]);
  for (const f of moved) {
    f.x = f.initialX;
    f.y = f.initialY;
  }
  const image = surface.transferToImageBitmap();
  postMessage({ type: 'image', view, image }, [image]);
}

onmessage = ({ data }) => {
  const { type } = data;
  if (type === 'font') {
    const font = new FontFace('Goeist', data.bytes, { weight: '700' });
    font
      .load()
      .then(() => {
        self.fonts.add(font);
        postMessage({ type: 'ready' });
      })
      .catch(error => postMessage({ type: 'error', message: error.message }));
    return;
  }
  if (type === 'clear') {
    files = [];
    drawing = null;
    return;
  }
  if (type === 'frame') return render(data);
  if (type === 'graph' || type === 'metadata') index(data);
  if (type !== 'routes') applyState(data);
  if (data.scene) {
    drawing = buildDrawing(data.scene);
    interactions(data.layout);
  }
};
