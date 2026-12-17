# Plan 3: in-language debugging helpers

**Status: built** (see the Debugging section of DEVELOPER.md). How it turned out:
- `breakpoint()`, `assert(...)`, `dump(x)` and `stacktrace()` are built-ins in Sema (`checkDebugBuiltin`) unless the
  program has a function of that name; IrGen emits them (`emitDebugBuiltin`); the runtime part is
  `runtime/vizrt_debug.c`.
- `stacktrace()` didn't need plan 2's table: it walks the stack with `RtlCaptureStackBackTrace` and names frames
  with dbghelp.dll, which reads the PDB from plan 1. So it needs `--debug` or `-g`; without a PDB it says so.
  Frames outside `.vc` source (the runtime, the entry point) are left out. The runtime is now compiled with unwind
  tables (`-fasynchronous-unwind-tables`), without which the walk stopped at its first frame.
- `dump` prints `<see #k>` for an object already shown and `<see label>` for the dumped value itself; depth 8,
  100 items. `reflect_member` gained `isRef` and `reflect_type` gained `itemIsRef` (hashtable<T&>), which dump
  needs; `ReflectionType` gained atomic, atomic_flag, mutex, semaphore and thread, and an `atomic<T>`'s itemType is T.
- `assert` in a debug build also stops in an attached debugger before exiting.
- Tests: `tests/run/dump`, `dump_debug`, `assert_fail`, `assert_release`, `stacktrace`, `tests/debugger/breakpoint`,
  and error tests for each built-in's arguments.

**Goal:** small built-ins that make debugging from inside a program easy.

| Built-in | Behaviour |
|---|---|
| `breakpoint();` | Stops in an attached debugger (`int3` / `llvm.debugtrap`). Does nothing when no debugger is attached (checked with `IsDebuggerPresent`). |
| `assert(cond);` / `assert(cond, "msg");` | Debug builds: if `cond` is false, prints `vizc: assert failed at file.vc(l,c): msg` plus the stack, and exits with code 3. Release builds don't evaluate it. |
| `dump(x);` | Prints any value recursively through its reflect_type: field names, nested structs and unions, arrays with indexes, strings quoted, enums by name, references and pointers as an address plus the target (with cycle protection: an object already printed shows as `<see #3>`), function values as their function name. |
| `stacktrace()` | Returns the current call stack as a string (one `at name file(line,col)` per frame), so it can be printed or logged. |

## Design
- `breakpoint` and `assert` are compiler built-ins, so `assert`'s message and location are constant
  and cost nothing in release.
- `dump` is a runtime function taking `(ptr value, ptr reflect_type)`. It walks members, items, entries
  and pointer targets using the existing reflection data. A depth limit (default 8) and a visited set
  keep it finite. `dump(x, depth)` could change the limit. Output format matches `print("{}")` for
  simple values.
- `stacktrace()` needs the function/line table from plan 2. A minimal table (function names and
  address ranges) is enough for a first version; plan 2 adds line precision.

## Tests
- `dump` of nested structs, unions, static and dynamic arrays, strings, enums, hashtables, a linked
  list with a cycle, a `pointer`, and a `new` object.
- `assert` failing in a debug build (exit code 3, message, line) and being skipped in release.
- `breakpoint()` without a debugger is a no-op.
- `stacktrace()` from a nested call lists the callers in order.

**Effort:** about a day.
