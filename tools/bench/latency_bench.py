"""Phase 1 C-ABI benchmark calling translator_core.dll strictly via Python ctypes."""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import statistics
import subprocess
import sys
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Self

import psutil

# ---------------------------------------------------------------------------
# C-ABI definitions matching core/include/translator_c_api.h (§5.1)
# ---------------------------------------------------------------------------

BIME_LANG_OFF = 0
BIME_LANG_EN = 1
BIME_LANG_JA = 2
BIME_LANG_KO = 3
BIME_LANG_FR = 4

LANG_NAMES = {
    BIME_LANG_OFF: "OFF",
    BIME_LANG_EN: "EN",
    BIME_LANG_JA: "JA",
    BIME_LANG_KO: "KO",
    BIME_LANG_FR: "FR",
}

BIME_OK = 0
BIME_ERR_INVALID_ARG = 1
BIME_ERR_NOT_FOUND = 2
BIME_ERR_TIMEOUT = 3
BIME_ERR_MODEL_UNLOADED = 4
BIME_ERR_INTERNAL = 5

BIME_SRC_NONE = 0
BIME_SRC_DICT = 1
BIME_SRC_LRU = 2
BIME_SRC_NMT = 3


class BimeItem(ctypes.Structure):
    _fields_ = [
        ("text_utf8", ctypes.c_char_p),
        ("source", ctypes.c_uint8),
    ]


class BimeBatchResult(ctypes.Structure):
    _fields_ = [
        ("seq_id", ctypes.c_uint64),
        ("lang", ctypes.c_int),
        ("count", ctypes.c_size_t),
        ("items", ctypes.POINTER(BimeItem)),
    ]


class BimeInitConfig(ctypes.Structure):
    _fields_ = [
        ("assets_root_utf8", ctypes.c_char_p),
        ("model_manifest_utf8", ctypes.c_char_p),
        ("initial_lang", ctypes.c_int),
        ("debounce_ms", ctypes.c_uint32),
        ("idle_unload_minutes", ctypes.c_uint32),
        ("lru_capacity", ctypes.c_uint32),
    ]


BIME_ASYNC_CB = ctypes.CFUNCTYPE(None, ctypes.POINTER(BimeBatchResult), ctypes.c_void_p)


# ---------------------------------------------------------------------------
# SLA Thresholds (docs/PROJECT_MASTER_PLAN.md §1.3)
# ---------------------------------------------------------------------------

SLA_TIER1_P50_MS = 1.0
SLA_TIER1_P99_MS = 2.0
SLA_TIER2_P95_MS = 120.0
SLA_SYNC_MAX_MS = 400.0
SLA_ACTIVE_RAM_MB = 900.0
SLA_IDLE_RAM_MB = 80.0


@dataclass
class DecodedBatch:
    seq_id: int
    lang: int
    items: list[tuple[str, int]]
    received_at: float


def percentile(sorted_values: list[float], pct: float) -> float:
    """Compute linear-interpolated percentile on sorted values."""
    if not sorted_values:
        return 0.0
    if len(sorted_values) == 1:
        return sorted_values[0]
    rank = (pct / 100.0) * (len(sorted_values) - 1)
    low = int(rank)
    high = min(low + 1, len(sorted_values) - 1)
    frac = rank - low
    return sorted_values[low] + frac * (sorted_values[high] - sorted_values[low])


def find_translator_dll(repo_root: Path, explicit_path: Path | None) -> Path:
    """Locate built translator_core.dll on Windows (preferring windows-x64-release)."""
    if explicit_path is not None:
        if not explicit_path.is_file():
            raise FileNotFoundError(f"DLL not found: {explicit_path}")
        return explicit_path.resolve()

    search_roots = [
        repo_root / "build" / "windows-x64-release",
        repo_root / "build" / "core-unit-tests",
        repo_root / "build",
    ]
    for root in search_roots:
        if root.is_dir():
            matches = sorted(root.rglob("translator_core.dll"))
            if matches:
                return matches[0].resolve()
    raise FileNotFoundError(
        "Could not locate translator_core.dll under build/windows-x64-release or build/core-unit-tests"
    )


