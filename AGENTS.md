# AGENTS.md — Bilingual-IME 协作与防记忆缺失入口索引

本项目的**唯一真理源（Single Source of Truth, SSOT）**位于：[docs/PROJECT_MASTER_PLAN.md](docs/PROJECT_MASTER_PLAN.md)。

## 每次会话启动必读（强制顺序）

在创建、修改任何源码或配置文件之前，必须先读取并遵守以下内容：

1. [第 1 节：产品规格冻结表](docs/PROJECT_MASTER_PLAN.md#1-产品规格冻结表product-spec-freeze--slas) — 锁定横排无括号双行 UI、4 语种（EN/JA/KO/FR）单激活态与快捷键/延迟 SLA。
2. [第 2 节：冻结决策记录（ADR-001 ~ ADR-010）](docs/PROJECT_MASTER_PLAN.md#2-深度架构审计与冻结决策记录adr-001--adr-010) — 禁止推翻已冻结架构决策。
3. [第 9 节：分阶段里程碑追踪表](docs/PROJECT_MASTER_PLAN.md#9-分阶段里程碑追踪表master-execution-tracker-phase-0--phase-4) 与 [第 10 节：进度日志](docs/PROJECT_MASTER_PLAN.md#10-变更与进度日志模板session-progress-log) — 明确当前阶段与未完成项。

## 严禁回退的架构红线

- **禁止**改回竖排默认布局，或给候选词下方译文加上括号。
- **禁止**在 `WeaselTSF.dll` 中引入任何翻译依赖（`CTranslate2`、`SentencePiece`、`SQLite3`、`nlohmann/json` 等）或模型读取逻辑。
- **禁止**破坏 `WeaselServer.exe (/MT)` 与 `translator_core.dll (/MD)` 之间的纯 C-ABI (`extern "C"`) 边界。
- **禁止**在 `core/` 目录内引入 `windows.h` 或任何 Windows 专属 API。
- **禁止**在 Phase 1–4 引入阿拉伯语（AR 延后至 Phase 5+）。
- **禁止**将 GPU / CUDA 设为默认必选运行时依赖（默认纯 CPU INT8）。

## 每次会话收尾必做

1. 仅在完整跑通对应阶段 Exit Gate 验证命令后，才勾选 `docs/PROJECT_MASTER_PLAN.md` 第 9 节任务框。
2. 在第 10 节进度日志追加一条真实记录（日期、阶段、完成项、实测数据/偏差、下一步阻塞）。
