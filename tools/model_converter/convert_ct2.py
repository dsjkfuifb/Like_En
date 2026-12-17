"""Convert HuggingFace NMT / CausalLM models to CTranslate2 INT8 format and emit manifest.json."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any


@dataclass(frozen=True)
class ModelPreset:
    key: str
    hf_model: str
    model_id: str
    license: str
    model_family: str
    source_lang_code: str
    target_lang_codes: dict[str, str]


PRESETS: dict[str, ModelPreset] = {
    "nllb-600m": ModelPreset(
        key="nllb-600m",
        hf_model="facebook/nllb-200-distilled-600M",
        model_id="nllb-200-distilled-600M-int8",
        license="CC-BY-NC-4.0",
        model_family="nllb",
        source_lang_code="zho_Hans",
        target_lang_codes={
            "EN": "eng_Latn",
            "JA": "jpn_Jpan",
            "KO": "kor_Hang",
            "FR": "fra_Latn",
        },
    ),
    "m2m100-418m": ModelPreset(
        key="m2m100-418m",
        hf_model="facebook/m2m100_418M",
        model_id="m2m100_418M-int8",
        license="MIT",
        model_family="m2m100",
        source_lang_code="zh",
        target_lang_codes={
            "EN": "en",
            "JA": "ja",
            "KO": "ko",
            "FR": "fr",
        },
    ),
    "opus-mt-zh-en": ModelPreset(
        key="opus-mt-zh-en",
        hf_model="Helsinki-NLP/opus-mt-zh-en",
        model_id="opus-mt-zh-en-int8",
        license="CC-BY-4.0",
        model_family="marian",
        source_lang_code="zh",
        target_lang_codes={"EN": "en"},
    ),
    "opus-mt-tc-big-zh-ja": ModelPreset(
        key="opus-mt-tc-big-zh-ja",
        hf_model="Helsinki-NLP/opus-mt-tc-big-zh-ja",
        model_id="opus-mt-tc-big-zh-ja-int8",
        license="CC-BY-4.0",
        model_family="marian",
        source_lang_code="zh",
        target_lang_codes={"JA": "ja"},
    ),
    "opus-mt-zh-ko": ModelPreset(
        key="opus-mt-zh-ko",
        hf_model="shun89/opus-mt-zh-ko",
        model_id="opus-mt-zh-ko-int8",
        license="Apache-2.0",
        model_family="marian",
        source_lang_code="zh",
        target_lang_codes={"KO": "ko"},
    ),
    "opus-mt-en-fr": ModelPreset(
        key="opus-mt-en-fr",
        hf_model="Helsinki-NLP/opus-mt-en-fr",
        model_id="opus-mt-en-fr-int8",
        license="Apache-2.0",
        model_family="marian",
        source_lang_code="en",
        target_lang_codes={"FR": "fr"},
    ),
    "opus-mt-tc-big-en-fr": ModelPreset(
        key="opus-mt-tc-big-en-fr",
        hf_model="Helsinki-NLP/opus-mt-tc-big-en-fr",
        model_id="opus-mt-tc-big-en-fr-int8",
        license="CC-BY-4.0",
        model_family="marian",
        source_lang_code="en",
        target_lang_codes={"FR": "fr"},
    ),
    "opus-mt-tc-big-en-ko": ModelPreset(
        key="opus-mt-tc-big-en-ko",
        hf_model="Helsinki-NLP/opus-mt-tc-big-en-ko",
        model_id="opus-mt-tc-big-en-ko-int8",
        license="CC-BY-4.0",
        model_family="marian",
        source_lang_code="en",
        target_lang_codes={"KO": "ko"},
    ),
    "opus-mt-en-jap": ModelPreset(
        key="opus-mt-en-jap",
        hf_model="Helsinki-NLP/opus-mt-en-jap",
        model_id="opus-mt-en-jap-int8",
        license="Apache-2.0",
        model_family="marian",
        source_lang_code="en",
        target_lang_codes={"JA": "ja"},
    ),
    "qwen2.5-0.5b-instruct": ModelPreset(
        key="qwen2.5-0.5b-instruct",
        hf_model="Qwen/Qwen2.5-0.5B-Instruct",
        model_id="qwen2.5-0.5b-instruct-int8",
        license="Apache-2.0",
        model_family="qwen2",
        source_lang_code="zh",
        target_lang_codes={
            "EN": "English",
            "JA": "Japanese",
            "KO": "Korean",
            "FR": "French",
        },
    ),
}

TOKENIZER_PATTERNS = (
    "*.model",
    "*.spm",
    "tokenizer*.json",
    "vocab*.json",
    "merges.txt",
    "special_tokens_map.json",
    "added_tokens.json",
)

CT2_GENERATED_FILES = frozenset({
    "config.json",
    "model.bin",
    "shared_vocabulary.json",
    "source_vocabulary.json",
    "target_vocabulary.json",
    "vocabulary.json",
})


def compute_sha256(file_path: Path, chunk_size: int = 4 * 1024 * 1024) -> str:
    """Compute lowercase SHA256 hex digest of a file."""
    digest = hashlib.sha256()
    with file_path.open("rb") as fh:
        while True:
            chunk = fh.read(chunk_size)
            if not chunk:
                break
            digest.update(chunk)
    return digest.hexdigest()


def ensure_d_drive_caches(project_root: Path) -> None:
    """Ensure HuggingFace caches stay inside the workspace cache directory."""
    cache_dir = project_root / ".cache" / "hf"
    cache_dir.mkdir(parents=True, exist_ok=True)
    os.environ.setdefault("HF_HOME", str(cache_dir))


def resolve_hf_snapshot(model_ref: str) -> Path:
    """Resolve a local path or download a HuggingFace model snapshot into HF_HOME."""
    candidate = Path(model_ref)
    if candidate.exists():
        return candidate.resolve()

    from huggingface_hub import HfApi, snapshot_download
    from huggingface_hub.errors import HfHubHTTPError

    ignore = ["*.h5", "*.ot", "*.msgpack", "training_args.bin"]
    try:
        files = set(HfApi().list_repo_files(repo_id=model_ref))
        if any(f.endswith(".safetensors") for f in files):
            ignore.append("pytorch_model.bin")
    except (HfHubHTTPError, OSError) as exc:
        print(f"[convert_ct2] Warning: could not pre-list repo files for {model_ref}: {exc}", file=sys.stderr)

    snapshot_path = snapshot_download(repo_id=model_ref, ignore_patterns=ignore)
    return Path(snapshot_path).resolve()


def copy_tokenizer_artifacts(src_dir: Path, dst_dir: Path) -> list[str]:
    """Copy SentencePiece / tokenizer artifacts from snapshot into converted model dir."""
    copied: list[str] = []
    seen: set[str] = set()
    for pattern in TOKENIZER_PATTERNS:
        for file_path in sorted(src_dir.glob(pattern)):
            if (
                file_path.is_file()
                and file_path.name not in seen
                and file_path.name not in CT2_GENERATED_FILES
            ):
                shutil.copy2(file_path, dst_dir / file_path.name)
                copied.append(file_path.name)
                seen.add(file_path.name)
    return copied


def find_tokenizer_files(output_dir: Path) -> tuple[str, str | None]:
    """Locate primary tokenizer/SPM file and optional target SPM file inside output_dir."""
    if (output_dir / "source.spm").is_file():
        tgt = "target.spm" if (output_dir / "target.spm").is_file() else None
        return "source.spm", tgt

    preferred = [
        "sentencepiece.bpe.model",
        "sentencepiece.model",
        "spm.model",
        "spiece.model",
    ]
    for name in preferred:
        if (output_dir / name).is_file():
            return name, None
    models = sorted(p.name for p in output_dir.glob("*.model") if p.is_file())
    if models:
        return models[0], None
    spms = sorted(p.name for p in output_dir.glob("*.spm") if p.is_file())
    if spms:
        return spms[0], None
    if (output_dir / "tokenizer.json").is_file():
        return "tokenizer.json", None
    raise FileNotFoundError(f"No SentencePiece or tokenizer.json file found in {output_dir}")


def fix_sepvoc_vocab_if_needed(snapshot_dir: Path, output_dir: Path) -> bool:
    """Fix Helsinki-NLP sepvoc Marian models whose vocab.json only lists target.spm pieces."""
    import sentencepiece as spm

    shared_path = output_dir / "shared_vocabulary.json"
    src_spm_path = output_dir / "source.spm"
    tgt_spm_path = output_dir / "target.spm"
    tok_cfg_path = snapshot_dir / "tokenizer_config.json"

    if not (shared_path.is_file() and src_spm_path.is_file() and tgt_spm_path.is_file()):
        return False

    sp_src = spm.SentencePieceProcessor(str(src_spm_path))
    sp_tgt = spm.SentencePieceProcessor(str(tgt_spm_path))
    shared_vocab: list[str] = json.loads(shared_path.read_text(encoding="utf-8"))

    # Detect sepvoc: either tokenizer_config name_or_path contains 'sepvoc', OR
    # >20% of source.spm pieces are missing from shared_vocabulary.json while target.spm matches.
    is_sepvoc = False
    if tok_cfg_path.is_file():
        tok_cfg_text = tok_cfg_path.read_text(encoding="utf-8")
        if "sepvoc" in tok_cfg_text:
            is_sepvoc = True

    if not is_sepvoc:
        shared_set = set(shared_vocab)
        src_sample = [sp_src.id_to_piece(i) for i in range(min(500, sp_src.get_piece_size()))]
        missing_ratio = sum(1 for p in src_sample if p not in shared_set) / max(len(src_sample), 1)
        if missing_ratio > 0.25:
            is_sepvoc = True

    if not is_sepvoc:
        return False

    source_vocab = [sp_src.id_to_piece(i) for i in range(sp_src.get_piece_size())]
    # Preserve trailing special tokens such as <pad> if present in shared_vocab
    if len(shared_vocab) > sp_tgt.get_piece_size():
        source_vocab.extend(shared_vocab[sp_tgt.get_piece_size() :])

    (output_dir / "source_vocabulary.json").write_text(
        json.dumps(source_vocab, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    (output_dir / "target_vocabulary.json").write_text(
        json.dumps(shared_vocab, ensure_ascii=False, indent=2) + "\n",
        encoding="utf-8",
    )
    shared_path.unlink()
    print("[convert_ct2] Split sepvoc shared_vocabulary.json -> source_vocabulary.json + target_vocabulary.json")
    return True


def stage_zip_checkpoint_if_needed(snapshot_dir: Path, model_id: str) -> Path:
    """If snapshot only has a legacy non-zip pytorch_model.bin, re-save as modern zip checkpoint."""
    import zipfile

    has_safetensors = any(snapshot_dir.glob("*.safetensors"))
    bin_path = snapshot_dir / "pytorch_model.bin"
    if has_safetensors or not bin_path.is_file() or zipfile.is_zipfile(bin_path):
        return snapshot_dir

    import torch

    staged_dir = snapshot_dir.parents[2] / "staged" / model_id
    staged_bin = staged_dir / "pytorch_model.bin"
    if staged_bin.is_file() and zipfile.is_zipfile(staged_bin):
        return staged_dir

    staged_dir.mkdir(parents=True, exist_ok=True)
    for item in snapshot_dir.iterdir():
        if item.is_file() and item.name != "pytorch_model.bin":
            shutil.copy2(item, staged_dir / item.name)

    print(f"[convert_ct2] Re-packing legacy non-zip checkpoint -> {staged_bin}")
    state_dict = torch.load(bin_path, map_location="cpu", weights_only=False)
    torch.save(state_dict, staged_bin)
    return staged_dir


def convert_model(
    *,
    hf_model: str,
    model_id: str,
    license_name: str,
    model_family: str,
    source_lang_code: str,
    target_lang_codes: dict[str, str],
    models_root: Path,
    quantization: str = "int8",
    beam_size: int = 1,
    intra_threads: int = 4,
    max_decoding_length: int = 64,
    manifest_out: Path | None = None,
    candidate_note: str | None = None,
    force: bool = True,
) -> dict[str, Any]:
    """Convert a HuggingFace model to CTranslate2 and return manifest data."""
    import ctranslate2

    output_dir = (models_root / model_id).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    snapshot_dir = resolve_hf_snapshot(hf_model)
    load_dir = stage_zip_checkpoint_if_needed(snapshot_dir, model_id)
    print(f"[convert_ct2] Snapshot ready: {snapshot_dir}")
    print(f"[convert_ct2] Converting {hf_model} -> {output_dir} (quantization={quantization})")

    converter = ctranslate2.converters.TransformersConverter(str(load_dir))
    converter.convert(
        output_dir=str(output_dir),
        quantization=quantization,
        force=force,
    )

    copied_files = copy_tokenizer_artifacts(snapshot_dir, output_dir)
    print(f"[convert_ct2] Copied tokenizer files: {copied_files}")
    fix_sepvoc_vocab_if_needed(snapshot_dir, output_dir)

    model_bin = output_dir / "model.bin"
    if not model_bin.is_file():
        raise FileNotFoundError(f"Expected converted weights at {model_bin}")

    spm_filename, target_spm_filename = find_tokenizer_files(output_dir)
    model_sha256 = compute_sha256(model_bin)

    manifest: dict[str, Any] = {
        "schema_version": 1,
        "backend": "ctranslate2",
        "model_id": model_id,
        "model_family": model_family,
        "license": license_name,
        "quantization": quantization,
        "model_dir": model_id,
        "spm_model": f"{model_id}/{spm_filename}",
        "source_lang_code": source_lang_code,
        "target_lang_codes": target_lang_codes,
        "beam_size": beam_size,
        "intra_threads": intra_threads,
        "max_decoding_length": max_decoding_length,
        "sha256": model_sha256,
    }
    if target_spm_filename is not None:
        manifest["target_spm_model"] = f"{model_id}/{target_spm_filename}"
    if candidate_note:
        manifest["status"] = "CANDIDATE_PENDING_USER_LICENSE_CONFIRMATION"
        manifest["notes"] = candidate_note

    if manifest_out is not None:
        manifest_out.parent.mkdir(parents=True, exist_ok=True)
        manifest_out.write_text(
            json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )
        print(f"[convert_ct2] Wrote manifest: {manifest_out}")

    # Also write per-model manifest inside output_dir for reproducibility
    (output_dir / "manifest.model.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    return manifest


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Convert HuggingFace NMT/LLM model to CTranslate2 INT8 and emit manifest.json."
    )
    parser.add_argument(
        "--preset",
        choices=sorted(PRESETS.keys()),
        help="Built-in Bilingual-IME model preset.",
    )
    parser.add_argument("--hf-model", help="Override HuggingFace repo id or local model path.")
    parser.add_argument("--model-id", help="Override output directory name and manifest model_id.")
    parser.add_argument("--license", dest="license_name", help="SPDX license identifier.")
    parser.add_argument("--model-family", default="seq2seq", help="Model family tag.")
    parser.add_argument("--source-lang", help="Source language code (e.g. zho_Hans or zh).")
    parser.add_argument(
        "--target-langs-json",
        help='JSON object mapping EN/JA/KO/FR to model codes, e.g. \'{"EN":"eng_Latn",...}\'.',
    )
    parser.add_argument(
        "--models-root",
        type=Path,
        default=Path(__file__).resolve().parents[2] / "assets" / "models",
        help="Root directory where converted model folders are stored.",
    )
    parser.add_argument(
        "--quantization",
        default="int8",
        choices=["int8", "int8_float16", "int16", "float16", "float32"],
        help="CTranslate2 weight quantization type (default: int8).",
    )
    parser.add_argument("--beam-size", type=int, default=1)
    parser.add_argument("--intra-threads", type=int, default=4)
    parser.add_argument("--max-decoding-length", type=int, default=64)
    parser.add_argument(
        "--write-manifest",
        type=Path,
        default=None,
        help="Optional path to write manifest.json (e.g. assets/models/manifest.json).",
    )
    parser.add_argument(
        "--candidate-note",
        default=None,
        help="Optional status note when writing a candidate manifest.",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    project_root = Path(__file__).resolve().parents[2]
    ensure_d_drive_caches(project_root)

    if args.preset:
        preset = PRESETS[args.preset]
        hf_model = args.hf_model or preset.hf_model
        model_id = args.model_id or preset.model_id
        license_name = args.license_name or preset.license
        model_family = preset.model_family
        source_lang = args.source_lang or preset.source_lang_code
        target_langs = (
            json.loads(args.target_langs_json)
            if args.target_langs_json
            else dict(preset.target_lang_codes)
        )
    else:
        if not (args.hf_model and args.model_id and args.license_name and args.source_lang and args.target_langs_json):
            print(
                "Error: either --preset or all of --hf-model, --model-id, --license, --source-lang, --target-langs-json are required.",
                file=sys.stderr,
            )
            return 2
        hf_model = args.hf_model
        model_id = args.model_id
        license_name = args.license_name
        model_family = args.model_family
        source_lang = args.source_lang
        target_langs = json.loads(args.target_langs_json)

    manifest = convert_model(
        hf_model=hf_model,
        model_id=model_id,
        license_name=license_name,
        model_family=model_family,
        source_lang_code=source_lang,
        target_lang_codes=target_langs,
        models_root=args.models_root,
        quantization=args.quantization,
        beam_size=args.beam_size,
        intra_threads=args.intra_threads,
        max_decoding_length=args.max_decoding_length,
        manifest_out=args.write_manifest,
        candidate_note=args.candidate_note,
    )
    print(json.dumps(manifest, indent=2, ensure_ascii=False))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
