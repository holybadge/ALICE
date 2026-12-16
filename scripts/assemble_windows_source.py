#!/usr/bin/env python3
"""Assemble a Windows source review archive from the checkout and verified caches (Python 3.11+)."""

import argparse
import base64
import gzip
import hashlib
import io
import json
from pathlib import Path
import re
import subprocess
import tarfile
import tempfile
import tomllib
import zipfile

from stage_frontend_notices import collect
from stage_windows_notices import DESKTOP, LICENSES, PORTS, TARGET, cargo, rust_notices

ROOT = DESKTOP.parents[1]


def digest(data):
    return hashlib.sha256(data).hexdigest()


def require(condition, message):
    if not condition:
        raise ValueError(message)


def git(*args):
    return subprocess.check_output(['git', *args], cwd=ROOT).decode('utf-8')


def project(add, review):
    # No general inclusion of untracked files. Require a reviewed list for an RC worktree.
    extra = set(git('ls-files', '-z', '--others', '--exclude-standard').split('\0')) - {''}
    approved = set(review.read_text('utf-8-sig').splitlines()) if review else set()
    tracked = set(git('ls-files', '-z').split('\0')) - {''}
    # An RC can intentionally remove tracked paths before the release commit.
    # Require explicit review of each such deletion alongside new files.
    deleted = set(git('ls-files', '-z', '--deleted').split('\0')) - {''}
    changes = extra | {'- ' + name for name in deleted}
    require(changes == approved, f'Unreviewed worktree changes: {sorted(changes ^ approved)}')
    tracked -= deleted
    executable = {line.split('\t', 1)[1] for line in git('ls-files', '-sz').split('\0') if line.startswith('100755 ')}
    for name in ('LICENSE', 'NOTICE', 'WINDOWS-ML-EXCEPTION.txt'):
        require(name in tracked | extra and (ROOT / name).read_bytes().strip(), f'Missing project notice: {name}')
    for name in sorted(tracked | extra):
        path = ROOT / name
        require(path.is_file() and not path.is_symlink() and path.resolve().is_relative_to(ROOT), name)
        add('ALICE/' + name, path.read_bytes(), name in executable)
    return {'base': git('rev-parse', 'HEAD').strip(), 'dirty': bool(git('status', '--porcelain')),
            'files': len(tracked | extra)}


# Only these exact versions have been reviewed. Keep lock-addressed originals
# out of the archive when their tests or other targets contain unused binaries.
LOCAL_CRATES = {
    'flate2-1.1.9': {'tests/corrupt-gz-file.bin'},
    'libloading-0.8.9': {'tests/nagisa32.dll', 'tests/nagisa64.dll'},
    'ttf-parser-0.25.1': {'tests/fonts/colr_1.ttf', 'tests/fonts/colr_1_variable.ttf', 'tests/fonts/demo.ttf'},
    'wry-0.55.1': {'examples/custom_protocol/wasm.wasm'},
    'webview2-com-sys-0.38.2': {
        f'{arch}/{file}' for arch in ('arm64', 'x86', 'x64')
        for file in ('WebView2Loader.dll', 'WebView2Loader.dll.lib', 'WebView2LoaderStatic.lib')
    } - {'x64/WebView2LoaderStatic.lib'},
}


def local_cargo_inputs(manifest, lock, snapshots):
    require(set(snapshots) == set(LOCAL_CRATES), 'Review x64 Cargo snapshot versions')
    manifest += '\n[patch.crates-io]\n'
    for key, item in sorted(snapshots.items()):
        name, version = key.rsplit('-', 1)
        manifest += f'{name} = {{ path = "../../../../cargo/local/{key}" }}\n'
        identity = f'name = "{name}"\nversion = "{version}"\n'
        old = (identity + 'source = "registry+https://github.com/rust-lang/crates.io-index"\n'
               + f'checksum = "{item["sha256"]}"\n')
        require(lock.count(old) == 1, f'Review Cargo.lock source: {key}')
        lock = lock.replace(old, identity)
    return manifest, lock


