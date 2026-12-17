# Like_En 更新推送发布指南

`Like_En` 内置了零外部依赖、浅色未来感样式的更新推送与自动升级机制（基于 Windows 原生 `WinHTTP` + `BCrypt` SHA-256 校验），完全运行在 `WeaselSetup.exe` 用户态进程中，不侵入 `WeaselTSF.dll`，也不拖慢打字响应。

## 一、工作原理

1. **自动后台检测**：`WeaselServer.exe` 启动 15 秒后静默触发一次检查（之后每 6 小时轮询，按 `check_interval_hours: 24` 节流），无更新或离线时完全静默零打扰。
2. **手动检测**：用户可随时通过托盘菜单「检查更新」或 `Like_En 设置 -> 检查更新` 主动检测。
3. **通知与用户选择**：
   - 当远端 `update.json` 中的 `version` 高于当前客户端版本时，弹出浅色未来感更新通知窗口，展示版本号跃迁（如 `v0.1.0 → v0.2.0`）、发布日期与更新日志。
   - **立即更新**：窗口内实时进度条下载新版安装包，同步校验 `SHA-256`；校验通过后自动拉起 UAC 安装程序执行覆盖升级（校验失败则自动删除临时文件并中止）。
   - **暂不更新**：关闭弹窗，下次周期检查再提醒。
   - **忽略此版本**：记录至 `HKCU\Software\Rime\Weasel\Updates\SkippedVersion`，不再针对该版本自动弹窗（手动检查仍可见）。

---

## 二、首次配置（绑定你的 GitHub 仓库）

在你创建好 GitHub 仓库（例如 `yourname/Like_En`）后，执行一次绑定命令：

```powershell
python tools\release\publish_update.py --configure-feed --repo yourname/Like_En
```

这会自动将 `assets/config/bilingual.yaml` 中的 `update.feed_url` 更新为：

```yaml
update:
  enabled: true
  feed_url: "https://github.com/yourname/Like_En/releases/latest/download/update.json"
  check_interval_hours: 24
```

然后重新打包 `Like_En-0.1.0-setup.exe` 分发给用户即可。

> 也支持直接指向任意静态 HTTPS JSON 地址（如 Gitee / 阿里云 OSS / 腾讯云 COS / 自有服务器），或直接指向 GitHub Releases API：`https://api.github.com/repos/yourname/Like_En/releases/latest`。

---

## 三、发布新版本推送（3 步完成）

### 第 1 步：更新版本号并编译打包新版安装程序

1. 将以下 2 处版本号升级为新版本（例如 `0.2.0`）：
   - `windows/third_party/weasel/WeaselSetup/UpdateChecker.h` 中的 `kCurrentVersion = "0.2.0"`
   - `windows/installer/bilingual_ime.nsi` 中的 `BIME_VERSION "0.2.0"`（以及卸载器 `bilingual_ime_uninstall.nsi`）
2. 编译 Weasel、执行 `stage_release.ps1` 与 `makensis` 生成根目录的 `Like_En-0.2.0-setup.exe`。

### 第 2 步：一键生成带 SHA-256 的 `update.json`

```powershell
python tools\release\publish_update.py `
  --version 0.2.0 `
  --repo yourname/Like_En `
  --installer Like_En-0.2.0-setup.exe `
  --title "Like_En 0.2.0 正式发布" `
  --notes "• 新增：全新特性说明\n• 优化：性能与体验提升\n• 修复：已知问题修复" `
  --out out\update.json
```

### 第 3 步：上传至 GitHub Releases

在 GitHub 仓库中新建 Release（Tag 为 `v0.2.0`），将以下**两个文件**作为 Release Assets 上传并发布：
1. `Like_En-0.2.0-setup.exe`
2. `update.json`

（或直接使用命令行：`gh release create v0.2.0 Like_En-0.2.0-setup.exe out/update.json --repo yourname/Like_En`）

发布成功后，已安装旧版 `Like_En` 的用户就会自动收到浅色未来感更新通知弹窗，并自由选择「立即更新」、「暂不更新」或「忽略此版本」。

---

## 四、本地测试推送效果（无需提前上传 GitHub）

启动一个本地静态服务并临时通过环境变量指定本地源：

```powershell
# 1. 把 update.json 和测试安装包放到某个目录，例如 D:\tmp_update，启动本地 HTTP 服务：
python -m http.server 18999 --bind 127.0.0.1 --directory D:\tmp_update

# 2. 在另一个终端触发手动检查更新弹窗：
$env:LIKE_EN_UPDATE_FEED_URL = "http://127.0.0.1:18999/update.json"
.\windows\third_party\weasel\output\WeaselSetup.exe /checkupdate /manual
```
