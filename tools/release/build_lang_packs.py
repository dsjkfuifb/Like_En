#!/usr/bin/env python3
"""Build on-demand JA/KO/FR offline NMT language packs and packs.json manifest.

Usage:
  python tools/release/build_lang_packs.py --version 0.2.0 --repo dsjkfuifb/Like_En

Outputs into out/lang-packs/:
  - like_en-pack-ja.zip  (opus-mt-tc-big-zh-ja-int8/)
  - like_en-pack-fr.zip  (opus-mt-en-fr-int8/)
  - like_en-pack-ko.zip  (opus-mt-tc-big-en-ko-int8/)
  - packs.json           (download URLs, SHA-256, size_bytes, metadata)
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import re
import sys
import zipfile
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
DEFAULT_MODELS_DIR = REPO_ROOT / "assets" / "models"
DEFAULT_OUT_DIR = REPO_ROOT / "out" / "lang-packs"

REQUIRED_MODEL_FILES = ("model.bin", "source.spm", "target.spm")

PACK_SPECS = (
    {
        "lang": "JA",
        "name": "日本語 (JA)",
        "description": "日语离线长句神经翻译模型 (OPUS-MT INT8)",
        "model_dir": "opus-mt-tc-big-zh-ja-int8",
        "archive_name": "like_en-pack-ja.zip",
        "license": "CC-BY-4.0",
    },
    {
        "lang": "FR",
        "name": "Français (FR)",
        "description": "法语离线长句神经翻译模型 (OPUS-MT INT8)",
        "model_dir": "opus-mt-en-fr-int8",
        "archive_name": "like_en-pack-fr.zip",
        "license": "Apache-2.0",
    },
    {
        "lang": "KO",
        "name": "한국어 (KO)",
        "description": "韩语离线长句神经翻译模型 (OPUS-MT INT8)",
        "model_dir": "opus-mt-tc-big-en-ko-int8",
        "archive_name": "like_en-pack-ko.zip",
        "license": "CC-BY-4.0",
    },
)

FIXED_ZIP_TIME = (2026, 1, 1, 0, 0, 0)


def normalize_version(raw: str) -> str:
    ver = raw.strip()
    if ver.startswith(("v", "V")):
        ver = ver[1:]
    if not re.match(r"^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$", ver):
        raise ValueError(f"Invalid semantic version: {raw!r}")
    return ver


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def build_pack_zip(
    model_root: Path,
    model_dir_name: str,
    out_zip: Path,
    compress_level: int,
) -> tuple[int, int, int]:
    src_dir = model_root / model_dir_name
    if not src_dir.is_dir():
        raise FileNotFoundError(f"Model directory missing: {src_dir}")

    for req in REQUIRED_MODEL_FILES:
        req_path = src_dir / req
        if not req_path.is_file() or req_path.stat().st_size == 0:
            raise FileNotFoundError(f"Required model file missing or empty: {req_path}")

    files = sorted(p for p in src_dir.rglob("*") if p.is_file())
    uncompressed_bytes = sum(p.stat().st_size for p in files)

    out_zip.parent.mkdir(parents=True, exist_ok=True)
    tmp_zip = out_zip.with_suffix(".zip.tmp")
    if tmp_zip.exists():
        tmp_zip.unlink()

    with zipfile.ZipFile(
        tmp_zip,
        mode="w",
        compression=zipfile.ZIP_DEFLATED,
        compresslevel=compress_level,
    ) as zf:
        for fpath in files:
            rel = fpath.relative_to(model_root).as_posix()
            zi = zipfile.ZipInfo(filename=rel, date_time=FIXED_ZIP_TIME)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            with fpath.open("rb") as src_f:
                zf.writestr(zi, src_f.read(), compress_type=zipfile.ZIP_DEFLATED, compresslevel=compress_level)

    # Verify archive integrity before atomic rename
    with zipfile.ZipFile(tmp_zip, mode="r") as zf:
        bad = zf.testzip()
        if bad is not None:
            tmp_zip.unlink(missing_ok=True)
            raise RuntimeError(f"Corrupted ZIP entry {bad} in {out_zip.name}")

    tmp_zip.replace(out_zip)
    return out_zip.stat().st_size, uncompressed_bytes, len(files)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Build Like_En on-demand JA/FR/KO NMT language packs and packs.json."
    )
    parser.add_argument("--version", default="0.2.0", help="Release version (default: 0.2.0)")
    parser.add_argument("--repo", default="dsjkfuifb/Like_En", help="GitHub owner/repo")
    parser.add_argument(
        "--models-dir",
        type=Path,
        default=DEFAULT_MODELS_DIR,
        help="Path to assets/models directory",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=DEFAULT_OUT_DIR,
        help="Output directory for language pack ZIPs and packs.json",
    )
    parser.add_argument(
        "--compress-level",
        type=int,
        default=6,
        choices=range(1, 10),
        help="ZIP deflate compression level 1-9 (default: 6)",
    )
    parser.add_argument(
        "--base-url",
        default="",
        help="Optional explicit base URL for downloads (default: GitHub Releases tag URL)",
    )
    args = parser.parse_args()

    version = normalize_version(args.version)
    repo = args.repo.strip().strip("/")
    base_url = (
        args.base_url.rstrip("/")
        if args.base_url
        else f"https://github.com/{repo}/releases/download/v{version}"
    )

    out_dir: Path = args.out_dir.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    pack_entries: list[dict[str, object]] = []
    total_zip_bytes = 0
    total_raw_bytes = 0

    for spec in PACK_SPECS:
        archive_name = spec["archive_name"]
        model_dir_name = spec["model_dir"]
        out_zip = out_dir / archive_name

        print(f"[PACK] Building {archive_name} from {model_dir_name} ...", flush=True)
        size_bytes, raw_bytes, file_count = build_pack_zip(
            args.models_dir.resolve(),
            model_dir_name,
            out_zip,
            args.compress_level,
        )
        digest = sha256_file(out_zip)
        total_zip_bytes += size_bytes
        total_raw_bytes += raw_bytes

        download_url = f"{base_url}/{archive_name}"
        pack_entries.append(
            {
                "lang": spec["lang"],
                "name": spec["name"],
                "description": spec["description"],
                "model_dir": model_dir_name,
                "archive_name": archive_name,
                "download_url": download_url,
                "sha256": digest,
                "size_bytes": size_bytes,
                "uncompressed_bytes": raw_bytes,
                "file_count": file_count,
                "license": spec["license"],
            }
        )
        print(
            f"  [OK] {archive_name}: {size_bytes / (1024 * 1024):.2f} MB "
            f"(raw {raw_bytes / (1024 * 1024):.2f} MB, {file_count} files) sha256={digest[:16]}...",
            flush=True,
        )

    manifest = {
        "schema_version": 1,
        "version": version,
        "repo": repo,
        "published_at": dt.date.today().isoformat(),
        "release_page": f"https://github.com/{repo}/releases/tag/v{version}",
        "builtin_langs": ["EN"],
        "packs": pack_entries,
    }
    manifest_path = out_dir / "packs.json"
    manifest_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    print(
        f"\n[DONE] Built {len(pack_entries)} language packs -> {out_dir}\n"
        f"       Total ZIP size: {total_zip_bytes / (1024 * 1024):.2f} MB "
        f"(raw {total_raw_bytes / (1024 * 1024):.2f} MB)\n"
        f"       Manifest: {manifest_path}",
        flush=True,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
