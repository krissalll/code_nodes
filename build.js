const { execFileSync } = require('node:child_process');
const { copyFileSync } = require('node:fs');
const { join } = require('node:path');

execFileSync(
  'zig',
  [
    'cc',
    '-target',
    'wasm32-wasi',
    '-mexec-model=reactor',
    '-O3',
    '-g0',
    '-Wall',
    '-Werror',
    '-Wl,-z,stack-size=4194304',
    '-Wl,--max-memory=1073741824',
    'engine/base.c',
    'engine/layout.c',
    'engine/route.c',
    'engine/worker.c',
    '-o',
    'nodes.wasm'
  ],
  { stdio: 'inherit', cwd: __dirname }
);

// vsce rewrites the README's image paths to GitHub URLs. Keep local paths for the offline guide.
copyFileSync(join(__dirname, 'README.md'), join(__dirname, 'guide.md'));
