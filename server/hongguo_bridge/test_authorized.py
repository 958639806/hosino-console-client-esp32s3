"""Synthetic, local-only provider data. No browser, account or platform access."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import authorized
    from source import SourceError
finally:
    sys.path.pop(0)

SID = "7100000000000000001"
MP4 = b"\x00\x00\x00\x18ftypisom" + b"test" * 70000


def entry(number, data=MP4):
    return {"number":number, "sha256":hashlib.sha256(data).hexdigest()}


class AuthorizedTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.tmp = Path(temp.name)
        self.base = self.tmp / "publisher"
        self.folder = self.base / SID
        self.folder.mkdir(parents=True)
        self.file = self.folder / "1.mp4"
        self.file.write_bytes(MP4)
        self.manifest = self.folder / "license.json"
        self.data = dict(series_id=SID, expires_at=int(time.time())+600,
                         device_stream=True, revoked=False, episodes=[entry(1)])
        self.write()
        self.app = authorized.Authorized(self.base)
        self.out = self.tmp / "output.mp4"
        self.out.write_bytes(b"prior")

    def write(self, **fields):
        self.manifest.write_text(json.dumps({**self.data, **fields}), "utf8")

    def current(self):
        episode, = self.app.episodes(SID)
        return episode["id"]

    def denied(self, eid):
        self.assertFalse(self.app.valid(eid))
        with self.assertRaises(SourceError):
            self.app.download(eid, self.out)
        self.assertEqual(self.out.read_bytes(), b"prior")
        self.assertEqual(list(self.tmp.glob(".hg-authorized-*")), [])

    def test_verified_rows_and_stable_keys(self):
        (self.folder / "6.mp4").write_bytes(MP4)
        self.write(episodes=[entry(6),entry(1),entry(3)])
        rows = self.app.episodes(SID)
        self.assertEqual([row["number"] for row in rows], [1,6])
        self.assertEqual(rows, authorized.Authorized(self.base).episodes(SID))
        self.assertNotEqual(rows[0]["id"], rows[1]["id"])
        for row in rows:
            eid = row["id"]
            self.assertRegex(eid, r"^95[0-9]{17}$")
            self.assertEqual(row, {"id":eid, "number":row["number"], "playable":True,
                                   "title":f"第{row['number']}集","preview":False,
                                   "licensed":True,"ms":0,"vid":""})
            self.assertTrue(self.app.valid(eid))
            self.app.download(eid, self.out)
            self.assertEqual(self.out.read_bytes(),MP4)

    def test_no_default_grant_or_unknown_eid(self):
        self.manifest.unlink()
        self.assertEqual(self.app.episodes(SID), [])
        for bad in ("../" + SID, "", None, [], True, 42):
            self.assertEqual(self.app.episodes(bad), [])
            self.assertFalse(self.app.valid(bad))
        self.denied("95"+"0"*17)
        self.denied("11"+"0"*17)
        self.denied("91"+"0"*17)

    def test_fail_closed_schema(self):
        for fields in (dict(series_id="7100000000000000002"),dict(device_stream=False),
                       dict(device_stream=1),dict(device_stream="true"),dict(revoked=True),
                       dict(revoked=0),dict(expires_at=None),dict(expires_at=1),
                       dict(expires_at=time.time()+500),dict(episodes=[entry(1),entry(1)]),
                       dict(episodes=[entry(True)]),dict(episodes=[entry(0)]),
                       dict(episodes=[entry(4097)]),dict(episodes=[dict(entry(1),file="../1.mp4")]),
                       dict(episodes=[dict(entry(1),revoked=True)]),dict(episodes=None),
                       dict(episodes=[dict(entry(1), sha256="bad")]),dict(roles=["public"])):
            with self.subTest(keys=list(fields)):
                self.write(**fields)
                self.assertEqual(self.app.episodes(SID), [])
        for bad in self.data:
            self.manifest.write_text(json.dumps({k:v for k,v in self.data.items() if k!=bad}),"utf8")
            self.assertEqual(self.app.episodes(SID), [])

    def test_invalid_and_duplicate_json(self):
        for bad in (b"[]", b"null", b"\xff", b"{"*4000, b"["*2000+b"]"*2000,
                    b" "*(1024*1024+1), b'{"revoked":true,'+json.dumps(self.data).encode()[1:]):
            self.manifest.write_bytes(bad)
            self.assertEqual(self.app.episodes(SID),[])

    def test_expiry_revocation_and_delete(self):
        eid = self.current()
        with patch.object(authorized.time,"time",return_value=self.data["expires_at"]):
            self.denied(eid)
            self.assertEqual(self.app.episodes(SID),[])
        self.write(revoked=True)
        self.denied(eid)
        self.write()
        eid = self.current()
        self.manifest.unlink()
        self.denied(eid)

    def test_bad_hash_and_false_media(self):
        self.write(episodes=[entry(1,MP4+b"x")])
        self.assertEqual(self.app.episodes(SID),[])
        for data in (b"<!DOCTYPE html>",b"",b"ftyp",b"abcdfTypabcd"):
            self.file.write_bytes(data)
            self.write(episodes=[entry(1,data)])
            self.assertEqual(self.app.episodes(SID),[])

    def test_media_size_bound(self):
        with self.file.open("wb") as f:
            f.truncate(128*1024**2+1)
        with patch.object(self.app,"_verify",side_effect=AssertionError("oversized video reached hash")):
            self.assertEqual(self.app.episodes(SID),[])

    def test_different_file_generation_is_not_cached(self):
        eid = self.current()
        reference = self.file.stat()
        replacement = self.tmp / "other"
        replacement.write_bytes(MP4[:-1]+b"!")
        os.utime(replacement, ns=(reference.st_atime_ns,reference.st_mtime_ns))
        os.replace(replacement,self.file)
        self.denied(eid)
        self.assertEqual(self.app.episodes(SID),[])
        self.write(episodes=[entry(1,self.file.read_bytes())])
        self.assertNotEqual(self.current(),eid)

    def test_same_size_in_place_edit_with_restored_time(self):
        eid = self.current()
        reference = self.file.stat()
        self.file.write_bytes(MP4[:-1]+b"!")
        os.utime(self.file, ns=(reference.st_atime_ns,reference.st_mtime_ns))
        self.denied(eid)
        self.assertEqual(self.app.episodes(SID),[])

    def test_protect_original_media_and_manifest(self):
        eid = self.current()
        with self.assertRaises(SourceError):
            self.app.download(eid, self.manifest)
        self.assertEqual(self.file.read_bytes(),MP4)
        self.assertEqual(json.loads(self.manifest.read_bytes()),self.data)
        os.link(self.file,self.tmp/"other.mp4")
        self.denied(eid)
        self.assertEqual(self.app.episodes(SID),[])

    def test_symlink_files_are_rejected(self):
        eid = self.current()
        other = self.tmp / "other.mp4"
        self.file.rename(other)
        try:
            self.file.symlink_to(other)
        except (OSError,NotImplementedError):
            # Windows may not grant unprivileged symlink creation. Exercise
            # the same reparse-point rejection with a read-only stub.
            self.file.write_bytes(MP4)
            from types import SimpleNamespace
            fake = SimpleNamespace(st_file_attributes=0x400)
            with patch.object(Path,"lstat",return_value=fake):
                self.denied(eid)
                self.assertEqual(self.app.episodes(SID),[])
            return
        self.denied(eid)
        self.assertEqual(self.app.episodes(SID),[])

    def test_cancellation_preserves_destination(self):
        eid = self.current()
        event = threading.Event()
        event.set()
        with self.assertRaisesRegex(SourceError,"cancelled"):
            self.app.download(eid,self.out,event)
        with patch.object(event,"is_set",side_effect=[False,False,True]):
            with self.assertRaisesRegex(SourceError,"cancelled"):
                self.app.download(eid,self.out,event)
        self.assertEqual(self.out.read_bytes(),b"prior")
        self.assertFalse(list(self.tmp.glob(".hg-authorized-*")))

    def test_revoke_before_publish_and_during_initial_hash(self):
        verified = self.app._verify
        def revoke(*args):
            verified(*args)
            self.write(revoked=True)

        with patch.object(self.app,"_verify",side_effect=revoke):
            self.assertEqual(self.app.episodes(SID),[])
        self.write()
        eid = self.current()
        with patch.object(self.app,"_verify",side_effect=revoke):
            with self.assertRaisesRegex(SourceError,"license_invalid"):
                self.app.download(eid,self.out)
        self.assertEqual(self.out.read_bytes(),b"prior")
        self.assertFalse(list(self.tmp.glob(".hg-authorized-*")))


if __name__ == "__main__":
    unittest.main()
