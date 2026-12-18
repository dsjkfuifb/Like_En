"""Deterministic offline ETL pipeline to build Tier 1 SQLite dictionaries.

Builds read-only WITHOUT ROWID SQLite3 databases for Bilingual-IME:
  - assets/dicts/dict_en.db (CC-CEDICT, CC-BY-SA-4.0)
  - assets/dicts/dict_ja.db (Kaikki.org Japanese Wiktionary, CC-BY-SA-3.0/GFDL)
  - assets/dicts/dict_ko.db (Kaikki.org Korean Wiktionary, CC-BY-SA-3.0/GFDL)
  - assets/dicts/dict_fr.db (CFDICT, CC-BY-SA-3.0)

Strictly conforms to docs/PROJECT_MASTER_PLAN.md §4.4, §5.2, and ADR-004/005/006.
"""

from __future__ import annotations

import argparse
import collections
import gzip
import hashlib
import json
import os
import re
import sqlite3
import urllib.request
from collections.abc import Iterable
from dataclasses import dataclass
from datetime import UTC, datetime
from pathlib import Path

CEDICT_LINE_RE = re.compile(r"^(\S+)\s+(\S+)\s+\[([^\]]+)\]\s+/(.+)/\s*$")
CJK_HEADWORD_RE = re.compile(r"^[\u3400-\u4dbf\u4e00-\u9fff]{1,12}$")
CJK_ANY_RE = re.compile(r"[\u3400-\u4dbf\u4e00-\u9fff]")
HANGUL_ANY_RE = re.compile(r"[\uac00-\ud7a3]")
PINYIN_TONE_RE = re.compile(r"\b[a-zA-ZüÜ]+[1-5]\b")
JA_RUBY_RE = re.compile(
    r"\^\([^()]*（[^（）]*）[^()]*\)|\^\([^()]*\)|\^（[^（）]*）"
)
JA_SAME_AS_PREFIX_RE = re.compile(
    r"^[（(]\s*(?:日本語に同じ|日本語とほぼ同じ|日本語と同様)\s*[）)]\s*"
)
PARENS_RE = re.compile(
    r"\([^()]*\)|\[[^\[\]]*\]|（[^（）]*）|【[^【】]*】|〔[^〔〕]*〕|<[^<>]*>"
)
CL_RE = re.compile(r"\bCL\s*:[^/;]*", re.IGNORECASE)
WHITESPACE_RE = re.compile(r"\s+")
SPACE_BEFORE_PUNCT_RE = re.compile(r"\s+([,;:!?])")

DEFAULT_OVERRIDES_PATH = Path(__file__).resolve().parent / "curated_overrides.json"

EN_RAW_REJECT_RE = re.compile(
    r"(?:\bvariant of\b|\bold variant\b|\barchaic variant\b|\berhua variant\b|"
    r"\bsurname\b|\babbr\.?\s+(?:for|of|to)\b|\babbreviation\b|\bsame as\b|"
    r"\bused in\b|\bclassifier for\b|\bkangxi radical\b|\balso written\b|"
    r"\balso called\b|\balso translated\b|\balso pr\.?\b|\btaiwan pr\.?\b|"
    r"\bpr\.\s*\[|\brefers to\b|\b(?:mandarin|prc|tw|taiwan|japanese|korean)\s+equivalent\b|"
    r"\bone of the\b|\bcounty in\b|\bdistrict of\b|\bprefecture\b|\btownship\b|"
    r"^see\s+|^see also\b|^lit\.|^fig\.|^CL\s*:)",
    re.IGNORECASE,
)

EN_CLAUSE_REJECT_RE = re.compile(
    r"(?:\bsb\b|\bsb's\b|\bsth\b|\betc\.?\b|\be\.g\.|\bi\.e\.|\besp\.|"
    r"\busu\.|\bapprox\.|\borig\.|\blit\.|\bfig\.|[:\"|~～^])",
    re.IGNORECASE,
)

EN_PREP_TO_NEXT = frozenset(
    {
        "the",
        "a",
        "an",
        "this",
        "that",
        "these",
        "those",
        "my",
        "your",
        "his",
        "her",
        "its",
        "our",
        "their",
        "one's",
        "some",
        "any",
        "no",
        "all",
        "every",
        "each",
        "date",
        "perfection",
        "death",
        "boot",
        "wit",
        "extremes",
        "excess",
        "zero",
        "oneself",
        "whom",
        "what",
        "which",
        "nothing",
        "nowhere",
        "heaven",
        "hell",
    }
)

