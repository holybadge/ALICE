#!/usr/bin/env python3
"""Inventory declared licenses, not legal compatibility. Requires Python 3.11+ and Cargo."""

import argparse
from concurrent.futures import ThreadPoolExecutor
from email.parser import BytesHeaderParser
import hashlib
import json
from pathlib import Path
import subprocess
import tomllib
from urllib.parse import quote
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[1]
LOCKS = ("apps/desktop/src-tauri/Cargo.lock", "package-lock.json",
         "apps/desktop/package-lock.json", "uv.lock")


def registry_license(item):
    ecosystem, name, version, wheels = item
    encoded = quote(name, safe="")
    release = quote(version, safe="")
    url = (f"https://pypi.org/pypi/{encoded}/{release}/json" if ecosystem == "pypi"
           else f"https://registry.npmjs.org/{encoded}/{release}")
    for _ in range(2):
        try:
            with urlopen(url, timeout=15) as response:
                data = json.load(response)
            if ecosystem == "pypi":
                data = data["info"]
            if data["version"] != version:
                raise ValueError("registry version mismatch")
            value = data.get("license_expression") or data.get("license")
            if not value:
                value = [c for c in data.get("classifiers", []) if c.startswith("License ::")]
            if value:
                return value
            break
        except (OSError, KeyError, ValueError):
            continue
    # Some PyPI JSON records omit the license included in wheel METADATA.
    for wheel in wheels:
        url = wheel["url"]
        if not url.startswith("https://files.pythonhosted.org/"):
            continue
        try:
            with urlopen(url + ".metadata", timeout=10) as response:
                headers = BytesHeaderParser().parsebytes(response.read())
            if headers["Version"] == version:
                value = headers["License-Expression"] or headers["License"]
                if value:
                    return value
        except (OSError, ValueError):
            continue
    return None


def scan():
    rows = []
    cargo = ROOT / LOCKS[0]
    metadata = json.loads(subprocess.check_output([
        "cargo", "metadata", "--locked", "--format-version", "1",
        "--manifest-path", str(cargo.with_name("Cargo.toml")),
    ]))
    crates = {(p["name"], p["version"]): p["license"] for p in metadata["packages"]}
    for package in tomllib.loads(cargo.read_text())["package"]:
        if "source" in package:
            key = package["name"], package["version"]
            rows.append(dict(lock=LOCKS[0], name=key[0], version=key[1], license=crates.get(key)))
    pending = {}
    for lock in LOCKS[1:3]:
        for path, p in json.loads((ROOT / lock).read_text())["packages"].items():
            if not path:
                continue
            name = p.get("name", path.split("node_modules/")[-1])
            row = dict(lock=lock, name=name, version=p["version"], dev=p.get("dev", False),
                       optional=p.get("optional", False), license=p.get("license"))
            if not row["license"]:
                pending[len(rows)] = ("npm", name, p["version"], [])
            rows.append(row)
    for p in tomllib.loads((ROOT / LOCKS[3]).read_text())["package"]:
        if "registry" in p["source"]:
            pending[len(rows)] = ("pypi", p["name"], p["version"], p.get("wheels", []))
            rows.append(dict(lock=LOCKS[3], name=p["name"], version=p["version"]))
    with ThreadPoolExecutor(max_workers=6) as pool:
        for index, license_value in zip(pending, pool.map(registry_license, pending.values())):
            rows[index]["license"] = license_value
    return rows


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    rows = scan()
    missing = [f"{r['name']}@{r['version']}" for r in rows if not r["license"]]
    report = {
        "lockSha256": {lock: hashlib.sha256((ROOT / lock).read_bytes()).hexdigest() for lock in LOCKS},
        "unresolved": missing, "dependencies": rows,
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"{len(rows)} locked third-party entries; missing license metadata: {missing}")
    return int(bool(missing))


if __name__ == "__main__":
    raise SystemExit(main())
