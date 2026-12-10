# Plan 4: live inspector

**Goal:** look inside a VIZC program while it runs: its threads, globals and heap objects, browsed and
watched through reflection, with the option to pause and resume. This is the "runtime visualisation"
side of VIZC, and something general-purpose debuggers don't do naturally.

## What it shows
- **Threads:** every thread_context (index, name, OS id), whether it's running, sleeping, or waiting on
  a mutex or semaphore (and which one, and who holds it), and its call stack (via plan 2's table).
- **Globals:** every global with its value, expandable through reflection.
- **Heap:** every live `new` object, grouped by type ("37 Node, 1 List"), with where it was made. An
  object graph view follows reference fields and pointers.
- **Watches:** pin any value and see it update.
- **Control:** pause all threads at a safe point, step a frame, resume.

## Design
- **Data the runtime needs:**
  - a table of globals (name, address, reflect_type), emitted by vizcomp;
  - the reflect_type of every `new` object in its debug header (today it records the type name);
  - a registry of live thread contexts (the runtime already creates them) plus "waiting on" fields set
    by mutex/semaphore/join waits.
- **Transport:** in debug builds (or with `--inspect`), the runtime starts an inspector thread that
  serves a named pipe `\\.\pipe\vizc-<pid>`. The protocol is small JSON messages: `list_threads`,
  `list_globals`, `heap_summary`, `read(addr, type_id, depth)`, `pause`, `resume`, `watch(addr, type_id)`.
  Values are serialised through reflection, the same walk as `dump()`.
- **Pausing:** `SuspendThread` on every VIZC thread except the inspector, then read memory safely; or a
  cooperative safe-point flag checked at loop back-edges in `--inspect` builds (safer for reading
  strings and arrays mid-update).
- **Viewer:** either a VIZC + SDL3 program (dogfooding the language) or a local web page served by a
  small bridge. Start with a console viewer (`vizc-inspect <pid>`) for the protocol, then a graphical one.

## Steps
1. Reflection-typed heap headers and the globals table; `heap_summary()` callable from VIZC.
2. The pipe server with read-only queries; console viewer.
3. Thread states and waits.
4. Pause/resume and watches.
5. Graphical viewer with an object-graph view.

## Risks
- Reading memory while other threads change it can show torn values; the safe-point pause solves this
  for paused views, and live views accept it.
- The inspector thread must not take locks the program holds.

**Effort:** a project of its own, one to two weeks for a useful first version.
