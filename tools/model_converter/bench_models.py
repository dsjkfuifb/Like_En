"""Benchmark CTranslate2 INT8 NMT / CausalLM models on CPU against Bilingual-IME Phase 0 SLAs.

Uses pure `ctranslate2` + `sentencepiece` (or `tokenizers` for CausalLM), with zero
`torch`/`transformers` imports so memory and latency reflect the C++ runtime footprint.
"""

from __future__ import annotations

import argparse
import json
import os
import platform
import statistics
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

import psutil

SAMPLE_INPUTS: list[str] = [
    "战斗",
    "战痘",
    "我想去吃火锅",
    "明天下午三点开会",
    "不好意思打扰一下",
    "人工智能正在改变世界",
]

BATCH3_POOL: list[list[str]] = [
    ["我想去吃火锅", "明天下午三点开会", "不好意思打扰一下"],
    ["战痘", "我想去吃火锅", "人工智能正在改变世界"],
    ["战斗", "明天下午三点开会", "不好意思打扰一下"],
]

TARGET_LANGS = ("EN", "JA", "KO", "FR")

SLA_LATENCY_MS = 120.0
SLA_RAM_MB = 900.0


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


def dir_size_mb(path: Path) -> float:
    """Return total size in MiB of all files inside path."""
    total_bytes = sum(p.stat().st_size for p in path.rglob("*") if p.is_file())
    return total_bytes / (1024.0 * 1024.0)


def load_ct2_vocab(model_dir: Path) -> set[str]:
    """Load CTranslate2 shared/source vocabulary tokens for language token resolution."""
    for name in ("shared_vocabulary.json", "source_vocabulary.json", "vocabulary.json"):
        vocab_path = model_dir / name
        if vocab_path.is_file():
            data = json.loads(vocab_path.read_text(encoding="utf-8"))
            if isinstance(data, list):
                return set(data)
            if isinstance(data, dict):
                return set(data.keys())
    return set()


def resolve_lang_token(vocab: set[str], lang_code: str) -> str:
    """Resolve NLLB (`zho_Hans`) or M2M100 (`__zh__`) language token from CT2 vocab."""
    wrapped = f"__{lang_code}__"
    if wrapped in vocab:
        return wrapped
    if lang_code in vocab:
        return lang_code
    raise ValueError(f"Language token for '{lang_code}' not found in CTranslate2 vocabulary")


def translate_multilingual(
    translator: Any,
    sp: Any,
    texts: list[str],
    src_lang_token: str,
    tgt_lang_token: str,
    beam_size: int,
    max_decoding_length: int,
) -> tuple[list[str], float, float]:
    """Run SentencePiece encode + CT2 translate_batch + SentencePiece decode for NLLB/M2M100."""
    t0 = time.perf_counter()
    source_tokens = [
        [src_lang_token, *sp.encode(text, out_type=str), "</s>"] for text in texts
    ]
    target_prefixes = [[tgt_lang_token] for _ in texts]

    t_ct2_start = time.perf_counter()
    results = translator.translate_batch(
        source_tokens,
        target_prefix=target_prefixes,
        beam_size=beam_size,
        max_decoding_length=max_decoding_length,
    )
    t_ct2_end = time.perf_counter()

    special = {tgt_lang_token, src_lang_token, "</s>", "<s>", "<pad>"}
    outputs: list[str] = []
    for res in results:
        hyp_tokens = [t for t in res.hypotheses[0] if t not in special]
        outputs.append(sp.decode(hyp_tokens).strip())

    t1 = time.perf_counter()
    return outputs, (t1 - t0) * 1000.0, (t_ct2_end - t_ct2_start) * 1000.0


def translate_marian(
    translator: Any,
    sp_src: Any,
    sp_tgt: Any,
    texts: list[str],
    beam_size: int,
    max_decoding_length: int,
) -> tuple[list[str], float, float]:
    """Run source.spm encode + CT2 translate_batch + target.spm decode for MarianMT."""
    t0 = time.perf_counter()
    source_tokens = [[*sp_src.encode(text, out_type=str), "</s>"] for text in texts]

    t_ct2_start = time.perf_counter()
    results = translator.translate_batch(
        source_tokens,
        beam_size=beam_size,
        max_decoding_length=max_decoding_length,
    )
    t_ct2_end = time.perf_counter()

    special = {"</s>", "<s>", "<pad>"}
    outputs: list[str] = []
    for res in results:
        hyp_tokens = [t for t in res.hypotheses[0] if t not in special]
        outputs.append(sp_tgt.decode(hyp_tokens).strip())

    t1 = time.perf_counter()
    return outputs, (t1 - t0) * 1000.0, (t_ct2_end - t_ct2_start) * 1000.0