def rust(add, snapshots):
    root = DESKTOP / 'src-tauri'
    lock_text = (root / 'Cargo.lock').read_text('utf8')
    lock = tomllib.loads(lock_text)
    checks = {(p['name'], p['version']): p['checksum'] for p in lock['package'] if 'checksum' in p}
    metadata = json.loads(cargo('metadata', '--offline', '--format-version', '1', '--filter-platform', TARGET))
    packages = {}
    for pkg in metadata['packages']:
        if pkg['id'] == metadata['resolve']['root']:
            continue
        src = Path(pkg['manifest_path']).parent
        name = f"{pkg['name']}-{pkg['version']}.crate"
        archive = src.parents[2] / 'cache' / src.parent.name / name
        data = archive.read_bytes()
        require(digest(data) == checks[pkg['name'], pkg['version']], name)
        key = name.removesuffix('.crate')
        if key in LOCAL_CRATES:
            item = snapshots[key] = {'sha256': digest(data)}
            add(f'cargo/local/{key}.tar.gz', source_snapshot(data, key, item))
            if key.startswith('webview2-com-sys-'):
                with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as src:
                    original = src.extractfile(key + '/build.rs').read().decode('utf-8')
                # Preserve the original in the snapshot and supply a separate
                # build script that copies only the SDK file actually linked.
                modified, count = re.subn(
                    r'const WEBVIEW2_LIBS: &\[&str\] = &\[\s*"WebView2Loader.dll",\s*'
                    r'"WebView2Loader.dll.lib",\s*"WebView2LoaderStatic.lib",\s*\];',
                    'const WEBVIEW2_LIBS: &[&str] = &["WebView2LoaderStatic.lib"];', original)
                targets = '&["arm64", "x64", "x86"]'
                require(count == 1 and modified.count(targets) == 1, 'Review WebView2 build inputs')
                modified = modified.replace(targets, '&["x64"]')
                add('cargo/local/build.rs', ('// ALICE x64 rebuild: copy only the static x64 SDK loader.\n' + modified).encode())
        else:
            add('cargo/' + name, data)
        packages[name] = pkg['license']
    manifest, lock_text = local_cargo_inputs((root / 'Cargo.toml').read_text('utf8'), lock_text, snapshots)
    add('cargo/local/Cargo.toml', manifest.encode())
    add('cargo/local/Cargo.lock', lock_text.encode())
    return packages


# These are outside the Windows build. Keep source, licenses, build logic and
# Preserve the other Cargo and npm packages intact. Match full relative paths.
OMIT = {
    **LOCAL_CRATES,
    'plugins-workspace': {'examples/api/src-tauri/gen/android/gradle/wrapper/gradle-wrapper.jar',
                          'plugins/deep-link/examples/app/src-tauri/gen/android/gradle/wrapper/gradle-wrapper.jar'},
    'react': {'compiler/apps/playground/public/fonts/Source-Code-Pro-Regular.woff2',
              'compiler/apps/playground/public/graphvizlib.wasm'},
    'tauri': {'crates/tauri-cli/scripts/vswhere.exe',
              'crates/tauri-cli/templates/mobile/android/gradle/wrapper/gradle-wrapper.jar'},
    'opencv4': {'modules/java/test/pure_test/lib/junit-4.11.jar',
                'platforms/android/aar-template/gradle/wrapper/gradle-wrapper.jar',
                'platforms/android/gradle-wrapper/gradle/wrapper/gradle-wrapper.jar',
                'samples/java/sbt/sbt/sbt-launch.jar'},
    'libwebp': {'gradle/wrapper/gradle-wrapper.jar', 'swig/libwebp.jar'},
}


def source_snapshot(data, key, item):
    if key not in OMIT:
        return data
    removed = {}
    output = io.BytesIO()
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as src, \
            gzip.GzipFile(fileobj=output, mode='wb', mtime=0, compresslevel=5) as gz, \
            tarfile.open(fileobj=gz, mode='w|') as dest:
        for entry in src:
            path = entry.name.partition('/')[2]
            stream = src.extractfile(entry) if entry.isfile() else None
            if path in OMIT[key]:
                require(stream and path not in removed, entry.name)
                removed[path] = digest(stream.read())
            else:
                dest.addfile(entry, stream)
    require(removed.keys() == OMIT[key], f'Review source snapshot exclusions: {key}')
    result = output.getvalue()
    item['omittedFilesSha256'] = removed
    item['snapshotSha256'] = digest(result)
    return result


