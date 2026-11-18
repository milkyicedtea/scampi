#!/usr/bin/env python3
"""Split the bundled terminal color-scheme data into one JSON file per scheme.

The source data is derived from WezTerm's built-in color schemes,
``docs/colorschemes/data.json`` (https://github.com/wezterm/wezterm), which
WezTerm in turn collects from iTerm2-Color-Schemes, Gogh, base16,
terminal.sexy and ef-themes.  See
``apps/desktop/resources/licenses/COLOR-SCHEMES.txt`` for the full provenance
and upstream licenses.

Input: a compact JSON array whose entries have the keys ``name``, ``author``,
``ansi`` (16 hex strings), ``foreground``, ``background`` and ``cursor``.

Output: one file per scheme named after the slug of its display name
(lowercase ASCII, runs of characters outside [a-z0-9] replaced by ``-``,
leading/trailing dashes stripped).  The ``name`` field keeps the display name
exactly.  Files are pretty-printed with the ANSI array on a single line and a
trailing newline.

Seven of the 1001 bundled schemes have names that differ only by case or
punctuation (for example ``Dracula`` and ``Dracula+``), so their plain slugs
collide.  Dropping either scheme would change the registry, so collisions are
resolved deterministically: within a slug group, names are sorted by
lowercase name and then exact name, the first keeps the plain slug and the
rest get ``-2``, ``-3``, ... appended.  The collisions are reported on stderr.
Pass ``--strict-slugs`` to fail instead (empty slugs always fail).

The script never deletes files; remove stale files by hand if schemes are
dropped upstream.  Exit status is non-zero on invalid input, empty slugs, or
duplicate display names.
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path
from typing import NoReturn

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_OUTPUT_DIR = REPO_ROOT / "apps/desktop/resources/color-schemes"

SLUG_RUN = re.compile(r"[^a-z0-9]+")


def slugify(name: str) -> str:
    return SLUG_RUN.sub("-", name.lower()).strip("-")


def fail(message: str) -> NoReturn:
    print(f"split-color-schemes: {message}", file=sys.stderr)
    raise SystemExit(1)


def load_schemes(path: Path) -> list[dict]:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except OSError as error:
        fail(f"cannot read {path}: {error}")
    except json.JSONDecodeError as error:
        fail(f"{path} is not valid JSON: {error}")
    if not isinstance(data, list):
        fail(f"{path} must contain a JSON array")
    return data


def validate(schemes: list[dict], source: Path) -> None:
    for index, scheme in enumerate(schemes):
        where = f"{source}: entry {index}"
        if not isinstance(scheme, dict):
            fail(f"{where} is not an object")
        name = scheme.get("name")
        if not isinstance(name, str) or not name:
            fail(f"{where} has a missing or empty name")
        ansi = scheme.get("ansi")
        if not isinstance(ansi, list) or len(ansi) != 16:
            fail(f"{where} ({name!r}) must have exactly 16 ANSI colors")
        for key in ("author", "foreground", "background", "cursor"):
            if not isinstance(scheme.get(key), str):
                fail(f"{where} ({name!r}) has a non-string {key!r}")


def assign_filenames(
    schemes: list[dict], strict: bool
) -> tuple[list[tuple[dict, str]], int]:
    groups: dict[str, list[dict]] = {}
    for scheme in schemes:
        base = slugify(scheme["name"])
        if not base:
            fail(f"empty slug for scheme name {scheme['name']!r}")
        groups.setdefault(base, []).append(scheme)

    assigned: list[tuple[dict, str]] = []
    collisions = 0
    for base, group in groups.items():
        names = [scheme["name"] for scheme in group]
        if len(names) != len(set(names)):
            fail(f"duplicate display names among {names!r}")
        if len(group) > 1:
            collisions += 1
            if strict:
                fail(f"duplicate slug {base!r} for names {sorted(names)!r}")
        group.sort(key=lambda scheme: (scheme["name"].lower(), scheme["name"]))
        for position, scheme in enumerate(group):
            filename = base if position == 0 else f"{base}-{position + 1}"
            assigned.append((scheme, filename))
        if len(group) > 1:
            resolved = [base] + [
                f"{base}-{position}" for position in range(2, len(group) + 1)
            ]
            print(
                f"split-color-schemes: slug {base!r} collides for "
                f"{sorted(names)!r}; resolved as {resolved!r}",
                file=sys.stderr,
            )
    return assigned, collisions


def render(scheme: dict) -> str:
    def quote(value: str) -> str:
        return json.dumps(value, ensure_ascii=False)

    ansi = ", ".join(quote(color) for color in scheme["ansi"])
    return (
        "{\n"
        f'  "name": {quote(scheme["name"])},\n'
        f'  "author": {quote(scheme["author"])},\n'
        f'  "ansi": [{ansi}],\n'
        f'  "foreground": {quote(scheme["foreground"])},\n'
        f'  "background": {quote(scheme["background"])},\n'
        f'  "cursor": {quote(scheme["cursor"])}\n'
        "}\n"
    )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "input",
        type=Path,
        help="compact JSON array to split (for example WezTerm's "
        "docs/colorschemes/data.json)",
    )
    parser.add_argument(
        "-o",
        "--output-dir",
        type=Path,
        default=DEFAULT_OUTPUT_DIR,
        help=f"directory for the per-scheme files (default: {DEFAULT_OUTPUT_DIR})",
    )
    parser.add_argument(
        "--strict-slugs",
        action="store_true",
        help="fail on colliding slugs instead of appending -2, -3 suffixes",
    )
    args = parser.parse_args()

    schemes = load_schemes(args.input)
    validate(schemes, args.input)
    assigned, collisions = assign_filenames(schemes, args.strict_slugs)

    output_dir = args.output_dir
    output_dir.mkdir(parents=True, exist_ok=True)
    for scheme, filename in assigned:
        (output_dir / f"{filename}.json").write_text(
            render(scheme), encoding="utf-8"
        )

    print(
        f"split-color-schemes: wrote {len(assigned)} schemes to {output_dir}"
        + (f" ({collisions} colliding slugs disambiguated)" if collisions else "")
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
