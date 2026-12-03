import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from deck_server import update_controller


class UpdateTests(unittest.TestCase):
    def test_fast_forward_noop_and_local_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, deck = root/'source', root/'deck'
            def git(path, *args):
                return subprocess.run(['git', '-C', str(path), *args], check=True,
                                      capture_output=True, text=True).stdout.strip()
            source.mkdir()
            git(source, 'init', '-b', 'main')
            git(source, 'config', 'user.email', 'test@example.com')
            git(source, 'config', 'user.name', 'Test')
            (source/'app').write_text('one')
            git(source, 'add', 'app'); git(source, 'commit', '-m', 'initial')
            git(root, 'clone', str(source), str(deck))
            self.assertFalse(update_controller(deck)['updated'])
            (source/'app').write_text('two')
            git(source, 'commit', '-am', 'update')
            (deck/'pool.local').write_text('keep settings')
            self.assertTrue(update_controller(deck)['updated'])
            self.assertEqual((deck/'app').read_text(), 'two')
            self.assertEqual((deck/'pool.local').read_text(), 'keep settings')
            (deck/'app').write_text('local edit')
            with self.assertRaisesRegex(ValueError, 'Local code changes'):
                update_controller(deck)
            self.assertEqual((deck/'app').read_text(), 'local edit')
            git(deck, 'config', 'user.email', 'test@example.com')
            git(deck, 'config', 'user.name', 'Test')
            git(deck, 'commit', '-am', 'local commit')
            with self.assertRaises(ValueError):
                update_controller(deck)
            self.assertEqual((deck/'app').read_text(), 'local edit')


if __name__ == '__main__':
    unittest.main()
