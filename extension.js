const vscode = require('vscode');
const { execFile } = require('node:child_process');
const { promisify } = require('node:util');
const { Worker } = require('node:worker_threads');
const path = require('node:path');
const fs = require('node:fs');
const { randomBytes } = require('node:crypto');

const run = promisify(execFile);
const { window, workspace, commands, Uri } = vscode;
// Status values from the built-in Git extension, indexed by its Status enum.
const gitStatus = ['M', 'A', 'D', 'R', 'A', 'M', 'D', 'U', 'I', 'A', 'R', 'M'];
const watched =
  '**/{*.c,*.h,*.cc,*.cpp,*.hpp,*.cxx,*.hh,*.hxx,*.cu,*.cuh,*.py,compile_commands.json,pyproject.toml,.gitignore}';
const excluded =
  /(^|\/)(\.git|\.hg|\.svn|\.venv|venv|__pycache__|node_modules|\.cache|external|third_party|build|dist)\//;

async function scan(folder, signal) {
  const programs = process.platform === 'win32' ? [['py', '-3'], ['python']] : [['python3']];
  for (const [program, ...prefix] of programs) {
    try {
      const args = [...prefix, '-I', '-S', '-B', path.join(__dirname, 'scan.py'), folder.uri.fsPath];
      const result = await run(program, args, {
        cwd: __dirname,
        signal,
        windowsHide: true,
        maxBuffer: 128 * 1024 * 1024
      });
      return JSON.parse(result.stdout);
    } catch (error) {
      if (error.code === 'ENOENT') continue;
      if (error.stderr) throw new Error(error.stderr.trim().split('\n').at(-1));
      throw error;
    }
  }
  throw new Error('Install Python 3.11 or newer on the workspace host, then refresh Code Nodes.');
}

function html(webview, kind) {
  const media = Uri.file(path.join(__dirname, 'media'));
  webview.options = { enableScripts: true, localResourceRoots: [media] };
  const nonce = randomBytes(18).toString('base64');
  const url = file => webview.asWebviewUri(Uri.joinPath(media, file));
  const scripts = kind === 'map' ? ['common', 'drawing', 'map'] : ['common', 'sidebar'];
  const worker = kind === 'map' ? `worker-src blob:; connect-src ${webview.cspSource};` : '';
  const body = fs.readFileSync(path.join(__dirname, 'media', kind + '.html'), 'utf8');
  return `<!doctype html><html><head><meta charset="utf-8">
    <meta http-equiv="Content-Security-Policy" content="default-src 'none'; font-src ${webview.cspSource}; style-src ${webview.cspSource}; script-src 'nonce-${nonce}'; ${worker}">
    <link rel="stylesheet" href="${url('style.css')}">
    </head><body class="${kind}">${body}
    ${scripts.map(name => `<script nonce="${nonce}" src="${url(name + '.js')}"></script>`).join('')}
    </body></html>`;
}

