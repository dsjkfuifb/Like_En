# Bilingual-IME Windows Release Staging & NSIS Installer

This directory contains the release staging script and Unicode NSIS 3.x installer/uninstaller definitions for **Bilingual-IME** (`x64` Windows 8.1/10/11).

## Contents

- `stage_release.ps1`: Assembles a self-contained offline deployment bundle in `D:\bilingual-ime\out\release-stage\`:
  - **Weasel (`/MT`)**: `weasel.dll` (x86), `weaselx64.dll` (x64), `WeaselServer.exe` (x64), `WeaselSetup.exe` (x86), `WeaselDeployer.exe` (x64), `rime.dll`, `WinSparkle.dll`, `WeaselLanguageProfile.ps1`, `start_service.bat`, `stop_service.bat`, and `data/` (rewritten `default.yaml` base `schema_list` to `luna_pinyin_simp` only + OpenCC + `assets/rime/*.custom.yaml`).
  - **Translation Core (`/MD`, CPU INT8)**: `translator_core.dll`, `ctranslate2.dll`, `dnnl.dll`, `libprotobuf-lite.dll`, `abseil_dll.dll`, `spdlog.dll`, `fmt.dll`. Automatically fails if any CUDA/NVIDIA/DirectML DLL is found.
  - **Offline Assets**: `assets/config/bilingual.yaml`, `assets/rime/{default,weasel,luna_pinyin,luna_pinyin_simp}.custom.yaml`, `assets/dicts/dict_{en,ja,ko,fr}.db`, `assets/models/manifest.json`, and (when `-IncludeModels` is enabled, default `$true`) the 4 Candidate C INT8 models (`opus-mt-zh-en-int8`, `opus-mt-tc-big-zh-ja-int8`, `opus-mt-en-fr-int8`, `opus-mt-tc-big-en-ko-int8`).
- `bilingual_ime.nsi`: Unicode NSIS 3.x installer script compiling to `D:\bilingual-ime\BilingualIME-0.1.0-setup.exe`. Defaults `$INSTDIR` to `D:\Program Files\BilingualIME` (falling back to `$PROGRAMFILES64\BilingualIME`), runs `WeaselSetup.exe /s` silently, deploys the 4 pure-Pinyin horizontal `*.custom.yaml` overrides to `RimeUserDir`, purges stale `bopomofo`/`cangjie5`/`quick5`/`stroke`/`terra_pinyin` build artifacts, runs `WeaselDeployer.exe /deploy` silently (no legacy `/i` or `/install` wizards), starts `WeaselServer.exe` safely at user level via `WeaselSetup.exe /runserver` (shell-token de-elevated), adds the Start Menu shortcut `【Bilingual-IME】伴随翻译设置` (`WeaselSetup.exe /settings`), and finishes with a checked checkbox to open `WeaselSetup.exe /settings`.
- `bilingual_ime_uninstall.nsi`: Standalone Unicode NSIS 3.x uninstaller script compiling to `D:\bilingual-ime\BilingualIME-0.1.0-uninstall.exe`, providing a clean GUI/silent uninstall flow that stops `WeaselServer.exe /q`, unregisters TSF (`WeaselSetup.exe /u`), and cleans files, `UserDir` overrides, Start Menu shortcuts, and `HKLM`/`HKCU` Rime registry keys.

---

## 1. Stage the Self-Contained Release Bundle

From PowerShell 5.1 inside `D:\bilingual-ime`:

```powershell
# Full offline bundle (including Candidate C INT8 models)
.\windows\installer\stage_release.ps1

# Optional: stage without NMT models (e.g., dict-only/lightweight test)
.\windows\installer\stage_release.ps1 -IncludeModels:$false
```

Output directory: `D:\bilingual-ime\out\release-stage\`

---

## 2. Build the Root Installer & Uninstaller (`D:\bilingual-ime\`)

Using portable Unicode NSIS 3.x (`D:\tools\nsis\nsis-3.10\makensis.exe`):

```powershell
Set-Location D:\bilingual-ime\windows\installer
& "D:\tools\nsis\nsis-3.10\makensis.exe" bilingual_ime.nsi
& "D:\tools\nsis\nsis-3.10\makensis.exe" bilingual_ime_uninstall.nsi
```

Optional flags for `bilingual_ime.nsi`:
- `-DUSE_LZMA`: Use solid LZMA compression (smaller installer, slower build).
- `-DNO_MODELS`: Omit Candidate C model weights from the `.exe` installer.

Output binaries (repo root):
- `D:\bilingual-ime\BilingualIME-0.1.0-setup.exe`
- `D:\bilingual-ime\BilingualIME-0.1.0-uninstall.exe`

---

## 3. Manual Install, Live Test & Clean Uninstall (Administrator PowerShell)

### Install via NSIS Setup
```powershell
# Interactive GUI install:
Start-Process -Verb RunAs "D:\bilingual-ime\BilingualIME-0.1.0-setup.exe"

# Or silent unattended install:
Start-Process -Wait -Verb RunAs "D:\bilingual-ime\BilingualIME-0.1.0-setup.exe" -ArgumentList "/S"
```

### Uninstall Cleanly
Run the standalone root uninstaller, use Windows **Installed Apps / Add or Remove Programs** ("Bilingual-IME 双语伴随输入法"), or run elevated:
```powershell
# Interactive GUI uninstall:
Start-Process -Verb RunAs "D:\bilingual-ime\BilingualIME-0.1.0-uninstall.exe"

# Or silent unattended uninstall:
Start-Process -Wait -Verb RunAs "D:\bilingual-ime\BilingualIME-0.1.0-uninstall.exe" -ArgumentList "/S"
```
This runs `WeaselServer.exe /q`, `WeaselSetup.exe /u`, removes `HKLM\SOFTWARE\Rime` and `HKCU\Software\Rime`, removes the uninstall & `Run` registry entries, cleans `UserDir` custom YAML overrides, and deletes all installed files.
