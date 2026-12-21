#!/usr/bin/env python3
"""Cross-platform idempotent downloader for JieLi e_badge_707_sdk_200.

SPDX-License-Identifier: AGPL-3.0-or-later
Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.

Fixes Linux/macOS compatibility (uses native `curl` instead of Windows `curl.exe`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.parse
import urllib.request
from pathlib import Path

BASE_URL = "https://gitlab.zh-jieli.com/e_badge/e_badge_707_sdk_200"
API_TREE = "https://gitlab.zh-jieli.com/api/v4/projects/e_badge%2Fe_badge_707_sdk_200/repository/tree"
# R1-22: pinned commit SHA of JieLi e_badge_707_sdk_200 (2025-09-09)
REF = "d0167685d032d745d88fe50233302edd46941622"
MANIFEST_PATH = Path(__file__).resolve().parent / "sdk_manifest.sha256"

ROOT_RAW_FILES = ["README.md", ".gitignore", "project.jlproj"]
DIRECT_SUBTREES = [
    "SDK/.vscode",
    "SDK/audio",
    "SDK/build",
    "SDK/interface",
    "SDK/tools",
    "SDK/cpu/components",
    "SDK/cpu/config",
    "SDK/cpu/periph_demo",
    "SDK/cpu/power",
    "SDK/cpu/br35/charge",
    "SDK/cpu/br35/liba",
    "SDK/cpu/br35/periph",
    "SDK/cpu/br35/power",
    "SDK/cpu/br35/ui_driver",
]
SPLIT_DIRS = ["SDK", "SDK/apps", "SDK/cpu/br35", "SDK/cpu/br35/tools"]
SKIP_SUBTREES = {"SDK/cpu/br35/tools/UI工程"}


def safe_name(path: str) -> str:
    return path.replace("/", "__").replace(".", "_")


def list_tree(repo_path: str) -> list[dict]:
    items: list[dict] = []
    page = 1
    while True:
        q = urllib.parse.urlencode({"per_page": 100, "page": page, "path": repo_path, "ref": REF})
        req = urllib.request.Request(f"{API_TREE}?{q}", headers={"User-Agent": "curl/8.0"})
        with urllib.request.urlopen(req, timeout=30) as resp:
            batch = json.loads(resp.read().decode("utf-8"))
        if not batch:
            break
        items.extend(batch)
        if len(batch) < 100:
            break
        page += 1
    return items


def curl_download(url: str, dst: Path) -> None:
    curl_bin = "curl.exe" if os.name == "nt" else "curl"
    part = dst.with_name(dst.name + ".part")
    if part.exists():
        part.unlink()
    cmd = [
        curl_bin,
        "-fL",
        "--http1.1",
        "--retry",
        "3",
        "--retry-delay",
        "3",
        "--connect-timeout",
        "20",
        "-sS",
        "-o",
        str(part),
        url,
    ]
    res = subprocess.run(cmd)
    if res.returncode != 0 or not part.exists():
        if part.exists():
            part.unlink()
        raise RuntimeError(f"{curl_bin} failed (rc={res.returncode}) for {url}")
    part.replace(dst)


def fetch_raw_file(repo_path: str, sdk_dir: Path, done_dir: Path, force: bool) -> None:
    marker = done_dir / f"raw_{safe_name(repo_path)}.done"
    dst = sdk_dir / repo_path
    if marker.exists() and dst.exists() and not force:
        return
    dst.parent.mkdir(parents=True, exist_ok=True)
    enc = "/".join(urllib.parse.quote(p, safe="") for p in repo_path.split("/"))
    url = f"{BASE_URL}/-/raw/{REF}/{enc}"
    curl_download(url, dst)
    marker.write_text("ok\n", encoding="utf-8")


def fetch_subtree(subpath: str, sdk_dir: Path, cache_dir: Path, done_dir: Path, force: bool) -> None:
    marker = done_dir / f"tree_{safe_name(subpath)}.done"
    if marker.exists() and not force:
        print(f"[fetch_sdk] skip {subpath} (cached)")
        return

    tar_path = cache_dir / f"{safe_name(subpath)}.tar.gz"
    q = urllib.parse.urlencode({"path": subpath})
    url = f"{BASE_URL}/-/archive/{REF}/e_badge_707_sdk_200-{REF}.tar.gz?{q}"

    for attempt in range(1, 3):
        if force or not tar_path.exists():
            print(f"[fetch_sdk] downloading {subpath} (attempt {attempt})...")
            curl_download(url, tar_path)
        try:
            with tarfile.open(tar_path, "r:gz") as tf:
                for m in tf.getmembers():
                    if m.islnk() or m.issym():
                        continue
                    parts = m.name.split("/", 1)
                    if len(parts) < 2 or not parts[1]:
                        continue
                    rel = Path(parts[1])
                    if rel.is_absolute() or ".." in rel.parts:
                        raise RuntimeError(f"Unsafe archive path: {m.name}")
                    target = sdk_dir / rel
                    if m.isdir():
                        target.mkdir(parents=True, exist_ok=True)
                    elif m.isfile():
                        target.parent.mkdir(parents=True, exist_ok=True)
                        src_f = tf.extractfile(m)
                        if src_f is None:
                            continue
                        with src_f, open(target, "wb") as out_f:
                            shutil.copyfileobj(src_f, out_f)
            break
        except (tarfile.TarError, EOFError, OSError) as exc:
            print(f"[fetch_sdk] extract failed for {subpath}: {exc}")
            if tar_path.exists():
                tar_path.unlink()
            if attempt == 2:
                raise
    marker.write_text("ok\n", encoding="utf-8")
    print(f"[fetch_sdk] ok {subpath}")


def verify_manifest(sdk_dir: Path) -> None:
    if not MANIFEST_PATH.exists():
        raise RuntimeError(f"SDK manifest missing: {MANIFEST_PATH}")
    checked = 0
    for raw_line in MANIFEST_PATH.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        want_sha, rel_path = line.split(None, 1)
        rel_path = rel_path.strip()
        target = sdk_dir / rel_path
        orig = target.with_name(target.name + ".t3orig")
        check_path = orig if orig.exists() else target
        if not check_path.exists():
            raise RuntimeError(f"SDK manifest check failed: missing {target}")
        h = hashlib.sha256()
        with check_path.open("rb") as f:
            for chunk in iter(lambda: f.read(65536), b""):
                h.update(chunk)
        got_sha = h.hexdigest()
        if got_sha != want_sha:
            raise RuntimeError(
                f"SDK manifest SHA-256 mismatch for {rel_path}:\n  want: {want_sha}\n  got:  {got_sha}"
            )
        checked += 1
    print(f"[fetch_sdk] Manifest verified OK ({checked} pinned SDK files match {REF[:12]}).")


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description="Fetch JieLi AC707N SDK (e_badge_707_sdk_200)")
    parser.add_argument("--dest", type=Path, default=repo_root / ".ref" / "Open-Atorch-T3" / "sdk" / "ac707n")
    parser.add_argument("--cache", type=Path, default=repo_root / ".ref" / "cache" / "sdk-chunks")
    parser.add_argument("--force", action="store_true")
    parser.add_argument("--verify-only", action="store_true", help="Verify pinned SDK SHA-256 manifest without downloading")
    args = parser.parse_args()

    sdk_dir = args.dest
    cache_dir = args.cache
    done_dir = cache_dir / "done"
    complete_flag = sdk_dir / ".sdk-complete"
    makefile = sdk_dir / "SDK" / "Makefile"

    if args.verify_only:
        verify_manifest(sdk_dir)
        return 0

    if complete_flag.exists() and makefile.exists() and not args.force:
        verify_manifest(sdk_dir)
        print(f"[fetch_sdk] AC707N SDK already ready at {sdk_dir}")
        return 0

    if args.force and sdk_dir.exists():
        shutil.rmtree(sdk_dir)
    if args.force and done_dir.exists():
        shutil.rmtree(done_dir)

    sdk_dir.mkdir(parents=True, exist_ok=True)
    cache_dir.mkdir(parents=True, exist_ok=True)
    done_dir.mkdir(parents=True, exist_ok=True)

    for f in ROOT_RAW_FILES:
        fetch_raw_file(f, sdk_dir, done_dir, args.force)

    subtrees = list(DIRECT_SUBTREES)
    for parent in SPLIT_DIRS:
        for entry in list_tree(parent):
            if entry["type"] == "blob":
                fetch_raw_file(entry["path"], sdk_dir, done_dir, args.force)
            elif (
                entry["type"] == "tree"
                and entry["path"] not in subtrees
                and entry["path"] not in SPLIT_DIRS
                and entry["path"] != "SDK/cpu"
            ):
                if entry["path"] in SKIP_SUBTREES:
                    print(f"[fetch_sdk] skip optional non-build dir: {entry['path']}")
                elif parent in ("SDK/apps", "SDK/cpu/br35/tools"):
                    subtrees.append(entry["path"])

    for st in subtrees:
        fetch_subtree(st, sdk_dir, cache_dir, done_dir, args.force)

    required = [
        sdk_dir / "SDK" / "Makefile",
        sdk_dir / "SDK" / "cpu" / "br35" / "sdk_ld.c",
        sdk_dir / "SDK" / "apps",
    ]
    missing = [str(p) for p in required if not p.exists()]
    if missing:
        raise RuntimeError(f"SDK incomplete, missing: {missing}")

    verify_manifest(sdk_dir)
    complete_flag.write_text(f"e_badge_707_sdk_200 {REF}\n", encoding="utf-8")
    print(f"[fetch_sdk] Done: {makefile}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