function activate(context) {
  const keep = (...disposables) => context.subscriptions.push(...disposables);
  let panel, side, folder, watcher, git, repo, gitListener, lastEditor;
  let timer,
    scanJob,
    worker,
    dirty = true,
    status = '',
    locatePath;
  let model,
    original,
    scene,
    revision = 0,
    job = 0;
  let history = [null],
    cursor = 0,
    query = '',
    changes = {},
    gitMode = false;

  function track(editor) {
    if (editor && workspace.getWorkspaceFolder(editor.document.uri)) lastEditor = editor.document.uri;
  }
  track(window.activeTextEditor);
  keep(window.onDidChangeActiveTextEditor(track));

  function send(view, type, content = {}) {
    if (view) view.webview.postMessage({ type, ...content });
  }

  // The graph and its selection/colors must reach the webview in the same frame.
  function state(view, type = 'state', graph) {
    if (!view) return;
    const name = history[cursor];
    const focus = name == null ? -1 : (model?.byPath.get(name) ?? -1);
    const message =
      status || model?.warning || (scene?.incomplete ? 'Some connections have no clear route.' : '');
    send(view, type, {
      ...graph,
      focus,
      query,
      gitMode,
      changes,
      message,
      back: cursor > 0,
      next: cursor + 1 < history.length
    });
  }

  function update() {
    state(side);
    state(panel);
  }

  function load(view, reuse = false) {
    if (!view) return;
    if (!model) return state(view);
    state(view, reuse ? 'metadata' : 'graph', {
      revision,
      title: folder.name,
      rows: model.rows,
      order: model.order,
      scene: !reuse && view === panel ? scene : undefined
    });
  }

  function syncGit(reconcile = false) {
    const next = {};
    if (repo && model) {
      const { indexChanges, workingTreeChanges, untrackedChanges, mergeChanges } = repo.state;
      for (const change of [...indexChanges, ...workingTreeChanges, ...untrackedChanges, ...mergeChanges]) {
        const id = model.byPath.get(relative(change.uri));
        if (id == null) continue;
        const code = gitStatus[change.status] || '!';
        if (code !== 'I' && (!next[id] || code !== 'M')) next[id] = code;
      }
      if (reconcile && model.rows.some((row, i) => row[5] && changes[i] === 'D' && next[i] !== 'D'))
        schedule();
    }
    if (JSON.stringify(changes) === JSON.stringify(next)) return;
    changes = next;
    if (gitMode && reconcile) update();
  }

  function bindGit() {
    const current = folder && git?.getRepository(folder.uri);
    if (repo === current) return;
    gitListener?.dispose();
    repo = current;
    gitListener = repo?.state.onDidChange(() => syncGit(true));
    syncGit(true);
  }

  async function connectGit() {
    const ext = vscode.extensions.getExtension('vscode.git');
    if (!ext) return;
    const api = await ext.activate();
    if (!api.enabled) return;
    git = api.getAPI(1);
    keep(git.onDidOpenRepository(bindGit), git.onDidCloseRepository(bindGit));
    bindGit();
  }

  function relative(uri) {
    return path.relative(folder.uri.fsPath, uri.fsPath).split(path.sep).join('/');
  }

  function cancel() {
    clearTimeout(timer);
    timer = undefined;
    scanJob?.controller.abort();
    worker?.terminate();
    scanJob = worker = undefined;
    job++;
  }

  function schedule() {
    dirty = true;
    if (timer || scanJob) return;
    timer = setTimeout(
      () => {
        timer = undefined;
        if (panel?.visible || side?.visible) refresh();
      },
      panel?.visible ? 35 : 450
    );
  }

  function setFolder(next) {
    if (next === folder) return;
    cancel();
    watcher?.dispose();
    folder = next;
    model = scene = original = locatePath = undefined;
    query = '';
    history = [null];
    cursor = 0;
    dirty = true;
    send(panel, 'clear');
    send(side, 'clear');
    bindGit();
    if (!folder) return;
    watcher = workspace.createFileSystemWatcher(new vscode.RelativePattern(folder, watched));
    const change = uri => {
      if (excluded.test(relative(uri))) return;
      schedule();
    };
    watcher.onDidChange(change);
    watcher.onDidCreate(change);
    watcher.onDidDelete(change);
  }

  function chooseFolder() {
    const current = lastEditor && workspace.getWorkspaceFolder(lastEditor);
    setFolder(current || workspace.workspaceFolders?.[0]);
    if (folder) return true;
    status = 'Open a project folder to explore Code Nodes.';
    update();
    return false;
  }

  function select(id) {
    const name = model?.rows[id]?.[0] ?? null;
    if (name !== history[cursor]) {
      history.splice(++cursor);
      history.push(name);
    }
    query = '';
    reveal();
    update();
  }

  function locate() {
    if (!lastEditor) return window.showInformationMessage('Open a source file first.');
    const name = relative(lastEditor);
    if (!model) {
      locatePath = name;
      return;
    }
    const id = model.byPath.get(name);
    if (id != null) return select(id);
    window.showInformationMessage('The active file is outside this map.');
  }

  function accept(rows, warning, order, result) {
    const byPath = new Map(rows.map((row, i) => [row[0], i]));
    const retained = name => name == null || byPath.has(name);
    cursor = history.slice(0, cursor + 1).filter(retained).length - 1;
    history = history.filter(retained);
    model = { rows, order, warning, byPath };
    if (result) original = scene = result;
    revision++;
    status = '';
    if (locatePath != null && byPath.has(locatePath)) {
      history.splice(++cursor);
      history.push(locatePath);
      query = '';
    }
    locatePath = undefined;
    syncGit();
    load(side, !result);
    load(panel, !result);
    if (dirty) schedule();
  }

  function createWorker() {
    const thread = new Worker(path.join(__dirname, 'worker.js'));
    thread.on('message', data => {
      if (thread !== worker) return;
      if (data.order) {
        const { rows, warning } = scanJob;
        scanJob = undefined;
        accept(rows, warning, data.order, data.scene);
      } else if (data.version === job) {
        scene = { ...data.scene, folders: original.folders };
        send(panel, 'routes', { scene });
        update();
      }
    });
    thread.on('error', error => {
      if (thread !== worker) return;
      worker = scanJob = undefined;
      status = 'Layout failed. ' + error.message;
      dirty = true;
      update();
    });
    return thread;
  }

  async function refresh() {
    if (!folder || !dirty || scanJob) return;
    dirty = false;
    if (!model) {
      status = 'Indexing source files…';
      update();
    }
    const task = (scanJob = { controller: new AbortController() });
    try {
      const [warning, rows] = await scan(folder, task.controller.signal);
      if (task !== scanJob) return;
      if (!model) {
        status = 'Routing connections…';
        update();
      }
      task.rows = rows;
      task.warning = warning;
      worker ??= createWorker();
      worker.postMessage({ data: rows });
    } catch (error) {
      if (scanJob !== task) return;
      scanJob = undefined;
      status = error.message;
      dirty = true;
      update();
    }
  }

  async function openFile(id, link) {
    const row = model?.rows[id];
    if (!row) return;
    const site = row[3].find(edge => edge[0] === link);
    const line = Math.max(0, (site?.[1] || row[2]) - 1);
    const uri = Uri.joinPath(folder.uri, row[0]);
    if (relative(uri) !== row[0]) return;
    if (row[5] || changes[id] === 'D') {
      if (!git || !repo)
        return window.showInformationMessage('Enable the VS Code Git extension to compare deleted files.');
      const empty = uri.with({ scheme: 'code-nodes-empty' });
      await commands.executeCommand('vscode.diff', git.toGitUri(uri, 'HEAD'), empty, row[0] + ' (deleted)');
    } else {
      await window.showTextDocument(uri, { selection: new vscode.Range(line, 0, line, 0) });
    }
  }

  function receive(view, message) {
    const { type, id, revision: seen } = message;
    if (type === 'ready') return load(view);
    if (type === 'leave') {
      if (lastEditor) return window.showTextDocument(lastEditor).then(undefined, () => panel?.dispose());
      return panel?.dispose();
    }
    if (!model || seen !== revision) return;
    switch (type) {
      case 'select':
        return select(id);
      case 'open':
        return openFile(id, message.link).catch(error => window.showErrorMessage(error.message));
      case 'search':
        side?.show(true);
        send(side, 'search');
        break;
      case 'query':
        // The sidebar already has the text. Echoing it can overwrite a later keystroke.
        query = message.value;
        return state(panel);
      case 'navigate': {
        const target = cursor + message.step;
        if (target < 0 || target >= history.length) return;
        cursor = target;
        query = '';
        break;
      }
      case 'git':
        gitMode = !gitMode;
        break;
      case 'reset':
        if (scanJob?.rows) return;
        job++;
        scene = original;
        send(panel, 'routes', { scene, fit: true });
        return select(-1);
      case 'move': {
        if (!worker || scanJob?.rows || !scene.pads[id]) return send(panel, 'routes', { scene });
        const { x, y } = message;
        if (![x, y].every(n => Number.isFinite(n) && Math.abs(n) < 1e8)) return;
        const positions = scene.pads.slice();
        positions[id] = [x, y, ...positions[id].slice(2)];
        scene = { ...scene, pads: positions };
        worker.postMessage({ version: ++job, positions });
        return;
      }
      default:
        return;
    }
    if (!gitMode && model.rows[model.byPath.get(history[cursor])]?.[5]) history[cursor] = null;
    update();
  }

  function attach(view, kind) {
    const channel = view.webview.onDidReceiveMessage(message => receive(view, message));
    view.onDidDispose(() => channel.dispose());
    view.webview.html = html(view.webview, kind);
  }

  function reveal() {
    if (panel) {
      if (!panel.active) panel.reveal();
      return;
    }
    panel = window.createWebviewPanel('codeNodes.map', 'Code Nodes', vscode.ViewColumn.Active, {
      retainContextWhenHidden: true
    });
    panel.iconPath = Uri.file(path.join(__dirname, 'media', 'nodes.svg'));
    panel.onDidDispose(() => {
      panel = undefined;
    });
    panel.onDidChangeViewState(() => {
      if (panel?.visible && dirty) refresh();
    });
    attach(panel, 'map');
  }

  async function open() {
    if (!chooseFolder()) return window.showInformationMessage(status);
    if (!side?.visible) await commands.executeCommand('codeNodes.files.focus');
    reveal();
    refresh();
  }

  keep(
    window.registerWebviewViewProvider(
      'codeNodes.files',
      {
        resolveWebviewView(view) {
          side = view;
          attach(view, 'sidebar');
          view.onDidDispose(() => {
            side = undefined;
          });
          view.onDidChangeVisibility(() => {
            if (view.visible && chooseFolder()) {
              reveal();
              refresh();
            }
          });
          if (chooseFolder()) {
            reveal();
            refresh();
          }
        }
      },
      { webviewOptions: { retainContextWhenHidden: true } }
    ),
    workspace.registerTextDocumentContentProvider('code-nodes-empty', {
      provideTextDocumentContent: () => ''
    }),
    commands.registerCommand('codeNodes.open', open),
    commands.registerCommand('codeNodes.guide', () => {
      return commands.executeCommand('markdown.showPreview', Uri.joinPath(context.extensionUri, 'guide.md'));
    }),
    commands.registerCommand('codeNodes.locate', async () => {
      await open();
      if (folder) locate();
    }),
    commands.registerCommand('codeNodes.refresh', () => {
      dirty = true;
      return open();
    }),
    workspace.onDidChangeWorkspaceFolders(() => {
      if (workspace.workspaceFolders?.includes(folder)) return;
      setFolder(undefined);
      if (side?.visible || panel?.visible) open();
    }),
    {
      dispose() {
        cancel();
        watcher?.dispose();
        gitListener?.dispose();
        panel?.dispose();
      }
    }
  );
  connectGit().catch(error => console.warn('Code Nodes Git integration', error));
}

module.exports = { activate };
