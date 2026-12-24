# Bilingual-IME 离线多语种伴随翻译输入法 · 架构总纲与项目追踪计划

> [!IMPORTANT]
> 本文档是 **Bilingual-IME** 项目的**唯一真理源（Single Source of Truth, SSOT）**。所有架构决策、接口契约、依赖矩阵与阶段验收标准均在此冻结，并由仓库根目录 [AGENTS.md](../AGENTS.md) 强制索引。

---

## 0. AI / 协作者交接纪律（防记忆缺失协议 / Anti-Amnesia Protocol）

为防止跨会话、跨模型或多人协作时出现记忆丢失、技术栈漂移或破坏既定边界，**任何会话在修改代码前必须严格执行以下交接流程**：

1. **会话启动必读清单（按顺序）**：
   - 第一步：通读 [第 1 节：产品规格冻结表](#1-产品规格冻结表product-spec-freeze--slas)，确认交互与 SLA 红线。
   - 第二步：核对 [第 2 节：冻结决策记录（ADR-001 ~ ADR-010）](#2-深度架构审计与冻结决策记录adr-001--adr-010)，禁止推翻已冻结决策，除非用户明确批准新增修订 ADR。
   - 第三步：查看 [第 9 节：分阶段里程碑追踪表](#9-分阶段里程碑追踪表master-execution-tracker-phase-0--phase-4) 与 [第 10 节：进度日志](#10-变更与进度日志模板session-progress-log)，定位当前唯一正在推进的 Phase 与未勾选项。
2. **会话收尾必做清单**：
   - 更新第 9 节对应任务的勾选状态（仅在通过对应 Exit Gate 验证命令后勾选）。
   - 在第 10 节追加一行 `日期 | 阶段 | 完成项 | 实测数据/偏差 | 下一步阻塞/待办`。
3. **严禁回退的架构红线（Forbidden Regressions）**：
   - **禁止**将默认候选框改回竖排布局，或给下方译文重新加上括号。
   - **禁止**在 `WeaselTSF.dll` 中引入任何翻译依赖（`CTranslate2`、`SentencePiece`、`SQLite3`、`nlohmann/json` 等）或模型文件读取逻辑。
   - **禁止**破坏 `WeaselServer.exe (/MT)` 与 `translator_core.dll (/MD)` 之间的纯 C-ABI (`extern "C"`) 隔离边界。
   - **禁止**在 `core/` 目录内引入任何 `windows.h` 或平台专属 Win32/TSF API。
   - **禁止**在 Phase 1–4 引入阿拉伯语（AR / RTL 双向排版统一延后至 Phase 5+）。
   - **禁止**将 GPU / CUDA 设为默认必选运行时依赖（默认必须为纯 CPU INT8 离线推理）。

---

## 1. 产品规格冻结表（Product Spec Freeze & SLAs）

### 1.1 核心交互与视觉呈现

用户输入拼音（例如 `zhandou`）时，在任意 Windows 宿主软件（微信、浏览器、VSCode、Word、记事本等）光标处呈现**横排紧凑双行候选栏**：

```text
zhan dou                                                [EN]
1. 战斗      2. 战痘          3. 颤抖       4. 栈道     5. 占都
   fight        fight acne       tremble       plank...
```

- **排版原则**：横排布局、无括号；每列下方小号译文左对齐于该候选词的**第一个中文字符正下方**（跳过 `1. ` 序号宽度）；右上角显示当前激活语种徽标（`[EN]` / `[JA]` / `[KO]` / `[FR]`，关闭态隐藏）。
- **语种范围（Phase 1–4 冻结）**：
  - 支持 4 门目标语言 + 关闭态：`EN`（英语）、`JA`（日语）、`KO`（韩语）、`FR`（法语）、`OFF`（暂停翻译）。
  - **单激活态原则**：同一时刻仅激活 1 种目标语言，仅驻留该语言对应的词表句柄；切换语种时热切换查表目标并原地刷新当前候选栏。
  - **显式延后项**：阿拉伯语（`AR`）涉及 RTL 双向排版与连写隔离，明确延后至 Phase 5+。

### 1.2 快捷键契约（仅在 `composing == true` 组词态生效，可配置）

| 快捷键 | 触发作用域 | 精确行为 |
| :--- | :--- | :--- |
| `Space` | 组词态 | 走 `librime` 原生路径，仅上屏当前高亮候选词的**中文**（如 `战斗`） |
| `Shift + Space` | 组词态 | 由 `WeaselTSF` 抢先吞掉（屏蔽 Windows 默认全角/半角切换），上屏当前高亮候选词对应的**目标语种译文**（如 `fight`）并结束本次组词 |
| `Shift + 1` ~ `Shift + 5` | 组词态 | 直接上屏当前页第 `N` 个候选词对应的**目标语种译文** |
| `Ctrl + Shift + L` | 任意时刻（IME 激活时） | 循环切换激活语种：`EN -> JA -> KO -> FR -> OFF -> EN`；若正处于组词态，立即重新查表/翻译并重绘候选栏 |

### 1.3 性能、资源与隐私 SLA

| 指标类别 | 硬性 SLA 阈值 | 说明与兜底策略 |
| :--- | :--- | :--- |
| **Tier 1 批量词表查询**（整页 5 候选） | `< 1 ms`（P99 `< 2 ms`） | 主线程同步完成，首帧立刻绘制中文 + 词表译文，打字零卡顿 |
| **Tier 2 NMT 批推理**（CPU INT8，1–3 个 OOV 短语/长句） | `< 120 ms`（目标 `40–90 ms`） | 经过 `150 ms` 防抖后在后台单线程异步执行，不阻塞按键 |
| **`Shift + Space` 同步快通路超时** | `<= 400 ms` | 若用户不等防抖结束就按 `Shift+Space`，跳过防抖同步直译；超时或异常则**降级上屏中文**，绝不吞字/丢字 |
| **空闲内存占用**（10 分钟未触发 Tier 2 后） | `< 80 MB` | 自动卸载 NMT 模型释放内存，保留 `< 20 MB` 词表常驻 |
| **活跃内存占用**（1 词表 + NMT 常驻） | `< 900 MB` | 0 MB 独立显存占用（纯 CPU INT8） |
| **隐私安全保护** | 密码框 100% 静默 | 检测 TSF `InputScope`（`IS_PASSWORD` / `IS_NUMERIC_PIN` / `IS_ALPHANUMERIC_PIN`）及进程黑名单，命中时跳过 Tier 1 & Tier 2 并清空 `sub_texts` |

---

## 2. 深度架构审计与冻结决策记录（ADR-001 ~ ADR-010）

在正式开工前对初版架构进行了系统级审计，提前排除了 10 个高危工程陷阱并形成冻结决策：

| ADR 编号 | 冻结决策 | 解决的审计陷阱与核心依据 | 明确否决的替代方案 |
| :--- | :--- | :--- | :--- |
| **ADR-001** | 基于 `rime/weasel`（`librime` + Windows TSF）构建原生系统输入法 | 实现 `zhandou -> 战斗 / fight` 原生内嵌候选与 `Space` / `Shift+Space` 无缝分流，无需额外弹窗和剪贴板污染 | 悬浮输入伴侣（Tauri/Electron 浮窗 + 模拟 `Ctrl+V`） |
| **ADR-002** | **利用 Weasel 进程局域性**：`WeaselUI` 运行在 `WeaselServer.exe` 内（与 `librime` 同进程），而非 `WeaselTSF.dll` 内 | 异步 Tier 2 译文返回时，Worker 线程直接 `PostMessage(ui_hwnd, WM_WEASEL_TRANSLATION_READY, seq_id, 0)` 通知 UI 线程重绘，**无需为显示译文新增额外的 Named Pipe 往返通信** | 在 `WeaselTSF.dll` 内渲染候选栏，或把异步译文通过 Pipe 反向推送给宿主进程 |
| **ADR-002a** | **ADR-002 实机修订（`WeaselTSF` 候选框 `bime.*` 展示同步）**：上游 `WeaselServer` 隐藏 `m_ui` 并由 `WeaselTSF.dll`（`CCandidateList::_ui`）实际绘制候选框；翻译计算仍 100% 留驻 `WeaselServer`，仅经 `WeaselIPC` `ResponseParser`（`bime.*`）同步预解析展示文本 | 保持 `WeaselTSF.dll`（x86/x64 `/MT`）**零翻译依赖**（零 `translator_core`/`CTranslate2`/`SQLite3`/`SentencePiece`/`nlohmann/json`）与 Boost `serialize(Context)` 兼容性；异步 Tier 2 完成时由 `WeaselServer` 向注册的 `WeaselPanel` `HWND`（`WEASEL_IPC_SET_BIME_HWND`）投递 `WM_WEASEL_TRANSLATION_READY` 并辅以 `120 ms` 仅活跃期兜底定时器，驱动 `Client::SyncBilingual()`（`WEASEL_IPC_SYNC_BIME`）原地刷新译文 | 在 `WeaselTSF.dll` 内直接加载 `translator_core.dll` 或修改 Boost `serialize(Context)` 契约 |
| **ADR-003** | **纯 C-ABI (`extern "C"`) 动态库边界**：`WeaselServer.exe` 与 `translator_core.dll` 通过纯 C 接口隔离 | 彻底解决 Windows C++ 最致命的 **CRT 冲突**（`WeaselServer` 沿用上游 `/MT` 静态运行时，而 `CTranslate2`/`SentencePiece`/`vcpkg` 依赖 `/MD` 动态运行时）；同时保证 `WeaselTSF.dll`（x86+x64）保持纯粹 `/MT`、零翻译依赖；并且该 C-ABI 可直接跨平台复用于 macOS（Swift 原生调 C）、Linux、Android（JNI）及 Python `ctypes` 自动化测试 | 把 `CTranslate2` 静态链接进 `WeaselServer.exe`；或引入额外独立进程间 HTTP/gRPC 开销 |
| **ADR-004** | **双层离线引擎 + 单语种分表热切**：`Tier 1` 分语种词库（`dict_en/ja/ko/fr.db`）+ `Tier 2` 离线 NMT 兜底 | 既满足日常高频词 `<1ms` 整页 5 候选瞬时出译，又满足长句/新词的整句准确翻译；单激活态加载使闲置语种零内存消耗 | 每次按键对 5 个候选词全量跑 NMT；或把多语种全堆在一张大表里常驻 |
| **ADR-005** | Tier 1 词库存储格式选用 **SQLite3 只读 `WITHOUT ROWID` 聚簇 B-Tree** | 主键 `word_zh` 批量查 5 个词耗时 `< 0.05 ms`；单文件可随时用通用工具审阅/校验、天然支持事务与元数据表、零自定义二进制解析器 Bug、全平台通用 | 手写自定义二进制 Trie/mmap 文件格式 |
| **ADR-006** | **确定性离线词条清洗管线 (`tools/dict_builder/`)** | 原始开源词典（如 CC-CEDICT）释义冗长（如 `to fight; to battle; combat; (fig.)...`），既撑爆横排宽度，也会导致 `Shift+Space` 上屏整段解释而非单词；离线 ETL 必须按可复现脚本提炼出唯一简洁的 `commit_text`（如 `fight`）并经黄金样例单测门禁 | 运行时正则临时截断原始词典字符串 |
| **ADR-007** | **CPU-First INT8 推理**（`CTranslate2` + oneDNN/OpenBLAS，AVX2） | 输入法 24/7 伴随游戏、浏览器与 IDE 运行；强制用 GPU 会造成显存抢占、显卡驱动重置/休眠唤醒崩溃、安装包暴涨 `+500 MB` CUDA 运行库，且无法兼容集显轻薄本；CPU INT8 在现代 x64 处理器上即可达到 `40–90 ms` 且零显存风险 | 默认强绑定 CUDA / DirectML GPU 推理 |
| **ADR-008** | **`INmtBackend` 可插拔抽象 + 模型合规声明** | 审计发现 `NLLB-200-distilled-600M`（~620 MB INT8，单模型覆盖 4 语种且 0ms 切换，质量最优）采用 **CC-BY-NC-4.0（仅非商用）**；若未来有商用计划，可选 **MIT 协议的 `M2M100-418M`**（~450 MB INT8）或 **CC-BY-4.0 的 `OPUS-MT` 单向模型**；通过 `assets/models/manifest.json` 驱动，切换模型无需改一行 C++ 代码 | 在 C++ 代码中硬编码某单一模型的路径与分词逻辑 |
| **ADR-009** | **`Shift+Space` 同步快通路 + 组词态强拦截** | 解决两大竞态：① `WeaselTSF` 在 `composing == true` 时抢先拦截 `Shift+Space` 防止误触系统全半角切换；② 用户手速快于 `150 ms` 防抖窗口直接拍下 `Shift+Space` 时，跳过防抖直接同步调用 `bime_translate_sync(timeout=400ms)`，超时优雅降级上屏中文 | 未译完直接上屏空串或直接静默丢弃按键 |
| **ADR-010** | **上游最小侵入接缝模式（Minimal-Invasion Seam Pattern）** | 将 `rime/weasel` 与 `rime/librime` 锁定在精确 Git Commit；所有新增逻辑沉淀到 `windows/bilingual_bridge/`，上游文件仅保留有台账记录的 5 处极薄 Hook 点，确保未来可无痛同步上游安全补丁与新版 `librime` | 直接在上游几十个源文件中散落修改业务逻辑 |

---

## 3. 系统分层架构、进程边界、线程模型与生命周期

### 3.1 进程与模块边界图

```mermaid
flowchart TD
    subgraph P1["Process 1: 宿主应用 (微信 / Chrome / VSCode / Word)"]
        APP["宿主输入框 (ITfContext)"]
        TSF["WeaselTSF.dll (x86 / x64, /MT, 零翻译依赖)"]
        KEY["KeyInterceptor (Shift+Space / Shift+1~5 / Ctrl+Shift+L)"]
        PRIV["PrivacyGuard (InputScope 密码框检测)"]
        APP <--> TSF
        TSF --> KEY
        TSF --> PRIV
    end

    PIPE["Windows Named Pipe (WeaselIPC)"]
    TSF <--> PIPE

    subgraph P2["Process 2: WeaselServer.exe (x64, /MT)"]
        SRV["RimeWithWeaselHandler (UI & IPC 主线程)"]
        RIME["librime (拼音切分与候选生成)"]
        BRIDGE["BilingualBridge (seq_id / 状态机 / 协调层)"]
        UI["WeaselUI (Direct2D + DirectWrite 横排双行绘制)"]
        TRAY["WeaselTray (托盘语种菜单 / 休眠控制)"]

        PIPE <--> SRV
        SRV <--> RIME
        SRV <--> BRIDGE
        BRIDGE -- "PostMessage (WM_WEASEL_TRANSLATION_READY)" --> UI
        SRV --> UI
        TRAY --> BRIDGE

        subgraph CAPI["纯 C-ABI 动态库边界 (extern C)"]
            DLL["translator_core.dll (x64, /MD, 跨平台源码 core/)"]
            LM["LanguageManager (单激活热切)"]
            DICT["DictStore (Tier 1: SQLite WITHOUT ROWID)"]
            LRU["TranslationLRU (内存热词缓存)"]
            NMT["NmtEngine (Tier 2: CTranslate2 INT8 + SentencePiece)"]
            DLL --> LM
            DLL --> DICT
            DLL --> LRU
            DLL --> NMT
        end

        BRIDGE <--> DLL
    end
```

### 3.2 关键异步打字与同步快通路时序图

```mermaid
sequenceDiagram
    participant U as 用户按键
    participant TSF as "WeaselTSF.dll"
    participant Main as "WeaselServer 主线程"
    participant Core as "translator_core.dll (Tier 1 & LRU)"
    participant Worker as "NMT Worker 线程 (Tier 2)"
    participant UI as "WeaselUI (HWND)"

    Note over U,UI: 场景 A：常规打字（Tier 1 瞬时渲染 + Tier 2 防抖异步补全）
    U->>TSF: 键入 zhandou (非密码框)
    TSF->>Main: Named Pipe ProcessKeyEvent
    Main->>Main: librime 生成候选 战斗 战痘 颤抖 栈道 占都
    Main->>Core: "bime_lookup_dict_batch(EN, 5词, seq_id=42)"
    Core-->>Main: 命中 4 词, 未命中 占都 (耗时小于 1ms)
    Main->>UI: 第 1 次绘制：中文与 4 个词表译文立刻显示
    Main->>Worker: "bime_translate_async(占都, seq_id=42, debounce=150ms)"
    Note over Worker: 单槽 Latest-Wins：若 150ms 内 seq_id=43 到达则 42 自动作废
    Worker->>Worker: CTranslate2 translate_batch (40~90ms)
    Worker-->>Main: "PostMessage(WM_WEASEL_TRANSLATION_READY, seq=42)"
    Main->>Main: 校验 current_seq_id == 42 并写入 LRU
    Main->>UI: 第 2 次局部重绘：补齐剩余空缺译文

    Note over U,UI: 场景 B：极速 Shift+Space 译文上屏（防抖未结束时的同步快通路）
    U->>TSF: 打完长句后立即按 Shift+Space
    TSF->>TSF: composing==true 吞掉按键（屏蔽系统全半角）
    TSF->>Main: "Named Pipe CommitTranslation(index=0)"
    alt sub_text 0 已命中（词典 / LRU / 异步已完成）
        Main-->>TSF: 0ms 返回译文并清空 Rime 组词
    else sub_text 0 尚在防抖或推理中
        Main->>Core: "bime_translate_sync(candidate, timeout=400ms)"
        Core-->>Main: 返回译文（超时则降级返回中文）
        Main-->>TSF: 返回上屏文本并清空 Rime 组词
    end
    TSF->>U: ITfEditSession 写入宿主输入框
```

### 3.3 三线程并发模型与内存生命周期

1. **Thread 1 — `WeaselServer` UI & IPC 主线程**：
   - 唯一拥有 `WeaselUI` HWND、Rime Session 状态与 UI 渲染上下文的线程。
   - **铁律**：绝不执行磁盘全表扫描、模型加载或 NMT 推理；单次按键处理 `< 2 ms`。
2. **Thread 2 — 防抖与生命周期计时线程（Timer Thread）**：
   - 负责 `150 ms` 防抖到期触发，将有效请求移交 Worker 线程。
   - 每 60 秒触发一次 `bime_notify_idle_tick()` 检查：若距上次 Tier 2 推理超过 `idle_unload_minutes`（默认 `10` 分钟），向 Worker 投递卸载指令释放 NMT 模型内存（回收约 `500–700 MB` RAM），仅保留 `< 20 MB` 词典连接。
3. **Thread 3 — 单槽 NMT 推理工作线程（Single `Latest-Wins` Worker）**：
   - 独占 `CTranslate2::Translator` 实例与 `SentencePieceProcessor`，彻底消除多线程推理锁竞争与内存倍增。
   - 输入队列严格为 **长度 1 的覆盖槽位**（`std::optional<PendingTask>` + `std::atomic<uint64_t> active_seq_id`）：连续快打时只保留最新一次 `seq_id`，旧请求在入队与返回前双重丢弃。
   - **单字 OOV 过滤规则**：当候选页中出现**单汉字**且未命中 Tier 1 词表时，**禁止送入 Tier 2 NMT 推理**（单字孤立神经翻译质量低且浪费算力）。
   - **懒加载唤醒（Lazy Reload）**：若 NMT 模型已因空闲卸载，下一次遇到长句/OOV 时由 Worker 线程自动在后台重载模型，期间 Tier 1 词表服务不受任何影响。

---

## 4. 完整技术栈、依赖清单与可复现构建矩阵（BOM & Toolchain）

### 4.1 开发与构建工具链（全部显式锁定）

| 类别 | 工具 / 组件 | 推荐锁定版本 / 策略 | 用途与可复现说明 |
| :--- | :--- | :--- | :--- |
| **C++ 编译器** | Visual Studio 2022 (`MSVC v143`) | C++17 (`/std:c++17`, `/utf-8`) | 编译 `core`、`WeaselTSF`（x86+x64）、`WeaselServer`（x64） |
| **Windows SDK** | Windows 10/11 SDK | `10.0.22621.0+` | TSF (`msctf.h`, `inputscope.h`)、Direct2D、DirectWrite、Per-Monitor DPI v2 |
| **构建系统** | `CMake` + `Ninja` | `CMake >= 3.25` + `CMakePresets.json` | 统一驱动跨平台 `core/` 编译与预设切换 |
| **C++ 包管理** | `vcpkg`（Manifest Mode） | 根目录 `vcpkg.json` + `vcpkg-configuration.json`（锁定 `builtin-baseline` Git SHA） | 避免本机环境漂移，任意机器一键还原一致的依赖版本 |
| **安装包工具** | `NSIS` | `3.x`（Unicode） | 复用小狼毫 COM TSF 注册逻辑，打包 DLL、词表与配置 |
| **离线资产工具链** | `Python 3.11+` + `uv` | `tools/pyproject.toml` + `tools/uv.lock` | 确定性清洗 4 语种词典、转换/量化模型、运行性能压测（**不进入最终安装包**） |
| **版本控制** | `Git` | Submodule / 精确 Commit Pin | 锁定上游 `rime/weasel` 与 `rime/librime` 源码基线 |

### 4.2 二进制产物与运行时依赖隔离表（严格按 Target 拆分）

| 二进制产物 | 架构与 CRT | 直接依赖清单 | 严格禁止项 |
| :--- | :--- | :--- | :--- |
| **`WeaselTSF.dll`** | `x86` + `x64`<br>静态 `/MT` | 仅 Windows SDK（TSF COM、Win32 基础 API）、上游 `WeaselIPC` 客户端 | 严禁链接 `translator_core`、`CTranslate2`、`SQLite3`、`Boost` 大组件 |
| **`WeaselServer.exe`** | `x64`<br>静态 `/MT`（对齐上游） | `rime/weasel`（锁定 commit）、`rime/librime`（锁定 commit）、`Boost`（上游版本）、Direct2D/DirectWrite、`yaml-cpp`（上游自带）、动态加载 `translator_core.dll` | 严禁直接静态链接 `/MD` 编译的推理库 |
| **`translator_core.dll`** | `x64`<br>动态 `/MD` | `CTranslate2`（CPU INT8，oneDNN/OpenBLAS）、`SentencePiece`、`SQLite3`（amalgamation，`SQLITE_THREADSAFE=2`）、`nlohmann/json`（header-only）、`spdlog`；单测目标另链接 `GoogleTest` | 严禁包含 `windows.h` 或任何 Windows 专属 GUI/IPC 依赖（仅导出宏使用 `__declspec(dllexport)`） |

### 4.3 离线工具链依赖（`tools/`，仅构建期使用）

- `ctranslate2`（Python 转换器 `ct2-transformers-converter`）
- `transformers`、`sentencepiece`、`torch`（仅 CPU 转换权重，不需 GPU）
- `sqlite3`（Python 标准库，生成只读 `WITHOUT ROWID` 数据库）
- `pytest`、`ruff`（校验词典清洗规则与黄金词条测试）

### 4.4 离线词典与模型资产来源及协议台账（带 SHA256 锁定）

| 资产类型 | 数据 / 模型来源 | 许可证 | 预计体积 | 校验与备注 |
| :--- | :--- | :--- | :--- | :--- |
| **EN 词表 (`dict_en.db`)** | `CC-CEDICT`（主词库） | CC-BY-SA-4.0 | ~6–10 MB | `tools/dict_builder/sources.lock.json` 记录下载 URL 与 SHA256 |
| **JA / KO / FR 词表 (`dict_{ja,ko,fr}.db`)** | `Kaikki.org`（Wiktionary 提取 JSONL）+ `Tatoeba` / `Wikidata` 词频排序 | CC-BY-SA-3.0 / GFDL | 每语种 ~4–12 MB | 经确定性 ETL 清洗去噪、保留单一主译词 `commit_text` |
| **Tier 2 候选 A（质量最优，非商用）** | `facebook/nllb-200-distilled-600M`（INT8） | **CC-BY-NC-4.0**（非商用） | ~620 MB | 单模型原生覆盖 `zho_Hans -> eng/jpn/kor/fra`，切语种 0ms |
| **Tier 2 候选 B（商用友好，单模型）** | `facebook/m2m100_418M`（INT8） | **MIT**（可商用） | ~450 MB | 单模型覆盖全部 4 语种，切语种 0ms |
| **Tier 2 候选 C（商用友好，分语种）** | `Helsinki-NLP/opus-mt` / Tatoeba-Challenge（INT8） | **CC-BY-4.0**（可商用） | 每语种 ~80–150 MB | 切语种时后台异步重载对应模型；需在 Phase 0 评估 `zh->ko` / `zh->ja` 质量 |

### 4.5 调试、测试与性能分析工具

- **注入与 IPC 调试**：`Sysinternals DebugView`（查看 `WeaselTSF.dll` 与 `WeaselServer.exe` 输出日志）、Visual Studio Attach to Process（附加至 `notepad.exe` / `WeaselServer.exe`）。
- **性能与延迟剖析**：`Windows Performance Recorder (WPR)` / `ETW`、`ctest`（C++ 单元测试）、`tools/bench/latency_bench.py`（通过 `ctypes` 直调 `translator_core.dll` 采集 P50/P95/P99 延迟与内存峰值）。

---

## 5. 核心接口契约（Contracts — 代码级精确定义）

> [!NOTE]
> 以下 4 份契约在 Phase 1 起作为冻结接口执行，任何字段增删须向后兼容并同步更新本文档版本号。

### 5.1 纯 C-ABI 跨平台头文件（`core/include/translator_c_api.h`）

```c
#ifndef BIME_TRANSLATOR_C_API_H
#define BIME_TRANSLATOR_C_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
  #if defined(BIME_CORE_EXPORTS)
    #define BIME_API __declspec(dllexport)
  #else
    #define BIME_API __declspec(dllimport)
  #endif
#else
  #define BIME_API __attribute__((visibility("default")))
#endif

typedef struct bime_handle bime_handle_t;

typedef enum bime_lang {
    BIME_LANG_OFF = 0,
    BIME_LANG_EN  = 1,
    BIME_LANG_JA  = 2,
    BIME_LANG_KO  = 3,
    BIME_LANG_FR  = 4
} bime_lang_t;

typedef enum bime_status {
    BIME_OK                 = 0,
    BIME_ERR_INVALID_ARG    = 1,
    BIME_ERR_NOT_FOUND      = 2,
    BIME_ERR_TIMEOUT        = 3,
    BIME_ERR_MODEL_UNLOADED = 4,
    BIME_ERR_INTERNAL       = 5
} bime_status_t;

typedef enum bime_source {
    BIME_SRC_NONE = 0,
    BIME_SRC_DICT = 1,
    BIME_SRC_LRU  = 2,
    BIME_SRC_NMT  = 3
} bime_source_t;

typedef struct bime_item {
    const char* text_utf8;  /* NULL 或 "" 表示未命中 */
    uint8_t     source;     /* bime_source_t */
} bime_item_t;

typedef struct bime_batch_result {
    uint64_t     seq_id;
    bime_lang_t  lang;
    size_t       count;
    bime_item_t* items;     /* 长度等于 count，与输入候选词一一对应 */
} bime_batch_result_t;

typedef struct bime_init_config {
    const char* assets_root_utf8;      /* 包含 dicts/ 与 models/ 的根目录 */
    const char* model_manifest_utf8;   /* 如 "models/manifest.json" */
    bime_lang_t initial_lang;
    uint32_t    debounce_ms;           /* 默认 150 */
    uint32_t    idle_unload_minutes;   /* 默认 10 */
    uint32_t    lru_capacity;          /* 默认 4096 */
} bime_init_config_t;

/* 异步回调：所有权移交给回调接收方，使用完毕必须调用 bime_free_result */
typedef void (*bime_async_cb_t)(bime_batch_result_t* result, void* user_data);

/* 生命周期管理 */
BIME_API bime_status_t bime_create(
    const bime_init_config_t* cfg,
    bime_async_cb_t           async_cb,
    void*                     user_data,
    bime_handle_t**           out_handle);

BIME_API void bime_destroy(bime_handle_t* handle);

/* 语种热切换（自动递增内部 seq_id 并作废旧异步任务） */
BIME_API bime_status_t bime_switch_language(bime_handle_t* handle, bime_lang_t lang);
BIME_API bime_lang_t   bime_get_language(const bime_handle_t* handle);

/* Tier 1 + LRU 同步批量查表（<1ms，主线程直接调用） */
BIME_API bime_status_t bime_lookup_dict_batch(
    bime_handle_t*        handle,
    uint64_t              seq_id,
    const char* const*    candidates_utf8,
    size_t                count,
    bime_batch_result_t** out_result);

/* Tier 2 异步防抖批量翻译（仅投递未命中且长度 > 1 汉字的项，单槽覆盖） */
BIME_API bime_status_t bime_translate_async(
    bime_handle_t*     handle,
    uint64_t           seq_id,
    const char* const* candidates_utf8,
    size_t             count);

/* Shift+Space 同步快通路（跳过防抖，有界超时，例如 400ms） */
BIME_API bime_status_t bime_translate_sync(
    bime_handle_t*        handle,
    const char*           candidate_utf8,
    uint32_t              timeout_ms,
    bime_batch_result_t** out_result);

/* 生命周期心跳：检查空闲超时并自动卸载 NMT 模型 */
BIME_API void bime_notify_idle_tick(bime_handle_t* handle);

/* 统一释放所有由本 DLL 分配的返回结构（严禁调用方自行 free/delete） */
BIME_API void bime_free_result(bime_batch_result_t* result);

#ifdef __cplusplus
}
#endif

#endif /* BIME_TRANSLATOR_C_API_H */
```

### 5.2 分语种只读词典 SQLite Schema（`assets/dicts/dict_{en,ja,ko,fr}.db`）

```sql
PRAGMA page_size = 4096;
PRAGMA journal_mode = OFF;

CREATE TABLE meta (
    key   TEXT PRIMARY KEY,
    value TEXT NOT NULL
) WITHOUT ROWID;

-- 必含元信息键：schema_version, lang, source_name, source_sha256, built_at_utc, entry_count

CREATE TABLE entries (
    word_zh     TEXT PRIMARY KEY,          -- 规范化简体中文词条（UTF-8）
    commit_text TEXT NOT NULL,             -- 清洗后的单一简洁主译文（用于展示与 Shift+Space 上屏）
    alt_text    TEXT DEFAULT NULL,         -- 预留备选短译（Phase 5+ 可选循环）
    freq        INTEGER NOT NULL DEFAULT 0 -- 词频权重，用于冲突消歧
) WITHOUT ROWID;
```

> 运行时以 `SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX` 打开并配置 `PRAGMA mmap_size = 67108864;`（64 MB 内存映射上限），确保全页 5 词查询稳定在 `< 0.05 ms`。

### 5.3 模型清单 Schema（`assets/models/manifest.json`）

> 现已锁定为 `schema_version: 2`（Candidate C 分语种 + EN 中转 MarianMT INT8 混合阵容，兼容商用许可 `CC-BY-4.0` / `Apache-2.0`）；`core/src/ct2_backend.cpp` 同时向后兼容 `schema_version: 1` 单模型字段（`model_dir`、`spm_model`、`source_lang_code`、`target_lang_codes`）。

```json
{
  "schema_version": 2,
  "backend": "ctranslate2",
  "mode": "per_language",
  "quantization": "int8",
  "beam_size": 1,
  "intra_threads": 4,
  "max_decoding_length": 64,
  "models": {
    "zh-en": {
      "model_id": "opus-mt-zh-en-int8",
      "license": "CC-BY-4.0",
      "arch": "marian",
      "model_dir": "opus-mt-zh-en-int8",
      "source_spm": "opus-mt-zh-en-int8/source.spm",
      "target_spm": "opus-mt-zh-en-int8/target.spm",
      "sha256": "e4955858cae9542bef37424a9b79720e3db2f32501fe62264c0cd3eac6319777"
    },
    "zh-ja": {
      "model_id": "opus-mt-tc-big-zh-ja-int8",
      "license": "CC-BY-4.0",
      "arch": "marian",
      "model_dir": "opus-mt-tc-big-zh-ja-int8",
      "source_spm": "opus-mt-tc-big-zh-ja-int8/source.spm",
      "target_spm": "opus-mt-tc-big-zh-ja-int8/target.spm",
      "sha256": "c962cccb1484e19e5db8cf14a2eda39cd6a873837b959726ca1567957c36cc6b"
    },
    "en-fr": {
      "model_id": "opus-mt-en-fr-int8",
      "license": "Apache-2.0",
      "arch": "marian",
      "model_dir": "opus-mt-en-fr-int8",
      "source_spm": "opus-mt-en-fr-int8/source.spm",
      "target_spm": "opus-mt-en-fr-int8/target.spm",
      "sha256": "236b63e3029611a328693d704067ebdd75b800e5b3011cdec3dad4287fd29a36"
    },
    "en-ko": {
      "model_id": "opus-mt-tc-big-en-ko-int8",
      "license": "CC-BY-4.0",
      "arch": "marian",
      "model_dir": "opus-mt-tc-big-en-ko-int8",
      "source_spm": "opus-mt-tc-big-en-ko-int8/source.spm",
      "target_spm": "opus-mt-tc-big-en-ko-int8/target.spm",
      "sha256": "d97640f95e791715dadd7af2f87a22098d58b9efa03531588136dd4823a9a989"
    }
  },
  "routes": {
    "EN": ["zh-en"],
    "JA": ["zh-ja"],
    "KO": ["zh-en", "en-ko"],
    "FR": ["zh-en", "en-fr"]
  }
}
```

### 5.4 运行时用户配置 Schema（`assets/config/bilingual.yaml`）

```yaml
schema_version: 1
enabled: true
default_lang: "EN"
cycle_langs: ["EN", "JA", "KO", "FR", "OFF"]

performance:
  debounce_ms: 150
  sync_commit_timeout_ms: 400
  idle_unload_minutes: 10
  lru_capacity: 4096

ui:
  max_sub_width_px: 160
  long_sentence_chars: 6
  long_sentence_sub_width_px: 320
  sub_font_scale: 0.75
  sub_text_color: "0x6B7280"
  sub_text_highlight_color: "0x374151"

privacy:
  silence_in_password_fields: true
  excluded_processes:
    - "KeePassXC.exe"
    - "1Password.exe"
    - "Bitwarden.exe"

hotkeys:
  commit_translation: "Shift+Space"
  commit_nth_prefix: "Shift"     # Shift+1 .. Shift+5
  cycle_language: "Ctrl+Shift+L"
```

---

## 6. Windows `Weasel` 最小侵入改造清单与横排双行 UI 排版规范

### 6.1 上游接缝台账（Upstream Hook Ledger — 严控仅 5 处改造点）

| 序号 | 上游模块 | 侵入接缝位置 | 新增/委托逻辑（主体实现放 `windows/bilingual_bridge/`） |
| :--- | :--- | :--- | :--- |
| **H1** | `WeaselTSF` | `KeyEventSink` (`OnTestKeyDown` / `OnKeyDown`) & `InputScope` 检测 | ① 组词态下抢先拦截 `Shift+Space`、`Shift+1~5` 与 `Ctrl+Shift+L`，防止系统触发全半角切换；② 通过 `ITfContext` 查询 `GUID_PROP_INPUTSCOPE`，识别密码框并将 `is_password` 标志传给 Server |
| **H2** | `WeaselIPC` | 会话按键/动作通道 | 复用既有 `ProcessKeyEvent` / 扩展少量动作指令（`CommitTranslation(idx)`、`CycleTargetLang`、`SetPasswordMode(bool)`），**不传输 `sub_texts` 列表** |
| **H3** | `WeaselServer` | `RimeWithWeaselHandler` & 主窗口消息循环 | ① 候选更新时调用 `BilingualBridge::OnCandidatesUpdated()` 同步填表 + 投递异步任务；② 处理 `WM_WEASEL_TRANSLATION_READY` 更新 `Context.sub_texts` 并重绘；③ 响应 `CommitTranslation(idx)`（含 400ms 同步快通路） |
| **H4** | `WeaselUI` | `HorizontalLayout` & `DirectWrite` 绘制管线 | 引入 `BilingualLayoutHelper` 计算“主词 + 下方小字”双行联合列宽，绘制副行译文与右上角 `[EN]` 徽标 |
| **H5** | `WeaselTray` | 系统托盘右键菜单 | 增加“伴随翻译开关”、“默认语种选择（EN/JA/KO/FR）”、“立即释放模型内存”菜单项 |

### 6.2 横排双行 DirectWrite 几何排版模型

```text
┌────────────────────────────────────────────────────────────────────┐
│ zhan dou                                                    [EN]   │ ← Row 0: Preedit + 右对齐语种徽标
├──────────────┬────────────────┬──────────────┬────────────┬────────┤
│ 1. 战斗      │ 2. 战痘        │ 3. 颤抖      │ 4. 栈道    │ 5. 占都│ ← Row 1: 主候选 (y_main)
│    fight     │    fight acne  │    tremble   │    plank...│        │ ← Row 2: 译文 (y_sub, 无括号)
└──────────────┴────────────────┴──────────────┴────────────┴────────┘
     ▲
     └─ x_sub[i] = x_col[i] + width(label_prefix[i])  (精确左对齐于中文首字正下方)
```

1. **列几何计算公式（逻辑像素 DIP，由 Direct2D 自动适配 Per-Monitor DPI v2：100% / 125% / 150% / 200%）**：
   - `w_prefix[i] = measure_main(label[i])`（如 `"1. "` 的宽度）
   - `w_main[i] = w_prefix[i] + measure_main(candidate[i])`
   - `sub_limit[i] = (i == 0 && utf8_char_count(candidate[0]) >= long_sentence_chars) ? long_sentence_sub_width_px : max_sub_width_px`
   - `w_sub_clamped[i] = min(measure_sub(sub_text[i]), sub_limit[i])`（超出 `sub_limit[i]` 时使用 `IDWriteFactory::CreateEllipsisTrimmingSign` 自动末尾 `...` 截断）
   - `col_w[i] = max(w_main[i], w_prefix[i] + w_sub_clamped[i]) + col_gap`
   - `x_sub[i] = x_col[i] + w_prefix[i]`
   - `row_height = h_main + sub_line_gap + h_sub`（若整页均无译文或处于 `OFF`/密码框态，`row_height` 自动收缩回 `h_main`，与原版横排完全等高）
2. **字体层级与多文字回退链（DirectWrite `IDWriteFontFallback`）**：
   - 主字号：`15pt`（跟随 Rime 用户主题配置）；副行译文字号：`主字号 * 0.75`（约 `11pt`）。
   - 颜色层级：非高亮译文 `#6B7280`（低侵入度），当前高亮项译文 `#374151`（深色主题下相应提亮）。
   - 字体回退链：`Microsoft YaHei UI`（中文）→ `Segoe UI`（拉丁/法语重音符）→ `Yu Gothic UI`（日语假名/汉字）→ `Malgun Gothic`（韩语谚文），彻底杜绝日韩法文豆腐块乱码。

---

## 7. 可复现、可移植的 Monorepo 目录结构

```text
D:\bilingual-ime\
├── AGENTS.md                        # AI 会话入口索引（强制指向 docs/PROJECT_MASTER_PLAN.md）
├── CMakePresets.json                # windows-x64-release / core-unit-tests / 未来 macos-arm64 / android-arm64
├── vcpkg.json                       # C++ 依赖清单（CTranslate2 / SentencePiece / nlohmann-json / spdlog / gtest）
├── vcpkg-configuration.json         # 锁定 vcpkg builtin-baseline commit SHA
├── .gitignore                       # 忽略 build/、assets/models/*.bin、assets/dicts/*.db 等大文件
│
├── docs/
│   ├── PROJECT_MASTER_PLAN.md       # 本文档（项目唯一真理源 SSOT）
│   ├── PROGRESS_LOG.md              # 独立长周期实验与会话进度日志（与第 10 节同步）
│   └── BUILD_WINDOWS.md             # 零歧义 Windows 复现编译手册
│
├── core/                            # 【100% 跨平台纯 C++17 核心，零 WinAPI】
│   ├── CMakeLists.txt               # 构建 translator_core 共享库 + core_tests
│   ├── include/
│   │   └── translator_c_api.h       # 冻结的纯 C-ABI 对外头文件
│   ├── src/
│   │   ├── c_api.cpp                # C-ABI 适配、异常隔离与内存释放实现
│   │   ├── translator_core.hpp/.cpp # 协调 Tier1 + Tier2 + LRU + seq_id + 同步快通路
│   │   ├── language_manager.hpp/.cpp# 单激活语种状态机与分表句柄热插拔
│   │   ├── dict_store.hpp/.cpp      # SQLite3 WITHOUT ROWID 只读批量查询封装
│   │   ├── nmt_backend.hpp          # INmtBackend 抽象接口
│   │   ├── ct2_backend.hpp/.cpp     # CTranslate2 + SentencePiece INT8 实现
│   │   ├── lru_cache.hpp/.cpp       # 分语种线程安全 LRU 缓存
│   │   └── third_party/sqlite3/     # 锁定版本的 SQLite amalgamation (sqlite3.h / sqlite3.c)
│   └── tests/
│       ├── test_dict_store.cpp      # Tier 1 查词精度与 <1ms 性能单测
│       ├── test_lru_and_seq.cpp     # seq_id 乱序丢弃与并发竞争单测
│       ├── test_c_api_abi.cpp       # C-ABI 全链路与超时降级单测
│       └── test_nmt_backend.cpp     # NMT 批翻译与空闲卸载/懒加载单测
│
├── windows/                         # 【Windows 专属层】
│   ├── third_party/
│   │   └── weasel/                  # 锁定 commit 的 rime/weasel Git submodule
│   ├── bilingual_bridge/            # 所有新增 Windows 适配逻辑集中于此
│   │   ├── bilingual_bridge.hpp/.cpp# 加载 translator_core.dll、管理 WM 异步回调与同步快通路
│   │   ├── bilingual_layout.hpp/.cpp# 横排双行 DirectWrite 排版几何与绘制辅助
│   │   └── password_scope.hpp/.cpp  # TSF InputScope 密码框检测封装
│   ├── patches/                     # 针对上游 Weasel 5 处接缝的最小化 Git Patch 留档
│   └── installer/                   # NSIS 打包脚本（含 32/64 位 TSF DLL + 64 位 Server + translator_core.dll）
│
├── tools/                           # 【离线资产构建与压测工具链（Python + uv，不进安装包）】
│   ├── pyproject.toml
│   ├── uv.lock
│   ├── dict_builder/
│   │   ├── sources.lock.json        # 各语种原始词典 URL + SHA256
│   │   ├── build_dicts.py           # 确定性 ETL -> 生成 dict_{en,ja,ko,fr}.db
│   │   └── test_dict_quality.py     # 黄金词条清洗质量门禁测试
│   ├── model_converter/
│   │   └── convert_ct2.py           # 转换并 INT8 量化模型 + 自动写回 manifest.json SHA256
│   └── bench/
│       └── latency_bench.py         # 通过 ctypes 直调 translator_core.dll 输出 P50/P95/P99 与内存报告
│
├── assets/
│   ├── config/
│   │   └── bilingual.yaml           # 默认运行时配置
│   ├── rime/
│   │   └── weasel.custom.yaml       # 默认开启横排 horizontal: true 与基础配色
│   ├── dicts/                       # 构建产物 dict_{en,ja,ko,fr}.db（.gitignore，由脚本可复现生成）
│   └── models/
│       └── manifest.json            # 模型元信息与校验清单（权重文件 .gitignore）
│
└── tests/
    └── golden_cases.json            # 跨 Python / C++ / 手动真机验收共享的黄金用例集
```

---

## 8. 跨平台扩展映射蓝图（Phase 5+ Portability Matrix）

得益于 `core/` 纯 C-ABI + SQLite + `manifest.json` 的解耦设计，未来扩展至其他操作系统时，**翻译引擎、分表词库、模型清单与黄金测试集复用率接近 100%**：

| 目标平台 | 原生输入法外壳层 | `core/` 接入方式 | 推理加速与平台特化点 |
| :--- | :--- | :--- | :--- |
| **Windows（当前）** | `Weasel` (C++ / TSF / DirectWrite) | `translator_core.dll`（动态加载） | CPU INT8 (AVX2 / oneDNN) |
| **macOS** | `Squirrel`（鼠须管，Swift/ObjC + `InputMethodKit` + `librime`） | `libtranslator_core.dylib`（Swift Bridging Header 原生调用 C-ABI） | Apple Silicon CPU AMX / Accelerate 或 Metal |
| **Linux** | `fcitx5-rime`（C++） | `libtranslator_core.so`（动态链接） | CPU INT8 (AVX2 / oneDNN) |
| **Android** | `Trime`（同文输入法，Kotlin + `InputMethodService` + `librime` JNI） | 薄层 JNI 包装 `libtranslator_core.so` | ARM64 NEON INT8；移动端选用体积更小的端侧模型 |
| **iOS** | `UIInputViewController`（Keyboard Extension） | **受系统硬限制** | iOS 键盘扩展强制限制内存约 `40–60 MB`，仅可常驻轻量 Tier 1 词典，无法在键盘扩展进程内直接跑 400–600 MB 离线 NMT 模型 |

---

## 9. 分阶段里程碑追踪表（Master Execution Tracker: Phase 0 ~ Phase 4）

### Phase 0：仓库初始化、基线编译与模型压测选型 `[x] Completed (Non-elevated IPC verified; elevated UAC WeaselSetup /s deferred to user/Phase 2)`

- **Entry Gate**：用户确认本文档架构、模型许可倾向（NLLB vs M2M100/OPUS-MT）及仓库本地路径（已确定为 `D:\bilingual-ime`）。
- **核心任务清单**：
  - [x] 初始化 Monorepo 目录结构，补齐 `vcpkg.json`、`vcpkg-configuration.json`、`CMakePresets.json`、`.gitignore`。
  - [x] 添加并锁定 `rime/weasel`（含 `librime`）Git Commit，在本机成功编译原版 `WeaselTSF.dll`（x86/x64）与 `WeaselServer.exe`（x64）。
  - [x] 在本机安装原版编译产物并验证 `DebugView` 日志及附加进程断点调试可用。（已完成非提权隔离部署 `WeaselDeployer.exe /deploy` + `WeaselServer.exe` 实时 Named Pipe IPC 冒烟验证与 `LogLevel` / glog 诊断验证；需 UAC 提权的系统级 `WeaselSetup.exe /s` 注册延后至用户手动验收或 Phase 2）
  - [x] 使用 `tools/model_converter/` 转换候选 INT8 模型，在本机 CPU 上实测 1 句与 3 句 Batch 延迟、内存峰值及 4 语种（EN/JA/KO/FR）译文抽样质量，最终锁定 `manifest.json`。
- **Exit Gate（验收标准）**：
  - 原版小狼毫可在本地完整编译、安装、正常打字并卸载干净（非提权 `WeaselServer` + `WeaselDeployer` + IPC `zhandou -> 戰鬥` 与 `/q` 清理已实测通过；提权 TSF `/s` 注册待用户手动执行或 Phase 2 联调）。
  - 输出本机实测基线数据（P50/P95 延迟 `< 120 ms`、活跃内存 `< 900 MB`），记录至第 10 节日志。

### Phase 1：离线分表词库与跨平台翻译内核 (`core/` + `tools/`) `[x] Completed`

- **Entry Gate**：Phase 0 Exit Gate 全部通过，模型已锁定。
- **核心任务清单**：
  - [x] 编写 `tools/dict_builder/build_dicts.py` 与 `sources.lock.json`，确定性构建 `dict_en.db`、`dict_ja.db`、`dict_ko.db`、`dict_fr.db`（`WITHOUT ROWID`）。
  - [x] 编写 `tools/dict_builder/test_dict_quality.py` 与 `tests/golden_cases.json`，验证高频词 `commit_text` 简洁无冗余解释（如 `战斗 -> fight`）。
  - [x] 实现 `core/` 全部模块并编译产出 `translator_core.dll`（`/MD`），严格遵守 `core/include/translator_c_api.h` 契约。
  - [x] 实现 3 线程模型（`Latest-Wins` 单槽 Worker、`150 ms` 防抖、单字 OOV 过滤、`400 ms` 同步快通路、10 分钟空闲卸载 + 懒加载恢复）。
  - [x] 补齐 GoogleTest 单元测试与 `tools/bench/latency_bench.py`（通过 Python `ctypes` 验证纯 C-ABI 跨语言可用性）。
- **Exit Gate & 验证命令**：
  - `ctest --preset core-unit-tests --output-on-failure` 全绿。
  - `uv run pytest tools/dict_builder/test_dict_quality.py` 全绿。
  - `uv run python tools/bench/latency_bench.py` 实测确认：5 候选 Tier 1 `< 1 ms`，Tier 2 `< 120 ms`，切语种作废旧 `seq_id` 零乱序，模拟空闲 10 分钟后内存回落 `< 80 MB` 且再次查询可自动懒加载恢复。

### Phase 2：Windows TSF 拦截与双轨上屏数据通路（无 UI 盲打验证） `[x] Completed (6-case automated IPC verified; elevated UAC live-app typing deferred to user)`

- **Entry Gate**：Phase 1 Exit Gate 全绿，`translator_core.dll` 稳定可用。
- **核心任务清单**：
  - [x] 实现 `windows/bilingual_bridge/` 动态加载 `translator_core.dll` 并对接 `RimeWithWeaselHandler`（接缝 H3）。
  - [x] 实现 `WeaselTSF` 组词态拦截 `Shift+Space`、`Shift+1~5`、`Ctrl+Shift+L`（接缝 H1），确保不误触 Windows 全角/半角切换。
  - [x] 扩展 `WeaselIPC` 动作命令（接缝 H2），打通 `CommitTranslation(idx)` 与 `CycleTargetLang`。
  - [x] 实现 `InputScope` 密码框检测（`password_scope.cpp`），在密码框自动静默。
  - [x] 在 `WeaselServer` 消息循环接入 `WM_WEASEL_TRANSLATION_READY` 异步刷新通道。
- **Exit Gate & 黄金验证用例**：
  - 记事本 / Chrome / VSCode 盲打验证（已通过 `windows/tests/phase2_ipc_test.cpp` 自动化 Named Pipe IPC 6/6 用例实测；真实宿主 UAC 提权安装打字延后至用户验收）：
    1. 输入 `zhandou` + `Space` -> 上屏 `战斗`。
    2. 输入 `zhandou` + `Shift+Space` -> 上屏 `fight`（不触发全角切换）。
    3. 输入 `zhandou` + `Shift+3` -> 直接上屏第 3 候选译文 `tremble`。
    4. 输入未收录长句 `woxiangquchihuoguo` 后 `< 50 ms` 内立刻连按 `Shift+Space` -> 同步快通路在 `<= 400 ms` 内上屏英文整句，不丢字。
    5. 按 `Ctrl+Shift+L` 循环切至 `JA / KO / FR / OFF` -> `Shift+Space` 输出对应语言（`OFF` 态退化为正常中文行为）。
    6. 在浏览器 `<input type="password">` 框中打字 -> 日志确认 Tier 1 & Tier 2 均零触发。

### Phase 3：横排双行 DirectWrite UI 渲染 (`WeaselUI`) `[x] Completed (100/150/200% DPI Direct2D visual & geometry verified; live-app UAC typing deferred to user)`

- **Entry Gate**：Phase 2 全部盲打与同步快通路黄金用例通过。
- **核心任务清单**：
  - [x] 默认配置启用横排布局（`assets/rime/weasel.custom.yaml`）。
  - [x] 实现 `windows/bilingual_bridge/bilingual_layout.cpp` 并接入 `WeaselUI`（接缝 H4）：完成按列对齐（译文左对齐于中文首字正下方）、无括号渲染、超宽省略截断（`160px` / 长句 `320px`）、右上角 `[EN]` 徽标绘制。
  - [x] 配置 DirectWrite 多语种字体回退链（中 / 英 / 日 / 韩 / 法重音符）。
  - [x] 验证整页无译文或 `OFF` / 密码框态自动收缩回单行高度。
- **Exit Gate（视觉与兼容性验收）**：
  - 在 `100%`、`150%`、`200%` Windows DPI 缩放下，于微信、Chrome、VSCode、Word 中实测横排双行候选框清晰锐利、列对齐整齐、无裁切、无豆腐块乱码（已完成 100%/150%/200% DPI Direct2D/WIC 离屏实景渲染与几何全量验收；真实宿主提权打字延后至用户验收）。
  - 组词中途按 `Ctrl+Shift+L`，候选栏下方译文原地秒刷为新语种（EN -> JA -> KO -> FR）且无闪烁错位。

### Phase 4：安全打磨、托盘控制与 NSIS 打包交付 `[~] Build, E2E & NSIS Ready (Awaiting User UAC Install & 3–7 Day Soak)`

- **Entry Gate**：Phase 3 真机视觉与 4 语种交互验收通过。
- **核心任务清单**：
  - [x] 接入 `WeaselTray` 托盘控制菜单（接缝 H5）：伴随翻译总开关、语种快速切换、手动释放模型内存。
  - [x] 实现 `bilingual.yaml` 热加载与 `excluded_processes` 进程黑名单静默（如密码管理器）。
  - [x] 编写并验证 `windows/installer/` NSIS 打包脚本：正确安装并注册 32/64 位 `WeaselTSF.dll`、64 位 `WeaselServer.exe`、`translator_core.dll`、4 份 `dict_*.db` 与模型配置（已生成 `out/release-stage/` 133 文件 648.2 MB 零 CUDA 及 Unicode NSIS 3.10 安装包 `out/BilingualIME-0.1.0-setup.exe` 523.62 MB，并完成自动化发布包 E2E 验收）。
  - [ ] 执行 3~7 天日常主力自用稳定性回归（含系统休眠唤醒、全屏应用、管理员权限窗口、长时间空闲休眠与唤醒）。
- **Exit Gate（正式发布验收）**：
  - 在干净的 Windows x64 测试环境（或全新用户目录）中，单安装包完成安装、正常使用与干净卸载，无残留注册表/文件锁。
  - 连续高强度使用无崩溃、无内存泄漏、密码框与黑名单应用 100% 静默。

---

## 10. 变更与进度日志模板（Session Progress Log）

> 每次推进任务或做出参数调整后，在下方追加记录，确保项目演进全程可回溯。

| 日期 | 阶段 | 完成项 | 实测数据 / 偏差说明 | 下一步阻塞 / 待办 |
| :--- | :--- | :--- | :--- | :--- |
| 2026-12-17 | Architecture | 完成深度架构审计，冻结 ADR-001 ~ ADR-010、C-ABI/SQLite/配置契约与 Phase 0–4 追踪总纲 | 无偏差；明确延后阿拉伯语（AR）至 Phase 5+，明确 NLLB 非商用协议风险 | 待用户确认模型许可选型后启动 Phase 0 |
| 2026-12-17 | Workspace Setup | 在 D 盘创建项目根目录 `D:\bilingual-ime`，落盘 `docs/PROJECT_MASTER_PLAN.md` 与 `AGENTS.md` | 避开 C 盘空间与长路径问题；尚未开始拉取代码与编译 | 待用户确认模型许可选型及将 `D:\bilingual-ime` 设为工作区后进入 Phase 0 |
| 2026-12-17 | Phase 0 | 完成仓库脚手架、原版 Weasel (`/MT` x86+x64) 编译与非提权实时 IPC 冒烟测试、Candidate A/B/C CPU INT8 压测并锁定 `manifest.json` v2 | Candidate C（`CC-BY-4.0`/`Apache-2.0`，共享磁盘 `568.6 MB`）全部达标：EN `30.9 ms`/`133 MB`、JA `28.9 ms`/`261 MB`、FR `58.8 ms`/`230 MB`、KO `82.3 ms`/`358 MB`；Weasel `zhandou -> 戰鬥` IPC 冒烟通过并干净清理（提权 `WeaselSetup /s` 延后至用户/Phase 2） | 启动 Phase 1：构建 4 语种 SQLite 词库与 `translator_core.dll`（`/MD`） |
| 2026-12-17 | Phase 1 | 构建 4 语种 SQLite `WITHOUT ROWID` 词典、实现纯 C++17 `/MD` `translator_core.dll`（CTranslate2 v4.9.3 + oneDNN v3.12 INT8 + SQLite 3.55.0）并通过全部 Exit Gate 验收 | 词典（`dict_en.db` 91,552、`dict_ja.db` 29,166、`dict_ko.db` 14,163、`dict_fr.db` 50,899）`pytest` 16/16（0.28s）；`ctest` 4/4（3.04s）；`latency_bench.py` (`ctypes` C-ABI) `OVERALL SLA PASS: True`：Tier 1 5词 P50 `0.046 ms`/P99 `0.083 ms`，Tier 2 sync P50/P95 EN `37.1/44.2 ms`、JA `38.4/45.1 ms`、FR `67.7/81.8 ms`、KO `97.4/105.1 ms`，活跃 RSS `133.4 MB`、空闲卸载 `41.2 MB`（`< 80 MB`）、懒加载恢复/单字过滤/`seq_id` 压测全过 | 启动 Phase 2：`windows/bilingual_bridge/` 与 Weasel H1/H2/H3 接缝改造及 6 用例 IPC 自动化验证 |
| 2026-12-17 | Phase 2 | 完成 `windows/bilingual_bridge/{password_scope,bilingual_bridge}.*` 与 Weasel H1/H2/H3 最小侵入接缝（`windows/patches/phase2_h1_h2_h3.patch`），并通过 6 用例端到端 Named Pipe IPC 验收 | `phase2_h1_h2_h3.patch` 仅改 14 文件（`498+/17-`，管道不传 `sub_texts`）；`dumpbin` 确认 `weasel.dll`（x86 `/MT`）与 `weaselx64.dll`（x64 `/MT`）零翻译/CRT 依赖、`WeaselServer.exe`（x64 `/MT`）零静态导入 `translator_core.dll`；`phase2_ipc_test.exe` 6/6 全过（`我想去吃火锅` 同步快通路 `218.87 ms <= 400 ms`，密码模式计数 `(60,31,1)->(60,31,1)` 零触发，EN/JA/KO/FR/OFF 切换正常，进程与注册表干净清理） | 启动 Phase 3：DirectWrite 横排双行渲染 (`bilingual_layout.*` + H4) 与多 DPI 视觉验证 |
| 2026-12-17 | Phase 3 | 完成 `windows/bilingual_bridge/bilingual_layout.*` 与 WeaselUI H4 接缝（`windows/patches/phase3_h1_to_h4.patch`），并通过多 DPI Direct2D 几何与视觉渲染验收 | `phase3_h1_to_h4.patch` 累计 25 文件（`889+/50-`），`WeaselIPCData.h` 零修改；`phase3_ui_render_test.exe` 8 场景（100%/150%/200% DPI + EN/JA/KO/FR + 截断 `...` + `OFF` 单行坍缩 `162px->129px`）全部通过并经视觉目检无乱码/重叠/括号；`phase2_ipc_test.exe` 6/6 回归通过（`215.71 ms`） | 启动 Phase 4：WeaselTray 托盘控制（H5）、配置热加载、进程黑名单、Release 打包与 NSIS 安装器 |
| 2026-12-17 | Phase 4 | 完成 H5 托盘菜单、bilingual.yaml 热重载、KeePassXC 黑名单静默、发布目录打包与 Unicode NSIS 3.10 安装包编译 | 全部 5 套自动化测试全绿（ctest 4/4、pytest 16/16、phase2_ipc 6/6、phase3_ui 8/8、phase4_e2e 4/4）；托盘释放内存 Private 122.8->30.1 MB 并懒加载恢复；`BilingualIME-0.1.0-setup.exe` 523.62 MB，0 CUDA 依赖 | 待用户以管理员权限运行安装程序并完成 3~7 天主力实机稳定性回归 |
| 2026-12-17 | Phase 4 (Packaging Fix) | 锁定纯简体拼音 (`luna_pinyin_simp` 单方案+`weasel.custom.yaml` 横排/非内嵌/托盘/aqua)、静默 `/s`+`/deploy` NSIS 安装流、独立根目录卸载器 `BilingualIME-0.1.0-uninstall.exe` 与根目录输出 | `out\release-stage` 137 文件 `648.2 MB` (`CUDA_DLL_COUNT=0`)，base `data\default.yaml` 仅含 `luna_pinyin_simp`；根目录产出 `BilingualIME-0.1.0-setup.exe`（`549,057,462` B）与 `BilingualIME-0.1.0-uninstall.exe`（`96,813` B），`out\` 无残留 `.exe` | 待 `@qa-verifier` 全量回归验收及用户提权实机安装验证 |
| 2026-12-18 | Phase 4 (TSF/IPC/Settings/NSIS Fix) | 落地 **ADR-002a**（`WeaselTSF` `CCandidateList::_ui` 经 `ResponseParser` `bime.*` + `WM_WEASEL_TRANSLATION_READY`/120ms 定时器刷新译文，零翻译依赖）；消除 `OnTestKeyDown`/`OnKeyDown` 内 `TF_ES_SYNC` 锁与首键 6 次黑洞；新增 `WeaselSetup.exe /runserver`（shell token 降权自启）与 `/settings` 用户态设置窗口；更新 `bilingual_ime.nsi` 自动 `/runserver`、结束页勾选 `/settings` 及开始菜单快捷方式并重编根目录安装包 | `out\release-stage` 137 文件 `648.42 MB`（`CUDA_DLL_COUNT=0`），`weasel.dll`/`weaselx64.dll`/`WeaselServer.exe`/`WeaselSetup.exe`/`WeaselDeployer.exe` 与编译输出哈希一致；根目录生成 `BilingualIME-0.1.0-setup.exe`（`549,163,346` B）与 `BilingualIME-0.1.0-uninstall.exe`（`96,813` B），`out\BilingualIME-*.exe` 计数 `0` | 待 `@verifier-2` 全量回归审计与用户提权安装实机验收 |
| 2026-12-18 | Phase 4 (Maintenance/UX/Punct Fix) | 修复 `WeaselDeployer` 触发 `StartMaintenance()->Finalize()` 后 `EndMaintenance()` 未重建 `m_bilingual` 导致译文消失的关键缺陷；抑制未处理 Key-Up 重复重置异步翻译队列；在 `WeaselSetup /settings` 中内建 6 套候选框配色下拉框并移除会误弹旧版 `WeaselDeployer`（方案选单/十六进制配色）的入口（托盘与开始菜单同步收敛）；重写 `luna_pinyin_simp.custom.yaml` 与 `luna_pinyin.custom.yaml` 为简体直输标点表（`\` 直出 `、` 免选，ASCII 模式自动还原英文标点） | 全部 5 套回归全绿：`ctest` 4/4、`pytest` 16/16、`phase2_ipc_test.exe` 8/8（含 Case 8 维护后译文恢复与 `\` 免选直出 `、` 及英文模式直出 `\`）、`phase3_ui_render_test.exe` 8/8、`phase4_e2e_test.exe` 4/4；实机安装与 `/deploy` 前后实时 Named Pipe 探针均返回 `bime.badge=[EN]`、`Where's the translation?` 与 `commit=、`；根目录输出 `BilingualIME-0.1.0-setup.exe`（`549,164,454` B）与 `BilingualIME-0.1.0-uninstall.exe`（`96,813` B），`out\` 零残留 `.exe` | 已实机就绪，待用户桌面打字体验确认 |
| 2026-12-18 | Phase 4 (Like_En Brand, Light Futuristic UI & Uninstall Handoff Fix) | 全面更名为 **Like_En**（`WeaselUtility.h` IME 名称、`.rc` 资源、托盘菜单、NSIS 安装/卸载器）；修复卸载时右下角输入法消失/卡顿缺陷（`imesetup.cpp` 在注销 TSF/COM 前通过 `ITfInputProcessorProfileMgr` 平滑切离至系统已有输入法并广播 `WM_INPUTLANGCHANGEREQUEST`/`WM_SETTINGCHANGE`，`WeaselLanguageProfile.ps1` 清理悬空默认输入法覆盖并兜底保留 `zh-CN` 微软拼音，卸载器先 `/u` 后 `/q` 且消除重复调用）；升级候选栏为每行 7 词（`menu/page_size: 7`、`Shift+1~7`）、`←/→` 选词（`selector/bindings`）与 `↑/↓` 选拼音音节（`navigator/bindings`），新增浅色未来感主题 `like_en_light` 及冰蓝 HUD 胶囊 `[EN]` 徽标；重绘安装/卸载浅色未来感侧边栏与横幅 BMP 并以 GDI 卡片与键帽胶囊重构 `WeaselSetup /settings` 指导弹窗 | `build.bat weasel` x64+Win32 0 警告 0 错误；实时 Named Pipe 验证 `cand=7`、`→` 高亮 `0->1`、`↑/↓` 拼音光标按音节移动、`weasel.yaml` 生效 `like_en_light + horizontal=true`；全部 5 套回归全绿：`ctest` 4/4（3.57s）、`pytest` 16/16（0.32s）、`phase2_ipc_test.exe` 8/8、`phase3_ui_render_test.exe` 8/8、`phase4_e2e_test.exe` 4/4（Private 内存 `135.6->31.4 MB`）；`out\release-stage` 137 文件 `648.44 MB`（`CUDA_DLL_COUNT=0`）；根目录生成 `Like_En-0.1.0-setup.exe`（`549,249,809` B）与 `Like_En-0.1.0-uninstall.exe`（`139,354` B），`out\` 零残留 `.exe` | 待用户实机安装 `Like_En-0.1.0-setup.exe` 并体验浅色未来感 7 词横排与平滑卸载 |
| 2026-12-18 | Phase 4 (Update Push & Auto-Upgrade Notification) | 实现 **Like_En 更新推送与用户自主升级系统**：在 `WeaselSetup` 中新增零外部依赖 `UpdateChecker.{h,cpp}`（`WinHTTP` TLS 1.2/1.3 + 系统代理 + 302 重定向 + 双格式 JSON 解析兼容 `update.json` 与 GitHub Releases API + `BCrypt` 流式 SHA-256 校验）与浅色未来感弹窗 `UpdateNotifyDlg.{h,cpp}`（支持「立即更新」内置进度条下载校验并拉起 UAC 覆盖升级、「暂不更新」、「忽略此版本」及下载失败回退浏览器下载）；彻底移除 `WeaselServer` 旧版 `WinSparkle` 上游检查并改由轻量后台定时器每 6 小时静默调用 `WeaselSetup /checkupdate /auto`（托盘「检查更新」与设置弹窗「检查更新」/「自动检查更新」开关同步接入）；在 `assets/config/bilingual.yaml` 增加 `update` 配置段并在 NSIS 默认开启；新增一键发布脚本 `tools/release/publish_update.py` 与 `docs/UPDATE_PUBLISHING.md` | `build.bat weasel` x64+Win32 0 警告 0 错误；`dumpbin /imports` 确认 `weasel.dll`/`weaselx64.dll` 与 `WeaselServer.exe` 均零 `WINHTTP`/`bcrypt`/`WinSparkle` 导入；新增 `windows/tests/update_e2e_test.cpp` 本地 HTTP 联调 **25/25 断言全过**（含 302 重定向、GitHub API 回退、节流、忽略版本、SHA-256 正常通过与篡改拦截删档、`publish_update.py` 与实机 `WeaselSetup /checkupdate /auto` 静默退出）；全部 5 套既有回归全绿：`ctest` 4/4（2.81s）、`pytest` 16/16（0.25s）、`phase2_ipc_test.exe` 8/8（OOV 同步 `201.61 ms`）、`phase3_ui_render_test.exe` 8/8、`phase4_e2e_test.exe` 4/4（Private `123.1->31.6 MB`）；`out\release-stage` 137 文件 `648.54 MB`（`CUDA_DLL_COUNT=0`）；根目录重编 `Like_En-0.1.0-setup.exe`（`549,297,182` B）与 `Like_En-0.1.0-uninstall.exe`（`139,354` B） | 待用户绑定自己的 GitHub 仓库地址（`publish_update.py --configure-feed --repo <owner>/<repo>`）即可向所有客户端推送版本更新通知 |
| 2026-12-18 | Day 2 / v0.2.0 (Quality, Speed, Slim & Typo Tolerance) | 完成四大升级并打包 **Like_En v0.2.0**：① **拼音误拼与模糊音容错**（`luna_pinyin_simp.custom.yaml`/`luna_pinyin.custom.yaml` 启用 `translator/enable_correction` 与 `fuzz/...` 换位/模糊音规则，`kaisih->开始`、`zhognwen->中文`、`nihoa->你好`、`xihuna->喜欢` 全部首位命中且不损精确匹配，补强 `phase2_ipc_test` Case 9/10）；② **Tier 1 词典质量大改**（修复 `TradToSimpNormalizer` 508 处错字、找回 3,593 缺失高频英文词、新建 `curated_overrides.json` 568 EN/254 JA/245 KO/211 FR 精选词条，450+ 日常高频词缺失 `32/70/74/9 -> 0/0/0/0`）；③ **Tier 2 NMT 质量与速度优化**（`debounce_ms` `150->75ms`、SQLite `PREPARE_PERSISTENT`+`64MB mmap`、零分配 LRU、动态解码长度上限、批内去重、`zh->en` 中转缓存、`beam=2`/重复惩罚/后处理及缺模型平滑降级 Tier 1）；④ **安装包瘦身 84.2% + 按需扩展语种长句包**（默认精简包内置 4 语种离线词典 + 英文长句 NMT，移除 `WinSparkle.dll` 及冗余旧方案/OpenCC，启用 `/SOLID lzma`；新增 `build_lang_packs.py` 与 `WeaselSetup` 浅色未来感 `ModelPackDlg` 按需下载校验安装 JA/KO/FR 长句包） | 独立 QA 7/7 测试全绿：`ctest` 4/4（2.75s）、`pytest` 20/20（0.65s）、`latency_bench` `OVERALL SLA PASS: True`（Tier 1 P50 `0.046ms`/P99 `0.063ms`；Tier 2 EN P50 `37.3ms`、JA `38.0ms`、FR 热中转 `28.1ms`、KO 热中转 `52.9ms`；空闲内存 `42.1 MB`）、`phase2_ipc_test` 10/10（`kaisih` rank=1 `开始`/`start`）、`phase3_ui_render_test` 8/8、`phase4_e2e_test` 4/4（精简包 Private `123.5->30.6 MB`）、`update_e2e_test` 24/24、`ModelPackMgr` 11/11；`dumpbin /imports` 零违规；安装包 **`523.85 MB -> 82.81 MB`**（`Like_En-0.2.0-setup.exe` `86,831,075` B，`Like_En-0.2.0-uninstall.exe` `139,355` B，`out\` 顶层 0 `.exe`），`out\lang-packs\` 产出 JA/FR/KO ZIP 及 `packs.json` | 待用户决定是否立即提交并发布 `v0.2.0` 至 GitHub Releases（触发已装 `v0.1.0` 客户端实机更新弹窗） |
| 2026-12-18 | Day 2 / v0.2.0 (Long-Sentence Accuracy & Modern Icons) | ① **长难句拼音准确率根治**：接入 `iDvel/rime-ice` 现代简体词库（`like_en_pinyin.dict.yaml` + `cn_dicts/{8105,base,ext,others}`）与 Qwen 蒸馏 Octagram 中文统计语言模型 `qwen-zh-hans.gram`（校准 `collocation_penalty=-14` 等参数），关闭会破坏长句切分的 `enable_correction` 与宽泛方言模糊音，保留无冲突相邻字母换位容错（`kaisih->开始` 仍首位命中）；② **全套浅色未来感新图标**：通过 `windows/installer/generate_icons.py` 重绘 7 份 7 层多分辨率 RGBA `.ico`（`weasel/WeaselSetup/zh/en/reload/full/half`，彻底替换旧版 `屮` 与灰框 `[中]`），全量嵌入 5 个 Weasel 二进制与 NSIS 安装/卸载器 | 18 条长难句实时 Named Pipe 基准：整句全对率 **`8/18 (44.4%) -> 15/18 (83.3%)`**，字符准确率 **`89.30% -> 98.89%`**（零切分错词，仅 3 处单字同音），`kaisih->开始` 首位命中；`WeaselDeployer /deploy` `3.67s` 0 错误；全量回归绿灯：`ctest` 4/4、`pytest` 20/20、`phase2_ipc_test` 11/11、`phase3_ui_render_test` 8/8、`phase4_e2e_test` 4/4；`dumpbin /imports` 零违规；根目录精简安装包 `Like_En-0.2.0-setup.exe` **`107.23 MB`**（`112,440,776` B，较 `v0.1.0` 瘦身 **79.5%**）、`Like_En-0.2.0-uninstall.exe`（`172,635` B），`out\` 顶层 0 `.exe` | 待用户确认新图标与长句体验后提交并发布 `v0.2.0` 至 GitHub Releases |
| 2026-12-18 | Day 2 / v0.2.0 (Uninstaller UI Fix) | 修复独立与内置卸载器出现「安装」标题/按钮的缺陷：在 `bilingual_ime_uninstall.nsi` 全量覆写 `Caption`/`InstallButtonText`（「卸载(&U)」）/`CompletedText`/`BrandingText`/`MUI_PAGE_INSTFILES` 头文案/`MUI_ABORTWARNING_TEXT` 并统一 `Microsoft YaHei UI 9`；在 `bilingual_ime.nsi` 补齐 `UninstallCaption`、`BrandingText`、自定义浅色未来感卸载欢迎/完成页并精简冗余确认页 | `makensis /V2` 0 警告 0 错误；实机启动卸载弹窗并截屏目检确认窗口标题 `卸载 Like_En 0.2.0`、按钮 `卸载(&U)`/`取消(&C)`、退出确认弹窗及新 `LE` 图标均零「安装」/「Nullsoft」残留；重编根目录 `Like_En-0.2.0-setup.exe`（`112,453,390` B / `107.24 MB`）与 `Like_En-0.2.0-uninstall.exe`（`173,363` B），`out\` 顶层 0 `.exe` | 待用户确认后提交并发布 `v0.2.0` 至 GitHub Releases |
| 2026-12-18 | Day 2 / v0.2.0 (Shift+Space Mode & Taskbar Icon Cache Fix) | ① **彻底修复 `Shift+Space` / `Shift+1~7` / `Ctrl+Shift+L` 上屏译文后误切英文模式**：在 `WeaselTSF`（`KeyEventSink.cpp`）抑制热键消费后配对的 `Shift` KeyUp 转发（保留宿主应用 Shift 释放与正常单击 `Shift` 切换），并在 `RimeWithWeasel.cpp` 的 `CommitTranslation`/`CycleTargetLang` 中通过 `DisarmAsciiComposerShift` 主动解除 `librime` `ascii_composer` 待触发状态并锁定原 `ascii_mode`；② **解决升级后桌面右下角图标仍命中旧缓存的问题**：随版本目录安装独立 `weasel.ico`/`zh.ico`/`en.ico`，`Register.cpp` 改为注册带版本路径的 `<WeaselRoot>\weasel.ico`、`LanguageBar.cpp` 优先读取 `<WeaselRoot>\zh.ico`/`en.ico`，安装与注册后触发 `SHChangeNotify` 并安全刷新 `TextInputHost.exe` | `build.bat weasel` x64+Win32 0 警告 0 错误；`dumpbin /imports` 零违规；提取并目检全部内嵌图标确认 `IconIndex=0` 为新版青蓝 `LE`、`IDI_ZH` 为新版 `中`、`IDI_EN` 为新版 `EN`；全套回归全绿：`ctest` 4/4、`pytest` 20/20、`phase2_ipc_test` **12/12**（Case 12a `Shift_L Down -> CommitTranslation -> Shift_L Up` 保持 `ascii=0` 且续打 `nihao->你好`，Case 12c 单击 `Shift` 切换 `0->1->0` 正常）、`phase3_ui_render_test` 8/8、`phase4_e2e_test` 4/4（Private `123.4->30.4 MB`）；根目录重编 `Like_En-0.2.0-setup.exe`（`112,444,788` B / `107.24 MB`）与 `Like_En-0.2.0-uninstall.exe`（`173,363` B），`out\` 顶层 0 `.exe` | 待用户重新运行新版 `Like_En-0.2.0-setup.exe` 实机确认右下角新图标与 `Shift+Space` 体验后发布 `v0.2.0` 至 GitHub |
| 2026-12-20 | Day 3 / v0.3.0 (Common-Freq Ranking, Habit Learning & CN/EN Polish) | ① **常用字排序与生僻字清除**：精简 `8105.dict.yaml` 移除 4,245 个生僻/罕用/Ext-B/异体尾字并校准 `shi/ji/wo` 现代高频顺序，剔除 `base.dict.yaml` 碎片词（`我系/我洗/我喜` 等），关闭 `enable_completion` 并挂载 `charset_filter`，全量 404 音节 Top-7 非 GB2312 生僻字从 `60/414` 降至 `0` 个生僻字（`woxihuanni` 优化为 `我喜欢你/我喜欢/我/握/窝/卧/沃`）；② **个人高频自学习全打通**：配置 `like_en_user` 用户词库与 `encode_commit_history`/`max_phrase_length: 7`，并在 `RimeWithWeasel::CommitTranslation` 中打通 `Shift+Space` / `Shift+1~7` 同步写入 `user_dict`（密码框仍 100% 静默），`bilingual_ime.nsi` 确认覆盖升级无损保留 `%APPDATA%\Rime\*.userdb`；③ **中英混输与译文精修**：新增 `cn_dicts/like_en_en_mix.dict.yaml`（242 个无冲突高频英文/技术词，支持 `woyongpythonxiedaima->我用Python写代码` 且 `ai->爱` 不被抢占），`core/` 为纯 ASCII 候选跳过中文 NMT 幻觉、还原 CamelCase 专有名词并精修长短句首字母大小写与标点空格 | 独立 QA 7/7 全绿：`ctest` 4/4（3.26s）、`pytest` 20/20（0.80s）、`latency_bench` `OVERALL SLA PASS: True`（Tier 1 P50 `0.046ms`，Tier 2 EN `36.9ms`、JA `41.9ms`、FR 热中转 `28.4ms`、KO 热中转 `53.9ms`，空闲 `42.1 MB`）、`phase2_ipc_test` **13/13**（含 Case 11 长句 `98.89%`、Case 13a 零生僻字、Case 13b `Space` 与 `Shift+Space` 双通道 2–3 次上屏自动提前至首位、Case 13c `woyongpythonxiedaima -> 我用Python写代码 -> 'I wrote the code in Python.'`）、`phase3_ui_render_test` 8/8、`phase4_e2e_test` 4/4、`WeaselDeployer /deploy` `4.06s` 0 错误；`dumpbin /imports` 零违规；归档 `releases\v0.3.0\Like_En-0.3.0-setup.exe`（`107.23 MB`）、`Like_En-0.3.0-uninstall.exe`（`0.17 MB`）与 `update.json` | 待用户确认后提交并发布 `v0.3.0` 至 GitHub Releases |
