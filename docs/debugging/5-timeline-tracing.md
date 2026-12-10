# Plan 5: timeline tracing

**Goal:** see what every thread did over time: function and job spans, lock and semaphore waits, joins,
as a timeline per thread. Mainly for tuning the job system and finding lock contention.

## Design
- `--trace` build option. The runtime gives each thread a ring buffer of events
  `{ u64 timestamp (QueryPerformanceCounter), u32 name id, u8 kind (begin/end/instant/wait) }`.
- What gets recorded:
  - `trace("name") { ... };` blocks written by the programmer;
  - job begin/end in `jobs.vc` (named by the job group or a label);
  - mutex lock waits that actually block, semaphore waits, `join` waits, `sleep_ms`;
  - optionally every function entry/exit with `--trace=functions` (expensive, for short runs).
- At exit (or when `trace_flush()` is called), the runtime writes `<exe>.trace.json` in Chrome trace
  event format, which opens in Perfetto (ui.perfetto.dev) or `chrome://tracing`. Each thread is a row named
  by its thread_context name.
- Builds without `--trace` compile `trace` blocks to nothing.

## Tests
- A traced run of the jobs test produces valid JSON with one row per worker and the expected number
  of job spans.
- A contended mutex produces wait events.

**Effort:** two to three days.
