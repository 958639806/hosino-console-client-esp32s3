import concurrent.futures
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

if __package__:
    from .social import Library
else:
    from social import Library


def clip(n):
    return dict(id=str(1000000000000000000 + n), title=f"片段 {n}", author="示例作者", ms=3200, likes="18")


class SocialTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name) / "device"
        self.lib = Library(self.directory)

    def test_order_persistence_and_independent_devices(self):
        for n in (1, 2, 3, 2):
            self.assertTrue(self.lib.mark(clip(n), True))
            self.lib.seen(clip(n))
        self.assertEqual(self.lib.list("saved"), [clip(n) for n in (2, 3, 1)])
        self.lib.seen({**clip(3), "title": "标题更新"})
        other = Library(self.directory)
        self.assertEqual(other.list("history")[0]["title"], "标题更新")
        self.assertTrue(other.is_saved(clip(2)["id"]))
        self.assertFalse(other.mark(clip(2), False))
        self.assertFalse(self.lib.is_saved(clip(2)["id"]))
        self.assertEqual(len(self.lib.list("history")), 3)
        self.lib.clear_history()
        self.assertEqual(other.list("history"), [])
        self.assertEqual(other.list("saved"), [clip(3), clip(1)])
        self.assertEqual(Library(self.directory.parent / "another").list("saved"), [])

    def test_size_limits_and_eviction(self):
        for n in range(121):
            if n <= 80:
                self.lib.mark(clip(n), True)
            self.lib.seen(clip(n))
        self.assertEqual(self.lib.list("saved"), [clip(n) for n in range(80, 0, -1)])
        self.assertEqual(self.lib.list("history"), [clip(n) for n in range(120, 0, -1)])

    def test_no_transport_fields_or_link_text(self):
        data = {**clip(3), "title": "电影 https://example.org/?token=not-public",
                "author": "作者 Bearer not-public", "cookie": "not-public", "url": "https://example.org/file",
                "device_token": "not-public", "signed_play_urls": [{"url": "not-public"}]}
        self.lib.mark(data, True)
        self.lib.seen(data)
        raw = self.lib.path.read_text("utf-8")
        self.assertNotIn("not-public", raw)
        self.assertNotIn("example.org", raw)
        self.assertEqual(self.lib.list("history"), [{**clip(3), "title": "电影", "author": "作者"}])
        with self.assertRaises(ValueError):
            self.lib.mark(clip(4), "false")
        with self.assertRaises(ValueError):
            self.lib.seen({"id": "../clip"})
        with self.assertRaises(ValueError):
            self.lib.list("all")

    def test_concurrent_updates(self):
        def write(n):
            handle = Library(self.directory)
            handle.seen(clip(n))
            handle.mark(clip(n), True)
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            list(pool.map(write, range(36)))
        for tab in ("saved", "history"):
            self.assertEqual({v["id"] for v in self.lib.list(tab)}, {clip(n)["id"] for n in range(36)})

    def test_failed_commit_and_corrupt_input(self):
        self.lib.seen(clip(1))
        with mock.patch.object(os, "replace", side_effect=OSError("disk full")):
            with self.assertRaises(OSError):
                self.lib.seen(clip(2))
        self.assertEqual(self.lib.list("history"), [clip(1)])
        self.assertEqual(list(self.directory.iterdir()), [self.lib.path])
        self.lib.path.write_bytes(b"{")
        with self.assertRaises(ValueError):
            self.lib.mark(clip(3), True)
        self.assertEqual(self.lib.path.read_bytes(), b"{")


if __name__ == "__main__":
    unittest.main()
