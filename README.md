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

前往本仓库 **[Releases](https://github.com/dsjkfuifb/Like_En/releases/latest)** 下载（本地构建产物统一归档于 `releases/v<版本号>/`）：
- `Like_En-0.2.0-setup.exe`（**107 MB 精简离线安装包**，内置现代雾凇拼音词库 + Qwen 中文语言模型 + 4 语种离线词典 + 英语离线长句翻译，日/韩/法长句包可在设置内一键按需下载校验安装）
- `Like_En-0.2.0-uninstall.exe`（独立干净卸载程序）

### v0.2.0 重点更新
- **长难句识别准确率大幅跃升**：接入 `iDvel/rime-ice` 现代简体词库 + Qwen 蒸馏 Octagram 中文统计语言模型，18 条长难句实测字符准确率从 `89.30%` 提升至 **`98.89%`**，同时保留 `kaisih → 开始` 等相邻字母误拼容错。
- **翻译质量与速度双优化**：修复 508 处繁简错字并新增 1,278 条高频现代词条精选覆盖，NMT 启用 `beam=2` + 中转缓存 + `75 ms` 低防抖延迟。
- **安装包瘦身 79.5%**：`523.85 MB → 107.24 MB`，并新增浅色未来感「扩展长句包」按需下载管理器。
- **全套浅色未来感新图标 & 体验修复**：重绘 7 层多分辨率青蓝 `LE` / `中` / `EN` 任务栏与应用图标；修复 `Shift+Space` 上屏英文后误切英文模式以及卸载器文案问题。

## 文档与开发指南

- 架构与设计总纲：[docs/PROJECT_MASTER_PLAN.md](docs/PROJECT_MASTER_PLAN.md)
- Windows 编译说明：[docs/BUILD_WINDOWS.md](docs/BUILD_WINDOWS.md)
- 更新推送发布指南：[docs/UPDATE_PUBLISHING.md](docs/UPDATE_PUBLISHING.md)
- Weasel 完整定制补丁：[windows/patches/like_en_weasel_full.patch](windows/patches/like_en_weasel_full.patch)
