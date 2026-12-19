"""Offline checks for numbered owner files supplementing a web series."""
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import source


SID = "7100000000000000106"
OTHER = "7100000000000000107"
MP4 = b"\x00\x00\x00 ftypisom" + b"\0" * 110000


class LibraryMergeTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.library = self.root / "series"
        self.folder = self.library / SID
        self.folder.mkdir(parents=True)
        self.other = self.library / OTHER
        self.other.mkdir()
        self.source = source.Source(self.library, public_episodes=True)
        offline = patch.object(source, "_fetch", side_effect=AssertionError("no remote requests"))
        self.fetch = offline.start()
        self.addCleanup(offline.stop)
        self.addCleanup(self.fetch.assert_not_called)
        website = patch.object(self.source, "_online", side_effect=source.SourceError("timeout"))
        self.online = website.start()
        self.addCleanup(website.stop)

    def rows(self, sid=SID):
        return {row["number"]: row for row in self.source.detail(sid)["episodes"]}

    def test_same_number_different_series_registers_independent_files(self):
        first = self.folder / "006.mp4"
        second = self.other / "006.mp4"
        first.write_bytes(MP4)
        second.write_bytes(MP4[:-1] + b"2")
        first_id, second_id = self.rows()[6]["id"], self.rows(OTHER)[6]["id"]
        self.assertNotEqual(first_id, second_id)
        self.assertEqual(self.source.resolve(first_id), first)
        self.assertEqual(self.source.resolve(second_id), second)
        first.unlink()
        with self.assertRaisesRegex(source.SourceError, "^not_found$"):
            self.source.resolve(first_id)
        with self.assertRaisesRegex(source.SourceError, "^timeout$"):
            self.rows()
        self.assertEqual(self.source.resolve(second_id), second)

    def test_strict_numbers_only_nonrecursive_and_bounded(self):
        for name in ("0.mp4", "000.mp4", "4097.mp4", "00006.mp4", "6.0.mp4", "6.mp4.bak",
                     "第6集.mp4", "S02E06.mp4", "６.mp4", "+6.mp4", " 6.mp4", "6 .mp4",
                     "6.MP4", "006.mkv", "007.mp4", "010.mp4", "099.mp4", "100.mp4", "4096.mp4"):
            (self.folder / name).write_bytes(MP4)
        (self.folder / "08.mp4").mkdir()
        (self.folder / "08.mp4" / "006.mp4").write_bytes(MP4)
        rows = self.rows()
        self.assertEqual(list(rows), [7, 10, 99, 100, 4096])
        for row in rows.values():
            self.assertTrue(row["playable"])
            self.assertFalse(row["preview"] or row["vid"])
            self.assertEqual(row["ms"], 0)

    def test_standalone_manifest_preserves_padded_files_and_skips_conflicting_slot(self):
        (self.folder / "series.json").write_text(json.dumps({"title":"Owner","total":106}),"utf8")
        for name in ("06.mp4", "6.mp4", "006.mp4", "021.mp4", "106.mp4"):
            (self.folder / name).write_bytes(MP4)
        self.assertEqual(self.source.home("local")[0]["title"], "Owner")
        rows = self.rows()
        self.assertEqual(list(rows), [21, 106])
        self.assertEqual(self.source.resolve(rows[21]["id"]), self.folder/"021.mp4")
        self.online.assert_not_called()

    def test_explicit_denial_on_account_retry_never_becomes_a_local_page(self):
        (self.folder / "06.mp4").write_bytes(MP4)
        self.source.web = object()
        for denied in ("account_required", "verification_required", "official_only"):
            with self.subTest(denied=denied), patch.object(
                self.source, "_read_owner_catalogue", side_effect=source.SourceError(denied)
            ), self.assertRaisesRegex(source.SourceError, "^" + denied + "$"):
                self.source.detail(SID, signed=True)
        self.assertFalse(self.source._episodes)

    def test_indeterminate_account_retry_keeps_only_own_bytes(self):
        (self.folder / "06.mp4").write_bytes(MP4)
        self.source.web = object()
        self.source._remember([dict(id=SID, title="Known", author="Artist", total=106,
                                    episodes=[{"number":4, "playable":True}], vid="must_not_be_reused")])
        with patch.object(self.source, "_read_owner_catalogue", side_effect=source.SourceError("read_failed")):
            data = self.source.detail(SID, signed=True)
        self.assertEqual((data["title"], data["total"]), ("Known", 106))
        self.assertEqual([row["number"] for row in data["episodes"]], [6])
        self.assertNotIn("must_not_be_reused", json.dumps(data))
        self.assertTrue(data["web_unavailable"] and data["web_pending"])
        self.assertEqual(data["web_visible"], [])

    def test_late_alias_rejects_pending_id_and_copy(self):
        (self.folder / "006.mp4").write_bytes(MP4)
        ticket = self.rows()[6]["id"]
        output = self.root / "copy.mp4"
        output.write_bytes(b"existing")
        original = source._blocks
        def introduce_alias(*args):
            yield from original(*args)
            (self.folder / "06.mp4").write_bytes(MP4)
        with patch.object(source, "_blocks", side_effect=introduce_alias), self.assertRaisesRegex(
            source.SourceError, "^not_found$"
        ):
            self.source.download(ticket, output)
        self.assertEqual(output.read_bytes(), b"existing")
        self.assertFalse(list(self.root.glob(".hg-*")))
        with self.assertRaisesRegex(source.SourceError, "^not_found$"):
            self.source.resolve(ticket)
        with self.assertRaisesRegex(source.SourceError, "^timeout$"):
            self.rows()

    def test_linked_media_and_manifest_cannot_cross_series(self):
        other = self.other / "06.mp4"
        other.write_bytes(MP4)
        (self.folder / "006.mp4").hardlink_to(other)
        (self.folder / "07.mp4").write_bytes(MP4)
        self.assertEqual(list(self.rows()), [7])
        with self.assertRaisesRegex(source.SourceError, "^timeout$"):
            self.rows(OTHER)
        info = self.other / "series.json"
        info.write_text(json.dumps({"title":"Wrong"}),"utf8")
        (self.folder / "series.json").hardlink_to(info)
        with self.assertRaisesRegex(source.SourceError, "^bad_library$"):
            self.rows()
        self.assertEqual(self.source.home("local"), [])

    def test_file_and_directory_symbolic_links_are_rejected(self):
        other = self.other / "06.mp4"
        other.write_bytes(MP4)
        linked = self.folder / "006.mp4"
        alias = self.library / "7100000000000000108"
        try:
            linked.symlink_to(other)
            alias.symlink_to(self.other, target_is_directory=True)
        except OSError as error:
            # Windows may deny SeCreateSymbolicLinkPrivilege. Exercise the
            # same file and directory checks on ordinary temporary entries.
            if getattr(error, "winerror", None) != 1314:
                raise
            if not linked.is_symlink():
                linked.write_bytes(MP4)
            alias.mkdir(exist_ok=True)
            (alias / "06.mp4").write_bytes(MP4)
            original = Path.is_symlink
            simulated = patch.object(Path, "is_symlink",
                                     lambda path: path in (linked, alias) or original(path))
            simulated.start()
            self.addCleanup(simulated.stop)
        for sid in (SID, alias.name):
            with self.subTest(sid=sid), self.assertRaisesRegex(source.SourceError, "^timeout$"):
                self.rows(sid)
        self.assertFalse(self.source._episodes)

    def test_atomic_rename_to_another_spelling_never_revives_old_id(self):
        original = self.folder / "06.mp4"
        original.write_bytes(MP4)
        before = self.rows()[6]["id"]
        replacement = self.folder / "006.mp4"
        original.rename(replacement)
        after = self.rows()[6]["id"]
        self.assertNotEqual(before, after)
        with self.assertRaisesRegex(source.SourceError, "^not_found$"):
            self.source.resolve(before)
        self.assertEqual(self.source.resolve(after), replacement)

    def test_invalid_series_path_never_reaches_files_or_web(self):
        (self.other / "006.mp4").write_bytes(MP4)
        for name in ("../"+OTHER, f"{SID}/../{OTHER}", OTHER+" ", "0"*19, "７"*19):
            with self.subTest(name=name), self.assertRaisesRegex(source.SourceError, "^bad_id$"):
                self.source.detail(name)
        self.online.assert_not_called()


if __name__ == "__main__":
    unittest.main()