def translate_qwen(
    generator: Any,
    tokenizer: Any,
    texts: list[str],
    target_lang_name: str,
    beam_size: int,
    max_decoding_length: int,
) -> tuple[list[str], float, float]:
    """Run pure tokenizers + CT2 Generator.generate_batch for Qwen2.5-0.5B-Instruct."""
    t0 = time.perf_counter()
    prompts = [
        (
            "<|im_start|>system\n"
            f"Translate the Chinese text to {target_lang_name}. Output only the translation."
            "<|im_end|>\n"
            f"<|im_start|>user\n{text}<|im_end|>\n"
            "<|im_start|>assistant\n"
        )
        for text in texts
    ]
    encoded_batch = [tokenizer.encode(p, add_special_tokens=False).tokens for p in prompts]

    t_ct2_start = time.perf_counter()
    results = generator.generate_batch(
        encoded_batch,
        beam_size=beam_size,
        sampling_topk=1,
        max_length=max_decoding_length,
        include_prompt_in_result=False,
        end_token="<|im_end|>",
    )
    t_ct2_end = time.perf_counter()

    outputs: list[str] = []
    for res in results:
        seq_ids = [
            tid for tid in res.sequences_ids[0]
            if tokenizer.id_to_token(tid) not in ("<|im_end|>", "<|endoftext|>")
        ]
        outputs.append(tokenizer.decode(seq_ids, skip_special_tokens=True).strip())

    t1 = time.perf_counter()
    return outputs, (t1 - t0) * 1000.0, (t_ct2_end - t_ct2_start) * 1000.0


def summarize_latencies(
    one_total_ms: list[float],
    one_ct2_ms: list[float],
    batch3_total_ms: list[float],
    batch3_ct2_ms: list[float],
) -> tuple[dict[str, float], dict[str, float]]:
    one_total_sorted = sorted(one_total_ms)
    one_ct2_sorted = sorted(one_ct2_ms)
    b3_total_sorted = sorted(batch3_total_ms)
    b3_ct2_sorted = sorted(batch3_ct2_ms)
    return (
        {
            "e2e_p50_ms": round(percentile(one_total_sorted, 50), 2),
            "e2e_p95_ms": round(percentile(one_total_sorted, 95), 2),
            "e2e_mean_ms": round(statistics.mean(one_total_ms), 2),
            "ct2_p50_ms": round(percentile(one_ct2_sorted, 50), 2),
            "ct2_p95_ms": round(percentile(one_ct2_sorted, 95), 2),
        },
        {
            "e2e_p50_ms": round(percentile(b3_total_sorted, 50), 2),
            "e2e_p95_ms": round(percentile(b3_total_sorted, 95), 2),
            "e2e_mean_ms": round(statistics.mean(batch3_total_ms), 2),
            "ct2_p50_ms": round(percentile(b3_ct2_sorted, 50), 2),
            "ct2_p95_ms": round(percentile(b3_ct2_sorted, 95), 2),
        },
    )


