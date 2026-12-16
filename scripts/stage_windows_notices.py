#!/usr/bin/env python3
"""Collect Windows ML x64 notices, requiring reviewed supplements for missing crate texts."""

import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

from stage_frontend_notices import collect

DESKTOP = Path(__file__).resolve().parents[1] / "apps/desktop"
LICENSES = Path(__file__).resolve().parent / "licenses/windows"
TARGET = "x86_64-pc-windows-msvc"
# Native libraries on the Windows sidecar/worker Release link lines.
PORTS = ("ffmpeg", "jsoncpp", "libjpeg-turbo", "libpng", "libwebp", "opencv4", "openssl", "sqlite3", "zlib")


# epaint_default_fonts embeds these files whole. The generic OFL and UFL
# texts omit the copyright lines from the fonts' name tables.
FONTS = {
    'Hack-Regular.ttf': ('15f55cc0c85a2988d2b4b3a8cdb5d77fdfbaf319e1bb5309d725db9818fb7125',
                         'Source Foundry Authors and Bitstream, Inc. See Hack-Regular.txt.'),
    'NotoEmoji-Regular.ttf': ('415dc6290378574135b64c808dc640c1df7531973290c4970c51fdeb849cb0c5',
                              'Copyright 2013 Google Inc. All Rights Reserved. See OFL.txt.'),
    'Ubuntu-Light.ttf': ('80307b8da7649aa4ee4d484b232140e3ce1ec0ca093073d3c53c8f5a5ced7a70',
                         'Copyright 2011 Canonical Ltd.  Licensed under the Ubuntu Font Licence 1.0. See UFL.txt.'),
    'emoji-icon-font.ttf': ('3a706840d2f888b83c184f7d41900dbaa0151a806c4d130cc88539d53fedef0a',
                            'Copyright (c) 2014 John Slegers. See emoji-icon-font-mit-license.txt.'),
}


def cargo(*args: str) -> str:
    return subprocess.check_output(["cargo", *args, "--locked"], cwd=DESKTOP / "src-tauri", encoding="utf-8")


def rust_notices(output: Path) -> None:
    tree = cargo("tree", "--target", TARGET, "--edges", "normal", "--prefix", "none", "--format", "{p}")
    selected = {tuple(line.split()[:2]) for line in tree.splitlines()}
    metadata = json.loads(cargo("metadata", "--format-version", "1", "--filter-platform", TARGET))
    sections = [f"Cargo normal dependencies for {TARGET}. This is not a linker map."]
    supplements = {key: item for item in json.loads((LICENSES / 'rust.json').read_bytes())
                   for key in item['crates']}
    supplemented = 0
    missing = []
    # Keep notice order stable when the source archive's local x64 patches
    # replace crates.io package IDs with file URLs.
    for pkg in sorted(metadata["packages"], key=lambda item: f"{item['name']}@{item['version']}"):
        key = (pkg["name"], "v" + pkg["version"])
        if key not in selected:
            continue
        selected.remove(key)
        if pkg["id"] == metadata["resolve"]["root"]:
            continue
        root = Path(pkg["manifest_path"]).parent
        label = f"{pkg['name']} {pkg['version']} ({pkg['license'] or 'see upstream'})"
        sections.append(label)
        files = [p for p in sorted(root.iterdir()) if p.is_file() and p.name.lower().startswith(
            ("license", "licence", "notice", "copying", "copyright"))]
        if not files:
            entry = supplements.get(f"{pkg['name']} {pkg['version']}")
            vcs = root / '.cargo_vcs_info.json'
            if (not entry or not entry['sources'] or not vcs.is_file() or
                    json.loads(vcs.read_bytes())['git']['sha1'] != entry['revision']):
                missing.append(label)
            else:
                supplemented += 1
                for source, filename in entry['sources']:
                    text = (LICENSES / filename).read_text(encoding='utf-8')
                    if not text.strip():
                        raise ValueError(f'empty notice: {filename}')
                    sections.append(f'--- {source} ---\n{text}')
        if pkg['name'] == 'webview2-com-sys':
            loader = root / 'x64/WebView2LoaderStatic.lib'
            if hashlib.sha256(loader.read_bytes()).hexdigest() != (
                    '0659b741bde6348d4c4a6ec4ceb9af50e3d0048ed9cd3c8659bccbb61fde55ee'):
                raise ValueError('Review WebView2 SDK notices for the new x64 loader')
            shutil.copyfile(LICENSES / 'webview2-sdk.txt', output / 'webview2-sdk.txt')
        if pkg["name"] == "epaint_default_fonts":
            fonts = root / 'fonts'
            actual = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in fonts.glob('*.ttf')}
            if actual != {name: entry[0] for name, entry in FONTS.items()}:
                raise ValueError('Review changed epaint font files and copyright notices')
            sections.extend(f'fonts/{name}: {notice}' for name, (_, notice) in FONTS.items())
            files.extend(sorted(fonts.glob('*.txt')))
        for path in files:
            sections.append(f"--- {path.relative_to(root).as_posix()} ---\n{path.read_text(encoding='utf-8')}")
    if selected:
        raise ValueError(f"unresolved Cargo tree entries: {sorted(selected)}")
    if missing:
        raise ValueError('Missing reviewed Rust notices: ' + ', '.join(missing))
    print(f'Rust packages with supplemental notices: {supplemented}')
    (output / "rust.txt").write_text("\n\n".join(sections), encoding="utf-8")


def component_terms(notices: Path) -> bytes:
    # Tauri supplies the UTF-8 BOM when creating the NSIS LicenseData input.
    parts = [LICENSES / 'components-intro.txt', notices / 'WindowsML-license.txt',
             LICENSES / 'crt.txt', LICENSES / 'evergreen.txt']
    text = '\n\n'.join(path.read_text(encoding='utf-8-sig').strip() for path in parts)
    return (text + '\n').replace('\n', '\r\n').encode('utf-8')


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path, required=True)
    parser.add_argument("--share", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = args.output
    output.mkdir()
    for name in ("license.txt", "ThirdPartyNotices.txt"):
        shutil.copyfile(args.sdk / "licenses" / name, output / ("WindowsML-" + name))
    shutil.copyfile(args.sdk / "windows-ml-package.json", output / "windows-ml-package.json")
    for port in PORTS:
        shutil.copyfile(args.share / port / "copyright", output / f"{port}.txt")
    (output / "frontend.txt").write_text(collect(DESKTOP), encoding="utf-8")
    (output / 'microsoft-components.txt').write_bytes(component_terms(output))
    rust_notices(output)


if __name__ == "__main__":
    main()
