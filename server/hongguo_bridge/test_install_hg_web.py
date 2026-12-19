"""Offline installer tests. No upstream checkout, Node, or account data required."""
from contextlib import redirect_stderr, redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import install_hg_web as installer
finally:
    sys.path.pop(0)


def directory_link(link, target):
    if os.name == "nt":
        # Junctions exercise reparse-point handling without developer mode.
        import _winapi
        _winapi.CreateJunction(str(target), str(link))
    else:
        link.symlink_to(target, target_is_directory=True)


class InstallerTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.src, self.dest = self.root / "checkout", self.root / "installed"
        self.files = {}
        for name in installer.read_lock():
            path = self.src / name
            path.parent.mkdir(parents=True, exist_ok=True)
            data = (name + "\r\n").encode()
            path.write_bytes(data)
            self.files[name] = hashlib.sha256(data).hexdigest()

    def invoke(self, *args, expected=0):
        out = io.StringIO()
        with patch.object(installer, "read_lock", return_value=self.files), \
                redirect_stdout(out), redirect_stderr(out):
            code = installer.main([str(arg) for arg in args] + ["--dest", str(self.dest)])
        self.assertEqual(code, expected, out.getvalue())
        return out.getvalue()

    def test_pinned_manifest(self):
        lock = installer.read_lock()
        self.assertEqual(len(lock), 16)
        self.assertIn("LICENSE", lock)
        self.assertEqual(installer.DEFAULT_DEST, installer.LOCK.with_name("hongguo-web"))
        bad = self.root / "bad.json"
        lock["../outside"] = lock.pop("LICENSE")
        bad.write_text(json.dumps(lock))
        with patch.object(installer, "LOCK", bad), self.assertRaises(ValueError):
            installer.read_lock()

    def test_allowlist_and_read_only_recheck(self):
        extra = self.src / "server/config/apikeys.json"
        extra.write_bytes(b"unused fixture")
        original = Path.read_bytes

        def read(path):
            self.assertNotEqual(path, extra)
            return original(path)

        with patch.object(Path, "read_bytes", read):
            self.invoke("--source", self.src)
        self.assertEqual({p.relative_to(self.dest).as_posix(): p.read_bytes()
                          for p in self.dest.rglob("*") if p.is_file()},
                         {name: (self.src / name).read_bytes() for name in self.files})
        with patch.object(installer.tempfile, "TemporaryDirectory", side_effect=AssertionError), \
                patch.object(Path, "write_bytes", side_effect=AssertionError):
            self.invoke("--check")
            self.assertIn("already installed", self.invoke("--source", self.src))

    def test_empty_target_and_invalid_source(self):
        self.invoke("--check", expected=1)
        self.assertFalse(self.dest.exists())
        license_file = self.src / "LICENSE"
        original = license_file.read_bytes()
        license_file.write_bytes(b"changed")
        self.assertIn("SHA-256", self.invoke("--source", self.src, expected=1))
        self.assertFalse(self.dest.exists())
        license_file.write_bytes(original)
        self.dest.mkdir()
        self.invoke("--source", self.src)
        self.invoke("--check")

    def test_never_replace_dirty_or_incomplete_install(self):
        self.invoke("--source", self.src)
        extra = self.dest / "server/src/util/extra"
        extra.mkdir()
        self.invoke("--check", expected=1)
        self.invoke("--source", self.src, expected=1)
        extra.rmdir()
        license_file = self.dest / "LICENSE"
        license_file.write_bytes(b"local changes")
        self.invoke("--check", expected=1)
        self.invoke("--source", self.src, expected=1)
        self.assertEqual(license_file.read_bytes(), b"local changes")
        license_file.unlink()
        self.invoke("--source", self.src, expected=1)
        self.assertFalse(license_file.exists())

    def test_linked_destination_and_parent(self):
        outside = self.root / "outside"
        outside.mkdir()
        directory_link(self.dest, outside)
        self.invoke("--source", self.src, expected=1)
        self.dest = self.dest / "child"
        self.invoke("--source", self.src, expected=1)
        self.assertEqual(list(outside.iterdir()), [])

    def test_nested_directory_link_and_file_hardlink(self):
        self.invoke("--source", self.src)
        util = self.src / "server/src/util"
        directory_link_target = self.root / "util"
        util.rename(directory_link_target)
        directory_link(util, directory_link_target)
        self.invoke("--source", self.src, expected=1)
        os.link(self.dest / "LICENSE", self.root / "other")
        self.invoke("--check", expected=1)

    def test_failed_copy_leaves_no_partial_install(self):
        with patch.object(Path, "write_bytes", side_effect=OSError("disk full")):
            self.invoke("--source", self.src, expected=1)
        self.assertEqual(list(self.root.iterdir()), [self.src])


if __name__ == "__main__":
    unittest.main()