FR_RAW_REJECT_RE = re.compile(
    r"(?:\bvariante de\b|\bancienne variante\b|\bnom de famille\b|\babréviation\b|"
    r"\bclassificateur\b|\butilisé dans\b|\bradical kangxi\b|\bégalement écrit\b|"
    r"\bpron\.?\b|^voir\s+|\bcf\.?\b|\bdynastie\b|\bdistrict de\b|\bcomté de\b)",
    re.IGNORECASE,
)

FR_CLAUSE_REJECT_RE = re.compile(
    r"(?:\bqch\b|\bqqch\b|\bqqn\b|\betc\.?\b|\bcf\.?\b|[:\"|~～^])",
    re.IGNORECASE,
)

JA_REJECT_RE = re.compile(
    r"(?:日本語に同じ|日本語とほぼ同じ|日本語と同様|異体字|旧字体|略称|百家姓|"
    r"姓の一つ|中国人の姓|の地名|の国名|の王朝|の別称|の古称|に同じ|"
    r"を指す|のこと$|の状態$|部首|漢字の一つ|"
    r"の別表記|の異表記|の児化|の別形|の古形|の簡体字|の繁体字|の略記|"
    r"の一つ$|の一種$|の呼称$|の俗称$|の駒)"
)

KO_REJECT_RE = re.compile(
    r"(?:중국인의 성|성의 하나|백가성|옛 이름|나라 이름|땅 이름|지명|"
    r"의 약자|의 이체자|를 뜻하는|을 이르는|성씨|부수|한자의 하나|"
    r"의 연호|의 일종|의 하나|을 가리킴|를 가리킴|의 뜻$)"
)

DIALECT_OR_ARCHAIC_HINT_RE = re.compile(
    r"[（(][^()（）]*(?:dialect|coll\.|colloquial|archaic|literary|dated|slang|"
    r"obs\.|obsolete|cantonese|hakka|min nan|taiwan|tw|wu|regional|fig\.|"
    r"arch\.|fam\.|vulg\.|old|derog\.|humorous|euphem\.|"
    r"広東語|方言|古語|古用法|文語|俗語|廃語|閩南語|방언|고어|문어|속어)[^()（）]*[）)]",
    re.IGNORECASE,
)

TECHNICAL_DOMAIN_HINT_RE = re.compile(
    r"[（(][^()（）]*(?:math\.|physics|music|botany|zoology|chem\.|astron\.|"
    r"geol\.|anatomy|martial arts|opera|chess|mahjong|tcm|myth\.|buddhism|"
    r"taoism|linguistics|grammar|medicine|med\.|law|elec\.|mech\.)[^()（）]*[）)]",
    re.IGNORECASE,
)

MODERN_TECH_HINT_RE = re.compile(
    r"[（(][^()（）]*(?:computing|internet|software|it|tech)[^()（）]*[）)]",
    re.IGNORECASE,
)

TILDE_RE = re.compile(r"[~～〜]")
ELLIPSIS_RE = re.compile(r"\.\.\.|…")

FORBIDDEN_ARTIFACT_RE = re.compile(r"[;\(\)\[\]（）【】〔〕|^]|CL\s*:", re.IGNORECASE)


