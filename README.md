# Code Nodes

Explore an interactive map of your C, C++, CUDA or Python project. Select a file to see what it uses and which files depend on it.

<img src="media/screenshots/loop.png" width="42%" alt="Connections around loop.c and loop.h"> <img src="media/screenshots/common-math.png" width="55%" alt="The join between common_math.h and common_math.c">

## Explore the map

Click the circle in the Activity Bar or run **Code Nodes: Open Map** from the Command Palette.

- **Click a file** to trace its connections. Direct links are brightest. Each step farther away gets dimmer.
- **Double-click a file** to open it in the editor.
- **Press Ctrl+F** (**Cmd+F** on Mac) to find a file by name or path.
- **Drag the background** to pan, scroll to zoom, or press **0** to fit the whole project.

## Git changes

Click **main** to see changes. Green marks new files, gold marks edits and red marks deletions. Click **git** to return to the project colors.

<img src="media/screenshots/git-map.png" alt="Git changes across the project with added, modified and deleted files highlighted">

---

Requires desktop VS Code and Python 3.11 or later. With Universal Ctags, the map pairs headers with their source files.

[Goeist Mono Bold](https://github.com/shadcn-labs/goeist-font) by Aniket Pawar ([OFL 1.1](media/goeist-mono-LICENSE)) · [Codicons](https://github.com/microsoft/vscode-codicons) by Microsoft, with the circle icon converted to SVG and PNG ([CC BY 4.0](media/codicon-LICENSE)).
