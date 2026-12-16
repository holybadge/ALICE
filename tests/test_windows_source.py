"""Check that review snapshots remove only explicitly listed auxiliary files."""
import hashlib
import io
from pathlib import Path
import sys
import tarfile
import tomllib
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from assemble_windows_source import LOCAL_CRATES, OMIT, local_cargo_inputs, review_members, source_snapshot


def archive(paths):
    buffer = io.BytesIO()
    with tarfile.open(fileobj=buffer, mode='w:gz') as out:
        for name in paths:
            content = name.encode()
            entry = tarfile.TarInfo('repo-revision/' + name)
            entry.size = len(content)
            entry.mode = 0o755
            out.addfile(entry, io.BytesIO(content))
    return buffer.getvalue()


class WindowsSourceTest(unittest.TestCase):
    def test_exact_paths_only(self):
        keep = {'LICENSE', 'src/build.sh', 'example/other.jar', 'src/libwebp.jar'}
        for key, paths in OMIT.items():
            with self.subTest(key=key):
                original = archive(sorted(paths | keep))
                metadata = {}
                filtered = source_snapshot(original, key, metadata)
                self.assertEqual(filtered, source_snapshot(original, key, {}))
                self.assertEqual(metadata['snapshotSha256'], hashlib.sha256(filtered).hexdigest())
                self.assertEqual(metadata['omittedFilesSha256'],
                                 {p: hashlib.sha256(p.encode()).hexdigest() for p in paths})
                with tarfile.open(fileobj=io.BytesIO(filtered)) as result:
                    self.assertEqual(set(result.getnames()), {'repo-revision/' + p for p in keep})
                    for entry in result:
                        self.assertEqual(entry.mode, 0o755)
                        self.assertEqual(result.extractfile(entry).read(), entry.name.partition('/')[2].encode())
                self.assertEqual(review_members(filtered), ['repo-revision/example/other.jar', 'repo-revision/src/libwebp.jar'])

    def test_missing_or_duplicate_exclusions_fail(self):
        names = sorted(OMIT['libwebp'])
        for paths in (names[1:], names + names[:1]):
            with self.assertRaises(ValueError):
                source_snapshot(archive(paths), 'libwebp', {})

    def test_local_paths_preserve_locked_versions_and_other_sources(self):
        root = Path(__file__).resolve().parents[1] / 'apps/desktop/src-tauri'
        original = (root / 'Cargo.lock').read_text('utf-8')
        expected = tomllib.loads(original)
        snapshots = {}
        for pkg in expected['package']:
            key = pkg['name'] + '-' + pkg['version']
            if key in LOCAL_CRATES:
                snapshots[key] = {'sha256': pkg.pop('checksum')}
                del pkg['source']
        manifest = (root / 'Cargo.toml').read_text('utf-8')
        with self.assertRaises(ValueError):
            local_cargo_inputs(manifest, original, {})
        patched, lock = local_cargo_inputs(manifest, original, snapshots)
        self.assertEqual(tomllib.loads(lock), expected)
        parsed = tomllib.loads(patched)
        paths = parsed.pop('patch')['crates-io']
        self.assertEqual(parsed, tomllib.loads(manifest))
        for key in LOCAL_CRATES:
            path = paths[key.rsplit('-', 1)[0]]['path']
            self.assertEqual((root / path).resolve(), root.parents[3] / 'cargo/local' / key)
        snapshots[next(iter(snapshots))]['sha256'] = 'wrong'
        with self.assertRaises(ValueError):
            local_cargo_inputs(manifest, original, snapshots)

    def test_untouched_archives_retain_lock_hashes(self):
        original = archive(['test/data.bin'])
        self.assertEqual(source_snapshot(original, 'openssl', {}), original)


if __name__ == '__main__':
    unittest.main()
