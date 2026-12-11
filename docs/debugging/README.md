# Debugging VIZC programs: plans

Five ways to debug a running VIZC program, each saved as a plan that can be picked up on its own.
Numbers match the list discussed on 2026-12-11.

| # | Plan | Status |
|---|------|--------|
| 1 | [Native debug info (PDB + natvis)](1-native-debug-info.md) | being built |
| 2 | [Crash reports](2-crash-reports.md) | planned |
| 3 | [In-language helpers: breakpoint, assert, dump, stacktrace](3-language-helpers.md) | being built |
| 4 | [Live inspector](4-live-inspector.md) | first version built (`--inspect`, `examples/inspector`) |
| 5 | [Timeline tracing](5-timeline-tracing.md) | planned |

Suggested order after 1 and 3: 2 (small, and shares the function/line table with `stacktrace()`), then 5
when threading performance matters, then 4 as its own project.

What already exists: runtime checks that stop with exit code 3 (bounds, empty references, double delete,
mutex misuse), the debug-build leak report for `new`, `print`, and the linker's `.map` file.
