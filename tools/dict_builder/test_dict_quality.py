"""Quality gate tests for built Tier 1 SQLite dictionaries."""

from __future__ import annotations

import json
import re
import sqlite3
import time
from pathlib import Path

import pytest
from build_dicts import (
    TradToSimpNormalizer,
    clean_single_clause,
    extract_cedict_clauses,
    normalize_en_infinitive,
)

REPO_ROOT = Path(__file__).resolve().parents[2]
DICTS_DIR = REPO_ROOT / "assets" / "dicts"
LOCK_PATH = Path(__file__).resolve().parent / "sources.lock.json"
OVERRIDES_PATH = Path(__file__).resolve().parent / "curated_overrides.json"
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

EXPECTED_ENTRY_COLUMNS = ["word_zh", "commit_text", "alt_text", "freq"]

CJK_ANY_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff]")
HANGUL_ANY_RE = re.compile(r"[\uac00-\ud7a3]")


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


@pytest.fixture(scope="module")
def overrides_data() -> dict:
    return json.loads(OVERRIDES_PATH.read_text(encoding="utf-8"))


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

        cols = [
            row[1] for row in conn.execute("PRAGMA table_info(entries);").fetchall()
        ]
        assert cols == EXPECTED_ENTRY_COLUMNS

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
               OR commit_text LIKE '%〔%'
               OR commit_text LIKE '%〕%'
               OR commit_text LIKE '%;%'
               OR commit_text LIKE '%^%'
               OR commit_text LIKE '%|%'
               OR lower(commit_text) LIKE '%cl:%'
               OR lower(commit_text) LIKE '%variant of%'
               OR lower(commit_text) LIKE '%old variant%'
               OR lower(commit_text) LIKE '%abbr. for%'
               OR lower(commit_text) LIKE '%abbr. to%'
               OR lower(commit_text) LIKE '%abbr. of%'
               OR lower(commit_text) LIKE '%also pr%'
               OR lower(commit_text) LIKE 'surname %'
               OR (alt_text IS NOT NULL AND (
                    alt_text = ''
                 OR alt_text != trim(alt_text)
                 OR alt_text LIKE '%(%'
                 OR alt_text LIKE '%)%'
                 OR alt_text LIKE '%[%'
                 OR alt_text LIKE '%]%'
                 OR alt_text LIKE '%〔%'
                 OR alt_text LIKE '%〕%'
                 OR alt_text LIKE '%;%'
                 OR alt_text LIKE '%^%'
                 OR alt_text LIKE '%|%'
                 OR lower(alt_text) LIKE '%cl:%'
                 OR lower(alt_text) LIKE '%also pr%'
               ))
            LIMIT 10;
            """
        ).fetchall()
        assert bad_rows == [], f"{lang} has uncleaned artifacts: {bad_rows}"

        if lang in ("EN", "FR"):
            # No CJK characters, quotes, colons, or dictionary shorthand (sb/sth/qch)
            shorthand_re = (
                re.compile(r"\b(?:sb|sth)\b", re.IGNORECASE)
                if lang == "EN"
                else re.compile(r"\b(?:qch|qqch|qqn)\b", re.IGNORECASE)
            )
            leaked = []
            for w, c, a in conn.execute(
                "SELECT word_zh, commit_text, alt_text FROM entries;"
            ):
                for val in (c, a):
                    if not val:
                        continue
                    if (
                        CJK_ANY_RE.search(val)
                        or '"' in val
                        or ":" in val
                        or shorthand_re.search(val)
                    ):
                        leaked.append((w, val))
                        break
                if len(leaked) >= 10:
                    break
            assert leaked == [], f"{lang} has CJK/quote/shorthand leaks: {leaked}"

        if lang == "JA":
            ja_bad = conn.execute(
                """
                SELECT word_zh, commit_text
                FROM entries
                WHERE commit_text LIKE '%の別表記%'
                   OR commit_text LIKE '%の異表記%'
                   OR commit_text LIKE '%の児化%'
                LIMIT 10;
                """
            ).fetchall()
            assert ja_bad == [], f"JA has meta-reference glosses: {ja_bad}"

        if lang == "KO":
            # Non-curated KO entries must contain at least one Hangul syllable
            ko_non_hangul = []
            for w, c, freq in conn.execute(
                "SELECT word_zh, commit_text, freq FROM entries WHERE freq < 10000;"
            ):
                if not HANGUL_ANY_RE.search(c):
                    ko_non_hangul.append((w, c))
                    if len(ko_non_hangul) >= 10:
                        break
            assert ko_non_hangul == [], f"KO has non-Hangul entries: {ko_non_hangul}"
    finally:
        conn.close()


def test_curated_overrides_file_and_db_sync(overrides_data: dict) -> None:
    # Ensure curated_overrides.json has zero duplicate keys and meets coverage bar
    dup_keys: list[str] = []

    def _check_dups(pairs: list[tuple[str, object]]) -> dict:
        out: dict[str, object] = {}
        for k, v in pairs:
            if k in out:
                dup_keys.append(k)
            out[k] = v
        return out

    json.loads(OVERRIDES_PATH.read_text(encoding="utf-8"), object_pairs_hook=_check_dups)
    assert dup_keys == [], f"Duplicate keys in curated_overrides.json: {dup_keys}"

    overrides = overrides_data["overrides"]
    assert len(overrides["EN"]) >= 300
    assert len(overrides["JA"]) >= 200
    assert len(overrides["KO"]) >= 200
    assert len(overrides["FR"]) >= 200

    for lang in ("EN", "JA", "KO", "FR"):
        db_name, _, _ = LANG_CONFIG[lang]
        conn = _open_ro(DICTS_DIR / db_name)
        try:
            for word_zh, (exp_commit, exp_alt) in overrides[lang].items():
                row = conn.execute(
                    "SELECT commit_text, alt_text, freq FROM entries WHERE word_zh = ?;",
                    (word_zh,),
                ).fetchone()
                assert row is not None, f"{lang}: missing curated override '{word_zh}'"
                assert row[0] == exp_commit, (
                    f"{lang}: '{word_zh}' commit expected '{exp_commit}', got '{row[0]}'"
                )
                assert row[1] == exp_alt, (
                    f"{lang}: '{word_zh}' alt expected '{exp_alt}', got '{row[1]}'"
                )
                assert row[2] == 10000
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


def test_modern_everyday_quality_regressions() -> None:
    """Verify key modern daily/tech words recovered and freed from archaic/wrong senses."""
    expectations: dict[str, dict[str, str]] = {
        "EN": {
            # Previously missing from dict_en.db due to semicolon clause rejection
            "速度": "speed",
            "虽然": "although",
            "正在": "currently",
            "事情": "matter",
            "方法": "method",
            "办法": "solution",
            "目的": "purpose",
            "搜索": "search",
            "保存": "save",
            "减少": "reduce",
            "取消": "cancel",
            "实现": "achieve",
            "认为": "think",
            "正确": "correct",
            "合理": "reasonable",
            "起床": "get up",
            "请假": "take leave",
            "出差": "business trip",
            "点赞": "like",
            "拉黑": "block",
            "打卡": "check in",
            "重启": "restart",
            # Previously wrong-sense / awkward CC-CEDICT glosses
            "质量": "quality",
            "发烧": "have a fever",
            "酒店": "hotel",
            "界面": "interface",
            "更新": "update",
            "卸载": "uninstall",
            "密码": "password",
            "账号": "account",
            "登录": "log in",
            "复制": "copy",
            "粘贴": "paste",
            "撤销": "undo",
            "刷新": "refresh",
            "设置": "settings",
            "性能": "performance",
            "内存": "memory",
            "显示器": "monitor",
            "算法": "algorithm",
            "部署": "deploy",
            "修复": "fix",
            "沟通": "communicate",
            "开心": "happy",
            "难过": "sad",
            "害怕": "afraid",
            "厉害": "awesome",
            "加油": "keep it up",
            "微信": "WeChat",
            "支付宝": "Alipay",
            "需要": "need",
            "觉得": "think",
            "应该": "should",
            "打车": "take a taxi",
            "实用": "practical",
            "不错": "nice",
            "卡顿": "lag",
        },
        "JA": {
            "结果": "結果",
            "太阳": "太陽",
            "原因": "原因",
            "目的": "目的",
            "以前": "以前",
            "需要": "必要",
            "重要": "重要",
            "完成": "完了",
            "成功": "成功",
            "大家": "みんな",
            "文件": "ファイル",
            "优化": "最適化",
            "界面": "インターフェース",
            "卸载": "アンインストール",
            "账号": "アカウント",
            "酒店": "ホテル",
            "帮助": "助ける",
            "想法": "考え",
        },
        "KO": {
            "哪里": "어디",
            "耳机": "이어폰",
            "提高": "높이다",
            "开心": "기쁘다",
            "感觉": "느낌",
            "需要": "필요",
            "重要": "중요하다",
            "完成": "완료",
            "成功": "성공",
            "大家": "모두",
            "文件": "파일",
            "质量": "품질",
            "优化": "최적화",
            "卸载": "제거",
            "酒店": "호텔",
            "多少": "얼마",
            "引起": "일으키다",
        },
        "FR": {
            "非常": "très",
            "真的": "vraiment",
            "不客气": "de rien",
            "加油": "courage",
            "厉害": "impressionnant",
            "便宜": "pas cher",
            "卸载": "désinstaller",
            "更新": "mettre à jour",
            "密码": "mot de passe",
            "设置": "paramètres",
            "保存": "enregistrer",
            "复制": "copier",
            "粘贴": "coller",
            "紧张": "nerveux",
            "清楚": "clair",
            "诚实": "honnête",
            "沟通": "communiquer",
            "酒店": "hôtel",
        },
    }

    for lang, expected_map in expectations.items():
        db_name, _, _ = LANG_CONFIG[lang]
        conn = _open_ro(DICTS_DIR / db_name)
        try:
            for word_zh, expected_commit in expected_map.items():
                row = conn.execute(
                    "SELECT commit_text FROM entries WHERE word_zh = ?;", (word_zh,)
                ).fetchone()
                assert row is not None, f"{lang}: missing expected word '{word_zh}'"
                assert row[0] == expected_commit, (
                    f"{lang}: '{word_zh}' expected '{expected_commit}', got '{row[0]}'"
                )
        finally:
            conn.close()


def test_en_infinitive_and_cleaning_heuristics() -> None:
    # Infinitive stripping vs prepositional 'to'
    assert normalize_en_infinitive("to download") == "download"
    assert normalize_en_infinitive("to take a taxi") == "take a taxi"
    assert normalize_en_infinitive("to pay attention to") == "pay attention to"
    assert normalize_en_infinitive("to order") == "order"
    assert normalize_en_infinitive("to the east of") == "to the east of"
    assert normalize_en_infinitive("to date") == "to date"

    # Raw meta rejections caught before punctuation stripping
    assert clean_single_clause("also pr. [xia4zai4]", "EN") is None
    assert clean_single_clause("abbr. to 華航|华航", "EN") is None
    assert clean_single_clause("Mandarin equivalent: 的", "EN") is None
    assert clean_single_clause("to wink at sb", "EN") is None

    # JA ruby & same-as prefix normalization
    assert clean_single_clause("（日本語に同じ）目的。", "JA") == "目的"
    assert clean_single_clause("（方法など）考^(（かんが）)える", "JA") == "考える"
    assert clean_single_clause("「帐号」の別表記。", "JA") is None

    # Multi-synonym semicolon clause recovery (4+ items no longer dropped)
    clauses = extract_cedict_clauses(
        "speed; rate; velocity; (music) tempo", "EN", "su4 du4"
    )
    texts = [t for t, _ in clauses]
    assert "speed" in texts and "rate" in texts

    # Non-curated EN DB should have minimal residual 'to ...' prefixes (prepositional only)
    conn = _open_ro(DICTS_DIR / "dict_en.db")
    try:
        to_count = conn.execute(
            "SELECT COUNT(*) FROM entries WHERE lower(commit_text) LIKE 'to %';"
        ).fetchone()[0]
        assert to_count < 100, f"Too many EN 'to ...' prefixes remaining: {to_count}"
    finally:
        conn.close()


def test_trad_to_simp_normalizer_preserves_simplified() -> None:
    lines = [
        "需要 需要 [xu1 yao4] /to need/",
        "重要 重要 [zhong4 yao4] /important/",
        "完成 完成 [wan2 cheng2] /to complete/",
        "成功 成功 [cheng2 gong1] /to succeed/",
        "成 城 [cheng2] /typo variant/",
        "開始 开始 [kai1 shi4] /to begin/",
        "實現 实现 [shi2 xian4] /to achieve/",
    ]
    norm = TradToSimpNormalizer()
    norm.fit_from_cedict_lines(lines)
    assert norm.normalize("需要") == "需要"
    assert norm.normalize("重要") == "重要"
    assert norm.normalize("完成") == "完成"
    assert norm.normalize("成功") == "成功"
    assert norm.normalize("開始") == "开始"
    assert norm.normalize("實現") == "实现"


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