def frontend(add, cache, sources):
    packages = json.loads((DESKTOP / 'package-lock.json').read_bytes())['packages']
    expected = set()
    for key, pkg in packages.items():
        if not key or pkg.get('dev'):
            continue
        label = key.removeprefix('node_modules/') + '@' + pkg['version']
        expected.add(label)
        algo, value = pkg['integrity'].split('-', 1)
        require(algo == 'sha512', label)
        h = base64.b64decode(value, validate=True).hex()
        data = (cache / '_cacache/content-v2/sha512' / h[:2] / h[2:4] / h[4:]).read_bytes()
        require(hashlib.sha512(data).hexdigest() == h, label)
        add('npm/' + label.replace('/', '_') + '.tgz', data)
    upstream = json.loads((LICENSES / 'frontend-sources.json').read_bytes())
    require(expected == {p for item in upstream.values() for p in item['packages']}, 'Review frontend revisions')
    for filename, item in upstream.items():
        data = (sources / filename).read_bytes()
        require(digest(data) == item['sha256'], filename)
        key = filename.rsplit('-', 1)[0]
        add('upstream/' + filename, source_snapshot(data, key, item))
    return upstream


def native(add, args):
    downloads = args.vcpkg / 'downloads'
    add('native/vcpkg-LICENSE.txt', (args.vcpkg / 'LICENSE.txt').read_bytes())
    archives = {}
    for path in downloads.iterdir():
        if path.is_file() and path.name.startswith(('ffmpeg-', 'open-source-parsers-', 'libjpeg-turbo-',
                'webmproject-', 'pnggroup-', 'openssl-', 'sqlite-', 'madler-', 'opencv-opencv-')):
            archives[hashlib.sha512(path.read_bytes()).hexdigest()] = path
    result = {}
    for port in PORTS:
        share = args.share / port
        doc = json.loads((share / 'vcpkg.spdx.json').read_bytes())
        recipe, binary, *inputs = doc['packages']
        tree = recipe['downloadLocation'].split('@')[-1]
        require(inputs and binary['name'] == port + ':x64-windows-alice', port)
        changed = {}
        for item in inputs:
            original = item['checksums'][0]['checksumValue']
            path = archives[original]
            data = path.read_bytes()
            if port in OMIT and path.name.endswith('.tar.gz'):
                data = source_snapshot(data, port, item)
                changed[original] = hashlib.sha512(data).hexdigest()
                item['snapshotSha512'] = changed[original]
            add('native/downloads/' + path.name, data)
        require((port not in OMIT) or len(changed) == 1, f'Review filtered downloads: {port}')
        libs, patches, configs = {}, [], set()
        for item in doc['files']:
            name = item['fileName'].removeprefix('./')
            if item['SPDXID'].startswith('SPDXRef-port-file-'):
                data = (args.trees / tree / name).read_bytes()
                # Validate the original recipe before updating only the checksum
                # of a local source snapshot in the recipient's overlay.
                require(digest(data) == item['checksums'][0]['checksumValue'], port + '/' + name)
                if name == 'portfile.cmake':
                    for original, replacement in changed.items():
                        require(data.count(original.encode()) == 1, f'Review port checksum: {port}')
                        data = data.replace(original.encode(), replacement.encode())
                add(f'native/ports/{port}/{name}', data)
                patches.append(name)
                continue
            elif ((name.startswith('lib/') and name.endswith('.lib')) or
                  (port == 'ffmpeg' and name.startswith('bin/') and name.endswith('.dll'))):
                data = (args.share.parent / name).read_bytes()
                libs[name] = digest(data)
                if name.endswith('.dll'):
                    config = re.search(rb'--prefix=[ -~]{300,}', data)
                    require(config and b'LGPL version 2.1 or later' in data and
                            all(opt in config[0].split() for opt in (b'--disable-autodetect', b'--enable-shared', b'--disable-static')) and
                            not any(b'--enable-' + flag in config[0] for flag in (b'gpl', b'nonfree', b'version3')), name)
                    configs.add(re.sub(rb"--(prefix|pkg-config|extra-ldflags)='[^']*'", rb'--\1=<local>', config[0]))
            else:
                continue
            require(digest(data) == item['checksums'][0]['checksumValue'], port + '/' + name)
        require(libs and {'portfile.cmake', 'vcpkg.json'} <= set(patches), port)
        if port == 'ffmpeg':
            shipped = Path(__file__).with_name('windows-ffmpeg-dlls.txt').read_text().splitlines()
            require(len(configs) == 1 and len(libs) == 14 and all('bin/' + n in libs for n in shipped),
                    'Review FFmpeg DLLs, import libraries and configuration')
            add('native/metadata/ffmpeg/configure.txt', configs.pop() + b'\n')
        for name in ('copyright', 'vcpkg_abi_info.txt'):
            add(f'native/metadata/{port}/{name}', (share / name).read_bytes())
        result[port] = {'tree': tree, 'abi': binary['versionInfo'], 'inputs': inputs, 'libraries': libs}
    sqlite = args.sources / 'sqlite-src-3490200.zip'
    data = sqlite.read_bytes()
    require(digest(data) == 'c3101978244669a43bc09f44fa21e47a4e25cdf440f1829e9eff176b9a477862', sqlite.name)
    with zipfile.ZipFile(sqlite) as z:
        require(z.read('sqlite-src-3490200/manifest.uuid').strip() in
                (args.share.parent / 'include/sqlite3.h').read_bytes(), 'SQLite source ID')
    add('upstream/' + sqlite.name, data)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ('vcpkg', 'share', 'trees', 'npm-cache', 'sources', 'output'):
        parser.add_argument('--' + flag, type=Path, required=True)
    parser.add_argument('--reviewed-untracked', type=Path)
    args = parser.parse_args()
    require(not args.output.exists(), 'Choose a new output filename')
    require(not args.output.resolve().is_relative_to(ROOT) or
            git('check-ignore', '--', str(args.output.resolve())).strip(), 'Output must be ignored or outside checkout')
    with tempfile.TemporaryDirectory(dir=args.output.parent) as work:
        assemble(args, Path(work) / args.output.name)


