const { parentPort, workerData: root } = require('node:worker_threads');
const { execFileSync } = require('node:child_process');
const fs = require('node:fs');
const path = require('node:path');
const posix = path.posix;
const { readC, readPython, header } = require('./parse');

const patterns = ['c', 'h', 'cc', 'cpp', 'hpp', 'cxx', 'hh', 'hxx', 'cu', 'cuh', 'py'].map(ext => '*.' + ext);
const excluded =
  /(^|\/)(\.git|\.hg|\.svn|\.venv|venv|__pycache__|node_modules|\.cache|external|third_party|build|dist)\//;
const manifest = 'pyproject.toml';
const absolute = name => path.join(root, name);
const stat = name => fs.lstatSync(absolute(name), { throwIfNoEntry: false });
const limit = 4 * 1024 * 1024;
const cache = new Map();

function walk(dir, names) {
  let items;
  try {
    items = fs.readdirSync(absolute(dir), { withFileTypes: true });
  } catch (error) {
    if (!dir) throw error;
    return;
  }
  for (const item of items) {
    const name = posix.join(dir, item.name);
    if (item.isDirectory() && !excluded.test(name + '/')) walk(name, names);
    if (item.isFile() && (item.name === manifest || patterns.includes('*' + posix.extname(name))))
      names.add(name);
  }
}

// Git is optional. Run it from the extension directory, never resolve executables in the project.
function sources(git) {
  const names = new Set(),
    deleted = new Map(),
    changes = new Map();
  const env = { ...process.env };
  delete env.GIT_LITERAL_PATHSPECS;
  const run = (args, input) =>
    execFileSync(git || 'git', ['-C', root, ...args], {
      env,
      cwd: __dirname,
      windowsHide: true,
      stdio: ['pipe', 'pipe', 'ignore'],
      input,
      maxBuffer: 128 * 1024 * 1024
    });
  const result = { names, deleted, changes };
  try {
    const list = run([
      'ls-files',
      '-z',
      '-co',
      '--exclude-standard',
      '--',
      ...patterns,
      manifest,
      '*/' + manifest
    ]);
    for (const name of list.toString().split('\0')) if (name && !excluded.test(name)) names.add(name);
  } catch {
    walk('', names);
    return result;
  }

  // Raw records identify the original blobs. Numstat counts staged and unstaged edits together.
  let records;
  try {
    records = run([
      'diff',
      '--raw',
      '--numstat',
      '--relative',
      '--no-renames',
      '--no-abbrev',
      '--no-ext-diff',
      '--no-textconv',
      '-z',
      '--diff-filter=MD',
      'HEAD',
      '--',
      ...patterns
    ])
      .toString()
      .split('\0');
  } catch {
    return result; // A repository can have no commits yet.
  }
  for (let i = 0; i < records.length; i++) {
    const record = records[i];
    if (record.startsWith(':')) {
      const name = records[++i];
      if (record.startsWith(':100') && record.endsWith(' D') && !excluded.test(name) && !stat(name)) {
        names.add(name);
        deleted.set(name, record.split(' ')[2]);
      }
    } else {
      const match = /^(\d+)\t(\d+)\t([\s\S]+)$/.exec(record);
      if (match) changes.set(match[3], [Number(match[1]), Number(match[2])]);
    }
  }
  if (deleted.size) {
    let blobs;
    try {
      blobs = run(['cat-file', '--batch'], [...deleted.values()].join('\n') + '\n');
    } catch {
      for (const name of deleted.keys()) deleted.set(name, null);
      return result;
    }
    let offset = 0;
    for (const name of deleted.keys()) {
      const start = blobs.indexOf(10, offset) + 1;
      const size = Number(blobs.toString('ascii', offset, start - 1).split(' ')[2]);
      deleted.set(name, Number.isFinite(size) ? blobs.subarray(start, start + size) : null);
      offset = start + (size || 0) + 1;
    }
  }
  return result;
}

// Split a compilation command into arguments without interpreting or executing it.
function argumentsOf(command) {
  let word = '',
    quote = '';
  const args = [];
  for (let i = 0; i < command.length; i++) {
    const ch = command[i];
    if (ch === quote) quote = '';
    else if (!quote && (ch === '"' || ch === "'")) quote = ch;
    else if (ch === '\\' && process.platform !== 'win32' && quote !== "'") word += command[++i];
    else if (!quote && /\s/.test(ch)) {
      if (word) args.push(word);
      word = '';
    } else word += ch;
  }
  if (quote) throw Error('Unclosed quote');
  if (word) args.push(word);
  return args;
}