def benchmark_single_model(
    model_dir: Path,
    iterations: int = 24,
    warmup: int = 4,
    intra_threads: int = 4,
    beam_size: int = 1,
    max_decoding_length: int = 64,
) -> dict[str, Any]:
    """Load one converted model in the current process and collect disk, RAM, latency, and samples."""
    import ctranslate2
    import sentencepiece as spm

    manifest_path = model_dir / "manifest.model.json"
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Missing per-model manifest: {manifest_path}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    family = manifest.get("model_family", "seq2seq")
    langs = list(manifest["target_lang_codes"].keys())

    proc = psutil.Process(os.getpid())
    rss_before_mb = proc.memory_info().rss / (1024.0 * 1024.0)

    t_load0 = time.perf_counter()

    if family == "qwen2":
        from tokenizers import Tokenizer

        tok = Tokenizer.from_file(str(model_dir / "tokenizer.json"))
        spm_vocab_size = tok.get_vocab_size()
        generator = ctranslate2.Generator(
            str(model_dir),
            device="cpu",
            compute_type="int8",
            intra_threads=intra_threads,
            inter_threads=1,
        )
        load_time_ms = (time.perf_counter() - t_load0) * 1000.0
        rss_after_load_mb = proc.memory_info().rss / (1024.0 * 1024.0)

        def run_fn(texts: list[str], lang: str) -> tuple[list[str], float, float]:
            return translate_qwen(
                generator,
                tok,
                texts,
                manifest["target_lang_codes"][lang],
                beam_size,
                max_decoding_length,
            )

    elif family == "marian" or "target_spm_model" in manifest:
        src_spm_path = model_dir.parent / manifest["spm_model"]
        tgt_spm_path = model_dir.parent / manifest.get("target_spm_model", manifest["spm_model"])
        sp_src = spm.SentencePieceProcessor(str(src_spm_path))
        sp_tgt = spm.SentencePieceProcessor(str(tgt_spm_path))
        spm_vocab_size = sp_src.get_piece_size()
        translator = ctranslate2.Translator(
            str(model_dir),
            device="cpu",
            compute_type="int8",
            intra_threads=intra_threads,
            inter_threads=1,
        )
        load_time_ms = (time.perf_counter() - t_load0) * 1000.0
        rss_after_load_mb = proc.memory_info().rss / (1024.0 * 1024.0)

        def run_fn(texts: list[str], lang: str) -> tuple[list[str], float, float]:
            del lang
            return translate_marian(
                translator,
                sp_src,
                sp_tgt,
                texts,
                beam_size,
                max_decoding_length,
            )

    else:
        spm_rel = manifest["spm_model"]
        spm_path = model_dir.parent / spm_rel
        if not spm_path.is_file():
            spm_path = model_dir / Path(spm_rel).name
        vocab = load_ct2_vocab(model_dir)
        src_token = resolve_lang_token(vocab, manifest["source_lang_code"])
        prefix_tokens = {
            lang: resolve_lang_token(vocab, code)
            for lang, code in manifest["target_lang_codes"].items()
        }
        sp = spm.SentencePieceProcessor(str(spm_path))
        spm_vocab_size = sp.get_piece_size()
        translator = ctranslate2.Translator(
            str(model_dir),
            device="cpu",
            compute_type="int8",
            intra_threads=intra_threads,
            inter_threads=1,
        )
        load_time_ms = (time.perf_counter() - t_load0) * 1000.0
        rss_after_load_mb = proc.memory_info().rss / (1024.0 * 1024.0)

        def run_fn(texts: list[str], lang: str) -> tuple[list[str], float, float]:
            return translate_multilingual(
                translator,
                sp,
                texts,
                src_token,
                prefix_tokens[lang],
                beam_size,
                max_decoding_length,
            )

    for i in range(warmup):
        lang = langs[i % len(langs)]
        run_fn([SAMPLE_INPUTS[i % len(SAMPLE_INPUTS)]], lang)
        run_fn(BATCH3_POOL[i % len(BATCH3_POOL)], lang)

    one_sent_pool = SAMPLE_INPUTS[2:]
    one_total_ms: list[float] = []
    one_ct2_ms: list[float] = []
    for i in range(iterations):
        lang = langs[i % len(langs)]
        _, tot_ms, ct2_ms = run_fn([one_sent_pool[i % len(one_sent_pool)]], lang)
        one_total_ms.append(tot_ms)
        one_ct2_ms.append(ct2_ms)

    batch3_total_ms: list[float] = []
    batch3_ct2_ms: list[float] = []
    for i in range(iterations):
        lang = langs[i % len(langs)]
        _, tot_ms, ct2_ms = run_fn(BATCH3_POOL[i % len(BATCH3_POOL)], lang)
        batch3_total_ms.append(tot_ms)
        batch3_ct2_ms.append(ct2_ms)

    samples: dict[str, dict[str, str]] = {text: {} for text in SAMPLE_INPUTS}
    for lang in langs:
        outputs, _, _ = run_fn(SAMPLE_INPUTS, lang)
        for src_text, out_text in zip(SAMPLE_INPUTS, outputs, strict=True):
            samples[src_text][lang] = out_text

    mem_info = proc.memory_info()
    rss_active_mb = mem_info.rss / (1024.0 * 1024.0)
    peak_wset_mb = getattr(mem_info, "peak_wset", mem_info.rss) / (1024.0 * 1024.0)

    one_stats, b3_stats = summarize_latencies(
        one_total_ms, one_ct2_ms, batch3_total_ms, batch3_ct2_ms
    )

    return {
        "model_id": manifest["model_id"],
        "model_family": family,
        "target_langs": langs,
        "license": manifest["license"],
        "quantization": manifest["quantization"],
        "sha256": manifest["sha256"],
        "spm_model": manifest["spm_model"],
        "spm_vocab_size": spm_vocab_size,
        "disk_mb": round(dir_size_mb(model_dir), 2),
        "load_time_ms": round(load_time_ms, 1),
        "rss_before_mb": round(rss_before_mb, 1),
        "rss_after_load_mb": round(rss_after_load_mb, 1),
        "rss_active_mb": round(rss_active_mb, 1),
        "peak_wset_mb": round(peak_wset_mb, 1),
        "one_sent": one_stats,
        "batch3": b3_stats,
        "sla_pass": {
            "ram_lt_900mb": rss_active_mb < SLA_RAM_MB,
            "one_sent_p50_lt_120ms": one_stats["e2e_p50_ms"] < SLA_LATENCY_MS,
            "one_sent_p95_lt_120ms": one_stats["e2e_p95_ms"] < SLA_LATENCY_MS,
            "batch3_p50_lt_120ms": b3_stats["e2e_p50_ms"] < SLA_LATENCY_MS,
            "batch3_p95_lt_120ms": b3_stats["e2e_p95_ms"] < SLA_LATENCY_MS,
        },
        "samples": samples,
    }


