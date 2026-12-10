# Plan 2: crash reports

**Goal:** a crash never exits silently. It prints what happened, on which thread, and the VIZC call stack
with file and line, without needing a PDB or extra DLLs.

```
vizc: access violation reading 0x0 in thread 'job worker 2'
  at Node.find      list.vc(23,9)
  at List.remove    list.vc(41,5)
  at main          list.vc(88,3)
```

## Design
- **Function and line table.** vizcomp emits a constant table into the exe: for each function, its start
  address (`ptr @fn`), its VIZC name and a compact list of (code offset → line, column) entries. The code
  offsets come from labels placed at each statement (`blockaddress` or a per-statement call-site index);
  if exact offsets are awkward, function-level granularity plus the return-address line from the table of
  call sites is enough for a first version. The same table backs `stacktrace()` from plan 3.
- **Stack walking.** `RtlCaptureStackBackTrace` (kernel32/ntdll, no dbghelp) gives return addresses;
  each is looked up in the table (binary search by address).
- **Handler.** `AddVectoredExceptionHandler` in the runtime start-up catches access violations, divide by
  zero, stack overflow (handled on a guard: `SetThreadStackGuarantee` so there's room to report),
  illegal instructions and `int3` outside a debugger. It prints the report, then exits with code 4 (crash),
  keeping 3 for VIZC checks.
- The report includes the thread's `thread_context` index and name.
- **Minidump (debug builds).** Load `dbghelp.dll` dynamically and call `MiniDumpWriteDump` to write
  `<exe>.dmp`, which Visual Studio opens with plan 1's PDB.
- Release builds keep the handler (it costs nothing until a crash) but can leave out line numbers if the
  table size matters; a `--no-crash-report` option turns it off.

## Tests
- Run tests that crash on purpose (null rawptr read, divide by zero, deep recursion) and match the
  report's first lines and exit code 4.
- A crash on a worker thread names that thread.

## Open questions
- Line-level precision needs per-statement code offsets; start with function names plus call-site lines.
- Exceptions in C code (SDL) show the C frames as `?? (SDL3.dll+0x1234)`.

**Effort:** about a day.
