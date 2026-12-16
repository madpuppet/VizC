# VizC for Visual Studio Code

Syntax highlighting for `.vc` files, with comment toggling, bracket matching and auto-closing.

**Go to Definition on imports.** On an `import "file.vc";` line, F12, Ctrl+click or right-click > **Go to Definition**
opens the imported file. It's found the way vizcomp finds it: next to the importing file, then in each `-I` folder, then
in VizC's `lib` folder. The `-I` folders are the `imports` of any `.vzp` project file in the importing file's folder or a
folder above it, and the `vizc.importPaths` setting. VizC's folder (the one with `runtime` and `lib`) is the `vizc.root`
setting, `VIZC_RUNTIME`, a folder at or above the file that holds `runtime\vizrt.c`, or the one `vizcomp` on the PATH
belongs to.

## Installing

1. Download the `.vsix` file from the newest "VizC for VS Code" release at <https://github.com/madpuppet/vizc/releases>.
2. In VS Code, open the Extensions view, then its `...` menu, and choose **Install from VSIX...**. Or run
   `code --install-extension vizc-0.1.0.vsix` with the name of the file you downloaded.
3. If VS Code was already open, run **Developer: Reload Window**.

It updates the same way: install the newer `.vsix` over the old one. To remove it, uninstall VizC in the Extensions view.

## Changing it

After changing anything here, run this and reload VS Code:

```
editors\vscode\install.ps1
```

It packs the folder into `build\vizc-<version>.vsix` and installs that with the `code` command. It doesn't need Node.
`-PackOnly` makes the `.vsix` without installing it.

To publish a release, raise `version` in `package.json`, push that to main, then push a tag with the same version:

```
git tag vscode-v0.2.0
git push origin vscode-v0.2.0
```

`.github/workflows/vscode-release.yml` then packs the `.vsix` and attaches it to a new GitHub release.

| File | Role |
| --- | --- |
| `syntaxes/vizc.tmLanguage.json` | The TextMate grammar |
| `language-configuration.json` | Comments, brackets and auto-closing pairs |
| `extension.js` | Go to Definition on imports. Plain JavaScript with no dependencies, so packing still doesn't need Node |

The grammar lists the keywords from `vizcomp/src/Lexer.cpp`, the words the parser treats as keywords in context
(`import`, `interface`, `operator`, `lock`, `step`) and the built-in types, functions and globals from
`vizcomp/src/Sema.cpp`. Add new ones to the grammar too.

A grammar sees one line at a time and doesn't know which names are types. It colours a name as a type from where it is
(`Counter c`, `Counter &r`, `cast<T>`, `new T`), and takes a name with a capital before a `.` to be an enum or struct
(`Colour.red`). So `colour.red`, for an enum named in lower case, looks like a variable and its field.