def load_core_library(dll_path: Path, extra_dll_dirs: list[Path] | None = None) -> ctypes.CDLL:
    """Load translator_core.dll with proper Windows DLL search directories and C-ABI signatures."""
    if hasattr(os, "add_dll_directory"):
        os.add_dll_directory(str(dll_path.parent))
        for d in extra_dll_dirs or []:
            if d.is_dir():
                os.add_dll_directory(str(d))

    lib = ctypes.CDLL(str(dll_path))

    lib.bime_create.argtypes = [
        ctypes.POINTER(BimeInitConfig),
        BIME_ASYNC_CB,
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.c_void_p),
    ]
    lib.bime_create.restype = ctypes.c_int

    lib.bime_destroy.argtypes = [ctypes.c_void_p]
    lib.bime_destroy.restype = None

    lib.bime_switch_language.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.bime_switch_language.restype = ctypes.c_int

    lib.bime_get_language.argtypes = [ctypes.c_void_p]
    lib.bime_get_language.restype = ctypes.c_int

    lib.bime_lookup_dict_batch.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint64,
        ctypes.POINTER(ctypes.c_char_p),
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.POINTER(BimeBatchResult)),
    ]
    lib.bime_lookup_dict_batch.restype = ctypes.c_int

    lib.bime_translate_async.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint64,
        ctypes.POINTER(ctypes.c_char_p),
        ctypes.c_size_t,
    ]
    lib.bime_translate_async.restype = ctypes.c_int

    lib.bime_translate_sync.argtypes = [
        ctypes.c_void_p,
        ctypes.c_char_p,
        ctypes.c_uint32,
        ctypes.POINTER(ctypes.POINTER(BimeBatchResult)),
    ]
    lib.bime_translate_sync.restype = ctypes.c_int

    lib.bime_notify_idle_tick.argtypes = [ctypes.c_void_p]
    lib.bime_notify_idle_tick.restype = None

    lib.bime_free_result.argtypes = [ctypes.POINTER(BimeBatchResult)]
    lib.bime_free_result.restype = None

    return lib


def decode_and_free(
    lib: ctypes.CDLL, result_ptr: ctypes.POINTER(BimeBatchResult)
) -> DecodedBatch:
    """Copy fields out of bime_batch_result_t* and immediately free via bime_free_result."""
    now = time.perf_counter()
    try:
        res = result_ptr.contents
        items: list[tuple[str, int]] = []
        for idx in range(res.count):
            raw = res.items[idx].text_utf8
            text = raw.decode("utf-8") if raw else ""
            src = int(res.items[idx].source)
            items.append((text, src))
        return DecodedBatch(
            seq_id=int(res.seq_id),
            lang=int(res.lang),
            items=items,
            received_at=now,
        )
    finally:
        lib.bime_free_result(result_ptr)


def make_c_str_array(words: list[str]) -> tuple[Any, int]:
    """Build a ctypes char*[] array from UTF-8 Python strings."""
    encoded = [w.encode("utf-8") for w in words]
    arr_type = ctypes.c_char_p * len(encoded)
    return arr_type(*encoded), len(encoded)


