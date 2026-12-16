#!/usr/bin/env python3
"""Collect upstream notice files for the locked desktop production packages."""

import json
from pathlib import Path
import sys


def collect(desktop: Path) -> str:
    packages = json.loads((desktop / "package-lock.json").read_text(encoding="utf-8"))["packages"]
    sections = []
    for key, locked in sorted(packages.items()):
        if not key or locked.get("dev"):
            continue
        directory = desktop / key
        metadata = json.loads((directory / "package.json").read_text(encoding="utf-8"))
        name = key.split("node_modules/")[-1]
        if metadata["name"] != name or metadata["version"] != locked["version"]:
            raise ValueError(f"{name} differs from the desktop lockfile; run npm ci")
        files = [path for path in sorted(directory.iterdir()) if path.is_file()
                 and path.name.lower().startswith(("license", "licence", "notice", "copyright"))]
        if not files:
            raise ValueError(f"no upstream license file for {name}")
        sections.append(f"{name} {locked['version']} ({metadata.get('license', 'see below')})")
        for path in files:
            sections.append(f"--- {path.name} ---\n{path.read_text(encoding='utf-8')}")
    return "\n\n".join(sections)


if __name__ == "__main__":
    desktop = Path(__file__).resolve().parents[1] / "apps/desktop"
    Path(sys.argv[1]).write_text(collect(desktop), encoding="utf-8")
