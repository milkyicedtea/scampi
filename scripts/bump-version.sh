#!/usr/bin/env bash
# Set the release version everywhere it is pinned: the workspace Cargo.toml,
# CMakeLists.txt, the desktop app's SCAMPI_VERSION, both PKGBUILDs and the
# workspace entries in Cargo.lock. The release workflows reject a tag whose
# version differs from Cargo.toml or CMakeLists.txt.
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

usage() {
    cat <<'EOF'
Usage: scripts/bump-version.sh <major|minor|patch|X.Y.Z>

  major, --major    X.Y.Z -> (X+1).0.0
  minor, --minor    X.Y.Z -> X.(Y+1).0
  patch, --patch    X.Y.Z -> X.Y.(Z+1)
  X.Y.Z, vX.Y.Z     set that exact version
EOF
}

if [ $# -ne 1 ]; then
    usage >&2
    exit 1
fi

cur=$(grep -m1 '^version' Cargo.toml | cut -d'"' -f2)
IFS=. read -r major minor patch <<< "$cur"

case "${1#--}" in
    -h | help) usage; exit 0 ;;
    major) new="$((major + 1)).0.0" ;;
    minor) new="$major.$((minor + 1)).0" ;;
    patch) new="$major.$minor.$((patch + 1))" ;;
    *)
        new="${1#v}"
        if ! [[ $new =~ ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$ ]]; then
            echo "bump-version: expected major, minor, patch or X.Y.Z, got '$1'" >&2
            exit 1
        fi
        ;;
esac

if [ "$new" = "$cur" ]; then
    echo "bump-version: already at $cur" >&2
    exit 1
fi

# The first `version =` line is [workspace.package]; the crates inherit it.
sed -i "0,/^version = \".*\"/s//version = \"$new\"/" Cargo.toml
sed -i -E "s/^(project\(Scampi VERSION )[0-9.]+/\1$new/" CMakeLists.txt
sed -i -E "s/^(#define SCAMPI_VERSION \")[^\"]*/\1$new/" apps/desktop/main.cpp
sed -i -e "s/^pkgver=.*/pkgver=$new/" -e "s/^pkgrel=.*/pkgrel=1/" \
    packaging/arch/PKGBUILD packaging/aur/PKGBUILD

# sed succeeds without a match, so confirm every file actually moved.
check() {
    if ! grep -qE "$1" "$2"; then
        echo "bump-version: $2 was not updated to $new" >&2
        exit 1
    fi
}
check "^version = \"$new\"$" Cargo.toml
check "^project\(Scampi VERSION $new " CMakeLists.txt
check "^#define SCAMPI_VERSION \"$new\"$" apps/desktop/main.cpp
check "^pkgver=$new$" packaging/arch/PKGBUILD
check "^pkgver=$new$" packaging/aur/PKGBUILD

cargo update --workspace --offline --quiet

echo "$cur -> $new"
echo "Next: commit as 'chore(release): v$new', merge to main, tag v$new on main."