class CoreSession:
    """RAII wrapper around bime_handle_t with thread-safe async callback tracking."""

    def __init__(
        self,
        lib: ctypes.CDLL,
        assets_root: Path,
        manifest_rel: str = "models/manifest.json",
        initial_lang: int = BIME_LANG_EN,
        debounce_ms: int = 150,
        idle_unload_minutes: int = 10,
        lru_capacity: int = 4096,
    ) -> None:
        self.lib = lib
        self.handle = ctypes.c_void_p()
        self._lock = threading.Lock()
        self._events: dict[int, threading.Event] = {}
        self._results: list[DecodedBatch] = []

        @BIME_ASYNC_CB
        def _on_async(result_ptr: Any, user_data: Any) -> None:
            del user_data
            if not result_ptr:
                return
            decoded = decode_and_free(self.lib, result_ptr)
            with self._lock:
                self._results.append(decoded)
                ev = self._events.get(decoded.seq_id)
                if ev is not None:
                    ev.set()

        self._cb_ref = _on_async
        cfg = BimeInitConfig(
            assets_root_utf8=str(assets_root).encode("utf-8"),
            model_manifest_utf8=manifest_rel.encode("utf-8"),
            initial_lang=initial_lang,
            debounce_ms=debounce_ms,
            idle_unload_minutes=idle_unload_minutes,
            lru_capacity=lru_capacity,
        )
        rc = self.lib.bime_create(ctypes.byref(cfg), self._cb_ref, None, ctypes.byref(self.handle))
        if rc != BIME_OK or not self.handle.value:
            raise RuntimeError(f"bime_create failed with status={rc}")

    def close(self) -> None:
        if getattr(self, "handle", None) and self.handle.value:
            self.lib.bime_destroy(self.handle)
            self.handle = ctypes.c_void_p()

    def __enter__(self) -> Self:
        return self

    def __exit__(self, *args: object) -> None:
        self.close()

    def switch_language(self, lang: int) -> int:
        return int(self.lib.bime_switch_language(self.handle, lang))

    def get_language(self) -> int:
        return int(self.lib.bime_get_language(self.handle))

    def lookup_dict_batch(self, seq_id: int, candidates: list[str]) -> tuple[int, DecodedBatch | None]:
        arr, count = make_c_str_array(candidates)
        out_ptr = ctypes.POINTER(BimeBatchResult)()
        rc = int(self.lib.bime_lookup_dict_batch(self.handle, seq_id, arr, count, ctypes.byref(out_ptr)))
        if rc != BIME_OK or not out_ptr:
            return rc, None
        return rc, decode_and_free(self.lib, out_ptr)

    def translate_async(self, seq_id: int, candidates: list[str]) -> int:
        with self._lock:
            self._events[seq_id] = threading.Event()
        arr, count = make_c_str_array(candidates)
        return int(self.lib.bime_translate_async(self.handle, seq_id, arr, count))

    def wait_for_seq(self, seq_id: int, timeout_s: float = 2.0) -> DecodedBatch | None:
        with self._lock:
            ev = self._events.get(seq_id)
        if ev is None:
            return None
        if not ev.wait(timeout_s):
            return None
        with self._lock:
            for item in reversed(self._results):
                if item.seq_id == seq_id:
                    return item
        return None

    def snapshot_async_results(self) -> list[DecodedBatch]:
        with self._lock:
            return list(self._results)

    def translate_sync(self, candidate: str, timeout_ms: int = 400) -> tuple[int, DecodedBatch | None]:
        out_ptr = ctypes.POINTER(BimeBatchResult)()
        rc = int(
            self.lib.bime_translate_sync(
                self.handle,
                candidate.encode("utf-8"),
                timeout_ms,
                ctypes.byref(out_ptr),
            )
        )
        if not out_ptr:
            return rc, None
        return rc, decode_and_free(self.lib, out_ptr)

    def notify_idle_tick(self) -> None:
        self.lib.bime_notify_idle_tick(self.handle)


