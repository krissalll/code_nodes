# Code Nodes

Explore C, C++, CUDA and Python dependencies in VS Code. Select a file to see what it uses and which files depend on it, all the way through the project.

<img src="media/screenshots/loop.png" width="42%" alt="Connections around loop.c and loop.h"> <img src="media/screenshots/common-math.png" width="55%" alt="The join between common_math.h and common_math.c">

Open **Code Nodes** in the activity bar or run **Code Nodes: Open Map** from the Command Palette. Drag the background to pan and use the wheel to zoom around the pointer.

Each circle represents a saved source file. Bigger circles indicate more code or more connections. Rings mark entry points, and a wide join pairs a header with its implementation. Arrows run from a dependency to its users. If `main.c` includes `config.h`, the arrow points from `config.h` to `main.c`.

## Follow a dependency

Click a file. The selected file is brightest, and each step along the dependency chain gets darker. When several paths reach a file, the shortest path sets its brightness. Unrelated files fade to gray. Two source files that share a header stay separate unless one depends on the other.

Use **Find a file** above the map to search by name or path. Pick a result with **↑** or **↓** and press **Enter**, or click it. The map centers the file and zooms in if needed. Press **Enter** again to open the source. The crosshair locates the active editor file.

## See Git changes in context

The round button shows the current mode. Click **main** to see Git changes. Green marks additions and untracked files, gold marks modifications and red marks deletions. Open a deleted file to compare it with its last committed version. Click **git** to return to project colors.

<img src="media/screenshots/git-map.png" alt="Git changes across the project with added, modified and deleted files highlighted">

## Install locally

Use desktop VS Code 1.90 or later on Windows, macOS or Linux. Open a trusted folder backed by a filesystem. For WSL, Remote SSH or a dev container, install the extension and the following tools on the workspace host.

- **Python 3.11 or newer** runs the scanner. Make `python3` available on Linux and macOS, or `py -3` or `python` on Windows.
- **Universal Ctags** provides header and implementation matching. Check that `ctags --version` reports Universal Ctags. If it is unavailable, Code Nodes still shows includes and imports and displays a warning.
- **Git** supplies tracked files, ignore rules and deleted sources. Enable VS Code's built-in Git extension for change colors and deletion comparisons.

If you cloned the repository, [build the VSIX](#develop-and-package) first. In Extensions, open the **…** menu, select **Install from VSIX…** and choose `code-nodes-0.1.3.vsix`. You can also run this command in the directory containing the package.

```sh
code --install-extension code-nodes-0.1.3.vsix
```

The VSIX includes the compiled layout engine. Only developers building from source need a compiler and Node.js. Browser-only VS Code and virtual folders are unsupported.

## Try it locally

1. Open a trusted project with local includes or Python imports. Open a source file and press **Ctrl+Shift+T** or **Cmd+Shift+T**.
2. Use the crosshair to center that file. Hover over a circle to see its path, line count and direct connections. Hover over a bundle to see how many connections share the route.
3. Search for a dependency and choose it. Follow the highlighted paths, then use **Alt+Left** to return to the previous selection.
4. Drag a circle into clear space and release it to reroute the traces. **All files** fits the current positions. **Reset layout** restores the original arrangement.
5. Save a small edit in a disposable project. The line count should update without moving the map. Add an include or import and check the new connection. Use the refresh button to rescan manually.

## Controls

Run **Code Nodes: Open Guide** from the Command Palette to read this guide and view the screenshots offline.

| Action | Shortcut or gesture |
| --- | --- |
| Open map from a supported source editor | Ctrl+Shift+T, or Cmd+Shift+T on macOS |
| Find a file | Ctrl+F or Cmd+F |
| Choose a search result | ↑ or ↓, then Enter |
| Clear search and focus the map | Esc |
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

### How the map works

- `scan.py` indexes files and resolves local includes and imports. It sends paths with forward slashes and sorts rows by path.
- `engine/layout.c` and `engine/route.c` contain the placement and routing passes. `engine/base.c` supplies deterministic sorting, random draws and storage. `engine/worker.c` emits the canvas geometry. The engine is built locally from this repository.
- `worker.js` ranks and sizes files, reuses geometry after small edits and runs the WebAssembly engine off the extension host thread. `extension.js` owns workspace events, Git, selection history and source navigation.
- `media/drawing.js` draws the lanes, pads and labels. `media/raster.js` paints the overview and detail images in a web worker. `media/map.js` handles gestures and moves these images with the camera. `media/search.js` ranks search results, and `media/common.js` follows dependencies and users separately.

When updating placement or routing, compare the old and new builds on the same saved project snapshot. Check coordinates, radii, trace endpoints, lane counts, bridge heights and contacts before comparing screenshots.

## Third-party licenses

[Goeist Mono Bold](https://github.com/shadcn-labs/goeist-font) by Aniket Pawar is distributed under the SIL Open Font License 1.1 (`media/goeist-mono-LICENSE`). [Codicons](https://github.com/microsoft/vscode-codicons) by Microsoft, including the circle-large glyph converted to SVG and PNG, are distributed under CC BY 4.0 (`media/codicon-LICENSE`).
