# Code Nodes

Trace local includes and imports across C, C++, CUDA and Python projects. Select a file to see what it depends on, which files use it and where each connection appears in the source.

<img src="media/screenshots/loop.png" width="42%" alt="Connections around loop.c and loop.h"> <img src="media/screenshots/common-math.png" width="55%" alt="The join between common_math.h and common_math.c">

Open **Code Nodes** in the activity bar or run **Code Nodes: Open Map** from the Command Palette. Drag the background to pan and use the wheel to zoom around the pointer.

Each circle represents a saved source file. Bigger circles indicate more code or more connections. Rings mark entry points, and a wide join pairs a header with its implementation. Arrows run from a dependency to its users. If `main.c` includes `config.h`, the arrow points from `config.h` to `main.c`.

## See Git changes in context

Click the branch button to highlight changes across the project. In this map of Chalk, `port.h` is new, `git.c` has changed and `graph.c` was deleted.

<img src="media/screenshots/git-map.png" alt="Git changes across Chalk's source files">

## Install locally

Use desktop VS Code 1.90 or later on Windows, macOS or Linux. Open a trusted folder backed by a filesystem. For WSL, Remote SSH or a dev container, install the extension and the following tools on the workspace host.

- **Python 3.11 or newer** runs the scanner. Make `python3` available on Linux and macOS, or `py -3` or `python` on Windows.
- **Universal Ctags** provides header and implementation matching. Check that `ctags --version` reports Universal Ctags. If it is unavailable, Code Nodes still shows includes and imports and displays a warning.
- **Git** supplies tracked files, ignore rules and deleted sources. Enable VS Code's built-in Git extension for change colors and deletion comparisons.

If you cloned the repository, [build the VSIX](#develop-and-package) first. In Extensions, open the **…** menu, select **Install from VSIX…** and choose `code-nodes-0.1.2.vsix`. You can also run this command in the directory containing the package.

```sh
code --install-extension code-nodes-0.1.2.vsix
```

The VSIX includes the compiled layout engine. It needs no separate Chalk installation, compiler or Node.js runtime. Browser-only VS Code and virtual folders are unsupported.

## Try it on Chalk

1. Open Chalk's root folder. Open `src/main.c`, then run **Code Nodes: Open Map**. Look for `main.c` under **Entry points**.
2. Select `main.c`. **Depends on** should include `ssh.h` and `chalk.h`. Click the arrow beside `chalk.h` to jump to the include in `main.c`. Use **Code Nodes: Locate Active File** to return to the map.
3. Search for `code_nodes/route.c` and press **Enter**. Select `internal.h` and inspect **Used by**. Hover over a bundle to see how many connections share the route.
4. Zoom in with the wheel, pan the background, and drag a bubble into clear space. Release it and watch the traces reroute. **All files** fits the current positions. **Reset layout** restores automatic placement.
5. Toggle the branch button to see Git changes. A deleted file appears only in Git mode. Opening it compares the HEAD version with the deletion.
6. In a disposable project, save a small change that moves an include down a line. Its jump target should update without moving the graph. Add a new include and save to see the new connection. Use **Code Nodes: Refresh** to rescan manually.

## Controls

Run **Code Nodes: Open Guide** from the Command Palette to read this guide and view the screenshots offline.

| Action | Shortcut or gesture |
| --- | --- |
| Open map from a supported source editor | Ctrl+Shift+T, or Cmd+Shift+T on macOS |
| Find a file | Ctrl+F or Cmd+F |
| Follow selection history | Alt+Left or Alt+Right |
| Open a file | Double-click, middle-click, Enter or F12 |
| Clear the selection | Click the background |
| Pan | Drag the background or use arrow keys |
| Zoom | Wheel at pointer, or + and − at center |
| Fit | 0, Home or the zoom percentage |
| Return to the editor | Esc |

The open shortcut takes precedence over **Reopen Closed Editor** in supported source editors. Remap or remove `codeNodes.open` in Keyboard Shortcuts if you prefer the original binding.

## What gets scanned

Code Nodes reads saved files and local Git objects. It uses include search paths from the closest applicable `compile_commands.json` and script targets from `pyproject.toml`. It never executes build commands or imports project modules. It skips symbolic links, build outputs and common dependency folders. Files larger than 4 MiB contribute their size but skip link parsing. Conditional or generated includes and dynamic imports can produce missing or extra links. In a multi-root window the active source file chooses the folder, with the first folder as the default.

## Develop and package

Use Node.js 22 or later, npm and Zig 0.14.1 on PATH. Only the build uses Zig. From this repository, run the following to compile a local development build and launch it in a separate extension host.

```sh
npm run build
code --extensionDevelopmentPath="${PWD}" /path/to/project
```

In PowerShell, use `code --extensionDevelopmentPath="$PWD" C:\path\to\project`. Run `npm run package` to rebuild and create a local VSIX using the pinned VS Code packaging tool. No publishing account is needed for local installation.

### Updating the Chalk port

- `scan.py` corresponds to Chalk's `assets/code_nodes.py`. Paths on the wire use forward slashes. The worker and both views use the same path-sorted rows and link indices.
- `engine/layout.c` and `engine/route.c` contain the placement and routing passes. `engine/base.c` supplies deterministic sorting, random draws and storage. `engine/worker.c` emits the canvas geometry. The engine is built locally from this repository.
- `worker.js` ranks and sizes files, reuses geometry after small edits and runs the WebAssembly engine off the extension host thread. `extension.js` owns workspace events, Git, selection history and source navigation.
- `media/drawing.js` draws the lanes, pads and labels. `media/raster.js` paints the overview and detail images in a web worker. `media/map.js` handles gestures and moves these images with the camera. `media/sidebar.js` lists files and jumps to link sites.

When updating placement or routing, compare both versions on the same saved project snapshot. Check coordinates, radii, trace endpoints, lane counts, bridge heights and contacts before comparing screenshots. Canvas and GTK use different font rasterizers.

## Credits

The Code Nodes algorithms and interface come from Chalk. [Goeist Mono Bold](https://github.com/shadcn-labs/goeist-font) by Aniket Pawar is distributed under the SIL Open Font License 1.1 (`media/goeist-mono-LICENSE`). [Codicons](https://github.com/microsoft/vscode-codicons) by Microsoft, including the circle-large glyph converted to SVG and PNG, are distributed under CC BY 4.0 (`media/codicon-LICENSE`).
