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
PINYIN_TONE_RE = re.compile(r"\b[a-zA-ZüÜ]+[1-5]\b")
PARENS_RE = re.compile(
    r"\([^()]*\)|\[[^\[\]]*\]|（[^（）]*）|【[^【】]*】|<[^<>]*>"
)
CL_RE = re.compile(r"\bCL\s*:[^/;]*", re.IGNORECASE)
WHITESPACE_RE = re.compile(r"\s+")

# Curated high-frequency IME overrides so critical everyday words are 100% natural.
# Tuple format: (commit_text, alt_text)
CURATED_OVERRIDES: dict[str, dict[str, tuple[str, str | None]]] = {
    "EN": {
        "战斗": ("fight", "combat"),
        "战痘": ("fight acne", "acne care"),
        "颤抖": ("tremble", "shiver"),
        "栈道": ("plank road", "cliff walkway"),
        "火锅": ("hotpot", "hot pot"),
        "人工智能": ("artificial intelligence", "AI"),
        "你好": ("hello", "hi"),
        "谢谢": ("thank you", "thanks"),
        "电脑": ("computer", "PC"),
        "手机": ("mobile phone", "cell phone"),
        "会议": ("meeting", "conference"),
        "开会": ("hold a meeting", "meet"),
        "天气": ("weather", None),
        "工作": ("work", "job"),
        "学习": ("study", "learn"),
        "喜欢": ("like", "be fond of"),
        "苹果": ("apple", None),
        "咖啡": ("coffee", None),
        "朋友": ("friend", None),
        "问题": ("problem", "question"),
        "时间": ("time", None),
        "明天": ("tomorrow", None),
        "今天": ("today", None),
        "现在": ("now", None),
        "中国": ("China", None),
        "北京": ("Beijing", None),
        "上海": ("Shanghai", None),
        "吃饭": ("eat", "have a meal"),
        "喝水": ("drink water", None),
        "睡觉": ("sleep", None),
        "高兴": ("happy", "glad"),
        "对不起": ("sorry", "excuse me"),
        "没关系": ("no problem", "it's okay"),
        "再见": ("goodbye", "bye"),
        "早上好": ("good morning", None),
        "晚安": ("good night", None),
        "公司": ("company", None),
        "学校": ("school", None),
        "老师": ("teacher", None),
        "学生": ("student", None),
        "医生": ("doctor", None),
        "医院": ("hospital", None),
        "火车": ("train", None),
        "飞机": ("airplane", None),
        "地铁": ("subway", "metro"),
        "电影": ("movie", "film"),
        "音乐": ("music", None),
        "编程": ("programming", "coding"),
        "软件": ("software", None),
        "硬件": ("hardware", None),
        "网络": ("network", "internet"),
        "数据": ("data", None),
        "安全": ("security", "safety"),
        "翻译": ("translate", "translation"),
        "输入法": ("input method", "IME"),
        "东西": ("thing", "stuff"),
    },
    "JA": {
        "战斗": ("戦闘", "戦う"),
        "战痘": ("ニキビ対策", "ニキビケア"),
        "颤抖": ("震える", "身震い"),
        "栈道": ("桟道", "崖の歩道"),
        "火锅": ("火鍋", "鍋料理"),
        "人工智能": ("人工知能", "AI"),
        "你好": ("こんにちは", "やあ"),
        "谢谢": ("ありがとう", "感謝"),
        "电脑": ("コンピュータ", "パソコン"),
        "手机": ("携帯電話", "スマホ"),
        "会议": ("会議", "ミーティング"),
        "开会": ("会議を開く", "開会する"),
        "天气": ("天気", "天候"),
        "工作": ("仕事", "働く"),
        "学习": ("勉強する", "学ぶ"),
        "喜欢": ("好き", "好む"),
        "苹果": ("りんご", "アップル"),
        "咖啡": ("コーヒー", None),
        "朋友": ("友達", "友人"),
        "问题": ("問題", "質問"),
        "时间": ("時間", None),
        "明天": ("明日", None),
        "今天": ("今日", None),
        "现在": ("今", "現在"),
        "中国": ("中国", None),
        "北京": ("北京", None),
        "上海": ("上海", None),
        "吃饭": ("食事する", "食べる"),
        "喝水": ("水を飲む", None),
        "睡觉": ("寝る", "眠る"),
        "高兴": ("嬉しい", None),
        "对不起": ("すみません", "ごめんなさい"),
        "没关系": ("大丈夫", "構わない"),
        "再见": ("さようなら", "またね"),
        "早上好": ("おはよう", None),
        "晚安": ("おやすみ", None),
        "公司": ("会社", None),
        "学校": ("学校", None),
        "老师": ("先生", "教師"),
        "学生": ("学生", None),
        "医生": ("医者", "医師"),
        "医院": ("病院", None),
        "火车": ("列車", "電車"),
        "飞机": ("飛行機", None),
        "地铁": ("地下鉄", None),
        "电影": ("映画", None),
        "音乐": ("音楽", None),
        "编程": ("プログラミング", None),
        "软件": ("ソフトウェア", None),
        "硬件": ("ハードウェア", None),
        "网络": ("ネットワーク", "ネット"),
        "数据": ("データ", None),
        "安全": ("安全", "セキュリティ"),
        "翻译": ("翻訳", None),
        "输入法": ("入力方式", "IME"),
        "东西": ("もの", "品物"),
        "茶": ("お茶", "茶"),
    },
    "KO": {
        "战斗": ("전투", "싸우다"),
        "战痘": ("여드름 관리", "트러블 케어"),
        "颤抖": ("떨다", "전율하다"),
        "栈道": ("잔도", "절벽 길"),
        "火锅": ("훠궈", "샤브샤브"),
        "人工智能": ("인공지능", "AI"),
        "你好": ("안녕하세요", "안녕"),
        "谢谢": ("감사합니다", "고마워"),
        "电脑": ("컴퓨터", "PC"),
        "手机": ("휴대전화", "스마트폰"),
        "会议": ("회의", "미팅"),
        "开会": ("회의하다", "개회하다"),
        "天气": ("날씨", None),
        "工作": ("일", "일하다"),
        "学习": ("공부하다", "배우다"),
        "喜欢": ("좋아하다", None),
        "苹果": ("사과", None),
        "咖啡": ("커피", None),
        "朋友": ("친구", None),
        "问题": ("문제", "질문"),
        "时间": ("시간", None),
        "明天": ("내일", None),
        "今天": ("오늘", None),
        "现在": ("지금", "현재"),
        "中国": ("중국", None),
        "北京": ("베이징", None),
        "上海": ("상하이", None),
        "吃饭": ("식사하다", "밥 먹다"),
        "喝水": ("물 마시다", None),
        "睡觉": ("자다", "수면"),
        "高兴": ("기쁘다", "행복하다"),
        "对不起": ("죄송합니다", "미안해요"),
        "没关系": ("괜찮아요", None),
        "再见": ("안녕히 가세요", "잘 가요"),
        "早上好": ("좋은 아침", None),
        "晚安": ("안녕히 주무세요", "잘 자요"),
        "公司": ("회사", None),
        "学校": ("학교", None),
        "老师": ("선생님", "교사"),
        "学生": ("학생", None),
        "医生": ("의사", None),
        "医院": ("병원", None),
        "火车": ("기차", None),
        "飞机": ("비행기", None),
        "地铁": ("지하철", None),
        "电影": ("영화", None),
        "音乐": ("음악", None),
        "编程": ("프로그래밍", "코딩"),
        "软件": ("소프트웨어", None),
        "硬件": ("하드웨어", None),
        "网络": ("네트워크", "인터넷"),
        "数据": ("데이터", None),
        "安全": ("보안", "안전"),
        "翻译": ("번역", None),
        "输入法": ("입력기", "IME"),
        "东西": ("물건", "것"),
    },
    "FR": {
        "战斗": ("combat", "combattre"),
        "战痘": ("anti-acné", "soin acné"),
        "颤抖": ("trembler", "frissonner"),
        "栈道": ("chemin en planches", "passerelle"),
        "火锅": ("fondue chinoise", None),
        "人工智能": ("intelligence artificielle", "IA"),
        "你好": ("bonjour", "salut"),
        "谢谢": ("merci", "remercier"),
        "电脑": ("ordinateur", "PC"),
        "手机": ("téléphone portable", "mobile"),
        "会议": ("réunion", "conférence"),
        "开会": ("tenir une réunion", "se réunir"),
        "天气": ("météo", "temps"),
        "工作": ("travail", "travailler"),
        "学习": ("étudier", "apprendre"),
        "喜欢": ("aimer", None),
        "苹果": ("pomme", None),
        "咖啡": ("café", None),
        "朋友": ("ami", None),
        "问题": ("problème", "question"),
        "时间": ("temps", "heure"),
        "明天": ("demain", None),
        "今天": ("aujourd'hui", None),
        "现在": ("maintenant", None),
        "中国": ("Chine", None),
        "北京": ("Pékin", None),
        "上海": ("Shanghai", None),
        "吃饭": ("manger", None),
        "喝水": ("boire de l'eau", None),
        "睡觉": ("dormir", None),
        "高兴": ("heureux", "content"),
        "对不起": ("pardon", "désolé"),
        "没关系": ("pas de problème", "ce n'est rien"),
        "再见": ("au revoir", "salut"),
        "早上好": ("bonjour", None),
        "晚安": ("bonne nuit", None),
        "公司": ("entreprise", "société"),
        "学校": ("école", None),
        "老师": ("professeur", "enseignant"),
        "学生": ("étudiant", "élève"),
        "医生": ("médecin", "docteur"),
        "医院": ("hôpital", None),
        "火车": ("train", None),
        "飞机": ("avion", None),
        "地铁": ("métro", None),
        "电影": ("film", "cinéma"),
        "音乐": ("musique", None),
        "编程": ("programmation", None),
        "软件": ("logiciel", None),
        "硬件": ("matériel", None),
        "网络": ("réseau", "internet"),
        "数据": ("données", None),
        "安全": ("sécurité", None),
        "翻译": ("traduire", "traduction"),
        "输入法": ("méthode de saisie", "IME"),
        "东西": ("chose", "objet"),
    },
}