def benchmark_pivot_pair(
    hop1_dir: Path,
    hop2_dir: Path,
    iterations: int = 24,
    warmup: int = 4,
    intra_threads: int = 4,
    beam_size: int = 1,
    max_decoding_length: int = 64,
) -> dict[str, Any]:
    """Benchmark a 2-hop Zh -> EN -> Target MarianMT pivot pipeline with both models loaded."""
    import ctranslate2
    import sentencepiece as spm

    m1 = json.loads((hop1_dir / "manifest.model.json").read_text(encoding="utf-8"))
    m2 = json.loads((hop2_dir / "manifest.model.json").read_text(encoding="utf-8"))
    tgt_lang = next(iter(m2["target_lang_codes"].keys()))

    proc = psutil.Process(os.getpid())
    rss_before_mb = proc.memory_info().rss / (1024.0 * 1024.0)

    t_load0 = time.perf_counter()
    sp1_src = spm.SentencePieceProcessor(str(hop1_dir.parent / m1["spm_model"]))
    sp1_tgt = spm.SentencePieceProcessor(str(hop1_dir.parent / m1["target_spm_model"]))
    tr1 = ctranslate2.Translator(
        str(hop1_dir), device="cpu", compute_type="int8", intra_threads=intra_threads, inter_threads=1
    )

    sp2_src = spm.SentencePieceProcessor(str(hop2_dir.parent / m2["spm_model"]))
    sp2_tgt = spm.SentencePieceProcessor(str(hop2_dir.parent / m2["target_spm_model"]))
    tr2 = ctranslate2.Translator(
        str(hop2_dir), device="cpu", compute_type="int8", intra_threads=intra_threads, inter_threads=1
    )
    load_time_ms = (time.perf_counter() - t_load0) * 1000.0
    rss_after_load_mb = proc.memory_info().rss / (1024.0 * 1024.0)

    def run_pivot(texts: list[str]) -> tuple[list[str], float, float]:
        t0 = time.perf_counter()
        en_texts, _, ct2_1 = translate_marian(
            tr1, sp1_src, sp1_tgt, texts, beam_size, max_decoding_length
        )
        out_texts, _, ct2_2 = translate_marian(
            tr2, sp2_src, sp2_tgt, en_texts, beam_size, max_decoding_length
        )
        t1 = time.perf_counter()
        return out_texts, (t1 - t0) * 1000.0, ct2_1 + ct2_2

    for i in range(warmup):
        run_pivot([SAMPLE_INPUTS[i % len(SAMPLE_INPUTS)]])
        run_pivot(BATCH3_POOL[i % len(BATCH3_POOL)])

    one_sent_pool = SAMPLE_INPUTS[2:]
    one_total_ms: list[float] = []
    one_ct2_ms: list[float] = []
    for i in range(iterations):
        _, tot_ms, ct2_ms = run_pivot([one_sent_pool[i % len(one_sent_pool)]])
        one_total_ms.append(tot_ms)
        one_ct2_ms.append(ct2_ms)

    batch3_total_ms: list[float] = []
    batch3_ct2_ms: list[float] = []
    for i in range(iterations):
        _, tot_ms, ct2_ms = run_pivot(BATCH3_POOL[i % len(BATCH3_POOL)])
        batch3_total_ms.append(tot_ms)
        batch3_ct2_ms.append(ct2_ms)

    outputs, _, _ = run_pivot(SAMPLE_INPUTS)
    samples = {src: {tgt_lang: out} for src, out in zip(SAMPLE_INPUTS, outputs, strict=True)}

    mem_info = proc.memory_info()
    rss_active_mb = mem_info.rss / (1024.0 * 1024.0)
    peak_wset_mb = getattr(mem_info, "peak_wset", mem_info.rss) / (1024.0 * 1024.0)

    one_stats, b3_stats = summarize_latencies(
        one_total_ms, one_ct2_ms, batch3_total_ms, batch3_ct2_ms
    )
    licenses = [m1["license"]] + ([m2["license"]] if m2["license"] != m1["license"] else [])
    return {
        "model_id": f"{m1['model_id']} + {m2['model_id']}",
        "model_family": "marian-pivot",
        "target_langs": [tgt_lang],
        "license": " + ".join(licenses),
        "quantization": "int8",
        "sha256": f"{m1['sha256'][:12]}+{m2['sha256'][:12]}",
        "disk_mb": round(dir_size_mb(hop1_dir) + dir_size_mb(hop2_dir), 2),
        "hop2_disk_mb": round(dir_size_mb(hop2_dir), 2),
        "load_time_ms": round(load_time_ms, 1),
        "rss_before_mb": round(rss_before_mb, 1),
        "rss_after_load_mb": round(rss_after_load_mb, 1),
        "rss_active_mb": round(rss_active_mb, 1),
        "peak_wset_mb": round(peak_wset_mb, 1),
        "one_sent": one_stats,
        "batch3": b3_stats,
        "sla_pass": {
            "ram_lt_900mb": rss_active_mb < SLA_RAM_MB,
            "one_sent_p50_lt_120ms": one_stats["e2e_p50_ms"] < SLA_LATENCY_MS,
            "one_sent_p95_lt_120ms": one_stats["e2e_p95_ms"] < SLA_LATENCY_MS,
            "batch3_p50_lt_120ms": b3_stats["e2e_p50_ms"] < SLA_LATENCY_MS,
            "batch3_p95_lt_120ms": b3_stats["e2e_p95_ms"] < SLA_LATENCY_MS,
        },
        "samples": samples,
    }