def review_members(data):
    """Flag common binary/font inputs inside intact upstream source archives."""
    # vcpkg's sqlite-autoconf-3490200.zip is actually a gzip-compressed tar.
    stream = io.BytesIO(data)
    if data.startswith(b'PK\x03\x04'):
        with zipfile.ZipFile(stream) as archive:
            paths = archive.namelist()
    else:
        with tarfile.open(fileobj=stream, mode='r:*') as archive:
            paths = archive.getnames()
    pattern = re.compile(r'\.(?:so(?:\.\d+)*|a|obj|o|dll|lib|exe|msi|dylib|wasm|jar|class|bin|node|ttf|woff2?|otf)$', re.I)
    return sorted(path for path in paths if pattern.search(path))


def assemble(args, temp):
    manifest = {}
    embedded = {}
    with zipfile.ZipFile(temp, 'x') as z:
        def add(name, data, executable=False):
            require(name not in manifest and '..' not in Path(name).parts, name)
            info = zipfile.ZipInfo(name)
            info.create_system = 3
            info.external_attr = (0o100755 if executable else 0o100644) << 16
            if not name.endswith(('.crate', '.tgz', '.gz', '.zip')):
                info.compress_type = zipfile.ZIP_DEFLATED
            if name.startswith(('cargo/', 'npm/', 'upstream/', 'native/downloads/')) and name.endswith(
                    ('.crate', '.tgz', '.tar.gz', '.tar.xz', '.tar.bz2', '.zip')):
                members = review_members(data)
                if members:
                    embedded[name] = members
            z.writestr(info, data)
            manifest[name] = digest(data)

        snapshots = {}
        record = {'project': project(add, args.reviewed_untracked), 'cargo': rust(add, snapshots),
                  'cargoSnapshots': snapshots,
                  'frontend': frontend(add, args.npm_cache, args.sources), 'native': native(add, args)}
        # Preserve supplemental attributions alongside the dependency archives,
        # even for recipients who never download the installer.
        with tempfile.TemporaryDirectory(dir=temp.parent) as directory:
            notices = Path(directory)
            rust_notices(notices)
            (notices / 'frontend.txt').write_text(collect(DESKTOP), encoding='utf-8')
            for name in ('rust.txt', 'webview2-sdk.txt', 'frontend.txt'):
                add('notices/' + name, (notices / name).read_bytes())
        record['embeddedFilesForReview'] = embedded
        add('inventory.json', json.dumps(record, indent=2, sort_keys=True).encode())
        add('SHA256SUMS.txt', ''.join(f'{h}  {p}\n' for p, h in manifest.items()).encode())
    with zipfile.ZipFile(temp) as z:
        for name, h in manifest.items():
            require(digest(z.read(name)) == h, name)
    temp.rename(args.output)
    print(record['project'], len(record['cargo']), 'crates,', len(manifest), 'files verified')


if __name__ == '__main__':
    main()
