# VizC for Visual Studio Code

Syntax highlighting for `.vc` files, with comment toggling, bracket matching and auto-closing.

**Go to Definition on imports.** On an `import "file.vc";` line, F12, Ctrl+click or right-click > **Go to Definition**
opens the imported file. It's found the way vizcomp finds it: next to the importing file, then in each `-I` folder, then
in VizC's `lib` folder. The `-I` folders are the `imports` of any `.vzp` project file in the importing file's folder or a
folder above it, and the `vizc.importPaths` setting. VizC's folder (the one with `runtime` and `lib`) is the `vizc.root`
setting, `VIZC_RUNTIME`, a folder at or above the file that holds `runtime\vizrt.c`, or the one `vizcomp` on the PATH
belongs to.

## Installing

The extension comes with VizC: each release's zip has it in its `editors` folder, as `vizc-<version>.vsix`, with the
release's version.

1. In VS Code, open the Extensions view, then its `...` menu, and choose **Install from VSIX...** and pick that file. Or run
   `code --install-extension editorsizc-<version>.vsix` in the VizC folder.
2. If VS Code was already open, run **Developer: Reload Window**.

It updates the same way: install the newer release's `.vsix` over the old one. To remove it, uninstall VizC in the Extensions view.

## Changing it

After changing anything here, run this and reload VS Code:

```
editors\vscode\install.ps1
```

It packs the folder into `build\vizc-<version>.vsix` and installs that with the `code` command. It doesn't need Node.
`-PackOnly` makes the `.vsix` without installing it.

A VizC release (see *Releases* in DEVELOPER.md) packs it with `install.ps1 -PackOnly -Version <the release's version>` and
puts it in the zip, so there's nothing else to publish. The `version` in `package.json` is only for builds made here.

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