def run_tier1_bench(lib: ctypes.CDLL, assets_root: Path, golden: dict[str, Any]) -> dict[str, Any]:
    """Benchmark 5-candidate Tier 1 lookups via bime_lookup_dict_batch across EN/JA/KO/FR."""
    pages_by_lang: dict[int, list[list[str]]] = {
        BIME_LANG_EN: [
            ["战斗", "战痘", "颤抖", "栈道", "占都"],
            ["你好", "谢谢", "火锅", "电脑", "手机"],
            ["人工智能", "会议", "开会", "天气", "工作"],
        ],
        BIME_LANG_JA: [
            ["战斗", "战痘", "颤抖", "你好", "谢谢"],
            ["火锅", "电脑", "手机", "人工智能", "会议"],
        ],
        BIME_LANG_KO: [
            ["战斗", "战痘", "颤抖", "你好", "谢谢"],
            ["火锅", "电脑", "手机", "人工智能", "会议"],
        ],
        BIME_LANG_FR: [
            ["战斗", "战痘", "颤抖", "你好", "谢谢"],
            ["火锅", "电脑", "手机", "人工智能", "会议"],
        ],
    }

    latencies_ms: list[float] = []
    golden_checks: list[dict[str, Any]] = []

    with CoreSession(lib, assets_root, initial_lang=BIME_LANG_EN, lru_capacity=4096) as sess:
        seq = 1
        for lang in (BIME_LANG_EN, BIME_LANG_JA, BIME_LANG_KO, BIME_LANG_FR):
            assert sess.switch_language(lang) == BIME_OK
            assert sess.get_language() == lang
            pages = pages_by_lang[lang]

            # Cold-ish warmup pass
            for page in pages:
                rc, res = sess.lookup_dict_batch(seq, page)
                seq += 1
                assert rc == BIME_OK and res is not None

            # Timed 5-candidate batch pass (100 calls per language = 400 total)
            for i in range(100):
                page = pages[i % len(pages)]
                t0 = time.perf_counter()
                rc, res = sess.lookup_dict_batch(seq, page)
                dt = (time.perf_counter() - t0) * 1000.0
                seq += 1
                assert rc == BIME_OK and res is not None and len(res.items) == 5
                latencies_ms.append(dt)

        # Verify golden Tier 1 word hits if present in golden_cases.json
        tier1_golden = golden.get("tier1_hits", golden.get("tier1", {}))
        if isinstance(tier1_golden, dict):
            for lang_code, pairs in tier1_golden.items():
                lang_id = {v: k for k, v in LANG_NAMES.items()}.get(lang_code)
                if lang_id is None or not isinstance(pairs, dict):
                    continue
                sess.switch_language(lang_id)
                words = list(pairs.keys())[:5]
                if not words:
                    continue
                rc, res = sess.lookup_dict_batch(seq, words)
                seq += 1
                assert rc == BIME_OK and res is not None
                for word, (txt, src) in zip(words, res.items, strict=True):
                    golden_checks.append(
                        {
                            "lang": lang_code,
                            "word": word,
                            "expected": pairs[word],
                            "actual": txt,
                            "source": src,
                            "matched": txt == pairs[word],
                        }
                    )

        # Explicit check: candidate_page_example from golden_cases.json
        page_ex = golden.get("candidate_page_example", {})
        cands = page_ex.get("candidates", ["战斗", "战痘", "颤抖", "栈道", "占都"])
        exp_en = page_ex.get("expected_en", ["fight", "fight acne", "tremble", "plank road", ""])
        sess.switch_language(BIME_LANG_EN)
        rc, res = sess.lookup_dict_batch(seq, cands)
        assert rc == BIME_OK and res is not None
        actual_en = [txt for txt, _ in res.items]
        assert actual_en == exp_en, f"Expected EN page {exp_en}, got {actual_en}"
        zhandou_en = actual_en[0]

    sorted_ms = sorted(latencies_ms)
    p50 = round(percentile(sorted_ms, 50), 4)
    p95 = round(percentile(sorted_ms, 95), 4)
    p99 = round(percentile(sorted_ms, 99), 4)
    golden_ok = all(c["matched"] for c in golden_checks) if golden_checks else True
    return {
        "iterations": len(latencies_ms),
        "p50_ms": p50,
        "p95_ms": p95,
        "p99_ms": p99,
        "mean_ms": round(statistics.mean(latencies_ms), 4),
        "zhandou_en": zhandou_en,
        "golden_checks_passed": golden_ok,
        "sla_pass": golden_ok and p50 < SLA_TIER1_P50_MS and p99 < SLA_TIER1_P99_MS,
    }


