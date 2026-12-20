// Go to Definition on import "file.vc";: F12, Ctrl+click, or right-click > Go to Definition opens the imported file.
// The file is found the way vizcomp finds it (vizcomp/src/main.cpp, loadImports): next to the importing file, then in
// each -I folder, then in VizC's lib folder. The -I folders are the `imports` of .vzp project files in the importing
// file's folder and the folders above it, and the vizc.importPaths setting. Plain JavaScript with no dependencies, so
// install.ps1 still packs the extension without Node.
//
// Go to Definition on any other name, the outline and Go to Symbol use symbols.js, which reads the files' declarations.
//
// Opening a .vzp project file opens the folder it's in. Its .vc files open as they're looked for.
'use strict';
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');
const { Index, fileKey } = require('./symbols');

const IMPORT = /^\s*import\s+"([^"\n]*)"/;

function isFile(p) {
    try { return fs.statSync(p).isFile(); } catch { return false; }
}

function settings() { return vscode.workspace.getConfiguration('vizc'); }

// Folders from the settings, relative to the first workspace folder, with ${workspaceFolder} and ~ expanded.
function settingPath(p) {
    const ws = vscode.workspace.workspaceFolders;
    const root = ws && ws.length ? ws[0].uri.fsPath : '';
    p = p.replace(/\$\{workspaceFolder\}/g, root);
    if (p.startsWith('~')) p = path.join(require('os').homedir(), p.slice(1));
    return path.isAbsolute(p) || !root ? p : path.join(root, p);
}

// VizC's own folder, the one that holds runtime\vizrt.c and lib: the vizc.root setting, VIZC_RUNTIME, a folder at or
// above the file, or the folder of vizcomp on the PATH or up to five above it (as vizcomp's findRuntime looks).
function vizcRoot(fromDir) {
    const set = settings().get('root');
    if (set) return settingPath(set);
    if (process.env.VIZC_RUNTIME) return path.dirname(path.dirname(path.resolve(process.env.VIZC_RUNTIME)));
    const holdsRuntime = (d) => isFile(path.join(d, 'runtime', 'vizrt.c'));
    for (let d = fromDir; ; d = path.dirname(d)) {
        if (holdsRuntime(d)) return d;
        if (d === path.dirname(d)) break;
    }
    for (const dir of (process.env.PATH || '').split(path.delimiter)) {
        if (!dir || !['vizcomp.exe', 'vizcomp'].some((n) => isFile(path.join(dir, n)))) continue;
        let d = dir;
        for (let i = 0; i < 5; ++i, d = path.dirname(d)) {
            if (holdsRuntime(d)) return d;
            if (d === path.dirname(d)) break;
        }
    }
    return '';
}

// The paths in a field (`imports` or `sources`) of a .vzp file, from every target in it: values separated by commas or
// spaces, "quoted" or not, relative to the file's folder, with $(NAME) from the file's variables, VIZC, or the environment.
function vzpPaths(file, root, field) {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch { return []; }
    text = text.replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/"[^"\n]*"|\/\/[^\n]*/g, (m) => (m[0] === '"' ? m : ' '));
    const values = (list) => (list.match(/"[^"\n]*"|[^\s,"]+/g) || []).map((v) => v.replace(/^"|"$/g, ''));
    const vars = {};
    for (const m of text.matchAll(/(?:^|[;{}\n])\s*([A-Za-z_]\w*)\s*(\??=)([^;]*);/g)) {
        if (m[1] === field) continue;
        vars[m[1]] = { values: values(m[3]), onlyIfUnset: m[2] === '?=' };
    }
    const expand = (s, depth) => s.replace(/\$\(([^)]*)\)/g, (all, name) => {
        if (depth > 50) return all;
        if (name === 'VIZC') return root || all;
        const env = process.env[name];
        const v = vars[name];
        if (v && !(v.onlyIfUnset && env)) return v.values.map((x) => expand(x, depth + 1)).join(' ');
        return env || all;
    });
    const dir = path.dirname(file);
    const found = [];
    for (const m of text.matchAll(new RegExp(`\\b${field}\\s*=([^;]*);`, 'g')))
        for (const v of values(m[1])) {
            const p = expand(v, 0);
            if (!p.includes('$(')) found.push(path.resolve(dir, p));
        }
    return found;
}

// The -I folders of every project seen so far. An engine's files import each other through the -I folders of the project
// that uses the engine, whose .vzp isn't above them.
const knownDirs = new Set();

// The -I folders for a file: the vizc.importPaths setting, the imports of .vzp files at and above its folder, then those
// of the workspace's and other known projects.
function importDirs(fromDir, root) {
    const dirs = (settings().get('importPaths') || []).map(settingPath);
    const addProjects = (d) => {
        let names = [];
        try { names = fs.readdirSync(d).filter((n) => n.toLowerCase().endsWith('.vzp')); } catch { }
        for (const n of names) {
            for (const p of vzpPaths(path.join(d, n), root, 'imports')) {
                dirs.push(p);
                knownDirs.add(p);
            }
        }
    };
    for (let d = fromDir; ; d = path.dirname(d)) {
        addProjects(d);
        if (d === path.dirname(d)) break;
    }
    for (const w of vscode.workspace.workspaceFolders || []) addProjects(w.uri.fsPath);
    return [...new Set([...dirs, ...knownDirs])];
}

