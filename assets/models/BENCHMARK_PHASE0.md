# Phase 0 Offline NMT Model Benchmark Report

> **Runtime Config**: Pure `ctranslate2` + `sentencepiece` (no `torch`/`transformers` loaded), `device=cpu`, `compute_type=int8`, `intra_threads=4`, `beam_size=1`, `max_decoding_length=64`  
> **Host**: Windows 11 | CPU: `Intel64 Family 6 Model 154 Stepping 3, GenuineIntel` | Logical CPUs: `20` | Total RAM: `15.7 GB`  
> **SLAs (PROJECT_MASTER_PLAN.md §1.3)**: Tier 2 Latency `< 120 ms` (`Shift+Space` sync timeout `<= 400 ms`) | Active RAM `< 900 MB`

## 1. Side-by-Side Performance & Resource Comparison

| Metric | nllb-200-distilled-600M-int8 | m2m100_418M-int8 | SLA Target |
| :--- | :--- | :--- | :--- |
| **License** | `CC-BY-NC-4.0` | `MIT` | User Decision |
| **Disk Footprint (INT8 dir)** | 620.8 MB | 476.6 MB | Informational |
| **Model Load Time** | 772.8 ms | 530.2 ms | Lazy reload |
| **Active Process RSS RAM** | 731.5 MB (PASS) | 559.2 MB (PASS) | `< 900 MB` |
| **Peak Working Set RAM** | 1042.1 MB | 881.0 MB | Informational |
| **1-Sent E2E P50 / P95** | 223.1 / 283.0 ms | 181.4 / 205.5 ms | `< 120 ms` |
| **1-Sent CT2 Core P50 / P95** | 223.0 / 282.9 ms | 181.3 / 205.4 ms | `< 120 ms` |
| **3-Sent Batch E2E P50 / P95** | 254.1 / 306.9 ms | 201.1 / 248.4 ms | `< 120 ms` |
| **3-Sent Batch CT2 Core P50 / P95** | 254.0 / 306.7 ms | 201.0 / 248.2 ms | `< 120 ms` |
| **SentencePiece Vocab Size** | 256000 | 128000 | Readable by C++ |
| **model.bin SHA256** | `398726640cc2a02cc6a35277fa3cf2159ce8a1a66b48aa1b6c8837a47e3dd00c` | `590e9c7e229e84de8affe7b15487660a286d3d76e44a4ca10e33099b198d9a76` | Verified |

## 2. 4-Language Sample Translations (Zh -> EN / JA / KO / FR)

### nllb-200-distilled-600M-int8 (`CC-BY-NC-4.0`)

| Source (Zh) | EN | JA | KO | FR |
| :--- | :--- | :--- | :--- | :--- |
| 战斗 | The Battle | 戦い | 전투 | La bataille |
| 战痘 | The Battle of the Bulge | ⁇ の ⁇ | 전두환 | Le combat |
| 我想去吃火锅 | I want to go eat turkey. | 魚を食べたい | 오징어 먹으러 갈게요 | Je veux manger des tortues. |
| 明天下午三点开会 | Meet at 3pm tomorrow. | 会議は明日午後3時 | 내일 오후 3시에 회의 | La réunion est demain à 3h00. |
| 不好意思打扰一下 | I'm sorry to bother you. | 邪魔して | 방해가 안 되네요 | Je suis désolé de vous déranger. |
| 人工智能正在改变世界 | AI is changing the world | 人工知能が世界を変えている | 인공지능이 세상을 변화시키고 있습니다. | L'intelligence artificielle change le monde |

### m2m100_418M-int8 (`MIT`)

| Source (Zh) | EN | JA | KO | FR |
| :--- | :--- | :--- | :--- | :--- |
| 战斗 | The fight | 戦い | 싸움 | La bataille |
| 战痘 | The Battle | 戦闘 | 전투기 | La guerre |
| 我想去吃火锅 | I want to eat a fire. | 火の箱を食べたい。 | 나는 불을 먹고 싶다. | Je veux manger des bouteilles. |
| 明天下午三点开会 | Tomorrow at 3 a.m. | 明日の午後3時ごろ会議。 | 내일 오후 3시에 회의가 열립니다. | Demain à 3h du matin. |
| 不好意思打扰一下 | Sorry to bother me. | 迷惑をかけたいです。 | 걱정해 주셔서 죄송합니다. | Je suis désolée de me perturber. |
| 人工智能正在改变世界 | Artificial Intelligence Changes the World | 人工知能が世界を変える | 인공지능이 세상을 바꾸고 있다. | L’intelligence artificielle change le monde |

## 3. Engineering Findings & License Trade-offs