def render_markdown(results: list[dict[str, Any]], intra_threads: int) -> str:
    """Format side-by-side Phase 0 benchmark report markdown."""
    cpu_info = platform.processor() or "x86_64"
    ram_gb = psutil.virtual_memory().total / (1024.0**3)
    lines: list[str] = [
        "# Phase 0 Offline NMT Model Benchmark Report",
        "",
        f"> **Runtime Config**: Pure `ctranslate2` + `sentencepiece` (no `torch`/`transformers` loaded), `device=cpu`, `compute_type=int8`, `intra_threads={intra_threads}`, `beam_size=1`, `max_decoding_length=64`  ",
        f"> **Host**: {platform.system()} {platform.release()} | CPU: `{cpu_info}` | Logical CPUs: `{os.cpu_count()}` | Total RAM: `{ram_gb:.1f} GB`  ",
        f"> **SLAs (PROJECT_MASTER_PLAN.md §1.3)**: Tier 2 Latency `< {SLA_LATENCY_MS:.0f} ms` (`Shift+Space` sync timeout `<= 400 ms`) | Active RAM `< {SLA_RAM_MB:.0f} MB`",
        "",
        "## 1. Side-by-Side Performance & Resource Comparison",
        "",
        "| Metric | " + " | ".join(r["model_id"] for r in results) + " | SLA Target |",
        "| :--- | " + " | ".join(":---" for _ in results) + " | :--- |",
        "| **License** | " + " | ".join(f"`{r['license']}`" for r in results) + " | User Decision |",
        "| **Disk Footprint (INT8 dir)** | " + " | ".join(f"{r['disk_mb']:.1f} MB" for r in results) + " | Informational |",
        "| **Model Load Time** | " + " | ".join(f"{r['load_time_ms']:.1f} ms" for r in results) + " | Lazy reload |",
        "| **Active Process RSS RAM** | "
        + " | ".join(
            f"{r['rss_active_mb']:.1f} MB ({'PASS' if r['sla_pass']['ram_lt_900mb'] else 'FAIL'})"
            for r in results
        )
        + " | `< 900 MB` |",
        "| **Peak Working Set RAM** | " + " | ".join(f"{r['peak_wset_mb']:.1f} MB" for r in results) + " | Informational |",
        "| **1-Sent E2E P50 / P95** | "
        + " | ".join(f"{r['one_sent']['e2e_p50_ms']:.1f} / {r['one_sent']['e2e_p95_ms']:.1f} ms" for r in results)
        + " | `< 120 ms` |",
        "| **1-Sent CT2 Core P50 / P95** | "
        + " | ".join(f"{r['one_sent']['ct2_p50_ms']:.1f} / {r['one_sent']['ct2_p95_ms']:.1f} ms" for r in results)
        + " | `< 120 ms` |",
        "| **3-Sent Batch E2E P50 / P95** | "
        + " | ".join(f"{r['batch3']['e2e_p50_ms']:.1f} / {r['batch3']['e2e_p95_ms']:.1f} ms" for r in results)
        + " | `< 120 ms` |",
        "| **3-Sent Batch CT2 Core P50 / P95** | "
        + " | ".join(f"{r['batch3']['ct2_p50_ms']:.1f} / {r['batch3']['ct2_p95_ms']:.1f} ms" for r in results)
        + " | `< 120 ms` |",
        "| **model.bin SHA256** | "
        + " | ".join(f"`{r['sha256']}`" for r in results)
        + " | Verified |",
        "",
        "## 2. 4-Language Sample Translations (Zh -> EN / JA / KO / FR)",
        "",
    ]

    for r in results:
        langs = r.get("target_langs", list(TARGET_LANGS))
        lines.append(f"### {r['model_id']} (`{r['license']}`)")
        lines.append("")
        lines.append("| Source (Zh) | " + " | ".join(langs) + " |")
        lines.append("| :--- | " + " | ".join(":---" for _ in langs) + " |")
        for src in SAMPLE_INPUTS:
            row = r["samples"][src]
            lines.append("| " + src + " | " + " | ".join(row.get(lg, "") for lg in langs) + " |")
        lines.append("")

    return "\n".join(lines)


