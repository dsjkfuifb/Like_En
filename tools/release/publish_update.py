#!/usr/bin/env python3
"""Generate a signed-checksum update.json manifest for Like_En GitHub Releases.

Usage example:
  python tools/release/publish_update.py \
    --version 0.2.0 \
    --repo yourname/Like_En \
    --installer Like_En-0.2.0-setup.exe \
    --title "Like_En 0.2.0 正式发布" \
    --notes "• 新增：离线翻译提速\n• 修复：已知兼容性问题" \
    --out out/update.json

Optional one-time repo binding:
  python tools/release/publish_update.py --configure-feed --repo yourname/Like_En
"""

from __future__ import annotations

import argparse
import datetime as dt
import hashlib
import json
import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parents[2]
BILINGUAL_YAML = REPO_ROOT / "assets" / "config" / "bilingual.yaml"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def normalize_version(raw: str) -> str:
    ver = raw.strip()
    if ver.startswith(("v", "V")):
        ver = ver[1:]
    if not re.match(r"^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$", ver):
        raise ValueError(f"Invalid semantic version: {raw!r} (expected e.g. 0.2.0)")
    return ver


def update_bilingual_feed_url(repo: str, custom_feed_url: str | None = None) -> str:
    feed_url = (
        custom_feed_url.strip()
        if custom_feed_url
        else f"https://github.com/{repo.strip().strip('/')}/releases/latest/download/update.json"
    )
    if not feed_url.startswith("https://"):
        raise ValueError(f"Feed URL must use HTTPS: {feed_url}")

    text = BILINGUAL_YAML.read_text(encoding="utf-8")
    pattern = re.compile(r'^(\s*feed_url:\s*).*$', re.MULTILINE)
    if pattern.search(text):
        new_text = pattern.sub(rf'\1"{feed_url}"', text, count=1)
    else:
        suffix = "" if text.endswith("\n") else "\n"
        new_text = (
            text
            + suffix
            + "\nupdate:\n"
            + "  enabled: true\n"
            + f'  feed_url: "{feed_url}"\n'
            + "  check_interval_hours: 24\n"
        )
    BILINGUAL_YAML.write_text(new_text, encoding="utf-8")
    return feed_url


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate Like_En update.json manifest for GitHub Releases or static HTTPS hosting."
    )
    parser.add_argument("--version", help="Release semantic version, e.g. 0.2.0")
    parser.add_argument(
        "--repo",
        help="GitHub repository in 'owner/repo' format (e.g. alice/Like_En)",
    )
    parser.add_argument(
        "--installer",
        help="Path to the built installer EXE (e.g. Like_En-0.2.0-setup.exe)",
    )
    parser.add_argument(
        "--download-url",
        help="Explicit HTTPS download URL (optional if --repo is provided)",
    )
    parser.add_argument(
        "--release-page",
        help="Optional HTTPS release page URL (defaults to GitHub tag page when --repo is provided)",
    )
    parser.add_argument("--title", help="Notification title shown in update dialog")
    parser.add_argument(
        "--notes",
        help="Release notes text (literal '\\n' sequences are expanded to newlines)",
    )
    parser.add_argument(
        "--notes-file",
        help="UTF-8 text/markdown file containing release notes",
    )
    parser.add_argument(
        "--mandatory",
        action="store_true",
        help="Hide 'Skip this version' button in client notification dialog",
    )
    parser.add_argument(
        "--out",
        default=str(REPO_ROOT / "out" / "update.json"),
        help="Output path for update.json (default: out/update.json)",
    )
    parser.add_argument(
        "--configure-feed",
        action="store_true",
        help="Also update assets/config/bilingual.yaml update.feed_url for --repo / --feed-url",
    )
    parser.add_argument(
        "--feed-url",
        help="Custom HTTPS feed URL used with --configure-feed",
    )

    args = parser.parse_args()

    if args.configure_feed:
        if not args.repo and not args.feed_url:
            parser.error("--configure-feed requires --repo or --feed-url")
        bound = update_bilingual_feed_url(args.repo or "", args.feed_url)
        print(f"[OK] Updated {BILINGUAL_YAML} -> update.feed_url = {bound}")
        if not args.version and not args.installer:
            return 0

    if not args.version or not args.installer:
        parser.error("--version and --installer are required to generate update.json")

    version = normalize_version(args.version)
    installer_path = Path(args.installer).resolve()
    if not installer_path.is_file():
        print(f"[ERROR] Installer not found: {installer_path}", file=sys.stderr)
        return 1

    if args.download_url:
        download_url = args.download_url.strip()
    elif args.repo:
        repo = args.repo.strip().strip("/")
        download_url = (
            f"https://github.com/{repo}/releases/download/v{version}/{installer_path.name}"
        )
    else:
        parser.error("Provide either --repo or --download-url")

    if not download_url.startswith("https://"):
        print(f"[ERROR] download_url must use https://: {download_url}", file=sys.stderr)
        return 1

    release_page = (args.release_page or "").strip()
    if not release_page and args.repo:
        repo = args.repo.strip().strip("/")
        release_page = f"https://github.com/{repo}/releases/tag/v{version}"

    if args.notes_file:
        notes = Path(args.notes_file).read_text(encoding="utf-8").strip()
    elif args.notes:
        notes = args.notes.replace("\\n", "\n").strip()
    else:
        notes = "• 优化双语伴随翻译体验与稳定性"

    print(f"[INFO] Computing SHA-256 for {installer_path.name} ...")
    digest = sha256_file(installer_path)
    size_bytes = installer_path.stat().st_size

    manifest = {
        "schema_version": 1,
        "version": version,
        "title": (args.title or f"Like_En {version} 正式发布").strip(),
        "notes": notes,
        "download_url": download_url,
        "sha256": digest,
        "size_bytes": size_bytes,
        "published_at": dt.date.today().isoformat(),
        "release_page": release_page,
        "mandatory": bool(args.mandatory),
    }

    out_path = Path(args.out).resolve()
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )

    print(f"[OK] Generated manifest: {out_path}")
    print(f"     version   : {version}")
    print(f"     size      : {size_bytes:,} bytes ({size_bytes / (1024 * 1024):.2f} MB)")
    print(f"     sha256    : {digest}")
    print(f"     download  : {download_url}")
    if args.repo:
        repo = args.repo.strip().strip("/")
        print("\nNext step — publish to GitHub Releases:")
        print(
            f'  gh release create v{version} "{installer_path}" "{out_path}" '
            f'--repo {repo} --title "{manifest["title"]}" --notes "{notes}"'
        )
        print(
            "\nOr upload BOTH files manually on GitHub Releases page:\n"
            f"  1) {installer_path.name}\n"
            f"  2) {out_path.name}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