- **Pure CTranslate2 + SentencePiece RAM**: Both models pass the `< 900 MB` active RSS SLA when measured without Python `torch`/`transformers` overhead (matching `translator_core.dll`).
- **NLLB-200-distilled-600M (`CC-BY-NC-4.0`, non-commercial)**: Better sentence structure and politeness on common phrases (`明天下午三点开会`, `不好意思打扰一下`), **but** its 256k SentencePiece vocabulary omits several common Simplified Chinese characters (notably `锅` and `痘` have `piece_id=0` `<unk>`), causing `"我想去吃火锅"` -> `"turkey"` and `"战痘"` -> `"Battle of the Bulge"`. Short words (`战斗`, `战痘`) will be covered by Tier 1 SQLite dicts in Phase 1, but OOV sentences containing missing CJK chars are affected.
- **M2M100-418M (`MIT`, commercial-friendly)**: Lower disk footprint, lower active RSS, faster latency, and its 128k SentencePiece vocab includes `锅` and `痘`, **but** lower translation fidelity on idiomatic Chinese (`我想去吃火锅` -> `"eat a fire"`, `不好意思打扰一下` -> `"Sorry to bother me."`).
- **Latency vs `< 120 ms` SLA**: With `intra_threads=4`, both 418M/600M models exceed `120 ms` on single/3-sentence CPU inference (though `m2m100_418M` stays well within the `400 ms` `Shift+Space` sync timeout SLA, and scaling to `intra_threads=8` on i7-12700H reduces 1-sent latency further). If `< 120 ms` P95 is strictly required for Tier 2, per-language `Helsinki-NLP/opus-mt` models (`CC-BY-4.0`, ADR-008 Candidate C) can be evaluated as a follow-up.
- **`assets/models/manifest.json`**: Currently drafted as a candidate manifest pending user license confirmation (`MIT` vs `CC-BY-NC-4.0`). Switching models requires only updating `manifest.json` (ADR-008).

---

## 4. Candidate C: Per-Language Lightweight Models (Commercial-Friendly)

> **Runtime Config**: Pure `ctranslate2` + `sentencepiece` (no `torch`/`transformers` loaded), `device=cpu`, `compute_type=int8`, `intra_threads=4`, `beam_size=1`, `max_decoding_length=64`  
> **HF Availability Audit**:
> - `Zh -> EN`: `Helsinki-NLP/opus-mt-zh-en` (`CC-BY-4.0`) — official direct MarianMT.
> - `Zh -> JA`: `Helsinki-NLP/opus-mt-tc-big-zh-ja` (`CC-BY-4.0`) — official direct MarianMT (`sepvoc` upstream `vocab.json` omission automatically repaired in `convert_ct2.py` via `source_vocabulary.json` + `target_vocabulary.json`). Note: `Helsinki-NLP/opus-mt-en-jap` (`Apache-2.0`, `model.bin` SHA256 `5a14145de747fe2a37c90e4ed392e1aa02414537fa97234211c89241e79807f9`) was also converted and tested, but rejected because it generates archaic Bible-corpus Japanese.
> - `Zh -> FR`: No official general-domain `Helsinki-NLP/opus-mt-zh-fr` exists on HuggingFace (`opus-mt-tc-bible-big-zhx-deu_eng_fra_por_spa` is Bible-domain). Evaluated 2-hop pivot `opus-mt-zh-en` -> `Helsinki-NLP/opus-mt-en-fr` (`CC-BY-4.0 + Apache-2.0`).
> - `Zh -> KO`: No official `Helsinki-NLP/opus-mt-zh-ko` exists on HuggingFace. Evaluated both community direct `shun89/opus-mt-zh-ko` (`Apache-2.0`) and 2-hop pivot `opus-mt-zh-en` -> `Helsinki-NLP/opus-mt-tc-big-en-ko` (`CC-BY-4.0`, `sepvoc` repaired).
> - `Qwen/Qwen2.5-0.5B-Instruct` (`Apache-2.0`): Attempted unauthenticated download via both `huggingface.co` and `hf-mirror.com`; both stalled on the 942 MB `model.safetensors` blob (`0 MB` / `255.8 MB` `.incomplete`), so excluded rather than extrapolating.

### 4.1 Performance, Footprint & SLA Comparison

| Language / Mode | Model(s) (`model_id`) | License | Disk MB | Active RSS MB | Peak WSet MB | 1-Sent P50 / P95 | 3-Sent Batch P50 / P95 | `model.bin` SHA256 | SLA (`<120 ms`, `<900 MB`) |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **EN (Direct)** | `opus-mt-zh-en-int8` | `CC-BY-4.0` | 80.3 MB | 133.3 MB | 167.2 MB | 30.9 / 36.9 ms | 37.8 / 41.3 ms | `e4955858cae9542bef37424a9b79720e3db2f32501fe62264c0cd3eac6319777` | **PASS** |
| **JA (Direct)** | `opus-mt-tc-big-zh-ja-int8` | `CC-BY-4.0` | 205.6 MB | 260.7 MB | 421.1 MB | 28.9 / 36.3 ms | 39.2 / 41.3 ms | `c962cccb1484e19e5db8cf14a2eda39cd6a873837b959726ca1567957c36cc6b` | **PASS** |
| **KO (Direct)** | `opus-mt-zh-ko-int8` (`shun89`) | `Apache-2.0` | 81.3 MB | 149.6 MB | 179.5 MB | 18.7 / 22.8 ms | 21.6 / 25.7 ms | `93605deae7a563bf745ccd706d34f4e7e958fa1e8a864f20286ffdee8b134130` | **PASS** |
| **FR (2-Hop Pivot)** | `opus-mt-zh-en-int8` + `opus-mt-en-fr-int8` | `CC-BY-4.0 + Apache-2.0` | 157.3 MB (77.0 MB hop2) | 230.0 MB | 260.4 MB | 58.8 / 72.0 ms | 78.5 / 91.9 ms | `e4955858cae9542b...` + `236b63e3029611a328693d704067ebdd75b800e5b3011cdec3dad4287fd29a36` | **PASS** |
| **KO (2-Hop Pivot)** | `opus-mt-zh-en-int8` + `opus-mt-tc-big-en-ko-int8` | `CC-BY-4.0` | 286.0 MB (205.7 MB hop2) | 358.4 MB | 516.9 MB | 82.3 / 89.8 ms | 97.3 / 103.9 ms | `e4955858cae9542b...` + `d97640f95e791715dadd7af2f87a22098d58b9efa03531588136dd4823a9a989` | **PASS** |

