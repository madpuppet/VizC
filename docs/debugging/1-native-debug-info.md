# Plan 1: native debug info (PDB + natvis)

**Status: built** (see the README's Debugging section). How it turned out, where it differs from the plan below:
- `src/DebugInfo.cpp`. Locations come from marker lines that `emitStmt` writes into the function body
  (`  ;@dbg !N`); when a function is finished they're removed and every instruction gets the location of the marker
  before it, so no emitting code knows about debug info. Each `{ }` block is a `DILexicalBlock`.
- The language is `DW_LANG_C99`. References are `DW_TAG_reference_type` (debuggers show the object). `this` and a
  lambda's `captures` (its capture block as a struct) are kept in a stack slot so they show at `-O0`.
- Type names natvis matches: `string`, `array<T>`, `hashtable<T>` (slots are `hashtable<T>.slot`: hash, used,
  item), `pointer`, `function<Name>`, `mutex`, `semaphore`; a `thread` is a pointer to the runtime's
  `vizc_thread_rec`, whose full type comes from the runtime's own debug info. Atomics are typedefs of their value.
- `-g` / `-g0`; `--debug` implies `-g`. With `-g`, `/OPT:ICF` is off (folded functions confuse breakpoints).
- Tests: `tests/debugger/*.vc` run under cdb from `tests/run_tests.ps1` (skipped without cdb), plus a check that
  only `-g` or `--debug` writes a PDB. The `--debug` tests in `tests/run` all build with debug info.

**Goal:** debug a VIZC program at the source level in Visual Studio, VS Code (C++ debugger, `cppvsdbg`)
and WinDbg: breakpoints on `.vc` lines, stepping, call stacks, locals, parameters, watch windows and
every thread, with VIZC types shown readably.

## Design

### Compiler (IrGen)
- Emit LLVM debug metadata alongside the IR:
  - `!llvm.dbg.cu` with a `DICompileUnit` (language `DW_LANG_C` or a custom id, producer "vizcomp"),
    `DIFile` per source file (the import list already gives every file an index).
  - Module flags: `"CodeView", i32 1`, `"Debug Info Version", i32 3`.
  - A `DISubprogram` per function, method and lambda (`linkageName` = the IR name, `name` = the VIZC
    spelling, e.g. `Node.find`).
  - A `!dbg !DILocation(line, column, scope)` on every instruction that comes from a statement or
    expression. `SourceLoc` already carries file, line and column; IrGen needs a "current location" that
    each emitted instruction picks up.
  - `DILexicalBlock` for nested blocks so shadowed locals resolve correctly.
  - `llvm.dbg.declare` for every local alloca and parameter (`DILocalVariable`).
- Types (`DIType`):
  - numbers, bool, rawptr and typedefs (`DIDerivedType` typedef, so the debugger shows `SDL_Window`),
  - enums (`DICompositeType` enumeration with the underlying type),
  - structs and unions (`DW_TAG_structure_type` / `DW_TAG_union_type`, members at their offsets),
  - references as pointers to the target type,
  - static arrays as `DW_TAG_array_type`,
  - string / `array<T>` / hashtable / `pointer` / function values / thread / mutex / semaphore /
    atomics as named structs with their real layout (`vizc.arr` = size, capacity, data) so natvis can
    find them by name.
- Global variables: `DIGlobalVariableExpression` attached to each global.

### Driver (main.cpp)
- `-g` turns debug info on. `--debug` implies `-g`. Release builds stay without debug info unless `-g`
  is given.
- clang: `-g -gcodeview`; linker: `/DEBUG` (and `/PDB:<exe>.pdb`), plus `/NATVIS:vizc.natvis`.
- The runtime (`vizrt.c`) is compiled with `-g` too when `-g` is on, so stepping into it works.

### natvis (`runtime/vizc.natvis`, embedded with `/NATVIS`)
- `string`: shown as text (`data,[size]s8`), expandable to size/capacity.
- `array<T>`: `[size]` with `ArrayItems` over `data`.
- hashtable: the occupied slots as items.
- `pointer`: the target's type name (from its reflect_type) and the object.
- function values: inline capture vs heap capture, the action function's symbol.
- mutex: owner index and count; semaphore: count; thread: index, name, running.

## Steps
1. Locations only (`DISubprogram` + `DILocation`), so breakpoints and stepping work. Verify in cdb/WinDbg.
2. Locals, parameters and globals with basic types.
3. Structs, unions, enums, typedefs, static arrays, references.
4. The VIZC built-in types as named structs, and the natvis file.
5. Lambdas (the `%env` capture block as a struct), methods (`this`), threads.

## Tests
- IR checks in the test runner: a `-g` build of every `tests/run` program must still link, and
  `llc`/`clang` must accept the IR with `-verify`.
- A scripted debugger test where cdb is available: `cdb -c "bp `file.vc:12`; g; dv; q"` and compare the
  locals with expected output.
- Release builds without `-g` must produce byte-identical exes to before.

## Risks / open questions
- Every IrGen path that emits instructions needs a location; missing ones make stepping jumpy rather
  than wrong. Debug-location verification (`-verify-debug-info`) will catch inlined-call issues.
- Optimised builds (`-O2 -g`) will show optimised-away locals; that's normal.
- The language id: CodeView has no VIZC id; using C is fine for VS and WinDbg.

**Effort:** a few days.