function includePaths(dir, files, search, warnings) {
  const database = posix.join(dir, 'compile_commands.json');
  try {
    const info = stat(database);
    if (!info?.isFile()) return;
    if (info.size > 64 * 1024 * 1024) throw Error('Large database');
    for (const row of JSON.parse(fs.readFileSync(absolute(database), 'utf8').replace(/^\uFEFF/, ''))) {
      const relative = name =>
        path
          .relative(root, path.resolve(root, row.directory, name))
          .split(path.sep)
          .join('/');
      const file = relative(row.file);
      if (!files.has(file) || (dir !== '.' && !file.startsWith(dir + '/'))) continue;
      const args = row.arguments?.length ? row.arguments : argumentsOf(row.command);
      if (!Array.isArray(args) || args.some(arg => typeof arg !== 'string')) throw Error('Invalid arguments');
      const quote = [],
        user = [],
        system = [];
      for (let i = 0; i < args.length; i++) {
        const match = /^(-I|\/I|-iquote|-isystem)(.*)$/.exec(args[i]);
        if (!match) continue;
        const group = match[1] === '-iquote' ? quote : match[1] === '-isystem' ? system : user;
        group.push(relative(match[2] || args[++i] || ''));
      }
      search.set(file, { quote, common: user.concat(system) });
    }
  } catch {
    warnings.push('Could not read all include paths from ' + database + '.');
  }
}

function resolver(files, search) {
  const suffixes = new Map();
  for (const name of files.keys()) {
    for (let i = name.indexOf('/'); i >= 0; i = name.indexOf('/', i + 1)) {
      const tail = name.slice(i + 1);
      suffixes.set(tail, suffixes.has(tail) ? null : name);
    }
  }
  function include(file, { name, quoted }) {
    if (process.platform === 'win32') name = name.replaceAll('\\', '/');
    const { quote = [], common = [] } = search.get(file) || {};
    const dirs = quoted ? [posix.dirname(file), ...quote, ...common] : common;
    for (const dir of dirs) {
      const target = posix.join(dir, name);
      if (files.has(target)) return target;
    }
    name = posix.normalize(name);
    if (files.has(name)) return name;
    if (quoted || name.includes('/')) return suffixes.get(name);
  }
  function moduleFile(name, parent) {
    for (const tail of [name + '.py', name + '/__init__.py']) {
      const target = parent ? posix.join(parent, tail) : tail;
      if (files.has(target)) return target;
      if (!parent && suffixes.get(tail)) return suffixes.get(tail);
    }
  }
  function imported(file, { from, base, name }) {
    if (!from) return moduleFile(name.replaceAll('.', '/'));
    const dots = base.match(/^\.*/)[0].length;
    let parent = dots ? posix.dirname(file) : '';
    for (let i = 1; i < dots; i++) {
      if (parent === '.') return;
      parent = posix.dirname(parent);
    }
    const module = base.slice(dots).replaceAll('.', '/');
    return moduleFile(posix.join(module, name), parent) || (module && moduleFile(module, parent));
  }
  return { include, imported, moduleFile };
}

function scripts(file, moduleFile, entries, warnings) {
  try {
    const { project } = require('smol-toml').parse(fs.readFileSync(absolute(file), 'utf8'));
    for (const group of [project?.scripts, project?.['gui-scripts']]) {
      for (const value of Object.values(group || {})) {
        const name = value.split(':')[0].trim().replaceAll('.', '/');
        const target = moduleFile(name, posix.dirname(file)) || moduleFile(name);
        if (target) entries.add(target);
      }
    }
  } catch {
    warnings.push('Could not read script targets from ' + file);
  }
}

function countLines(data, count) {
  let { lines = 0, total = 0, nonblank = false } = count;
  for (let i = 0; i < data.length; i++) {
    const byte = data[i];
    if (byte === 10) total++;
    if (byte === 10 || byte === 13) nonblank = false;
    else if (!nonblank && byte !== 32 && (byte < 9 || byte > 13)) {
      lines++;
      nonblank = true;
    }
  }
  return { lines, total, nonblank };
}

// Count large generated files in chunks without retaining their contents or building a syntax tree.
function largeFile(file) {
  const block = Buffer.allocUnsafe(64 * 1024);
  const fd = fs.openSync(absolute(file), 'r');
  let count = { lines: 0, total: 0 },
    last = 10;
  try {
    let size;
    while ((size = fs.readSync(fd, block))) {
      count = countLines(block.subarray(0, size), count);
      last = block[size - 1];
    }
  } finally {
    fs.closeSync(fd);
  }
  return { lines: count.lines, total: count.total + Number(last !== 10), imports: [], skipped: true };
}