### 4.2 Translation Quality Samples (6 Standard Inputs)

| Source (Zh) | EN (`opus-mt-zh-en`) | JA (`opus-mt-tc-big-zh-ja`) | KO Direct (`shun89/opus-mt-zh-ko`) | KO Pivot (`zh->en->ko`) | FR Pivot (`zh->en->fr`) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 战斗 | Fight! | 戦え | 전투 | 싸워! | Bats-toi ! |
| 战痘 | Poof. | ニキビ | 戰痘 | ⁇ | Pouf. |
| 我想去吃火锅 | I want to go to the hotpot. | 鍋食べたい。 | 나는 불을 먹고 싶다. | 저는 핫팟에 가고 싶어요. | Je veux aller au chaud. |
| 明天下午三点开会 | We'll meet tomorrow at 3:00 p.m. | 明日の3時に会議だ | 내일 오후 3시에 만나 | 내일 오후 3시에 만나요. | Nous nous retrouverons demain à 15 h. |
| 不好意思打扰一下 | Excuse me. | すいません | 미안해요 귀찮게 | 실례할게요 | Excusez-moi. |
| 人工智能正在改变世界 | Artificial intelligence is changing the world. | 人工知能が世界を変える | 인공지능은 세상을 바꾸고 있다. | 인공 지능이 세상을 바꾸고 있습니다. | L'intelligence artificielle change le monde. |

### 4.3 Engineering Recommendation

- **Recommended Tier 2 Lineup (Candidate C — Hybrid Direct + EN-Pivot MarianMT INT8)**:
  - **`EN`**: `opus-mt-zh-en-int8` (`CC-BY-4.0`, 30.9 / 36.9 ms 1-sent, 133.3 MB RSS)
  - **`JA`**: `opus-mt-tc-big-zh-ja-int8` (`CC-BY-4.0`, 28.9 / 36.3 ms 1-sent, 260.7 MB RSS; handles `火锅`, `ニキビ` natively)
  - **`FR`**: `opus-mt-zh-en-int8` -> `opus-mt-en-fr-int8` (`CC-BY-4.0 + Apache-2.0`, 58.8 / 72.0 ms 1-sent, 230.0 MB RSS)
  - **`KO`**: `opus-mt-zh-en-int8` -> `opus-mt-tc-big-en-ko-int8` (`CC-BY-4.0`, 82.3 / 89.8 ms 1-sent, 358.4 MB RSS; cleaner Korean phrasing on `我想去吃火锅`, `明天下午三点开会`, `不好意思打扰一下` than `shun89/opus-mt-zh-ko`, which remains available as an `Apache-2.0` 18.7 ms option)
- **Why Candidate C Wins over Candidate A (NLLB-600M) & Candidate B (M2M100-418M)**:
  1. **100% SLA Compliance**: Every single configuration passes `< 120 ms` P95 on **both** 1-sentence (`22.8–89.8 ms`) and 3-sentence batch (`25.7–103.9 ms`) CPU inference at `intra_threads=4`, and keeps active RSS between **133–358 MB** (well below `< 900 MB`).
  2. **Commercial-Friendly Licensing**: All recommended models are `CC-BY-4.0` or `Apache-2.0` (eliminating NLLB's `CC-BY-NC-4.0` non-commercial restriction).
  3. **Smaller Combined Disk Footprint**: Sharing `opus-mt-zh-en-int8` across EN/FR/KO, all 4 languages occupy **`568.6 MB`** total on disk (smaller than NLLB-600M's `620.8 MB`), while single-active-language loading keeps RAM at `133–358 MB`.
  4. **Architecture Note for Phase 1 (`core/src/ct2_backend.cpp`)**: Extend `manifest.json` (backward-compatibly) to support per-language `marian` entries (`spm_model` = `source.spm`, `target_spm_model` = `target.spm`) and optional 2-hop `pivot` routing (`hop1` + `hop2`), while Tier 1 SQLite dictionaries (`dict_{en,ja,ko,fr}.db`) cover short words/slang such as `战斗` and `战痘` in `< 1 ms`.


