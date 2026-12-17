# Windows Build Guide — Bilingual-IME

This guide documents the verified Windows build environment, D-drive isolation policy, `vcpkg` dependency setup, and CTranslate2 integration plan for **Bilingual-IME**.

> [!IMPORTANT]
> **Architecture & CRT Isolation Rule (ADR-003)**
> - `WeaselTSF.dll` (x86 & x64) and `WeaselServer.exe` (x64) **must** keep upstream `/MT` static CRT and **zero** translation dependencies.
> - `translator_core.dll` (x64) uses `/MD` dynamic CRT (`x64-windows` vcpkg triplet) and communicates with `WeaselServer.exe` strictly across the pure C-ABI (`core/include/translator_c_api.h`).

---

## 1. Verified Local Toolchain (D-Drive Only)

All tools, caches, and build outputs are kept on `D:` to avoid filling `C:`.

| Tool / Component | Verified Path / Version | Notes |
| :--- | :--- | :--- |
| **IDE / MSVC** | `D:\Program Files\Microsoft Visual Studio\18\Community` | Visual Studio Community 2026; MSVC toolsets `14.44.35207` (v143) & `14.51.36231` |
| **Windows SDK** | `D:\Windows Kits\10` (`10.0.26100.0`) | Provides TSF (`msctf.h`, `inputscope.h`), Direct2D, DirectWrite |
| **CMake** | `D:\Program Files\CMake\bin\cmake.exe` (`4.4.3`) | Drives `CMakePresets.json` (`windows-x64-release`, `core-unit-tests`) |
| **Ninja** | `D:\Program Files\Microsoft Visual Studio\18\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe` | Bundled with VS 2026 |
| **vcpkg** | `D:\vcpkg\vcpkg.exe` (`HEAD`: `50a94137810c4e5367afcfaad9db32bfc4cbe7b8`) | Full git clone of `microsoft/vcpkg` (VS 2026's bundled `VC\vcpkg` is a minimal binary-only bundle without a git registry) |
| **Git** | `D:\git\Git\cmd\git.exe` (`2.50`) | Submodules & repo management |
| **Python** | `D:\python3_12\python.exe` (`3.12`) | Offline tools (`tools/`), managed via `uv` |

---

## 2. Environment Variables (PowerShell 5.1)

Set these before running `vcpkg`, `cmake`, or `uv` so downloads and caches stay on `D:`:

```powershell
$env:VCPKG_ROOT = "D:\vcpkg"
$env:VCPKG_DOWNLOADS = "D:\vcpkg\downloads"
$env:VCPKG_DEFAULT_BINARY_CACHE = "D:\bilingual-ime\.cache\vcpkg"
$env:VCPKG_FORCE_SYSTEM_BINARIES = "1"
$env:HF_HOME = "D:\bilingual-ime\.cache\hf"
$env:PIP_CACHE_DIR = "D:\bilingual-ime\.cache\pip"
$env:UV_CACHE_DIR = "D:\bilingual-ime\.cache\uv"
```
(`VCPKG_FORCE_SYSTEM_BINARIES=1` instructs `vcpkg` to use the installed CMake `4.4.3` instead of downloading CMake `4.4.5` from GitHub releases.)

To initialize the VS 2026 x64 build environment (including `cl.exe` and `ninja.exe` on `PATH`) in PowerShell 5.1:

```powershell
& "D:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64
```

---

## 3. vcpkg Port Audit & CTranslate2 Integration

`vcpkg.json` + `vcpkg-configuration.json` pin `D:\vcpkg` at commit `50a94137810c4e5367afcfaad9db32bfc4cbe7b8`.

### Verified vcpkg Ports (`vcpkg search`)

| Port | Version in Baseline | Included in `vcpkg.json` | Purpose |
| :--- | :--- | :--- | :--- |
| `sentencepiece` | `0.2.1` | Yes | Subword tokenization for Tier 2 NMT |
| `nlohmann-json` | `3.12.0#2` | Yes | Parsing `assets/models/manifest.json` |
| `spdlog` | `1.17.0#1` | Yes | Structured logging inside `translator_core.dll` |
| `gtest` | `1.18.0` | Yes | C++ unit tests (`core/tests/`) |
| `ctranslate2` | *Not available in vcpkg* | **Omitted** | Handled directly in `core/CMakeLists.txt` (see below) |

SQLite3 (`SQLITE_THREADSAFE=2`, read-only `WITHOUT ROWID`) is embedded as a pinned amalgamation under `core/src/third_party/sqlite3/`.

### How `core/CMakeLists.txt` Integrates CTranslate2 (CPU INT8, `/MD`)

Because `ctranslate2` is not published in the official vcpkg registry, `core/CMakeLists.txt` (Phase 1) must **not** depend on a vcpkg `ctranslate2` port. Instead, it supports two clean CPU-only integration paths:

1. **Default (`FetchContent` / `ExternalProject` or pinned prebuilt archive)**:
   - Download/build `OpenNMT/CTranslate2` pinned to a verified release tag with CPU INT8 flags only:
     - `-DWITH_CUDA=OFF -DWITH_CUDNN=OFF -DWITH_TENSOR_PARALLEL=OFF`
     - `-DWITH_MKL=OFF -DWITH_DNNL=ON` (or OpenBLAS) with AVX2 enabled (`-DBUILD_CLI=OFF -DBUILD_SHARED_LIBS=ON`)
     - `/MD` runtime (`CMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL`) matching `translator_core.dll`
   - Or fetch the pinned official Windows x64 CPU release archive (with SHA256 verification) into `build/` on `D:`.
2. **Pre-installed local override**:
   - Pass `-DBIME_CTRANSLATE2_ROOT="D:/deps/ctranslate2"` to `cmake` to point directly at a prebuilt `include/` + `lib/ctranslate2.lib` + `bin/ctranslate2.dll`.
   - CMake copies `ctranslate2.dll` alongside `translator_core.dll` in the output directory.

---

## 4. Building `core/` (`translator_core.dll` & Unit Tests)

Once Phase 1 populates `core/CMakeLists.txt`:

```powershell
# List available presets
& "D:\Program Files\CMake\bin\cmake.exe" --list-presets

# Configure & build Release translator_core.dll
& "D:\Program Files\CMake\bin\cmake.exe" --preset windows-x64-release
& "D:\Program Files\CMake\bin\cmake.exe" --build --preset windows-x64-release

# Configure, build, and run core unit tests
& "D:\Program Files\CMake\bin\cmake.exe" --preset core-unit-tests
& "D:\Program Files\CMake\bin\cmake.exe" --build --preset core-unit-tests
& "D:\Program Files\CMake\bin\ctest.exe" --preset core-unit-tests --output-on-failure
```

---

## 5. Building Stock `rime/weasel` (Phase 0 Baseline)

Upstream `rime/weasel` is pinned as a Git submodule at `windows/third_party/weasel` and built separately using its native `/MT` MSBuild/CMake workflow (outside `vcpkg.json` and `CMakePresets.json` to preserve strict `/MT` vs `/MD` isolation).