def load_curated_overrides(
    path: Path = DEFAULT_OVERRIDES_PATH,
) -> dict[str, dict[str, tuple[str, str | None]]]:
    """Load curated IME overrides from JSON with strict artifact validation."""
    if not path.is_file():
        return {"EN": {}, "JA": {}, "KO": {}, "FR": {}}
    raw = json.loads(path.read_text(encoding="utf-8"))
    overrides_obj = raw.get("overrides", {})
    result: dict[str, dict[str, tuple[str, str | None]]] = {}
    for lang, mapping in overrides_obj.items():
        lang_map: dict[str, tuple[str, str | None]] = {}
        for word_zh, pair in mapping.items():
            if not CJK_HEADWORD_RE.match(word_zh):
                raise ValueError(f"Invalid curated CJK headword ({lang}): {word_zh!r}")
            if not isinstance(pair, list) or len(pair) != 2:
                raise ValueError(
                    f"Curated override for {lang}:{word_zh} must be [commit, alt]"
                )
            commit_text, alt_text = pair[0], pair[1]
            if not isinstance(commit_text, str) or not commit_text.strip():
                raise ValueError(f"Empty curated commit_text for {lang}:{word_zh}")
            if commit_text != commit_text.strip() or FORBIDDEN_ARTIFACT_RE.search(
                commit_text
            ):
                raise ValueError(
                    f"Curated commit_text has forbidden artifact ({lang}:{word_zh}): {commit_text!r}"
                )
            if alt_text is not None:
                if not isinstance(alt_text, str) or not alt_text.strip():
                    raise ValueError(f"Invalid curated alt_text for {lang}:{word_zh}")
                if alt_text != alt_text.strip() or FORBIDDEN_ARTIFACT_RE.search(
                    alt_text
                ):
                    raise ValueError(
                        f"Curated alt_text has forbidden artifact ({lang}:{word_zh}): {alt_text!r}"
                    )
            lang_map[word_zh] = (commit_text, alt_text)
        result[lang] = lang_map
    return result


CURATED_OVERRIDES: dict[str, dict[str, tuple[str, str | None]]] = (
    load_curated_overrides()
)


@dataclass
class Candidate:
    text: str
    score: int
    order: int


class TradToSimpNormalizer:
    """Deterministic Traditional-to-Simplified converter built from CC-CEDICT."""

    def __init__(self) -> None:
        self.identity_words: set[str] = set()
        self.word_map: dict[str, str] = {}
        self.char_map: dict[str, str] = {}

    def fit_from_cedict_lines(self, lines: Iterable[str]) -> None:
        char_counts: dict[str, collections.Counter[str]] = collections.defaultdict(
            collections.Counter
        )
        raw_pairs: list[tuple[str, str]] = []
        for line in lines:
            m = CEDICT_LINE_RE.match(line.strip())
            if not m:
                continue
            trad, simp, _, _ = m.groups()
            raw_pairs.append((trad, simp))
            if trad == simp:
                self.identity_words.add(simp)
            if len(trad) == len(simp):
                for tc, sc in zip(trad, simp):
                    # Count BOTH tc == sc and tc != sc so common simplified chars
                    # are never corrupted by a single variant/typo entry.
                    char_counts[tc][sc] += 1

        for trad, simp in raw_pairs:
            if trad != simp and trad not in self.identity_words:
                self.word_map.setdefault(trad, simp)

        for tc, counts in char_counts.items():
            sc, top_n = counts.most_common(1)[0]
            if sc != tc and top_n / sum(counts.values()) >= 0.85:
                self.char_map.setdefault(tc, sc)

    def normalize(self, text: str) -> str:
        text = text.strip()
        if text in self.identity_words:
            return text
        if text in self.word_map:
            return self.word_map[text]
        return "".join(self.char_map.get(ch, ch) for ch in text)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest()


def ensure_sources(
    lock_data: dict, cache_dir: Path, allow_download: bool
) -> dict[str, Path]:
    cache_dir.mkdir(parents=True, exist_ok=True)
    paths: dict[str, Path] = {}
    for key, spec in lock_data["sources"].items():
        dest = cache_dir / spec["filename"]
        if not dest.is_file():
            if not allow_download:
                raise FileNotFoundError(
                    f"Missing cached source {dest}; run with --download to fetch"
                )
            req = urllib.request.Request(
                spec["url"], headers={"User-Agent": "Bilingual-IME-DictBuilder/1.0"}
            )
            with urllib.request.urlopen(req, timeout=300) as resp, open(dest, "wb") as out:
                while chunk := resp.read(1024 * 1024):
                    out.write(chunk)
        actual = sha256_file(dest)
        expected = spec["sha256"]
        if actual.lower() != expected.lower():
            raise ValueError(
                f"SHA256 mismatch for {dest}: expected {expected}, got {actual}"
            )
        paths[key] = dest
    return paths


def strip_nested_parens(text: str) -> str:
    prev = None
    cur = text
    while cur != prev:
        prev = cur
        cur = PARENS_RE.sub(" ", cur)
    return cur


def strip_edge_punct(text: str) -> str:
    return text.strip(" \t\r\n.,;:!?。、；：！？·•—–-/\"'“”‘’「」『』")