// VizC's folder and the -I folders for files in a folder, kept for a few seconds: reading a file's imports, and theirs,
// asks for them hundreds of times.
const searched = new Map();
function searchFolders(dir) {
    let s = searched.get(dir);
    if (!s || Date.now() - s.when > 3000) {
        const root = vizcRoot(dir);
        s = { when: Date.now(), root, dirs: importDirs(dir, root) };
        searched.set(dir, s);
    }
    return s;
}

function resolveImport(importPath, fromFile) {
    if (path.isAbsolute(importPath)) return isFile(importPath) ? importPath : '';
    const dir = path.dirname(fromFile);
    const here = path.join(dir, importPath);
    if (isFile(here)) return here;
    const { root, dirs } = searchFolders(dir);
    const tries = dirs.map((d) => path.join(d, importPath));
    if (root) tries.push(path.join(root, 'lib', importPath));
    return tries.find(isFile) || '';
}

// The import on a line, if the position is on it: its path and the range of the quoted text.
function importAt(document, position) {
    const line = document.lineAt(position.line).text;
    const m = IMPORT.exec(line);
    if (!m) return null;
    const start = line.indexOf('"', line.indexOf('import'));
    const range = new vscode.Range(position.line, start, position.line, start + m[1].length + 2);
    const statement = new vscode.Range(position.line, line.search(/\S/), position.line, range.end.character);
    return statement.contains(position) ? { path: m[1], range } : null;
}

// ---------------------------------------------------------------- names

const index = new Index(resolveImport, (file) => {
    const open = (vscode.workspace.textDocuments || []).find((d) => d.isDirty && d.uri.scheme === 'file' && fileKey(d.uri.fsPath) === fileKey(file));
    return open ? { text: open.getText(), version: open.version } : null;
}, () => knownDirs.size);

