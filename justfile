# Scampi developer tasks (Rust workspace + Qt desktop).
#
# `just` lists the recipes: fmt, lint, test, build, run, everything, bump, loc,
# duplicates.

set shell := ["bash", "-euo", "pipefail", "-c"]

build_dir := "build"
clang_dir := "build-clang"

# List the recipes.
[private]
default:
    @just --list

# Format the Rust workspace and the Qt sources in place.
fmt:
    cargo fmt --all
    clang-format -i apps/desktop/*.cpp apps/desktop/*.h apps/desktop/*.hpp

# Lint Rust (warnings are errors) and the Qt sources.
lint: configure-clang clazy
    cargo clippy --workspace --all-targets -- -D warnings
    run-clang-tidy -p {{clang_dir}} -j"$(nproc)" -quiet '/apps/desktop/[^/]+\.cpp$'

# Qt-aware checks (clazy level 1) that clang-tidy cannot see. clazy exits 0 on
# warnings, so the log is grepped to make the gate fail.
clazy: configure-clang
    find apps/desktop -maxdepth 1 -name '*.cpp' -print0 \
        | xargs -0 -P"$(nproc)" -n1 clazy-standalone -p {{clang_dir}} -checks=level1 \
        > {{clang_dir}}/clazy.log 2>&1; \
    cat {{clang_dir}}/clazy.log; \
    ! grep -q "warning: " {{clang_dir}}/clazy.log

# Compile database for clang-tidy. It needs a clang configure because Qt's CMake
# adds GCC-only flags (-mno-direct-extern-access) that clang-tidy rejects; the
# real build keeps using GCC.
configure-clang:
    cmake -S . -B {{clang_dir}} -DCMAKE_CXX_COMPILER=clang++ \
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_BUILD_TYPE=Debug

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

# Set the release version in every pinned file: `just bump patch|minor|major|X.Y.Z`.
bump level:
    scripts/bump-version.sh {{quote(level)}}

# Lines of code per file, Rust and C++.
loc:
    bunx --bun cloc crates apps/desktop --include-ext=rs,cpp,h,hpp --by-file

# Rust crates only.
loc-rust:
    bunx --bun cloc crates --include-ext=rs --by-file

# Qt sources only.
loc-cpp:
    bunx --bun cloc apps/desktop --include-ext=cpp,h,hpp --by-file

# Rust and C++ reports back to back.
loc-sep: loc-rust loc-cpp

# Copy-paste report for the Rust crates and the Qt sources.
duplicates:
    bunx --bun jscpd --reporters ai --format "rust,cpp" --min-tokens 100 --min-lines 10 crates apps/desktop
