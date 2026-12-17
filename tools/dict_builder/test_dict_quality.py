"""Quality gate tests for built Tier 1 SQLite dictionaries."""

from __future__ import annotations

import json
import sqlite3
import time
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parents[2]
DICTS_DIR = REPO_ROOT / "assets" / "dicts"
LOCK_PATH = Path(__file__).resolve().parent / "sources.lock.json"
GOLDEN_PATH = REPO_ROOT / "tests" / "golden_cases.json"

LANG_CONFIG = {
    "EN": ("dict_en.db", "cedict", 50_000),
    "JA": ("dict_ja.db", "kaikki_ja", 15_000),
    "KO": ("dict_ko.db", "kaikki_ko", 10_000),
    "FR": ("dict_fr.db", "cfdict", 30_000),
}

REQUIRED_META_KEYS = {
    "schema_version",
    "lang",
    "source_name",
    "source_sha256",
    "built_at_utc",
    "entry_count",
}


def _open_ro(db_path: Path) -> sqlite3.Connection:
    conn = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True)
    conn.execute("PRAGMA mmap_size = 67108864;")
    return conn


@pytest.fixture(scope="module")
def lock_data() -> dict:
    return json.loads(LOCK_PATH.read_text(encoding="utf-8"))


@pytest.fixture(scope="module")
def golden_data() -> dict:
    return json.loads(GOLDEN_PATH.read_text(encoding="utf-8"))


@pytest.mark.parametrize("lang", ["EN", "JA", "KO", "FR"])
def test_schema_and_meta(lang: str, lock_data: dict) -> None:
    db_name, src_key, min_entries = LANG_CONFIG[lang]
    db_path = DICTS_DIR / db_name
    assert db_path.is_file(), f"Missing built DB: {db_path}"

    conn = _open_ro(db_path)
    try:
        page_size = conn.execute("PRAGMA page_size;").fetchone()[0]
        journal_mode = conn.execute("PRAGMA journal_mode;").fetchone()[0]
        assert page_size == 4096
        assert str(journal_mode).lower() != "wal"
        for suffix in ("-wal", "-shm", "-journal"):
            assert not Path(f"{db_path}{suffix}").exists()

        ddl_rows = dict(
            conn.execute(
                "SELECT name, sql FROM sqlite_master WHERE type='table';"
            ).fetchall()
        )
        assert "meta" in ddl_rows and "WITHOUT ROWID" in ddl_rows["meta"].upper()
        assert "entries" in ddl_rows and "WITHOUT ROWID" in ddl_rows["entries"].upper()

        meta = dict(conn.execute("SELECT key, value FROM meta;").fetchall())
        assert REQUIRED_META_KEYS.issubset(meta.keys())
        assert meta["schema_version"] == "1"
        assert meta["lang"] == lang
        assert meta["source_sha256"] == lock_data["sources"][src_key]["sha256"]

        actual_count = conn.execute("SELECT COUNT(*) FROM entries;").fetchone()[0]
        assert int(meta["entry_count"]) == actual_count
        assert actual_count >= min_entries
    finally:
        conn.close()