// The files that a full path stands for, with * and ? in its names.
function glob(pattern) {
    const { root } = path.parse(pattern);
    let found = [root];
    for (const part of pattern.slice(root.length).split(/[\\/]/).filter(Boolean)) {
        if (!/[*?]/.test(part)) {
            found = found.map((d) => path.join(d, part));
            continue;
        }
        const name = new RegExp('^' + part.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*').replace(/\?/g, '.') + '$', 'i');
        found = found.flatMap((d) => {
            try { return fs.readdirSync(d).filter((n) => name.test(n)).sort().map((n) => path.join(d, n)); } catch { return []; }
        });
    }
    return found.filter(isFile);
}

const isVc = (p) => p.toLowerCase().endsWith('.vc');

// The .vc sources of the .vzp projects at and above a folder.
function projectSources(fromDir) {
    const found = [];
    for (let d = fromDir; ; d = path.dirname(d)) {
        let names = [];
        try { names = fs.readdirSync(d).filter((n) => n.toLowerCase().endsWith('.vzp')); } catch { }
        for (const n of names) found.push(...vzpPaths(path.join(d, n), vizcRoot(d), 'sources').filter(isVc).flatMap(glob));
        if (d === path.dirname(d)) break;
    }
    return found;
}

// Gives the position of an offset in a file's text. The file needn't be open.
function positions(file) {
    if (!file.lines) {
        file.lines = [0];
        for (let i = file.text.indexOf('\n'); i >= 0; i = file.text.indexOf('\n', i + 1)) file.lines.push(i + 1);
    }
    return (offset) => {
        let low = 0, high = file.lines.length - 1;
        while (low < high) {
            const mid = (low + high + 1) >> 1;
            if (file.lines[mid] <= offset) low = mid; else high = mid - 1;
        }
        return new vscode.Position(low, offset - file.lines[low]);
    };
}

function nameRange(file, d) {
    const at = positions(file);
    return new vscode.Range(at(d.at), at(d.at + (d.kind === 'operator' ? 'operator' : d.name).length));
}

function symbolKind(d) {
    const K = vscode.SymbolKind;
    return {
        struct: K.Struct, union: K.Struct, interface: K.Interface, enum: K.Enum, entry: K.EnumMember, typedef: K.Class, functype: K.Class,
        function: K.Function, operator: K.Operator, method: K.Method, field: K.Field,
    }[d.kind] || K.Variable;
}

const names = {
    provideDefinition(document, position) {
        const file = document.uri.fsPath;
        return index.definitions(file, document.offsetAt(position), () => projectSources(path.dirname(file)))
            .map((f) => new vscode.Location(vscode.Uri.file(f.file.path), nameRange(f.file, f.declaration)));
    },
    provideDocumentSymbols(document) {
        const file = document.uri.scheme === 'file' && index.file(document.uri.fsPath);
        if (!file) return [];
        const at = positions(file);
        const symbol = (d) => {
            const s = new vscode.DocumentSymbol(d.name, '', symbolKind(d), new vscode.Range(at(d.start), at(d.end)), nameRange(file, d));
            s.children = (d.members || []).map(symbol);
            return s;
        };
        return file.declarations.map(symbol);
    },
    // From what the open .vc files and the workspace's projects import. VS Code sorts them by how well they match.
    provideWorkspaceSymbols(query) {
        if (!query) return [];
        const files = vscode.workspace.textDocuments.filter((d) => d.languageId === 'vizc' && d.uri.scheme === 'file').map((d) => d.uri.fsPath);
        for (const w of vscode.workspace.workspaceFolders || []) files.push(...projectSources(w.uri.fsPath));
        const letters = query.toLowerCase();
        const matches = (name) => { // has the letters, in order
            let n = 0;
            for (const c of name.toLowerCase()) if (c === letters[n] && ++n === letters.length) return true;
            return false;
        };
        return index.reach(files).flatMap((file) => file.declarations.flatMap((d) => [d, ...d.members]).filter((d) => matches(d.name))
            .map((d) => new vscode.SymbolInformation(d.name, symbolKind(d), d.parent ? d.parent.name : '',
                new vscode.Location(vscode.Uri.file(file.path), nameRange(file, d)))));
    },
};

// ---------------------------------------------------------------- opening a .vzp project

function tabFile(tab) {
    return tab.input instanceof vscode.TabInputText && tab.input.uri.scheme === 'file' ? tab.input.uri.fsPath : '';
}
const allTabs = () => vscode.window.tabGroups.all.flatMap((g) => g.tabs);
const isVzpTab = (tab) => tabFile(tab).toLowerCase().endsWith('.vzp');

// Opens a project's folder and the .vzp, unless this window has the folder already. A window that's in use is left as it
// was, without the .vzp; an empty one becomes the project's.
async function openProject(vzp) {
    const uri = vscode.Uri.file(vzp);
    if (vscode.workspace.getWorkspaceFolder(uri)) return;
    const here = allTabs().filter((t) => fileKey(tabFile(t)) === fileKey(vzp));
    const inUse = !!vscode.workspace.workspaceFolders || allTabs().some((t) => t.isDirty || (tabFile(t) && !here.includes(t)));
    if (inUse) await vscode.window.tabGroups.close(here.filter((t) => !t.isDirty));
    await vscode.commands.executeCommand('vscode.openFolder', vscode.Uri.file(path.dirname(vzp)),
        { forceNewWindow: inUse, forceReuseWindow: !inUse, filesToOpen: [uri] });
}

let opening = Promise.resolve(); // one project at a time
function queueProject(vzp) {
    opening = opening.then(() => openProject(vzp)).catch((e) => vscode.window.showErrorMessage(`VizC: can't open ${vzp}: ${e.message || e}`));
    return opening;
}

function activateProjects(context) {
    const automatic = () => settings().get('openProjectFolder');
    context.subscriptions.push(
        vscode.window.tabGroups.onDidChangeTabs((e) => {
            if (automatic()) for (const t of e.opened.filter(isVzpTab)) queueProject(tabFile(t));
        }),
        vscode.commands.registerCommand('vizc.openProject', async (uri) => {
            const editor = vscode.window.activeTextEditor;
            if (!uri && editor && editor.document.fileName.toLowerCase().endsWith('.vzp')) uri = editor.document.uri;
            if (!uri) [uri] = await vscode.window.showOpenDialog({ filters: { 'VizC project': ['vzp'] } }) || [];
            if (uri) await queueProject(uri.fsPath);
        }));
    // The .vzp whose opening started the extension.
    const tab = vscode.window.tabGroups.activeTabGroup.activeTab;
    if (tab && isVzpTab(tab) && automatic()) queueProject(tabFile(tab));
}

function activate(context) {
    activateProjects(context);
    const selector = { language: 'vizc' };
    context.subscriptions.push(vscode.languages.registerDefinitionProvider(selector, {
        provideDefinition(document, position) {
            if (document.uri.scheme !== 'file') return null;
            const imp = importAt(document, position);
            if (!imp) return names.provideDefinition(document, position);
            const file = resolveImport(imp.path, document.uri.fsPath);
            if (!file) return null;
            const top = new vscode.Range(0, 0, 0, 0);
            return [{ originSelectionRange: imp.range, targetUri: vscode.Uri.file(file), targetRange: top, targetSelectionRange: top }];
        },
    }), vscode.languages.registerDocumentSymbolProvider(selector, names), vscode.languages.registerWorkspaceSymbolProvider(names));
}

function deactivate() { }

module.exports = { activate, deactivate, resolveImport, projectSources, index };