EN_REJECT_RE = re.compile(
    r"(?:\bvariant of\b|\bold variant\b|\barchaic variant\b|\berhua variant\b|"
    r"\bsurname\b|\babbr\.?\s+for\b|\babbreviation\b|\bsame as\b|\bused in\b|"
    r"\bclassifier for\b|\bkangxi radical\b|\balso written\b|\balso pr\.|"
    r"\btaiwan pr\.|\brefers to\b|\bone of the\b|\bcounty in\b|\bdistrict of\b|"
    r"\bprefecture\b|\btownship\b|^see\s+|^lit\.|^fig\.)",
    re.IGNORECASE,
)

FR_REJECT_RE = re.compile(
    r"(?:\bvariante de\b|\bancienne variante\b|\bnom de famille\b|\babréviation\b|"
    r"\bclassificateur\b|\butilisé dans\b|\bradical kangxi\b|\bégalement écrit\b|"
    r"\bpron\.\b|^voir\s+|\bdynastie\b|\bdistrict de\b|\bcomté de\b)",
    re.IGNORECASE,
)

JA_REJECT_RE = re.compile(
    r"(?:日本語に同じ|日本語とほぼ同じ|日本語と同様|異体字|旧字体|略称|百家姓|"
    r"姓の一つ|中国人の姓|の地名|の国名|の王朝|の別称|の古称|に同じ|"
    r"を指す|のこと$|の状態$|部首|漢字の一つ)"
)

