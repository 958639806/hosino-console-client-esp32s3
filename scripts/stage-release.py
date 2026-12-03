"""Stage the release in a new directory; never overwrite a developer's project."""
import argparse
import hashlib
import io
import json
import shutil
import subprocess
import zipfile
from pathlib import Path


def main():
    repo = Path(__file__).resolve().parents[1]
    ap = argparse.ArgumentParser(__doc__)
    ap.add_argument("--project", type=Path, required=True)
    ap.add_argument("--upstream", type=Path,
                    default=repo / "upstream/waveshare-esp32-s3-touch-amoled-2.16")
    args = ap.parse_args()
    project = args.project.resolve()
    if project.exists() or not str(project).isascii() or " " in str(project):
        ap.error("--project must be a new ASCII path without spaces")
    lock = json.loads((repo / "source-lock.json").read_bytes())
    base = subprocess.check_output(["git", "-C", str(args.upstream), "archive", "--format=zip",
                                    lock["upstream_commit"] + ":" + lock["upstream_project"]])
    index = json.loads((repo / "config/release-inputs.json").read_bytes())
    inputs = []
    for name, digest in index.items():
        data = (repo / "overlay-apps" / name).read_bytes()
        if name.endswith(".png"):
            canonical = data
        else:
            canonical = data.replace(b"\r\n", b"\n")
        if hashlib.sha256(canonical).hexdigest() != digest:
            raise ValueError("Release input differs from the index: " + name)
        inputs.append((name, canonical))
    project.mkdir(parents=True)
    with zipfile.ZipFile(io.BytesIO(base)) as archive:
        archive.extractall(project)
    for name, data in inputs:
        out = project / name
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_bytes(data)
    lock_data = (repo / "config/release-dependencies.lock.in").read_text(encoding="utf-8")
    (project / "dependencies.lock").write_text(lock_data.replace("@PROJECT@", project.as_posix()), encoding="utf-8")
    shutil.copyfile(repo / "config/release.sdkconfig", project / "sdkconfig")
    print(f"Staged {len(inputs)} release inputs over {lock['upstream_commit'][:12]} in {project}")


if __name__ == "__main__":
    main()