def run_isolated_subprocess(
    extra_args: list[str],
    iterations: int,
    warmup: int,
    intra_threads: int,
    beam_size: int,
    max_decoding_length: int,
) -> dict[str, Any]:
    """Run one benchmark target in a fresh Python subprocess for clean RSS RAM measurement."""
    cmd = [
        sys.executable,
        str(Path(__file__).resolve()),
        *extra_args,
        "--iterations",
        str(iterations),
        "--warmup",
        str(warmup),
        "--intra-threads",
        str(intra_threads),
        "--beam-size",
        str(beam_size),
        "--max-decoding-length",
        str(max_decoding_length),
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", check=True)
    return json.loads(proc.stdout)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="Benchmark converted CTranslate2 INT8 models.")
    parser.add_argument(
        "--models-root",
        type=Path,
        default=Path(__file__).resolve().parents[2] / "assets" / "models",
    )
    parser.add_argument(
        "--models",
        nargs="+",
        default=["nllb-200-distilled-600M-int8", "m2m100_418M-int8"],
        help="Model subdirectories under --models-root to benchmark.",
    )
    parser.add_argument(
        "--pivots",
        nargs="*",
        default=[],
        help="Optional 2-hop pivots as hop1:hop2 pairs under --models-root.",
    )
    parser.add_argument(
        "--single-model-dir",
        type=Path,
        default=None,
        help="Internal/single-model mode: benchmark one model dir and print JSON to stdout.",
    )
    parser.add_argument(
        "--pivot-dirs",
        nargs=2,
        type=Path,
        default=None,
        help="Internal/pivot mode: benchmark hop1_dir hop2_dir and print JSON to stdout.",
    )
    parser.add_argument("--iterations", type=int, default=24)
    parser.add_argument("--warmup", type=int, default=4)
    parser.add_argument("--intra-threads", type=int, default=4)
    parser.add_argument("--beam-size", type=int, default=1)
    parser.add_argument("--max-decoding-length", type=int, default=64)
    parser.add_argument("--json-out", type=Path, default=None)
    parser.add_argument("--markdown-out", type=Path, default=None)
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)

    if args.single_model_dir is not None:
        result = benchmark_single_model(
            model_dir=args.single_model_dir.resolve(),
            iterations=args.iterations,
            warmup=args.warmup,
            intra_threads=args.intra_threads,
            beam_size=args.beam_size,
            max_decoding_length=args.max_decoding_length,
        )
        print(json.dumps(result, ensure_ascii=False))
        return 0

    if args.pivot_dirs is not None:
        result = benchmark_pivot_pair(
            hop1_dir=args.pivot_dirs[0].resolve(),
            hop2_dir=args.pivot_dirs[1].resolve(),
            iterations=args.iterations,
            warmup=args.warmup,
            intra_threads=args.intra_threads,
            beam_size=args.beam_size,
            max_decoding_length=args.max_decoding_length,
        )
        print(json.dumps(result, ensure_ascii=False))
        return 0

    results: list[dict[str, Any]] = []
    for model_name in args.models:
        model_dir = (args.models_root / model_name).resolve()
        if not model_dir.is_dir():
            print(f"Error: model directory not found: {model_dir}", file=sys.stderr)
            return 2
        print(f"[bench_models] Benchmarking {model_dir} in isolated subprocess...", file=sys.stderr)
        res = run_isolated_subprocess(
            ["--single-model-dir", str(model_dir)],
            iterations=args.iterations,
            warmup=args.warmup,
            intra_threads=args.intra_threads,
            beam_size=args.beam_size,
            max_decoding_length=args.max_decoding_length,
        )
        results.append(res)

    for spec in args.pivots:
        if ":" not in spec:
            print(f"Error: invalid --pivots spec '{spec}' (expected hop1:hop2)", file=sys.stderr)
            return 2
        h1, h2 = spec.split(":", 1)
        d1 = (args.models_root / h1).resolve()
        d2 = (args.models_root / h2).resolve()
        print(f"[bench_models] Benchmarking pivot {h1} -> {h2} in isolated subprocess...", file=sys.stderr)
        res = run_isolated_subprocess(
            ["--pivot-dirs", str(d1), str(d2)],
            iterations=args.iterations,
            warmup=args.warmup,
            intra_threads=args.intra_threads,
            beam_size=args.beam_size,
            max_decoding_length=args.max_decoding_length,
        )
        results.append(res)

    if args.json_out is not None:
        args.json_out.parent.mkdir(parents=True, exist_ok=True)
        args.json_out.write_text(
            json.dumps(results, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )
        print(f"[bench_models] Wrote JSON results: {args.json_out}", file=sys.stderr)

    md = render_markdown(results, intra_threads=args.intra_threads)
    if args.markdown_out is not None:
        args.markdown_out.parent.mkdir(parents=True, exist_ok=True)
        args.markdown_out.write_text(md + "\n", encoding="utf-8")
        print(f"[bench_models] Wrote Markdown report: {args.markdown_out}", file=sys.stderr)
    else:
        print(md)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