@pytest.mark.parametrize("lang", ["EN", "JA", "KO", "FR"])
def test_no_cleaning_artifacts(lang: str) -> None:
    db_name, _, _ = LANG_CONFIG[lang]
    conn = _open_ro(DICTS_DIR / db_name)
    try:
        bad_rows = conn.execute(
            """
            SELECT word_zh, commit_text, alt_text
            FROM entries
            WHERE commit_text = ''
               OR commit_text != trim(commit_text)
               OR commit_text LIKE '%(%'
               OR commit_text LIKE '%)%'
               OR commit_text LIKE '%[%'
               OR commit_text LIKE '%]%'
               OR commit_text LIKE '%（%'
               OR commit_text LIKE '%）%'
               OR commit_text LIKE '%;%'
               OR lower(commit_text) LIKE '%cl:%'
               OR lower(commit_text) LIKE '%variant of%'
               OR lower(commit_text) LIKE '%old variant%'
               OR lower(commit_text) LIKE '%abbr. for%'
               OR lower(commit_text) LIKE 'surname %'
               OR (alt_text IS NOT NULL AND (
                    alt_text = ''
                 OR alt_text != trim(alt_text)
                 OR alt_text LIKE '%(%'
                 OR alt_text LIKE '%)%'
                 OR alt_text LIKE '%[%'
                 OR alt_text LIKE '%]%'
                 OR alt_text LIKE '%;%'
                 OR lower(alt_text) LIKE '%cl:%'
               ))
            LIMIT 10;
            """
        ).fetchall()
        assert bad_rows == [], f"{lang} has uncleaned artifacts: {bad_rows}"
    finally:
        conn.close()


@pytest.mark.parametrize("lang", ["EN", "JA", "KO", "FR"])
def test_golden_hits_and_oov_cases(lang: str, golden_data: dict) -> None:
    db_name, _, _ = LANG_CONFIG[lang]
    conn = _open_ro(DICTS_DIR / db_name)
    try:
        expected_map: dict[str, str] = golden_data["tier1_hits"][lang]
        for word_zh, expected_commit in expected_map.items():
            row = conn.execute(
                "SELECT commit_text FROM entries WHERE word_zh = ?;", (word_zh,)
            ).fetchone()
            assert row is not None, f"{lang}: missing golden word '{word_zh}'"
            assert row[0] == expected_commit, (
                f"{lang}: '{word_zh}' expected '{expected_commit}', got '{row[0]}'"
            )

        for oov in golden_data["tier1_oov"]:
            row = conn.execute(
                "SELECT commit_text FROM entries WHERE word_zh = ?;", (oov,)
            ).fetchone()
            assert row is None, f"{lang}: expected '{oov}' to be OOV, got {row}"

        for item in golden_data["tier2_oov"]:
            zh = item["zh"]
            row = conn.execute(
                "SELECT commit_text FROM entries WHERE word_zh = ?;", (zh,)
            ).fetchone()
            assert row is None, f"{lang}: Tier 2 phrase '{zh}' should be OOV, got {row}"

        for ch in golden_data["single_char_oov_filter"]:
            row = conn.execute(
                "SELECT commit_text FROM entries WHERE word_zh = ?;", (ch,)
            ).fetchone()
            assert row is None, f"{lang}: single-char OOV '{ch}' must not exist, got {row}"
    finally:
        conn.close()


@pytest.mark.parametrize("lang", ["EN", "JA", "KO", "FR"])
def test_five_word_batch_query_under_1ms(lang: str, golden_data: dict) -> None:
    db_name, _, _ = LANG_CONFIG[lang]
    conn = _open_ro(DICTS_DIR / db_name)
    candidates = golden_data["candidate_page_example"]["candidates"]
    sql = "SELECT word_zh, commit_text FROM entries WHERE word_zh IN (?, ?, ?, ?, ?);"
    try:
        # Warmup mmap & SQLite statement cache
        for _ in range(20):
            conn.execute(sql, candidates).fetchall()

        timings_ms: list[float] = []
        for _ in range(200):
            t0 = time.perf_counter()
            rows = dict(conn.execute(sql, candidates).fetchall())
            dt_ms = (time.perf_counter() - t0) * 1000.0
            timings_ms.append(dt_ms)
            assert "战斗" in rows

        timings_ms.sort()
        p50 = timings_ms[len(timings_ms) // 2]
        p99 = timings_ms[int(len(timings_ms) * 0.99)]
        assert p50 < 1.0, f"{lang} 5-word batch P50={p50:.3f} ms >= 1.0 ms"
        assert p99 < 2.0, f"{lang} 5-word batch P99={p99:.3f} ms >= 2.0 ms"
    finally:
        conn.close()
