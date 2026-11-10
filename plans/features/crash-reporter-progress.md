# Crash reporter — progress

## 2026-11-10

- Qt widgets cannot be shown safely inside a fatal signal handler, so the
  handler writes the report and re-executes the same binary with
  `--crash-dialog <report> -- <original args>`. The child process shows
  `CrashDialog` and can restart the app with its original arguments.
- The signal is re-raised with the default action afterwards: core dumps and
  the 128+N exit status are preserved.
- Verified with a throwaway harness: forced `SIGSEGV` exits 139 and `qFatal`
  exits 134; both produce a report with symbolized frames and a detached dialog
  process with the expected arguments.
- `ui_tests` covers report rendering, summary precedence (`Error:` over
  `Signal:`) and clipboard copy.
- Report path uses `QStandardPaths::GenericDataLocation`, so it lands in the
  same `Scampi` directory as the Rust core's data (`XDG_DATA_HOME` aware).

## 2026-11-10 (repeated crashes)

- The dialog child was forked from inside the signal handler, so it inherited
  the handler's `sa_mask` (all signals blocked); `execve` keeps the mask. Apps
  restarted from the dialog inherited it too, and a blocked `SIGSEGV` bypasses
  the handler entirely: the second crash died with 139 and produced no report
  or window.
- The forked child now clears the mask before `execv`, and
  `installCrashReporter` unblocks the fatal signals it handles. Verified: the
  dialog now has `SigBlk: 0` and dies on `SIGTERM`; repeated crashes and a
  launcher that blocks all signals both produce a report and a dialog.
