# VizC for Visual Studio Code

Syntax highlighting for `.vc` files, with comment toggling, bracket matching and auto-closing.

To install it, or to update it after changing anything here, run this and reload VS Code:

```
editors\vscode\install.ps1
```

It packs the folder into `build\vizc-vscode.vsix` and installs that with the `code` command. It doesn't need Node.
`-PackOnly` makes the `.vsix` without installing it.

| File | Role |
| --- | --- |
| `syntaxes/vizc.tmLanguage.json` | The TextMate grammar |
| `language-configuration.json` | Comments, brackets and auto-closing pairs |

The grammar lists the keywords from `vizcomp/src/Lexer.cpp`, the words the parser treats as keywords in context
(`import`, `interface`, `operator`, `lock`, `step`) and the built-in types, functions and globals from
`vizcomp/src/Sema.cpp`. Add new ones to the grammar too.

A grammar sees one line at a time and doesn't know which names are types. It colours a name as a type from where it is
(`Counter c`, `Counter &r`, `cast<T>`, `new T`), and takes a name with a capital before a `.` to be an enum or struct
(`Colour.red`). So `colour.red`, for an enum named in lower case, looks like a variable and its field.
