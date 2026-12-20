# VizC for Visual Studio Code

Syntax highlighting for `.vc` files, with comment toggling, bracket matching and auto-closing.

**Go to Definition on imports.** On an `import "file.vc";` line, F12, Ctrl+click or right-click > **Go to Definition**
opens the imported file. It's found the way vizcomp finds it: next to the importing file, then in each `-I` folder, then
in VizC's `lib` folder. The `-I` folders are the `imports` of any `.vzp` project file in the importing file's folder or a
folder above it, then of the workspace's projects, and the `vizc.importPaths` setting. VizC's folder (the one with `runtime` and `lib`) is the `vizc.root`
setting, `VIZC_RUNTIME`, a folder at or above the file that holds `runtime\vizrt.c`, or the one `vizcomp` on the PATH
belongs to.

**Go to Definition on names.** F12 or Ctrl+click on a function, method, field, variable, struct, enum or enum entry opens
the file that declares it, wherever it is: the project, its `imports` folders or VizC's `lib`. Alt+F12 shows it in place,
and Alt+Left goes back. It looks in what the file imports, then in the rest of the project. `a.b` goes to the `b` of `a`'s
struct; where the extension can't tell `a`'s type, it lists every `b`. Built-in functions, such as `print`, have no `.vc`
file to open.

**Symbols.** Ctrl+T finds a declaration by name anywhere in the project and what it imports. Ctrl+Shift+O and the Outline
view list the current file's.

**Opening a project.** Opening a `.vzp` project file opens the folder it's in too. Its `.vc` files open as you look for
them, with Go to Definition or the symbol search above. A window that already has other files or another folder open is left
alone, and the project gets its own. Turn the `vizc.openProjectFolder` setting off to open a `.vzp` file by itself; the
**VizC: Open Project (.vzp)** command still opens the project.

To open one by double-clicking it in Windows, right-click a `.vzp`, then **Open with** > **Choose another app** >
**Visual Studio Code** > **Always**. Or run `editors\vscode\install.ps1 -Associate`, which installs the extension too.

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
`-PackOnly` makes the `.vsix` without installing it. `-Associate` also makes Windows open `.vzp` files with VS Code.

A VizC release (see *Releases* in DEVELOPER.md) packs it with `install.ps1 -PackOnly -Version <the release's version>` and
puts it in the zip, so there's nothing else to publish. The `version` in `package.json` is only for builds made here.

| File | Role |
| --- | --- |
| `syntaxes/vizc.tmLanguage.json` | The TextMate grammar |
| `language-configuration.json` | Comments, brackets and auto-closing pairs |
| `extension.js` | Go to Definition, symbols, and opening `.vzp` projects. Plain JavaScript with no dependencies, so packing still doesn't need Node |
| `symbols.js` | Reads the declarations in `.vc` files, and works out which one a name stands for |

The grammar lists the keywords from `vizcomp/src/Lexer.cpp`, the words the parser treats as keywords in context
(`import`, `interface`, `operator`, `lock`, `step`) and the built-in types, functions and globals from
`vizcomp/src/Sema.cpp`. Add new ones to the grammar too.

A grammar sees one line at a time and doesn't know which names are types. It colours a name as a type from where it is
(`Counter c`, `Counter &r`, `cast<T>`, `new T`), and takes a name with a capital before a `.` to be an enum or struct
(`Colour.red`). So `colour.red`, for an enum named in lower case, looks like a variable and its field.
