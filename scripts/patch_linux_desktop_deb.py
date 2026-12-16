#!/usr/bin/env python3
"""Set ALICE identity, legacy compatibility and dependencies from the built ELF files."""

from __future__ import annotations

import argparse
import shutil
import subprocess
import tempfile
from pathlib import Path


COMPATIBILITY_FIELDS = {
    "Provides": "tagger (= 0.1.0)",
    "Replaces": "tagger (<= 0.1.0)",
    "Conflicts": "tagger (<= 0.1.0)",
}
PACKAGE_NAME = "alice-desktop"


def shared_library_dependencies(tree: Path) -> str:
    # dpkg-shlibdeps needs source control metadata and a local mapping for
    # the only private library. Never ignore missing system package metadata.
    debian = tree.parent / "debian"
    debian.mkdir()
    (debian / "control").write_text(
        f"Source: {PACKAGE_NAME}\n\nPackage: {PACKAGE_NAME}\nArchitecture: amd64\n",
        encoding="utf-8",
    )
    (debian / "shlibs.local").write_text(f"libonnxruntime 1 {PACKAGE_NAME}\n", encoding="utf-8")
    runtime = tree / "usr/lib/ALICE/runtime/lib"
    result = subprocess.run(
        ["dpkg-shlibdeps", "-O", f"-x{PACKAGE_NAME}", f"-l{runtime}",
         tree / "usr/bin/alice-desktop", tree / "usr/bin/tagger_local_backend",
         tree / "usr/bin/tagger_inference_worker", runtime / "libonnxruntime.so.1"],
        cwd=tree.parent, check=True, text=True, stdout=subprocess.PIPE,
    )
    for line in result.stdout.splitlines():
        if line.startswith("shlibs:Depends=") and line.split("=", 1)[1].strip():
            return line.split("=", 1)[1].strip()
    raise ValueError("dpkg-shlibdeps did not produce Debian dependencies")


def patch_control(text: str, dependencies: str | None = None) -> str:
    lines = text.rstrip("\n").splitlines()
    package_lines = [index for index, line in enumerate(lines) if line.startswith("Package:")]
    if len(package_lines) != 1 or lines[package_lines[0]].strip() != "Package: alice":
        raise ValueError("Debian control must define the unpatched Package: alice identity")
    lines[package_lines[0]] = f"Package: {PACKAGE_NAME}"
    if dependencies is not None:
        entries = [i for i, line in enumerate(lines) if line.startswith("Depends:")]
        if len(entries) != 1:
            raise ValueError("expected exactly one Depends field in the Tauri package")
        lines[entries[0]] = f"Depends: {dependencies}"
    fields = {
        line.split(":", 1)[0].strip()
        for line in lines
        if line and not line[0].isspace() and ":" in line
    }
    for name, value in COMPATIBILITY_FIELDS.items():
        if name in fields:
            raise ValueError(f"Debian control already defines {name}")
        lines.append(f"{name}: {value}")
    return "\n".join(lines) + "\n"


def patch_deb(package: Path) -> None:
    package = package.resolve()
    if not package.is_file():
        raise ValueError(f"Debian package does not exist: {package}")
    with tempfile.TemporaryDirectory(prefix="alice-deb-patch-") as root:
        tree = Path(root) / "tree"
        subprocess.run(
            ("dpkg-deb", "--raw-extract", str(package), str(tree)),
            check=True,
            stdout=subprocess.DEVNULL,
        )
        control = tree / "DEBIAN/control"
        if not control.is_file():
            raise ValueError("Debian package is missing DEBIAN/control")
        control.write_text(
            patch_control(control.read_text(encoding="utf-8"), shared_library_dependencies(tree)), encoding="utf-8"
        )
        output = Path(root) / package.name
        subprocess.run(
            ("dpkg-deb", "--root-owner-group", "--build", str(tree), str(output)),
            check=True,
            stdout=subprocess.DEVNULL,
        )
        shutil.copyfile(output, package)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--deb", type=Path, required=True)
    arguments = parser.parse_args()
    try:
        patch_deb(arguments.deb)
    except (OSError, subprocess.CalledProcessError, ValueError) as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