def normalize_en_infinitive(text: str) -> str:
    """Strip leading 'to ' from EN verb infinitives while preserving prepositional 'to'."""
    if not text.lower().startswith("to "):
        return text
    rest = text[3:].strip()
    if not rest:
        return text
    rest_words = rest.split()
    first_word = rest_words[0].lower().strip(".,;:")
    if first_word in EN_PREP_TO_NEXT:
        return text
    if 1 <= len(rest_words) <= 4:
        return rest
    return text


def clean_single_clause(raw: str, lang: str, pinyin_plain: str = "") -> str | None:
    s = raw.strip()
    if not s:
        return None

    # Check raw-level reject rules BEFORE stripping punctuation/parens
    # so markers like "also pr. [xia4zai4]" or "「帐号」の別表記" are caught reliably.
    if lang == "EN":
        if EN_RAW_REJECT_RE.search(s):
            return None
    elif lang == "FR":
        if FR_RAW_REJECT_RE.search(s):
            return None
    elif lang == "JA":
        s = JA_RUBY_RE.sub("", s)
        s = JA_SAME_AS_PREFIX_RE.sub("", s).strip()
        if not s or JA_REJECT_RE.search(s):
            return None
    elif lang == "KO" and KO_REJECT_RE.search(s):
        return None

    # Strip balanced parentheticals first so "(CL:...)" is removed cleanly without leaving "(".
    s = strip_nested_parens(s)
    s = CL_RE.sub("", s)
    s = WHITESPACE_RE.sub(" ", s)
    s = SPACE_BEFORE_PUNCT_RE.sub(r"\1", s)
    s = strip_edge_punct(s)
    if not s:
        return None
    if ELLIPSIS_RE.search(s):
        return None
    if FORBIDDEN_ARTIFACT_RE.search(s):
        return None
    if PINYIN_TONE_RE.search(s):
        return None

    if lang == "EN":
        if CJK_ANY_RE.search(s):
            return None
        if EN_RAW_REJECT_RE.search(s) or EN_CLAUSE_REJECT_RE.search(s):
            return None
        s = normalize_en_infinitive(s)
        words = s.split()
        if not (1 <= len(words) <= 4) or len(s) > 32:
            return None
    elif lang == "FR":
        if CJK_ANY_RE.search(s):
            return None
        if FR_RAW_REJECT_RE.search(s) or FR_CLAUSE_REJECT_RE.search(s):
            return None
        if pinyin_plain and s.lower().replace(" ", "") == pinyin_plain:
            return None
        words = s.split()
        if not (1 <= len(words) <= 4) or len(s) > 34:
            return None
    elif lang == "JA":
        if JA_REJECT_RE.search(s) or "。" in s:
            return None
        if len(s) > 14:
            return None
        if s.endswith(("こと", "もの", "状態", "意味", "飲物", "さま", "である")):
            return None
    elif lang == "KO":
        if KO_REJECT_RE.search(s):
            return None
        if len(s) > 14 or len(s.split()) > 4:
            return None
        if s.isascii() or not HANGUL_ANY_RE.search(s):
            return None
    return s


