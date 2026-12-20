// What's declared in .vc files, and which declaration a name in one stands for: for Go to Definition, the outline and
// Go to Symbol in extension.js. It reads declarations the way vizcomp/src/Parser.cpp does, and works out the types of
// simple expressions, so a.b finds the b of a's struct. It isn't a compiler: it doesn't choose between overloads, and
// where it can't tell a type, it gives every field and method with the name.
'use strict';
const fs = require('fs');

const fileKey = (p) => (process.platform === 'win32' ? p.toLowerCase() : p);

// Words that can come before a name without being its type.
const NOT_TYPES = new Set(('return extern this if elif else true false iterate countup countdown while struct union interface enum ' +
    'function typedef nullptr new delete switch case default break continue cast operator import step lock volatile').split(' '));
const BUILT_IN = /^(?:[iu](?:8|16|32|64)|f32|f64|bool|string)$/;
const LOOPS = new Set(['iterate', 'countup', 'countdown']);

// Names, numbers and single characters of punctuation, as { t: text, at: offset }. Comments are left out, and a string
// or character is one '"'.
function tokenize(text) {
    const tokens = [];
    const pattern = /\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$)|"(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*'?|[A-Za-z_]\w*|\d(?:\w|\.(?=\d))*|[^\s]/g;
    for (let m; (m = pattern.exec(text));) {
        const t = m[0];
        if (t.startsWith('//') || t.startsWith('/*')) continue;
        tokens.push({ t: t[0] === '"' || t[0] === "'" ? '"' : t, at: m.index });
    }
    return tokens;
}

const isName = (token) => !!token && /^[A-Za-z_]/.test(token.t);
const OPEN = { '(': ')', '[': ']', '{': '}', '<': '>' };
const CLOSE = { ')': '(', ']': '[', '}': '{', '>': '<' };
const has = (map, key) => Object.prototype.hasOwnProperty.call(map, key);

// The index of the token that closes the bracket at i, or the last token's.
function closing(tokens, i) {
    const open = tokens[i].t, close = OPEN[open];
    let depth = 0;
    for (let k = i; k < tokens.length; ++k) {
        if (tokens[k].t === open) ++depth;
        else if (tokens[k].t === close && --depth === 0) return k;
    }
    return tokens.length - 1;
}

// The index of the token that opens the bracket closed at i, or -1.
function opening(tokens, i) {
    const close = tokens[i].t, open = CLOSE[close];
    let depth = 0;
    for (let k = i; k >= 0; --k) {
        if (tokens[k].t === close) ++depth;
        else if (tokens[k].t === open && --depth === 0) return k;
    }
    return -1;
}

// A type at i, such as array<Item, 4>: { name, args, next } with the index after it (and after any &), or null.
function readType(tokens, i) {
    while (tokens[i] && tokens[i].t === 'volatile') ++i;
    if (!isName(tokens[i])) return null;
    const type = { name: tokens[i++].t, args: [] };
    if (tokens[i] && tokens[i].t === '<') {
        const end = closing(tokens, i);
        for (let k = i + 1; k < end;) {
            const arg = readType(tokens, k);
            if (arg) type.args.push(arg);
            k = arg ? arg.next : k + 1;
            while (k < end && tokens[k].t !== ',') ++k;
            ++k;
        }
        i = end + 1;
    }
    while (tokens[i] && tokens[i].t === '&') ++i;
    type.next = i;
    return type;
}

// ---------------------------------------------------------------- declarations

// The index of the ; that ends the statement at i, or of a } that closes what it's in.
function statementEnd(tokens, i) {
    for (; i < tokens.length; ++i) {
        const t = tokens[i].t;
        if (t === ';' || t === '}') return i;
        if (t === '(' || t === '[' || t === '{') i = closing(tokens, i);
    }
    return tokens.length - 1;
}

// The index after the , or the end of the list item at i.
function nextItem(tokens, i, end) {
    while (i < end && tokens[i].t !== ',') i = '([{'.includes(tokens[i].t) ? closing(tokens, i) + 1 : i + 1;
    return i + 1;
}

function readParams(tokens, i, end) {
    const params = [];
    while (i < end) {
        const type = readType(tokens, i);
        const n = type ? type.next : i;
        if (type && n < end && isName(tokens[n])) params.push({ name: tokens[n].t, kind: 'parameter', at: tokens[n].at, type });
        i = nextItem(tokens, n, end);
    }
    return params;
}