def run_tier2_bench(lib: ctypes.CDLL, assets_root: Path, golden: dict[str, Any]) -> dict[str, Any]:
    """Benchmark Tier 2 sync & async NMT across EN/JA/KO/FR, plus 1-char OOV filter."""
    tier2_entries = golden.get("tier2_oov", [])
    oov_sentences = [e["zh"] for e in tier2_entries if isinstance(e, dict) and e.get("zh")] or [
        "我想去吃火锅",
        "明天下午三点开会",
        "不好意思打扰一下",
        "人工智能正在改变世界",
    ]
    per_lang: dict[str, Any] = {}

    # lru_capacity=1 ensures rotating across 4 OOV sentences exercises real NMT, not LRU cache
    with CoreSession(
        lib,
        assets_root,
        initial_lang=BIME_LANG_EN,
        debounce_ms=20,
        idle_unload_minutes=10,
        lru_capacity=1,
    ) as sess:
        seq = 100
        for lang in (BIME_LANG_EN, BIME_LANG_JA, BIME_LANG_KO, BIME_LANG_FR):
            lang_name = LANG_NAMES[lang]
            assert sess.switch_language(lang) == BIME_OK

            # Warmup (loads language route and warms CPU caches)
            for s in oov_sentences[:2]:
                rc, res = sess.translate_sync(s, timeout_ms=2000)
                assert rc == BIME_OK and res is not None and res.items[0][0]

            sync_ms: list[float] = []
            samples: dict[str, str] = {}
            for i in range(12):
                text = oov_sentences[i % len(oov_sentences)]
                t0 = time.perf_counter()
                rc, res = sess.translate_sync(text, timeout_ms=400)
                dt = (time.perf_counter() - t0) * 1000.0
                assert rc == BIME_OK, f"bime_translate_sync failed ({lang_name}, rc={rc})"
                assert res is not None and len(res.items) == 1
                out_text, out_src = res.items[0]
                assert out_text, f"Empty translation for '{text}' ({lang_name})"
                assert out_src == BIME_SRC_NMT, f"Expected BIME_SRC_NMT, got src={out_src}"
                sync_ms.append(dt)
                samples[text] = out_text

            # Async path check (includes 20 ms debounce)
            async_target = "我想去吃火锅"
            t_async0 = time.perf_counter()
            assert sess.translate_async(seq, [async_target]) == BIME_OK
            async_res = sess.wait_for_seq(seq, timeout_s=2.0)
            async_total_ms = (time.perf_counter() - t_async0) * 1000.0
            seq += 1
            assert async_res is not None and async_res.items[0][0], (
                f"Async translation missing for {lang_name}"
            )

            sorted_sync = sorted(sync_ms)
            p50 = round(percentile(sorted_sync, 50), 2)
            p95 = round(percentile(sorted_sync, 95), 2)
            max_ms = round(max(sorted_sync), 2)
            per_lang[lang_name] = {
                "sync_p50_ms": p50,
                "sync_p95_ms": p95,
                "sync_max_ms": max_ms,
                "async_e2e_ms": round(async_total_ms, 2),
                "sla_pass": p95 < SLA_TIER2_P95_MS and max_ms <= SLA_SYNC_MAX_MS,
                "samples": samples,
            }

        # Single-character OOV filter check (incl. 4-byte UTF-8 astral CJK chars)
        single_chars = golden.get("single_char_oov_filter", ["𠮷", "𪚥", "囖"])
        sess.switch_language(BIME_LANG_EN)
        single_char_seq = seq + 50
        assert sess.translate_async(single_char_seq, single_chars) == BIME_OK
        time.sleep(0.15)
        cb_res = sess.wait_for_seq(single_char_seq, timeout_s=0.05)
        single_char_filtered = (cb_res is None) or all(not txt for txt, _ in cb_res.items)
        assert single_char_filtered, f"Single-char OOV leaked to NMT: {cb_res}"

    return {
        "per_lang": per_lang,
        "single_char_oov_filtered": single_char_filtered,
        "sla_pass": all(v["sla_pass"] for v in per_lang.values()) and single_char_filtered,
    }


def run_pivot_cache_bench(lib: ctypes.CDLL, assets_root: Path, golden: dict[str, Any]) -> dict[str, Any]:
    """Measure warm zh->en pivot cache reuse speedup when translating KO/FR after EN."""
    tier2_entries = golden.get("tier2_oov", [])
    oov_sentences = [e["zh"] for e in tier2_entries if isinstance(e, dict) and e.get("zh")] or [
        "我想去吃火锅",
        "明天下午三点开会",
        "不好意思打扰一下",
        "人工智能正在改变世界",
    ]
    warm_pivot: dict[str, Any] = {}
    with CoreSession(
        lib,
        assets_root,
        initial_lang=BIME_LANG_EN,
        debounce_ms=20,
        idle_unload_minutes=10,
        lru_capacity=4096,
    ) as sess:
        # Populate zh->en pivot cache via EN
        for s in oov_sentences:
            rc, res = sess.translate_sync(s, timeout_ms=2000)
            assert rc == BIME_OK and res is not None and res.items[0][0]

        for lang in (BIME_LANG_KO, BIME_LANG_FR):
            lname = LANG_NAMES[lang]
            assert sess.switch_language(lang) == BIME_OK
            # Warmup 2nd-hop model with an uncached sentence
            rc, res = sess.translate_sync("今天天气真不错", timeout_ms=2000)
            assert rc == BIME_OK and res is not None and res.items[0][0]

            times_ms: list[float] = []
            for s in oov_sentences:
                t0 = time.perf_counter()
                rc, res = sess.translate_sync(s, timeout_ms=400)
                dt = (time.perf_counter() - t0) * 1000.0
                assert rc == BIME_OK and res is not None and res.items[0][0]
                times_ms.append(dt)
            times_ms.sort()
            warm_pivot[lname] = {
                "warm_pivot_p50_ms": round(percentile(times_ms, 50), 2),
                "warm_pivot_max_ms": round(max(times_ms), 2),
            }
    return warm_pivot