def extract_cedict_clauses(
    gloss_str: str, lang: str, pinyin: str, is_direct: bool = True
) -> list[tuple[str, int]]:
    """Parse '/'-delimited CEDICT or CFDICT gloss string into scored clean candidates."""
    pinyin_plain = re.sub(r"[^a-zA-ZüÜ]", "", pinyin).lower()
    proper_noun = bool(pinyin) and pinyin[0].isupper()
    results: list[tuple[str, int]] = []
    segments = [seg.strip() for seg in gloss_str.split("/") if seg.strip()]

    for seg_idx, seg in enumerate(segments):
        # Skip whole-segment metadata redirects before splitting on ';'
        if lang == "EN" and EN_RAW_REJECT_RE.match(seg):
            continue
        if lang == "FR" and FR_RAW_REJECT_RE.match(seg):
            continue

        seg_has_dialect = bool(DIALECT_OR_ARCHAIC_HINT_RE.search(seg))
        seg_has_tech_domain = bool(TECHNICAL_DOMAIN_HINT_RE.search(seg))
        sub_parts = [
            p.strip() for p in re.split(r";(?![^()]*\))", seg) if p.strip()
        ]

        for sub_idx, sub in enumerate(sub_parts):
            sub_has_dialect = bool(DIALECT_OR_ARCHAIC_HINT_RE.search(sub))
            sub_has_tech_domain = bool(TECHNICAL_DOMAIN_HINT_RE.search(sub))
            sub_has_modern_tech = bool(MODERN_TECH_HINT_RE.search(sub))

            cleaned = clean_single_clause(sub, lang, pinyin_plain=pinyin_plain)
            if not cleaned:
                continue
            words = len(cleaned.split())
            lower_c = cleaned.lower()
            score = 100
            if not proper_noun:
                score += 40
            if is_direct:
                score += 20
            if sub_has_dialect or (seg_has_dialect and sub_idx == 0):
                score -= 45
            if sub_has_tech_domain or (seg_has_tech_domain and sub_idx == 0):
                score -= 18
            if sub_has_modern_tech:
                score += 8
            if words <= 2:
                score += 20
            elif words == 3:
                score += 8
            if lang == "EN":
                if "one's" in lower_c:
                    score -= 25
                if lower_c.startswith(("a ", "an ", "the ")):
                    score -= 12
                if "," in cleaned:
                    score -= 15
                if not proper_noun and cleaned[0].isupper() and cleaned != "I" and not cleaned.isupper():
                    score -= 8
            elif lang == "FR" and "," in cleaned:
                score -= 15
            score -= seg_idx * 6 + sub_idx * 3
            score -= len(cleaned) // 6
            results.append((cleaned, score))
    return results


def parse_cedict_like(
    path: Path, lang: str, gz: bool
) -> tuple[dict[str, list[Candidate]], list[str]]:
    entries: dict[str, list[Candidate]] = collections.defaultdict(list)
    raw_lines: list[str] = []
    opener = gzip.open if gz else open
    order = 0
    with opener(path, "rt", encoding="utf-8") as f:
        for line in f:
            raw_lines.append(line)
            m = CEDICT_LINE_RE.match(line.strip())
            if not m:
                continue
            _trad, simp, pinyin, gloss_str = m.groups()
            simp = simp.strip()
            if not CJK_HEADWORD_RE.match(simp):
                continue
            for text, score in extract_cedict_clauses(gloss_str, lang, pinyin):
                entries[simp].append(Candidate(text=text, score=score, order=order))
                order += 1
    return entries, raw_lines


def parse_kaikki_extract(
    path: Path, lang: str, normalizer: TradToSimpNormalizer
) -> dict[str, list[Candidate]]:
    """Extract Simplified Chinese -> JA or KO entries from Kaikki per-language JSONL.gz."""
    entries: dict[str, list[Candidate]] = collections.defaultdict(list)
    lang_code_target = lang.lower()
    # Keep katakana middot intact in JA; split KO on periods & middots too so
    # synonym lists like "방금. 금방. 금새" split into crisp individual candidates.
    split_re = (
        re.compile(r"[、。,;；/]+")
        if lang == "JA"
        else re.compile(r"[.,;；/·。]+")
    )
    penalized_tags = {"archaic", "dated", "dialectal", "obsolete", "slang", "rare"}
    order = 0

    with gzip.open(path, "rt", encoding="utf-8") as f:
        for line in f:
            obj = json.loads(line)
            lc = obj.get("lang_code")
            raw_word = (obj.get("word") or "").strip()
            if not raw_word:
                continue

            if lc == "zh":
                simp = normalizer.normalize(raw_word)
                if not CJK_HEADWORD_RE.match(simp):
                    continue
                is_already_simp = raw_word == simp
                for sense_idx, sense in enumerate(obj.get("senses", [])):
                    sense_tags = {str(t).lower() for t in (sense.get("tags") or [])}
                    tag_penalty = 35 if (sense_tags & penalized_tags) else 0
                    for raw_gloss in sense.get("glosses", []):
                        gloss_norm = raw_gloss
                        if lang == "JA":
                            gloss_norm = JA_RUBY_RE.sub("", gloss_norm)
                            gloss_norm = JA_SAME_AS_PREFIX_RE.sub("", gloss_norm).strip()
                            if not gloss_norm or JA_REJECT_RE.search(gloss_norm):
                                continue
                        elif lang == "KO" and KO_REJECT_RE.search(gloss_norm):
                            continue
                        has_hint = bool(DIALECT_OR_ARCHAIC_HINT_RE.search(gloss_norm))
                        # Strip parentheticals BEFORE splitting so periods/commas inside
                        # parenthetical notes never break balanced brackets.
                        gloss_no_parens = strip_nested_parens(gloss_norm)
                        parts = [
                            p.strip()
                            for p in split_re.split(gloss_no_parens)
                            if p.strip()
                        ]
                        if len(parts) > 5:
                            continue
                        for part_idx, part in enumerate(parts):
                            cleaned = clean_single_clause(part, lang)
                            if not cleaned:
                                continue
                            score = 130 + (10 if is_already_simp else 0)
                            score -= sense_idx * 8 + part_idx * 4
                            score -= tag_penalty + (35 if has_hint else 0)
                            if TILDE_RE.search(cleaned):
                                score -= 45
                            if lang == "JA":
                                if len(cleaned) > 8:
                                    score -= 25
                                if "の" in cleaned and len(cleaned) > 6:
                                    score -= 20
                            elif lang == "KO":
                                if len(cleaned.split()) > 2:
                                    score -= 20
                                if len(cleaned) > 10:
                                    score -= 20
                            score -= len(cleaned) // 6
                            entries[simp].append(
                                Candidate(text=cleaned, score=score, order=order)
                            )
                            order += 1
            elif lc == lang_code_target:
                cleaned_target = clean_single_clause(raw_word, lang)
                if not cleaned_target:
                    continue
                for tr in obj.get("translations", []):
                    if tr.get("lang_code") not in ("zh", "cmn"):
                        continue
                    zh_raw = (tr.get("word") or "").strip()
                    if not zh_raw:
                        continue
                    simp = normalizer.normalize(zh_raw)
                    if not CJK_HEADWORD_RE.match(simp):
                        continue
                    score = 105 - len(cleaned_target) // 6
                    if TILDE_RE.search(cleaned_target):
                        score -= 45
                    entries[simp].append(
                        Candidate(text=cleaned_target, score=score, order=order)
                    )
                    order += 1
    return entries