KO_REJECT_RE = re.compile(
    r"(?:중국인의 성|성의 하나|백가성|옛 이름|나라 이름|땅 이름|지명|"
    r"의 약자|의 이체자|를 뜻하는|을 이르는|성씨|부수|한자의 하나)"
)

DIALECT_OR_ARCHAIC_HINT_RE = re.compile(
    r"\((?:dialect|coll\.|colloquial|archaic|literary|dated|slang|obs\.|obsolete|"
    r"cantonese|hakka|min nan|taiwan|wu|regional|fig\.|arch\.|fam\.|vulg\.|"
    r"広東語|方言|古用法|文語|俗語|廃語|방언|고어|문어|속어)\)",
    re.IGNORECASE,
)
ELLIPSIS_RE = re.compile(r"\.\.\.|…")

FORBIDDEN_ARTIFACT_RE = re.compile(r"[;\(\)\[\]（）【】]|CL\s*:", re.IGNORECASE)


@dataclass
class Candidate:
    text: str
    score: int
    order: int


class TradToSimpNormalizer:
    """Deterministic Traditional-to-Simplified converter built from CEDICT & CFDICT."""

    def __init__(self) -> None:
        self.word_map: dict[str, str] = {}
        self.char_map: dict[str, str] = {}

    def fit_from_cedict_lines(self, lines: Iterable[str]) -> None:
        char_counts: dict[str, collections.Counter[str]] = collections.defaultdict(
            collections.Counter
        )
        for line in lines:
            m = CEDICT_LINE_RE.match(line.strip())
            if not m:
                continue
            trad, simp, _, _ = m.groups()
            if trad != simp:
                self.word_map.setdefault(trad, simp)
            if len(trad) == len(simp):
                for tc, sc in zip(trad, simp):
                    if tc != sc:
                        char_counts[tc][sc] += 1
        for tc, counts in char_counts.items():
            sc, top_n = counts.most_common(1)[0]
            if top_n / sum(counts.values()) >= 0.85:
                self.char_map.setdefault(tc, sc)

    def normalize(self, text: str) -> str:
        text = text.strip()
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
    return text.strip(" \t\r\n.,;:!?。、；：！？·•—–-/\"'“”‘’")