def run_seq_staleness_stress(lib: ctypes.CDLL, assets_root: Path) -> dict[str, Any]:
    """Rapidly switch EN->JA->KO->FR->OFF while firing async tasks; assert zero stale callbacks."""
    with CoreSession(
        lib,
        assets_root,
        initial_lang=BIME_LANG_EN,
        debounce_ms=30,
        idle_unload_minutes=10,
        lru_capacity=16,
    ) as sess:
        seq = 1000
        expected_lang_by_seq: dict[int, int] = {}
        langs = [BIME_LANG_EN, BIME_LANG_JA, BIME_LANG_KO, BIME_LANG_FR, BIME_LANG_OFF]

        for round_idx in range(3):
            for lang in langs:
                assert sess.switch_language(lang) == BIME_OK
                for j in range(3):
                    seq += 1
                    expected_lang_by_seq[seq] = lang
                    rc = sess.translate_async(seq, [f"人工智能正在改变世界测试{round_idx}{j}"])
                    assert rc == BIME_OK
                time.sleep(0.005)

        # Final valid request in EN to ensure worker stays healthy
        assert sess.switch_language(BIME_LANG_EN) == BIME_OK
        final_seq = seq + 1
        expected_lang_by_seq[final_seq] = BIME_LANG_EN
        assert sess.translate_async(final_seq, ["人工智能正在改变世界"]) == BIME_OK
        final_cb = sess.wait_for_seq(final_seq, timeout_s=2.0)
        assert final_cb is not None and final_cb.items[0][0]

        time.sleep(0.1)
        all_cbs = sess.snapshot_async_results()

    # Check monotonicity & language match (no callback from superseded OFF or wrong lang)
    prev_seq = -1
    monotonic = True
    lang_matched = True
    for cb in all_cbs:
        if cb.seq_id <= prev_seq:
            monotonic = False
        prev_seq = cb.seq_id
        if cb.lang == BIME_LANG_OFF:
            lang_matched = False
        exp = expected_lang_by_seq.get(cb.seq_id)
        if exp is not None and cb.lang != exp:
            lang_matched = False

    return {
        "submitted_tasks": len(expected_lang_by_seq),
        "callbacks_delivered": len(all_cbs),
        "monotonic_seq_id": monotonic,
        "lang_matched": lang_matched,
        "final_en_output": final_cb.items[0][0],
        "sla_pass": monotonic and lang_matched,
    }


