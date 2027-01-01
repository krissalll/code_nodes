'use strict';

const query = el('query'),
  results = el('results');
let matches = [],
  choice = 0,
  filterTimer;

function findFiles() {
  const text = query.value.trim().toLowerCase();
  matches = [];
  choice = 0;
  let best = 0;
  if (!text) return showResults(false);
  for (const id of order) {
    const file = files[id];
    if (file.hidden || !file.search.includes(text)) continue;
    const name = nameOf(file.search);
    let score = name.includes(text) ? 1 : 0;
    if (name.startsWith(text)) score = 2;
    if (name === text || file.search === text) score = 3;
    if (score > best) {
      best = score;
      matches.unshift(file);
    } else matches.push(file);
  }
  showResults(true);
}

function showResults(show) {
  query.setAttribute('aria-expanded', String(show));
  query.removeAttribute('aria-activedescendant');
  results.hidden = !show;
  results.replaceChildren();
  if (!show) return;
  if (!matches.length) {
    const none = document.createElement('div');
    none.className = 'none';
    none.textContent = 'No matching files';
    results.append(none);
    return;
  }
  // Keep the selected result near the middle without building a row per file.
  const first = Math.max(0, Math.min(choice - 3, matches.length - 7));
  for (let i = first; i < matches.length && i < first + 7; i++) {
    const f = matches[i];
    const row = document.createElement('button');
    row.id = 'match-' + f.id;
    row.title = f.path;
    row.tabIndex = -1;
    row.setAttribute('role', 'option');
    row.setAttribute('aria-selected', String(i === choice));
    row.setAttribute('aria-posinset', String(i + 1));
    row.setAttribute('aria-setsize', String(matches.length));
    if (i === choice) query.setAttribute('aria-activedescendant', row.id);
    const dot = document.createElement('span');
    dot.textContent = f.entry ? '◎' : '●';
    dot.style.color = rgb(f.color);
    const label = document.createElement('strong');
    label.textContent = f.name;
    row.append(dot, label);
    if (f.path !== f.name) {
      const directory = document.createElement('small');
      directory.textContent = f.path.slice(0, f.path.lastIndexOf('/'));
      row.append(directory);
    }
    row.onmousedown = e => e.preventDefault();
    row.onclick = () => selectFile(f.id, true);
    results.append(row);
  }
  results.querySelector('[aria-selected="true"]').scrollIntoView({ block: 'nearest' });
}

function clearSearch() {
  clearTimeout(filterTimer);
  query.value = '';
  matches = [];
  showResults(false);
}

query.oninput = () => {
  findFiles();
  clearTimeout(filterTimer);
  // Results must be usable immediately, even before the next map repaint.
  filterTimer = setTimeout(updateFilter, query.value ? 100 : 0);
};

query.onkeydown = e => {
  if (e.isComposing || e.ctrlKey || e.metaKey || e.altKey) return;
  if (e.key === 'Escape') {
    clearSearch();
    updateFilter();
    canvas.focus();
  } else if (e.key === 'Enter') {
    if (matches.length) selectFile(matches[choice].id, true);
  } else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
    if (matches.length) {
      choice = (choice + matches.length + (e.key === 'ArrowDown' ? 1 : -1)) % matches.length;
      showResults(true);
    }
  } else return;
  e.preventDefault();
  e.stopPropagation();
};
