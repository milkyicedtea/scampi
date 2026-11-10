# Crash reporter

## Done

- [x] POSIX handlers for `SIGSEGV`, `SIGABRT`, `SIGFPE`, `SIGILL`, `SIGBUS`;
      uncaught C++ exceptions (`std::terminate`); Qt fatal messages
      (`qInstallMessageHandler`).
- [x] Report with version, Qt/platform, signal/exception, fault address, last
      Qt message and backtrace, written to `<data>/Scampi/crashes` (last 20
      kept) before the process dies.
- [x] Detached second Scampi instance (`--crash-dialog <report> -- <args…>`)
      shows `CrashDialog`: report, «Copia errore», «Riavvia Scampi»,
      «Apri cartella», «Chiudi».
- [x] Dialog follows the app theme; restart reuses the original arguments.
- [x] Suppressed under a debugger or with `SCAMPI_NO_CRASH_DIALOG=1` (report is
      still written).
- [x] Repeated crashes keep working: the dialog child clears the signal mask
      inherited from the crashing handler, and install unblocks fatal signals.
- [x] Windows: unhandled exception filter, pure-virtual call and invalid CRT
      parameter handlers, raw stack addresses.

## Next

- [ ] Symbolize Windows stacks with DbgHelp/PDBs.
- [ ] Optional "send report" action once there is an issue endpoint.
