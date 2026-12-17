# Like_En — 离线双语伴随翻译输入法（Windows）

**Like_En** 是一款基于 Rime（小狼毫 Weasel）与纯 CPU INT8 本地神经翻译引擎（CTranslate2 + oneDNN）打造的 Windows 双语伴随输入法：打中文拼音时，候选词正下方实时呈现外文译文，支持 **EN / JA / KO / FR** 4 语种一键切换与直接上屏，全程纯本地离线运行、隐私安全。

## 核心特性

- **浅色未来感横排双行候选框**：默认每行 **7 个候选词**，译文无括号紧贴中文首字左对齐，右上角冰蓝 HUD 胶囊指示当前目标语言（`[EN]` / `[JA]` / `[KO]` / `[FR]`）。
- **顺手键位设计**：
  - `← / →`：左右选词
  - `↑ / ↓`：上下移动拼音音节光标
  - `Space`：上屏当前中文候选
  - `Shift + Space`：直接上屏首候选外文译文（支持未收录长句 `< 400 ms` 实时翻译）
  - `Shift + 1~7`：直接上屏第 N 个候选词的外文译文
  - `Ctrl + Shift + L`：循环切换目标语言（`EN → JA → KO → FR → OFF`）
  - `Shift`：中 / 英文模式切换，标点随模式自动直输（如中文模式下 `\` 免选直出 `、`）
- **两层极速离线引擎**：
  - Tier 1：SQLite `WITHOUT ROWID` 高频离线词典（`< 1 ms`）
  - Tier 2：CTranslate2 + oneDNN 纯 CPU INT8 神经机器翻译（零 CUDA/GPU 依赖，空闲自动卸载释放内存）
- **隐私零泄漏**：自动识别密码框与黑名单进程（如 KeePassXC / 1Password / Bitwarden），进入后 100% 静默不触发任何翻译。
- **内置更新推送通知**：基于 Windows 原生 `WinHTTP` + `BCrypt` SHA-256 校验，浅色未来感弹窗通知新版本，用户可自主选择「立即更新」、「暂不更新」或「忽略此版本」。

## 下载与安装

前往本仓库 **[Releases](https://github.com/dsjkfuifb/Like_En/releases/latest)** 下载：
- `Like_En-0.1.0-setup.exe`（完整离线安装包，内置简体拼音词库与 4 语种 INT8 模型）
- `Like_En-0.1.0-uninstall.exe`（独立干净卸载程序）

## 文档与开发指南

- 架构与设计总纲：[docs/PROJECT_MASTER_PLAN.md](docs/PROJECT_MASTER_PLAN.md)
- Windows 编译说明：[docs/BUILD_WINDOWS.md](docs/BUILD_WINDOWS.md)
- 更新推送发布指南：[docs/UPDATE_PUBLISHING.md](docs/UPDATE_PUBLISHING.md)
- Weasel 完整定制补丁：[windows/patches/like_en_weasel_full.patch](windows/patches/like_en_weasel_full.patch)
