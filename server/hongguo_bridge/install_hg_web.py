"""Offline installer for the pinned hongguo-web catalogue or private player."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import stat
import sys
import tempfile


RELEASE = "sunnysky123/hongguo-web v1.4.1 (0a6f58d7169a66f4381145c3ee27bcb2b944dc68)"
LOCK = Path(__file__).with_name("hg_web.lock.json")
DEFAULT_DEST = LOCK.with_name("hongguo-web")
# Pin the mapping, independent of the lock file's indentation and line endings.
LOCK_SHA256 = "038dfaed101f38b512eae683bc53ecdb2bd7c4a9b5910ec53d9835197e6583aa"
PLAYER_LOCK_SHA256 = "82a9a251efd799def65d29af18b2f31c7ed136009859e007bcb6c56534ed511e"


def read_lock(player=False):
    lock = LOCK.with_name("watch_player.lock.json") if player else LOCK
    files = json.loads(plain_bytes(lock))
    canonical = json.dumps(files, sort_keys=True, separators=(",", ":")).encode()
    if hashlib.sha256(canonical).hexdigest() != (PLAYER_LOCK_SHA256 if player else LOCK_SHA256):
        raise ValueError(f"{lock.name} does not match {RELEASE}")
    return files


def linked(info):
    return (stat.S_ISLNK(info.st_mode) or
            getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)


def plain_bytes(path):
    info = path.lstat()
    if (linked(info) or not stat.S_ISREG(info.st_mode) or info.st_nlink != 1
            or info.st_size > 1024 * 1024):
        raise ValueError(f"expected a regular, unlinked file: {path}")
    return path.read_bytes()


def directory_exists(root):
    # Do not resolve through a symlink or Windows junction before checking it.
    if os.name == "nt" and root.drive.startswith("\\\\"):
        raise ValueError("expected a local path")
    for directory in (*reversed(root.parents), root):
        try:
            info = directory.lstat()
        except FileNotFoundError:
            return False
        if linked(info) or not stat.S_ISDIR(info.st_mode):
            raise ValueError(f"expected a plain directory: {directory}")
    return True


def verified_files(root, files, *, exact):
    """Read only the locked paths. Never walk a checkout or open extra files."""
    if not directory_exists(root):
        raise ValueError(f"missing directory: {root}")
    children = {}
    for name in files:
        path = Path(name)
        while path.parts:
            children.setdefault(path.parent, set()).add(path.name)
            path = path.parent
    for subdir in sorted(children, key=lambda p: len(p.parts)):
        directory = root / subdir
        info = directory.lstat()
        if linked(info) or not stat.S_ISDIR(info.st_mode):
            raise ValueError(f"expected a plain directory: {directory}")
        if exact and {p.name for p in directory.iterdir()} != children[subdir]:
            raise ValueError(f"missing or unexpected entries in {directory}")
    result = {}
    for name, digest in files.items():
        path = root / name
        data = plain_bytes(path)
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"SHA-256 mismatch: {path}")
        result[name] = data
    return result


def install(source, dest, files):
    if source == dest or source in dest.parents or dest in source.parents:
        raise ValueError("source and destination must be separate directories")
    data = verified_files(source, files, exact=False)
    exists = directory_exists(dest)
    if exists and any(dest.iterdir()):
        verified_files(dest, files, exact=True)
        return "already installed"

    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".hg-web-", dir=dest.parent) as tmp:
        stage = Path(tmp) / "hongguo-web"
        for name, content in data.items():
            path = stage / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content)
        verified_files(stage, files, exact=True)
        # Windows cannot rename over an existing empty directory. rmdir refuses
        # to remove it if another writer populated it during verification.
        if exists and os.name == "nt":
            dest.rmdir()
        stage.rename(dest)
    return "installed"


def main(argv=None):
    parser = argparse.ArgumentParser(description=f"Offline installation of {RELEASE} (MIT).")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--source", type=Path, help="local upstream checkout or extracted archive")
    action.add_argument("--check", action="store_true", help="verify the installed tree without writing")
    parser.add_argument("--player", action="store_true", help="verify the separate, optional full player")
    parser.add_argument("--dest", type=Path, help="target (default: hongguo-web or watch-player)")
    args = parser.parse_args(argv)
    try:
        files = read_lock(args.player)
        default = LOCK.with_name("watch-player") if args.player else DEFAULT_DEST
        dest = Path(os.path.abspath(args.dest or default))
        if args.check:
            verified_files(dest, files, exact=True)
            status = "verified"
        else:
            status = install(Path(os.path.abspath(args.source)), dest, files)
    except (OSError, ValueError) as exc:
        print(f"hongguo-web: {exc}", file=sys.stderr)
        return 1
    print(f"{status}: {RELEASE}, {len(files)} files including MIT LICENSE, {dest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
