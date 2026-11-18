# Scampi developer tasks (Rust workspace + Qt desktop).
#
# `just` lists the recipes: fmt, lint, test, build, run, everything, loc,
# duplicates. Only the Rust workspace is formatted/linted: the C++ sources have
# no .clang-format, so there is no formatter to run on them.

set shell := ["bash", "-euo", "pipefail", "-c"]

build_dir := "build"

# List the recipes.
[private]
default:
    @just --list

# Format the Rust workspace in place.
fmt:
    cargo fmt --all

# Lint every workspace target; warnings are errors.
lint:
    cargo clippy --workspace --all-targets -- -D warnings

# Run the Rust tests and the Qt UI tests (offscreen via CTest).
test: build
    cargo test --workspace --all-targets
    ctest --test-dir {{build_dir}} --output-on-failure -R scampi_ui_tests

# Build the desktop app, the CLI and the Qt test binary.
build:
    cmake -S . -B {{build_dir}} -DCMAKE_BUILD_TYPE=Debug
    cmake --build {{build_dir}} --parallel

# Launch the desktop app (needs a display).
run: build
    ./{{build_dir}}/apps/desktop/scampi

# Format, lint and test: the gate to run before committing.
everything: fmt lint test

# Lines of code per file, Rust and C++.
loc:
    bunx --bun cloc crates apps/desktop --include-ext=rs,cpp,h --by-file

# Rust crates only.
loc-rust:
    bunx --bun cloc crates --include-ext=rs --by-file

# Qt sources only.
loc-cpp:
    bunx --bun cloc apps/desktop --include-ext=cpp,h --by-file

# Rust and C++ reports back to back.
loc-sep: loc-rust loc-cpp

# Copy-paste report for the Rust crates and the Qt sources.
duplicates:
    bunx --bun jscpd --reporters ai --format "rust,cpp" --min-tokens 100 --min-lines 10 crates apps/desktop