// The declarations from token i to end: { name, kind, at, start, end, type, params, body, members, parent }. kind is
// struct, union, interface, enum, typedef, functype, function, operator or variable, and inside a struct or enum:
// method, field or entry. at, start and end are offsets in the text, of the name and the whole declaration, and body is
// the range of tokens of a function's { }.
function readScope(tokens, i, end, inStruct) {
    const found = [];
    while (i < end) {
        const first = i;
        if (!isName(tokens[i])) { ++i; continue; }
        if (tokens[i].t === 'extern') ++i;
        const word = i < end ? tokens[i].t : '';
        const name = tokens[i + 1];
        let d = null;
        if (word === 'struct' || word === 'union' || word === 'interface' || word === 'enum') {
            if (isName(name)) {
                d = { name: name.t, kind: word, at: name.at, members: [] };
                let k = i + 2;
                while (k < end && tokens[k].t !== '{' && tokens[k].t !== ';') ++k;
                if (k < end && tokens[k].t === '{') {
                    const close = closing(tokens, k);
                    if (word !== 'enum') d.members = readScope(tokens, k + 1, close, true);
                    else for (let e = k + 1; e < close; e = nextItem(tokens, e, close)) {
                        const { t, at } = tokens[e];
                        if (isName(tokens[e])) d.members.push({ name: t, kind: 'entry', at, start: at, end: at + t.length, type: { name: d.name, args: [] } });
                    }
                    for (const m of d.members) m.parent = d;
                    k = close + 1;
                }
                i = k;
            }
        } else if (word === 'typedef') {
            if (isName(name)) d = { name: name.t, kind: 'typedef', at: name.at };
        } else if (word !== 'import') {
            const isFunctionType = word === 'function';
            const type = readType(tokens, isFunctionType ? i + 1 : i);
            const n = type ? type.next : end;
            if (n < end && isName(tokens[n])) {
                const isOperator = tokens[n].t === 'operator';
                let k = n + 1;
                while (isOperator && k < end && tokens[k].t !== '(') ++k;
                d = { name: tokens[n].t, kind: inStruct ? 'field' : 'variable', at: tokens[n].at, type };
                if (isOperator) d.name += tokens.slice(n + 1, k).map((x) => x.t).join('');
                i = n;
                if (k < end && tokens[k].t === '(') {
                    const close = closing(tokens, k);
                    d.kind = isFunctionType ? 'functype' : isOperator ? 'operator' : inStruct ? 'method' : 'function';
                    d.params = readParams(tokens, k + 1, close);
                    i = close + 1;
                    if (i < end && tokens[i].t === '{') {
                        d.body = [i, closing(tokens, i)];
                        i = d.body[1] + 1;
                    }
                }
            }
        }
        // With no ; after a function's }, while it's being written, the next declaration starts there.
        i = d && d.body && !(tokens[i] && tokens[i].t === ';') ? d.body[1] : Math.max(statementEnd(tokens, i), first);
        if (d) {
            d.members = d.members || [];
            d.start = tokens[first].at;
            d.end = Math.max(tokens[i].at + 1, d.at + d.name.length);
            found.push(d);
        }
        ++i;
    }
    return found;
}

const readDeclarations = (tokens) => readScope(tokens, 0, tokens.length, false);

// ---------------------------------------------------------------- files

// Files' declarations, kept until they change. resolveImport(path, fromFile) gives an import's file, or ''. openText(file)
// gives the text of a file with unsaved changes as { text, version }, or null. importsVersion() changes when an import
// might be found somewhere new.
class Index {
    constructor(resolveImport, openText, importsVersion) {
        this.resolveImport = resolveImport;
        this.openText = openText;
        this.importsVersion = importsVersion;
        this.files = new Map();
    }

    // { path, text, declarations, byName, imports }, or null if the file can't be read.
    file(path) {
        const key = fileKey(path);
        const old = this.files.get(key);
        try {
            const open = this.openText(path);
            const stat = open ? null : fs.statSync(path);
            const stamp = `${this.importsVersion()} ${open ? `open ${open.version}` : `${stat.mtimeMs} ${stat.size}`}`;
            if (old && old.stamp === stamp) return old;
            const text = (open ? open.text : fs.readFileSync(path, 'utf8')).replace(/^\uFEFF/, '');
            const file = { path, stamp, text, declarations: readDeclarations(tokenize(text)), byName: new Map() };
            for (const d of file.declarations) {
                if (!file.byName.has(d.name)) file.byName.set(d.name, []);
                file.byName.get(d.name).push(d);
            }
            file.imports = [...text.matchAll(/^[ \t]*import\s+"([^"\n]*)"/gm)].map((m) => this.resolveImport(m[1], path)).filter(Boolean);
            this.files.set(key, file);
            return file;
        } catch {
            this.files.delete(key);
            return null;
        }
    }

