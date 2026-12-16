// Go to Definition on import "file.vc";: F12, Ctrl+click, or right-click > Go to Definition opens the imported file.
// The file is found the way vizcomp finds it (vizcomp/src/main.cpp, loadImports): next to the importing file, then in
// each -I folder, then in VizC's lib folder. The -I folders are the `imports` of .vzp project files in the importing
// file's folder and the folders above it, and the vizc.importPaths setting. Plain JavaScript with no dependencies, so
// install.ps1 still packs the extension without Node.
'use strict';
const vscode = require('vscode');
const fs = require('fs');
const path = require('path');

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

// The `imports` folders of a .vzp file, from every target in it: values separated by commas or spaces, "quoted" or
// not, relative to the file's folder, with $(NAME) from the file's variables, VIZC, or the environment.
function vzpImports(file, root) {
    let text;
    try { text = fs.readFileSync(file, 'utf8'); } catch { return []; }
    text = text.replace(/\/\*[\s\S]*?\*\//g, ' ').replace(/"[^"\n]*"|\/\/[^\n]*/g, (m) => (m[0] === '"' ? m : ' '));
    const values = (list) => (list.match(/"[^"\n]*"|[^\s,"]+/g) || []).map((v) => v.replace(/^"|"$/g, ''));
    const vars = {};
    for (const m of text.matchAll(/(?:^|[;{}\n])\s*([A-Za-z_]\w*)\s*(\??=)([^;]*);/g)) {
        if (m[1] === 'imports') continue;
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
    for (const m of text.matchAll(/\bimports\s*=([^;]*);/g))
        for (const v of values(m[1])) {
            const p = expand(v, 0);
            if (!p.includes('$(')) found.push(path.resolve(dir, p));
        }
    return found;
}

// The -I folders for a file: the vizc.importPaths setting, then the imports of .vzp files at and above its folder.
function importDirs(fromDir, root) {
    const dirs = (settings().get('importPaths') || []).map(settingPath);
    for (let d = fromDir; ; d = path.dirname(d)) {
        let names = [];
        try { names = fs.readdirSync(d).filter((n) => n.toLowerCase().endsWith('.vzp')); } catch { }
        for (const n of names) dirs.push(...vzpImports(path.join(d, n), root));
        if (d === path.dirname(d)) break;
    }
    return [...new Set(dirs)];
}

function resolveImport(importPath, fromFile) {
    if (path.isAbsolute(importPath)) return isFile(importPath) ? importPath : '';
    const dir = path.dirname(fromFile);
    const here = path.join(dir, importPath);
    if (isFile(here)) return here;
    const root = vizcRoot(dir);
    const tries = importDirs(dir, root).map((d) => path.join(d, importPath));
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

function activate(context) {
    const selector = { language: 'vizc' };
    context.subscriptions.push(vscode.languages.registerDefinitionProvider(selector, {
        provideDefinition(document, position) {
            const imp = importAt(document, position);
            if (!imp || document.uri.scheme !== 'file') return null;
            const file = resolveImport(imp.path, document.uri.fsPath);
            if (!file) return null;
            const top = new vscode.Range(0, 0, 0, 0);
            return [{ originSelectionRange: imp.range, targetUri: vscode.Uri.file(file), targetRange: top, targetSelectionRange: top }];
        },
    }));
}

function deactivate() { }

module.exports = { activate, deactivate, resolveImport };