def select_best_pair(
    candidates: list[Candidate],
) -> tuple[str, str | None, int] | None:
    if not candidates:
        return None
    # Keep best score per unique case-folded translation
    best_by_key: dict[str, Candidate] = {}
    for cand in candidates:
        key = cand.text.lower()
        prev = best_by_key.get(key)
        if prev is None or (cand.score, -cand.order) > (prev.score, -prev.order):
            best_by_key[key] = cand

    ranked = sorted(
        best_by_key.values(),
        key=lambda c: (-c.score, len(c.text), c.order),
    )
    commit_text = ranked[0].text
    alt_text = ranked[1].text if len(ranked) > 1 else None
    freq = max(1, min(9000, ranked[0].score + len(candidates) * 2))
    return commit_text, alt_text, freq


def finalize_entries(
    raw_entries: dict[str, list[Candidate]],
    lang: str,
    overrides: dict[str, dict[str, tuple[str, str | None]]] | None = None,
) -> list[tuple[str, str, str | None, int]]:
    rows: dict[str, tuple[str, str | None, int]] = {}
    for word_zh, cands in raw_entries.items():
        if not CJK_HEADWORD_RE.match(word_zh):
            continue
        selected = select_best_pair(cands)
        if selected is None:
            continue
        rows[word_zh] = selected

    active_overrides = CURATED_OVERRIDES if overrides is None else overrides
    for word_zh, (commit_text, alt_text) in active_overrides.get(lang, {}).items():
        if FORBIDDEN_ARTIFACT_RE.search(commit_text):
            raise ValueError(f"Curated commit_text has forbidden artifact: {commit_text}")
        if alt_text and FORBIDDEN_ARTIFACT_RE.search(alt_text):
            raise ValueError(f"Curated alt_text has forbidden artifact: {alt_text}")
        rows[word_zh] = (commit_text, alt_text, 10000)

    return sorted(
        ((w, c, a, f) for w, (c, a, f) in rows.items()),
        key=lambda item: item[0],
    )