    // These files and all they import, nearest first.
    reach(paths) {
        const seen = new Set();
        const found = [];
        const queue = [...paths];
        for (let i = 0; i < queue.length; ++i) {
            const key = fileKey(queue[i]);
            if (seen.has(key)) continue;
            seen.add(key);
            const file = this.file(queue[i]);
            if (!file) continue;
            found.push(file);
            queue.push(...file.imports);
        }
        return found;
    }

    // What the name at an offset of a file stands for: [{ file, declaration }], or an empty array. projectSources() gives
    // the project's source files, searched when nothing that the file imports has the name.
    definitions(path, offset, projectSources) {
        const file = this.file(path);
        if (!file) return [];
        const tokens = tokenize(file.text);
        const i = tokens.findIndex((t) => t.at <= offset && offset <= t.at + t.t.length && isName(t));
        if (i < 0) return [];
        const find = (files) => {
            const resolver = new Resolver(file, tokens, files);
            const found = resolver.resolve(i);
            return found.length || !resolver.unsure ? found : resolver.membersNamed(tokens[i].t);
        };
        const near = find(this.reach([path]));
        return near.length || !projectSources ? near : find(this.reach([path, ...projectSources()]));
    }
}

// ---------------------------------------------------------------- names in a file

const ITEM_METHODS = new Set(['find', 'first', 'last', 'append', 'insert']); // of an array or hashtable, giving an item
const TYPE_KINDS = new Set(['struct', 'union', 'interface', 'enum']);
const MAX_DEPTH = 40;

class Resolver {
    constructor(file, tokens, files) {
        this.file = file;
        this.tokens = tokens;
        this.files = files;
        this.unsure = false; // whether the type of what's before a '.' couldn't be worked out
    }

    top(name) {
        return this.files.flatMap((file) => (file.byName.get(name) || []).map((declaration) => ({ file, declaration })));
    }

    membersNamed(name) {
        return this.files.flatMap((file) => file.declarations.flatMap((d) => d.members)
            .filter((m) => m.name === name).map((declaration) => ({ file, declaration })));
    }

    members(typeName, name) {
        return this.top(typeName).flatMap(({ file, declaration }) =>
            declaration.members.filter((m) => m.name === name).map((m) => ({ file, declaration: m })));
    }

    // The struct or enum, and the function, that token i is in.
    around(i) {
        const { at } = this.tokens[i];
        const inside = (list) => list.find((d) => d.start <= at && at < d.end);
        const outer = inside(this.file.declarations);
        const inner = outer && inside(outer.members);
        return { struct: outer && TYPE_KINDS.has(outer.kind) ? outer : null, func: inner || outer };
    }

    // What the name at token i stands for.
    resolve(i, depth = 0) {
        if (depth > MAX_DEPTH) return [];
        const { tokens } = this;
        const name = tokens[i].t;
        const here = (declaration) => [{ file: this.file, declaration }];
        if (i >= 2 && tokens[i - 1].t === '.' && tokens[i - 2].t !== '.') { // and not the end of a range, 0..count
            const type = this.typeOf(i - 2, depth + 1);
            if (type) return this.members(type.name, name);
            this.unsure = true;
            return [];
        }
        const { struct, func } = this.around(i);
        for (const d of [struct, func]) if (d && d.at === tokens[i].at) return here(d);
        if (func && func.params) {
            const local = func.body && this.local(i, func.body[0], depth);
            const declared = local || func.params.find((p) => p.name === name);
            if (declared) return here(declared);
        }
        const own = struct ? struct.members.filter((m) => m.name === name) : [];
        return own.length ? own.flatMap(here) : this.top(name);
    }

    // The local, loop name or lambda parameter that token i stands for: the nearest before it that's still in scope.
    local(i, from, depth) {
        const { tokens } = this;
        const name = tokens[i].t;
        for (let k = i; k > from; --k) {
            if (tokens[k].t === '}') { // a block that has ended, with its loop's names
                k = opening(tokens, k);
                let s = k;
                while (s > from && !';{}'.includes(tokens[s - 1].t)) --s;
                if (s >= 0 && LOOPS.has(tokens[s].t)) k = s;
                continue;
            }
            if (tokens[k].t !== name) continue;
            const type = this.declaredType(k) || this.loopType(k, depth);
            if (type) return { name, kind: 'local', at: tokens[k].at, type: type.name ? type : null };
        }
        return null;
    }

