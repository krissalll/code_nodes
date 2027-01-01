'use strict';

const query = el('query'),
  list = el('list');
let limit = 60,
  first;
let state = { query: '', focus: -1, changes: {}, gitMode: false };

function element(tag, parent, text, css) {
  const item = document.createElement(tag);
  if (text != null) item.textContent = text;
  if (css) item.className = css;
  parent.append(item);
  return item;
}

function row(root, file, site, line, pair) {
  first ??= file;
  const container = element('div', root, null, 'row');
  const button = element('button', container, null, 'item');
  const dot = element('span', button, file.entry ? '◎' : '●', file.entry ? 'marker entry' : 'marker');
  dot.style.color = rgb(file.color);
  const name = element('div', button, file.name, 'name');
  if (file.duplicate || (file.entry && file.path !== file.name)) element('small', name, file.path);
  const role = pair ? (site === file ? 'Implements  ·  ' : 'Header  ·  ') : '';
  const metric = element('span', button, file.lines, 'metric');
  if (role) {
    const hint = document.createElement('span');
    hint.className = 'role';
    hint.textContent = role;
    metric.prepend(hint);
  }
  button.title = `${role}${file.path}\n${file.lines} lines  ·  ${count(file.imports)} dependencies  ·  ${count(file.users)} dependents`;
  button.onclick = () => selectFile(file.id);
  if (site) {
    const jump = element('button', container, '\ueb14', 'icon');
    jump.title = `Open ${site.path} at line ${line}`;
    jump.setAttribute('aria-label', jump.title);
    jump.onclick = () => openFile(site.id, site === file ? selected.id : file.id);
  }
}

function populate(reset = true) {
  first = undefined;
  if (reset) {
    limit = 60;
    list.scrollTop = 0;
  }
  const root = document.createDocumentFragment();
  const heading = (name, n) => element('span', element('h2', root, name), n);
  let more = false;
  const items = order.map(id => files[id]).filter(f => !f.hidden);
  const links = items.reduce((n, f) => n + count(f.imports), 0);
  const number = (n, label) => n + ' ' + label + (n === 1 ? '' : 's');
  el('summary').textContent = number(items.length, 'file') + '  ·  ' + number(links, 'link');
  if (filtering) {
    const matches = items.filter(f => f.match);
    heading('Matches', matches.length);
    for (const f of matches.slice(0, limit)) row(root, f);
    more = matches.length > limit;
  } else if (selected) {
    row(root, selected);
    for (const [title, links] of [
      ['Depends on', selected.imports],
      ['Used by', selected.users]
    ]) {
      const shown = links.filter(visible);
      heading(title, shown.length);
      for (const [id, line, pair] of shown.slice(0, limit)) {
        const site = links === selected.imports ? selected : files[id];
        row(root, files[id], site, line, pair);
      }
      more ||= shown.length > limit;
    }
  } else {
    const entries = items.filter(f => f.entry).length;
    if (entries) heading('Entry points', entries);
    items.slice(0, limit).forEach((file, i) => {
      if (i === entries) heading('Files', items.length - entries);
      row(root, file);
    });
    more = items.length > limit;
  }
  if (more) {
    const button = element('button', root, 'Show more files', 'more');
    button.onclick = () => {
      limit += 60;
      populate(false);
    };
  }
  list.replaceChildren(root);
}

query.oninput = () => {
  state.query = query.value;
  applyState(state);
  populate();
  send('query', { value: query.value });
};
query.onkeydown = event => {
  if (event.key === 'Enter' && first) selectFile(first.id);
  if (event.key === 'Escape') {
    event.preventDefault();
    query.value = '';
    query.oninput();
    send('select', { id: state.focus });
  }
};
window.onmessage = ({ data }) => {
  if (data.type === 'graph' || data.type === 'metadata') index(data);
  if (data.type === 'clear') {
    files = [];
    order = [];
    populate();
  }
  if (data.type === 'search') {
    query.focus();
    query.select();
  }
  if (!['graph', 'metadata', 'state'].includes(data.type)) return;
  const changed = state.focus !== data.focus || state.query !== data.query || state.gitMode !== data.gitMode;
  state = data;
  el('status').textContent = data.message;
  query.value = data.query;
  applyState(state);
  populate(changed);
};
send('ready');
