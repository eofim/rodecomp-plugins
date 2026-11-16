"""An upstream build reused with --no-exe must still replace an old client."""
import tempfile
import unittest
from pathlib import Path

from build import install_executable


class InstallExecutableTests(unittest.TestCase):
    def test_reused_build_replaces_executable_and_matching_symbols(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, target = root / "exe", root / "client"
            source.mkdir()
            target.mkdir()
            (source / "Ragexe.exe").write_bytes(b"new-client-for-new-globals")
            (source / "Ragexe.pdb").write_bytes(b"matching-symbols")
            (target / "Ragexe.plugins.exe").write_bytes(b"old-client-different-globals")
            (target / "Ragnarok.exe").write_bytes(b"separate-2025-client")
            install_executable(source, target, "Ragexe.plugins.exe")
            self.assertEqual((target / "Ragexe.plugins.exe").read_bytes(), (source / "Ragexe.exe").read_bytes())
            self.assertEqual((target / "Ragexe.plugins.pdb").read_bytes(), b"matching-symbols")
            self.assertEqual((target / "Ragnarok.exe").read_bytes(), b"separate-2025-client")

    def test_missing_executable_fails_instead_of_retaining_old_one(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "Ragexe.plugins.exe").write_bytes(b"old-client")
            with self.assertRaises(FileNotFoundError):
                install_executable(root / "absent", root, "Ragexe.plugins.exe")
            self.assertEqual((root / "Ragexe.plugins.exe").read_bytes(), b"old-client")

    def test_basename_only(self):
        for name in ("../outside.exe", "nested/client.exe", "client.dll"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                install_executable(Path("unused"), Path("unused"), name)


if __name__ == "__main__":
    unittest.main()
