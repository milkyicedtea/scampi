# Project Rules

## Version Control
For version control practices, see the `COMMIT.md` file.

## Rust

- Fix clippy warnings before committing.
- Keep all struct derives: `Debug`, `Clone`, `Serialize`, `Deserialize`.
- Snake_case for DB columns, camelCase for API responses (via serde rename).
- Logging goes through the `log` crate macros (`log::error!`/`warn!`/`info!`/`debug!`), never `eprintln!`/`println!`. `procelyo_core::system_log` prints everything from `LOG_LEVEL` up on the console and keeps WARN/ERROR in `storage/logs/{system,auth}.log` (~10k lines each, rotated half gzipped) for the superadmin-only «Log di sistema» page: use `warn`/`error` only for what an operator must see, `info` for routine events. Auth events (`procelyo_platform::{auth,two_factor,verification}`, `procelyo_core::guards`) land in the auth channel. Never log secrets: passwords, tokens, OTP codes, API keys, SMTP/OPC UA credentials.

## Process

- When possible (e.g., for non-blocking tasks or tasks that don't depend on each other), using multiple agents is welcome and often recommended to speed up the work.
- Track tasks in `plans/modules/<module>-tasks.md` (whole modules) or `plans/features/<feature>-tasks.md` (cross-cutting features), with progress in the sibling `-progress.md`.
- Use `cargo` from the system itself; never run tests or builds through Docker containers.
- Use the `just` recipes (`just build`, `just test`, `just lint`, `just fmt`, …; `just --list` shows them all) for building, formatting, and verification. Call `cargo`, `cmake`, `ctest`, `clang-tidy`, etc. directly only when no recipe covers the need (e.g. running a single test or a narrower check).
- Never use browser/window testing unless explicitly asked. Verify UI-related behavior through type checks and non-browser/window tests.
- Never start the API or frontend during verification. The developer runs application services.
- No CSS files — inline styles only.