    // The type of the local or lambda parameter declared at token k, or null if it isn't a declaration.
    declaredType(k) {
        const { tokens } = this;
        let p = k - 1;
        const isReference = p >= 0 && tokens[p].t === '&';
        if (isReference) --p;
        if (p >= 0 && tokens[p].t === '>') p = opening(tokens, p) - 1;
        if (p < 0 || !isName(tokens[p]) || NOT_TYPES.has(tokens[p].t)) return null;
        let b = p - 1;
        if (b >= 0 && tokens[b].t === 'volatile') --b;
        const before = b >= 0 ? tokens[b].t : ';';
        if (!';{}(,:'.includes(before)) return null; // : after a case
        if (isReference && (before === '(' || before === ',')) { // (a & b) is a calculation, unless these are a lambda's parameters
            let nested = 0;
            for (; b >= 0; --b) {
                if (')]}'.includes(tokens[b].t)) ++nested;
                else if ('([{'.includes(tokens[b].t) && nested-- === 0) break;
            }
            if (b < 1 || tokens[b].t !== '(' || tokens[b - 1].t !== ']') return null;
        }
        const type = readType(tokens, p);
        return type && type.next === k ? type : null;
    }

    // The type of the name at token k in iterate<index, item&> items or countup<u8 i> 0..7: {} if it can't be worked
    // out, or null if it isn't one.
    loopType(k, depth) {
        const { tokens } = this;
        let p = k - 1;
        while (p >= 0 && (isName(tokens[p]) || tokens[p].t === ',' || tokens[p].t === '&')) --p;
        if (p < 1 || tokens[p].t !== '<' || !LOOPS.has(tokens[p - 1].t)) return null;
        if (isName(tokens[k - 1])) return { name: tokens[k - 1].t, args: [] }; // a type before the name
        if (tokens[p - 1].t !== 'iterate' || tokens[k - 1].t === '<') return { name: 'i32', args: [] };
        let end = closing(tokens, p) + 1;
        while (end < tokens.length && tokens[end].t !== '{' && tokens[end].t !== ';') {
            end = '(['.includes(tokens[end].t) ? closing(tokens, end) + 1 : end + 1;
        }
        return this.itemType(this.typeOf(end - 1, depth + 1)) || {};
    }

    itemType(type) {
        return (type && (type.name === 'array' || type.name === 'hashtable') && type.args[0]) || null;
    }

    // The type of the expression that ends at token i: a name, a call, an index, or a field or method of one of those.
    typeOf(i, depth) {
        const { tokens } = this;
        if (i < 0 || depth > MAX_DEPTH) return null;
        const { t } = tokens[i];
        if (t === '"') return { name: 'string', args: [] };
        if (t === ']') {
            const open = opening(tokens, i);
            return open > 0 ? this.itemType(this.typeOf(open - 1, depth + 1)) : null;
        }
        if (t === ')') {
            const open = opening(tokens, i);
            if (open < 1) return null;
            const callee = tokens[open - 1];
            if (callee.t === '>') { // cast<T>(value)
                const angle = opening(tokens, open - 1);
                return angle > 0 && tokens[angle - 1].t === 'cast' ? readType(tokens, angle + 1) : null;
            }
            if (!isName(callee) || NOT_TYPES.has(callee.t)) return null;
            if (ITEM_METHODS.has(callee.t) && open >= 3 && tokens[open - 2].t === '.') {
                const item = this.itemType(this.typeOf(open - 3, depth + 1));
                if (item) return item;
            }
            const found = this.resolve(open - 1, depth + 1);
            const type = this.typeFrom(found);
            if (!type || found[0].declaration.params) return type;
            const called = this.top(type.name).find((f) => f.declaration.kind === 'functype'); // a function value
            return called ? called.declaration.type : null;
        }
        if (!isName(tokens[i])) return null;
        if (t === 'this') {
            const { struct } = this.around(i);
            return struct ? { name: struct.name, args: [] } : null;
        }
        if (BUILT_IN.test(t)) return { name: t, args: [] }; // string.format
        return this.typeFrom(this.resolve(i, depth + 1));
    }

    // The type that a name's declarations share, or null. A struct's or enum's own name gives itself (Colour.red).
    typeFrom(found) {
        const types = found.map(({ declaration: d }) => (TYPE_KINDS.has(d.kind) ? { name: d.name, args: [] } : d.type));
        return types.length && types.every((t) => t && t.name === types[0].name) ? types[0] : null;
    }
}

module.exports = { Index, tokenize, readDeclarations, fileKey };
