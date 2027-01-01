# Code Nodes

Explore an interactive map of your C, C++, CUDA or Python project.

<img src="media/screenshots/loop.png" width="42%" alt="Connections around loop.c and loop.h"> <img src="media/screenshots/common-math.png" width="55%" alt="The join between common_math.h and common_math.c">

## Explore the map

Click the circle in the Activity Bar or run **Code Nodes: Open Map** from the Command Palette.

- **Click a file** to see its direct connections. Everything else fades to gray. Click empty space to clear the selection.
- **Click the file icon** beside a selected node, double-click the node or press **Enter** to open the file.
- **Hover over a file** to see how it connects. For example, **1 in, 2 out** means it depends on one file and two files depend on it.
- **Press Ctrl+F** (**Cmd+F** on Mac) to find a file by name or path.
- **Drag the background** to pan, scroll to zoom, or press **0** to fit the whole project. **Reset layout** restores file positions and clears the selection.

## Git changes

Click **main** to see changes. Green marks added and untracked files, gold marks edits and red marks deletions. Hover over a file to see lines added **(+)** and removed **(-)** since the last commit. Open a deleted file to view its diff. Click **git** to return to the project colors.

<img src="media/screenshots/git-map.png" alt="Git changes across the project with added, modified and deleted files highlighted">

---

The map works out of the box in a trusted folder in desktop VS Code. Git is optional.

[Goeist Mono Bold](https://github.com/shadcn-labs/goeist-font) by Aniket Pawar ([OFL 1.1](media/goeist-mono-LICENSE)) · [Codicons](https://github.com/microsoft/vscode-codicons) by Microsoft, with the circle icon converted to SVG and PNG ([CC BY 4.0](media/codicon-LICENSE)).