def write_sqlite_db(
    out_path: Path,
    lang: str,
    source_name: str,
    source_sha256: str,
    rows: list[tuple[str, str, str | None, int]],
    built_at_utc: str,
) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = out_path.with_suffix(".db.tmp")
    if tmp_path.exists():
        tmp_path.unlink()

    conn = sqlite3.connect(str(tmp_path))
    try:
        conn.execute("PRAGMA page_size = 4096;")
        conn.execute("PRAGMA journal_mode = OFF;")
        conn.execute("PRAGMA synchronous = OFF;")
        conn.execute(
            """
            CREATE TABLE meta (
                key   TEXT PRIMARY KEY,
                value TEXT NOT NULL
            ) WITHOUT ROWID;
            """
        )
        conn.execute(
            """
            CREATE TABLE entries (
                word_zh     TEXT PRIMARY KEY,
                commit_text TEXT NOT NULL,
                alt_text    TEXT DEFAULT NULL,
                freq        INTEGER NOT NULL DEFAULT 0
            ) WITHOUT ROWID;
            """
        )
        meta_rows = [
            ("schema_version", "1"),
            ("lang", lang),
            ("source_name", source_name),
            ("source_sha256", source_sha256),
            ("built_at_utc", built_at_utc),
            ("entry_count", str(len(rows))),
        ]
        conn.executemany("INSERT INTO meta(key, value) VALUES (?, ?);", meta_rows)
        conn.executemany(
            "INSERT INTO entries(word_zh, commit_text, alt_text, freq) VALUES (?, ?, ?, ?);",
            rows,
        )
        conn.commit()
        conn.execute("ANALYZE;")
        conn.commit()
    finally:
        conn.close()

    os.replace(tmp_path, out_path)


def build_all(
    lock_path: Path,
    cache_dir: Path,
    out_dir: Path,
    allow_download: bool = False,
    overrides_path: Path = DEFAULT_OVERRIDES_PATH,
) -> dict[str, int]:
    lock_data = json.loads(lock_path.read_text(encoding="utf-8"))
    source_paths = ensure_sources(lock_data, cache_dir, allow_download=allow_download)
    overrides = load_curated_overrides(overrides_path)
    built_at_utc = datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")

    normalizer = TradToSimpNormalizer()
    en_raw, cedict_lines = parse_cedict_like(source_paths["cedict"], "EN", gz=True)
    # Fit Traditional->Simplified normalizer exclusively from authoritative CC-CEDICT.
    normalizer.fit_from_cedict_lines(cedict_lines)

    fr_raw, _cfdict_lines = parse_cedict_like(source_paths["cfdict"], "FR", gz=False)

    ja_raw = parse_kaikki_extract(source_paths["kaikki_ja"], "JA", normalizer)
    ko_raw = parse_kaikki_extract(source_paths["kaikki_ko"], "KO", normalizer)

    lang_bundles = [
        ("EN", "cedict", en_raw, out_dir / "dict_en.db"),
        ("JA", "kaikki_ja", ja_raw, out_dir / "dict_ja.db"),
        ("KO", "kaikki_ko", ko_raw, out_dir / "dict_ko.db"),
        ("FR", "cfdict", fr_raw, out_dir / "dict_fr.db"),
    ]

    counts: dict[str, int] = {}
    for lang, src_key, raw_map, db_path in lang_bundles:
        rows = finalize_entries(raw_map, lang, overrides=overrides)
        spec = lock_data["sources"][src_key]
        write_sqlite_db(
            out_path=db_path,
            lang=lang,
            source_name=spec["source_name"],
            source_sha256=spec["sha256"],
            rows=rows,
            built_at_utc=built_at_utc,
        )
        counts[lang] = len(rows)
        size_mb = db_path.stat().st_size / (1024 * 1024)
        print(
            f"[dict_builder] {lang}: {len(rows):,} entries -> {db_path} ({size_mb:.2f} MB)"
        )
    return counts


def main(argv: list[str] | None = None) -> int:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Build Tier 1 SQLite dictionaries")
    parser.add_argument(
        "--lock",
        type=Path,
        default=Path(__file__).resolve().parent / "sources.lock.json",
    )
    parser.add_argument(
        "--overrides",
        type=Path,
        default=DEFAULT_OVERRIDES_PATH,
    )
    parser.add_argument(
        "--cache-dir",
        type=Path,
        default=repo_root / ".cache" / "dicts",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=repo_root / "assets" / "dicts",
    )
    parser.add_argument(
        "--download",
        action="store_true",
        help="Download missing sources into --cache-dir",
    )
    args = parser.parse_args(argv)
    build_all(
        args.lock,
        args.cache_dir,
        args.out_dir,
        allow_download=args.download,
        overrides_path=args.overrides,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