def clean_single_clause(raw: str, lang: str, pinyin_plain: str = "") -> str | None:
    # Strip balanced parentheticals first so "(CL:...)" is removed cleanly without leaving "(".
    s = strip_nested_parens(raw)
    s = CL_RE.sub("", s)
    s = WHITESPACE_RE.sub(" ", s)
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
        if EN_REJECT_RE.search(s):
            return None
        if s.lower().startswith("to ") and not s.lower().startswith("to be "):
            rest = s[3:].strip()
            if 1 <= len(rest.split()) <= 2:
                s = rest
        words = s.split()
        if not (1 <= len(words) <= 4) or len(s) > 32:
            return None
    elif lang == "FR":
        if FR_REJECT_RE.search(s):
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
        if s.endswith(("こと", "もの", "状態", "意味", "飲物")):
            return None
    elif lang == "KO":
        if KO_REJECT_RE.search(s):
            return None
        if len(s) > 16:
            return None
        if s.isascii():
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
        has_dialect_hint = bool(DIALECT_OR_ARCHAIC_HINT_RE.search(seg))
        # Reject obviously verbose multi-clause definitions before splitting ';'
        if ";" in seg:
            sub_parts = [p.strip() for p in seg.split(";") if p.strip()]
            if len(sub_parts) > 3 or any(len(p.split()) > 4 for p in sub_parts):
                continue
        else:
            sub_parts = [seg]

        for sub_idx, sub in enumerate(sub_parts):
            cleaned = clean_single_clause(sub, lang, pinyin_plain=pinyin_plain)
            if not cleaned:
                continue
            words = len(cleaned.split())
            score = 100
            if not proper_noun:
                score += 40
            if is_direct:
                score += 20
            if has_dialect_hint:
                score -= 35
            if words <= 2:
                score += 20
            elif words == 3:
                score += 8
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
    split_re = (
        re.compile(r"[、。・,;；/]+") if lang == "JA" else re.compile(r"[,;；/]+")
    )
    # Keep katakana middot intact by splitting JA only on 、。 , ; ； /
    if lang == "JA":
        split_re = re.compile(r"[、。,;；/]+")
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
                    tag_penalty = 30 if (sense_tags & penalized_tags) else 0
                    for raw_gloss in sense.get("glosses", []):
                        if lang == "JA" and JA_REJECT_RE.search(raw_gloss):
                            continue
                        if lang == "KO" and KO_REJECT_RE.search(raw_gloss):
                            continue
                        has_hint = bool(DIALECT_OR_ARCHAIC_HINT_RE.search(raw_gloss))
                        parts = [
                            p.strip() for p in split_re.split(raw_gloss) if p.strip()
                        ]
                        if len(parts) > 4:
                            continue
                        for part_idx, part in enumerate(parts):
                            cleaned = clean_single_clause(part, lang)
                            if not cleaned:
                                continue
                            score = 130 + (10 if is_already_simp else 0)
                            score -= sense_idx * 8 + part_idx * 4
                            score -= tag_penalty + (30 if has_hint else 0)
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
                    score = 100 - len(cleaned_target) // 6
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
    raw_entries: dict[str, list[Candidate]], lang: str
) -> list[tuple[str, str, str | None, int]]:
    rows: dict[str, tuple[str, str | None, int]] = {}
    for word_zh, cands in raw_entries.items():
        if not CJK_HEADWORD_RE.match(word_zh):
            continue
        selected = select_best_pair(cands)
        if selected is None:
            continue
        rows[word_zh] = selected

    for word_zh, (commit_text, alt_text) in CURATED_OVERRIDES.get(lang, {}).items():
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
    lock_path: Path, cache_dir: Path, out_dir: Path, allow_download: bool = False
) -> dict[str, int]:
    lock_data = json.loads(lock_path.read_text(encoding="utf-8"))
    source_paths = ensure_sources(lock_data, cache_dir, allow_download=allow_download)
    built_at_utc = datetime.now(UTC).strftime("%Y-%m-%dT%H:%M:%SZ")

    normalizer = TradToSimpNormalizer()
    en_raw, cedict_lines = parse_cedict_like(source_paths["cedict"], "EN", gz=True)
    normalizer.fit_from_cedict_lines(cedict_lines)

    fr_raw, cfdict_lines = parse_cedict_like(source_paths["cfdict"], "FR", gz=False)
    normalizer.fit_from_cedict_lines(cfdict_lines)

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
        rows = finalize_entries(raw_map, lang)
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
        print(f"[dict_builder] {lang}: {len(rows):,} entries -> {db_path} ({size_mb:.2f} MB)")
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
    build_all(args.lock, args.cache_dir, args.out_dir, allow_download=args.download)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