function inspect(file, data) {
  let { lines, total } = countLines(data, {});
  if (data.length && data.at(-1) !== 10) total++;
  if (data.length > limit) return { lines, total, imports: [], skipped: true };
  const text = data.toString('utf8').replace(/^\uFEFF/, '');
  const parsed = file.endsWith('.py') ? readPython(file, text) : readC(file, text);
  return { lines, total, ...parsed };
}

function read(file, info, deleted) {
  try {
    if (!info) return inspect(file, deleted);
    const cached = cache.get(file);
    if (
      cached &&
      cached.mtimeMs === info.mtimeMs &&
      cached.ctimeMs === info.ctimeMs &&
      cached.size === info.size
    )
      return cached;
    const parsed = info.size > limit ? largeFile(file) : inspect(file, fs.readFileSync(absolute(file)));
    const { mtimeMs, ctimeMs, size } = info;
    cache.set(file, { mtimeMs, ctimeMs, size, ...parsed });
    return parsed;
  } catch {
    return { lines: 0, total: 0, imports: [], skipped: true };
  }
}

function scan(git) {
  const { names, deleted, changes } = sources(git);
  const files = new Map(),
    dirs = new Set(),
    manifests = [],
    warnings = [];
  // A tracked directory can have been replaced with a symlink since the last commit.
  const allowed = new Map([['.', true]]);
  function local(dir) {
    if (!allowed.has(dir)) allowed.set(dir, local(posix.dirname(dir)) && !stat(dir)?.isSymbolicLink());
    return allowed.get(dir);
  }
  const sorted = Array.from(names, name => Buffer.from(name)).sort(Buffer.compare);
  for (const bytes of sorted) {
    const name = bytes.toString();
    if (!local(posix.dirname(name))) continue;
    const info = deleted.has(name) ? null : stat(name);
    if (!deleted.has(name) && !info?.isFile()) continue;
    if (posix.basename(name) === manifest) {
      manifests.push(name);
      continue;
    }
    for (let dir = posix.dirname(name); !dirs.has(dir); dir = posix.dirname(dir)) dirs.add(dir);
    files.set(name, { id: files.size, info });
  }
  for (const name of cache.keys()) if (!files.has(name) || deleted.has(name)) cache.delete(name);
  const base = path.basename(root).toLowerCase() === 'src' ? path.dirname(root) : root;
  const projects = new Map([['.', path.basename(base)]]),
    search = new Map();
  const nested = new Set(
    [...dirs].filter(dir => posix.basename(dir).toLowerCase() === 'src').map(posix.dirname)
  );
  for (const dir of [...dirs].sort((a, b) => a.length - b.length)) {
    includePaths(dir, files, search, warnings);
    if (dir === '.') continue;
    const own =
      nested.has(dir) ||
      fs.existsSync(absolute(dir + '/.git')) ||
      fs.existsSync(absolute(dir + '/' + manifest));
    const name = posix.basename(dir);
    projects.set(dir, own && name.toLowerCase() !== 'src' ? name : projects.get(posix.dirname(dir)));
  }
  const { moduleFile, include, imported } = resolver(files, search);
  const entries = new Set();
  for (const file of manifests) scripts(file, moduleFile, entries, warnings);
  let skipped = 0;
  for (const [name, file] of files) {
    file.data = read(name, file.info, deleted.get(name));
    if (file.data.skipped) skipped++;
  }
  const rows = [];
  for (const [name, file] of files) {
    const { lines, total, imports, entry, symbols } = file.data;
    const resolve = name.endsWith('.py') ? imported : include;
    const definitions = file.info && symbols && !header.test(name) ? [...symbols] : [];
    const edges = new Map();
    for (const item of imports) {
      const target = resolve(name, item);
      if (!target || target === name) continue;
      const edge = edges.get(target);
      if (edge) {
        edge[1] = Math.min(edge[1], item.line);
        continue;
      }
      const peer = files.get(target);
      const prototypes = header.test(target) && peer.info && peer.data.symbols;
      const pair = !!prototypes && definitions.some(fn => prototypes.has(fn));
      edges.set(target, [peer.id, item.line, pair]);
    }
    rows.push([
      name,
      lines,
      entry || Number(entries.has(name)),
      [...edges.values()],
      projects.get(posix.dirname(name)),
      deleted.has(name),
      total,
      ...(changes.get(name) || [0, 0])
    ]);
  }
  if (skipped) warnings.push('Could not index all links in ' + skipped + ' source file(s).');
  return { warning: warnings.join(' '), rows };
}

parentPort.on('message', git => parentPort.postMessage(scan(git)));
