import hashlib
import json
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from scripts import regression_samples as samples


class DecoderSamplesTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.manifest = self.root / 'manifest.json'
        self.items = []
        for name in reversed(samples.DECODER_IDS):
            (self.root / name).write_bytes(name.encode())
            self.items.append(dict(id=name, root='data', path=name,
                                   sha256=hashlib.sha256(name.encode()).hexdigest()))

    def verify(self):
        self.manifest.write_text(json.dumps(dict(schemaVersion=1, roots=['data'], samples=self.items)))
        with patch('sys.argv', ['regression_samples.py', '--manifest', str(self.manifest),
                                '--root', f'data={self.root}', '--verify-decoder', 'decoder']):
            return samples.main()

    @patch('subprocess.run')
    def test_argument_order_and_exit_code(self, run):
        run.return_value.returncode = 7
        self.assertEqual(self.verify(), 7)
        run.assert_called_once_with([Path('decoder'), *(self.root / k for k in samples.DECODER_IDS)],
                                    check=False)

    @patch('subprocess.run')
    def test_invalid_fixture_never_reaches_binary(self, run):
        self.items[0]['sha256'] = 'wrong'
        self.assertEqual(self.verify(), 1)
        self.items[0]['path'] = '../outside'
        self.assertEqual(self.verify(), 1)
        self.items.pop()
        self.assertEqual(self.verify(), 1)
        run.assert_not_called()