def run_idle_unload_check(lib: ctypes.CDLL, assets_root: Path) -> dict[str, Any]:
    """Run in an isolated subprocess to verify active RSS <900 MB, idle unload <80 MB, and lazy reload."""
    proc = psutil.Process(os.getpid())
    baseline_rss_mb = proc.memory_info().rss / (1024.0 * 1024.0)

    # Use idle_unload_minutes=0 so bime_notify_idle_tick triggers immediate idle unload
    with CoreSession(
        lib,
        assets_root,
        initial_lang=BIME_LANG_EN,
        debounce_ms=20,
        idle_unload_minutes=0,
        lru_capacity=64,
    ) as sess:
        rc, res1 = sess.translate_sync("我想去吃火锅", timeout_ms=2000)
        assert rc == BIME_OK and res1 is not None and res1.items[0][0]
        active_rss_mb = proc.memory_info().rss / (1024.0 * 1024.0)

        sess.notify_idle_tick()
        # Allow worker thread a brief window to complete unload if asynchronous
        idle_rss_mb = proc.memory_info().rss / (1024.0 * 1024.0)
        for _ in range(20):
            if idle_rss_mb < SLA_IDLE_RAM_MB:
                break
            time.sleep(0.05)
            idle_rss_mb = proc.memory_info().rss / (1024.0 * 1024.0)

        # Lazy reload on a fresh OOV sentence after unload
        rc2, res2 = sess.translate_sync("明天下午三点开会", timeout_ms=2000)
        assert rc2 == BIME_OK and res2 is not None and res2.items[0][0]
        reloaded_rss_mb = proc.memory_info().rss / (1024.0 * 1024.0)

    return {
        "baseline_rss_mb": round(baseline_rss_mb, 1),
        "active_rss_mb": round(active_rss_mb, 1),
        "idle_rss_mb": round(idle_rss_mb, 1),
        "reloaded_rss_mb": round(reloaded_rss_mb, 1),
        "lazy_reload_output": res2.items[0][0],
        "sla_pass": active_rss_mb < SLA_ACTIVE_RAM_MB and idle_rss_mb < SLA_IDLE_RAM_MB,
    }


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    repo_root = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description="Phase 1 C-ABI ctypes SLA benchmark.")
    parser.add_argument("--repo-root", type=Path, default=repo_root)
    parser.add_argument("--dll", type=Path, default=None, help="Explicit path to translator_core.dll.")
    parser.add_argument("--idle-check-only", action="store_true", help="Internal isolated idle-unload probe.")
    parser.add_argument("--json-out", type=Path, default=None)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    repo_root = args.repo_root.resolve()
    assets_root = repo_root / "assets"
    dll_path = find_translator_dll(repo_root, args.dll)
    extra_dirs = [Path("D:/deps/ctranslate2/bin"), Path("D:/deps/ctranslate2/lib")]
    lib = load_core_library(dll_path, extra_dll_dirs=extra_dirs)

    if args.idle_check_only:
        res = run_idle_unload_check(lib, assets_root)
        print(json.dumps(res, ensure_ascii=False))
        return 0 if res["sla_pass"] else 1

    golden_path = repo_root / "tests" / "golden_cases.json"
    golden = json.loads(golden_path.read_text(encoding="utf-8")) if golden_path.is_file() else {}

    print(f"[latency_bench] DLL: {dll_path}")
    tier1 = run_tier1_bench(lib, assets_root, golden)
    tier2 = run_tier2_bench(lib, assets_root, golden)
    pivot_reuse = run_pivot_cache_bench(lib, assets_root, golden)
    stress = run_seq_staleness_stress(lib, assets_root)

    # Run idle unload check in a fresh isolated subprocess so earlier handles don't skew RSS
    idle_cmd = [
        sys.executable,
        str(Path(__file__).resolve()),
        "--repo-root",
        str(repo_root),
        "--dll",
        str(dll_path),
        "--idle-check-only",
    ]
    idle_proc = subprocess.run(idle_cmd, check=False, capture_output=True, text=True, encoding="utf-8")
    if idle_proc.stdout.strip():
        idle = json.loads(idle_proc.stdout)
    else:
        raise RuntimeError(f"Idle check subprocess failed: {idle_proc.stderr}")

    report = {
        "dll_path": str(dll_path),
        "tier1": tier1,
        "tier2": tier2,
        "pivot_reuse": pivot_reuse,
        "seq_staleness": stress,
        "idle_lifecycle": idle,
        "all_slas_pass": (
            tier1["sla_pass"] and tier2["sla_pass"] and stress["sla_pass"] and idle["sla_pass"]
        ),
    }

    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print("\n=== Phase 1 C-ABI Benchmark Summary ===")
    print(
        f"Tier 1 (5-cand batch, {tier1['iterations']} runs): "
        f"P50={tier1['p50_ms']:.3f} ms, P99={tier1['p99_ms']:.3f} ms "
        f"| 战斗->'{tier1['zhandou_en']}' | PASS={tier1['sla_pass']}"
    )
    for lg, stats in tier2["per_lang"].items():
        extra = ""
        if lg in pivot_reuse:
            extra = f", warm_pivot_P50={pivot_reuse[lg]['warm_pivot_p50_ms']:.1f} ms"
        print(
            f"Tier 2 ({lg}): sync P50={stats['sync_p50_ms']:.1f} ms, "
            f"P95={stats['sync_p95_ms']:.1f} ms, max={stats['sync_max_ms']:.1f} ms, "
            f"async={stats['async_e2e_ms']:.1f} ms{extra} | PASS={stats['sla_pass']}"
        )
    print(
        f"Single-char OOV filter: {tier2['single_char_oov_filtered']} | "
        f"Seq staleness stress: monotonic={stress['monotonic_seq_id']}, "
        f"lang_matched={stress['lang_matched']}, PASS={stress['sla_pass']}"
    )
    print(
        f"Lifecycle RAM: active={idle['active_rss_mb']:.1f} MB (<900), "
        f"idle={idle['idle_rss_mb']:.1f} MB (<80), "
        f"reloaded={idle['reloaded_rss_mb']:.1f} MB, "
        f"lazy_reload='{idle['lazy_reload_output']}' | PASS={idle['sla_pass']}"
    )
    print(f"OVERALL SLA PASS: {report['all_slas_pass']}")

    return 0 if report["all_slas_pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
