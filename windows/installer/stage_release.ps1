[CmdletBinding()]
param(
    [string]$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path,
    [string]$StageDir = "",
    [switch]$IncludeModels = $true,
    [switch]$Clean = $true
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($StageDir)) {
    $StageDir = Join-Path $RepoRoot "out\release-stage"
}

$WeaselOut = Join-Path $RepoRoot "windows\third_party\weasel\output"
$CoreOut = Join-Path $RepoRoot "build\windows-x64-release\core"
$AssetsDir = Join-Path $RepoRoot "assets"

if ($Clean -and (Test-Path $StageDir)) {
    Remove-Item -Recurse -Force $StageDir
}
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

function Assert-CopyFile {
    param(
        [string]$Source,
        [string]$DestDir
    )
    if (-not (Test-Path $Source -PathType Leaf)) {
        throw "Required release artifact missing: $Source"
    }
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null
    Copy-Item -Force -Path $Source -Destination $DestDir
}

# 1. Weasel binaries (/MT x86+x64 TSF, x64 Server/Deployer, x86 Setup)
$weaselFiles = @(
    "weasel.dll",
    "weaselx64.dll",
    "WeaselServer.exe",
    "WeaselSetup.exe",
    "WeaselDeployer.exe",
    "rime.dll",
    "WinSparkle.dll",
    "WeaselLanguageProfile.ps1",
    "start_service.bat",
    "stop_service.bat",
    "LICENSE.txt",
    "README.txt"
)
foreach ($f in $weaselFiles) {
    Assert-CopyFile -Source (Join-Path $WeaselOut $f) -DestDir $StageDir
}
# Always prefer the latest source WeaselLanguageProfile.ps1 from WeaselSetup
$latestProfilePs1 = Join-Path $RepoRoot "windows\third_party\weasel\WeaselSetup\WeaselLanguageProfile.ps1"
if (Test-Path $latestProfilePs1 -PathType Leaf) {
    Copy-Item -Force -Path $latestProfilePs1 -Destination $StageDir
}

# 2. Weasel shared data (schemas + opencc, excluding build artifacts)
$weaselDataSrc = Join-Path $WeaselOut "data"
$weaselDataDst = Join-Path $StageDir "data"
if (-not (Test-Path $weaselDataSrc -PathType Container)) {
    throw "Required Weasel data directory missing: $weaselDataSrc"
}
New-Item -ItemType Directory -Force -Path $weaselDataDst | Out-Null
Get-ChildItem -Path $weaselDataSrc -File | Where-Object {
    $_.Extension -in @(".yaml", ".txt", ".gram")
} | ForEach-Object {
    Copy-Item -Force -Path $_.FullName -Destination $weaselDataDst
}

$openccSrc = Join-Path $weaselDataSrc "opencc"
$openccDst = Join-Path $weaselDataDst "opencc"
if (Test-Path $openccSrc -PathType Container) {
    New-Item -ItemType Directory -Force -Path $openccDst | Out-Null
    Get-ChildItem -Path $openccSrc -File | Where-Object {
        $_.Extension -in @(".json", ".ocd", ".ocd2")
    } | ForEach-Object {
        Copy-Item -Force -Path $_.FullName -Destination $openccDst
    }
}

# 3. Rewrite staged data\default.yaml base schema_list to luna_pinyin_simp ONLY
#    (keep all luna_pinyin*.yaml dict/schema files on disk so __include: luna_pinyin.schema:/ works)
$stagedDefaultYaml = Join-Path $weaselDataDst "default.yaml"
if (-not (Test-Path $stagedDefaultYaml -PathType Leaf)) {
    throw "Required staged default.yaml missing: $stagedDefaultYaml"
}
$defaultYamlRaw = [System.IO.File]::ReadAllText($stagedDefaultYaml, [System.Text.UTF8Encoding]::new($false))
$schemaListPattern = "(?ms)^schema_list:\r?\n(?:\s*-\s*schema:[^\r\n]*\r?\n?)+"
if ($defaultYamlRaw -notmatch $schemaListPattern) {
    throw "Failed to locate schema_list block in staged default.yaml"
}
$defaultYamlUpdated = [regex]::Replace(
    $defaultYamlRaw,
    $schemaListPattern,
    "schema_list:`n  - schema: luna_pinyin_simp`n",
    1
)
if ($defaultYamlUpdated -match "bopomofo|cangjie5|quick5|stroke|terra_pinyin") {
    throw "Staged default.yaml still references forbidden legacy schemas!"
}
[System.IO.File]::WriteAllText($stagedDefaultYaml, $defaultYamlUpdated, [System.Text.UTF8Encoding]::new($false))

# 4. Bilingual-IME Rime overrides -> both data\ (active shared_data_dir) and assets\rime\
$rimeSrcDir = Join-Path $AssetsDir "rime"
$rimeStageDir = Join-Path $StageDir "assets\rime"
New-Item -ItemType Directory -Force -Path $rimeStageDir | Out-Null
foreach ($rf in @("weasel.custom.yaml", "default.custom.yaml", "luna_pinyin.custom.yaml", "luna_pinyin_simp.custom.yaml")) {
    $srcFile = Join-Path $rimeSrcDir $rf
    Assert-CopyFile -Source $srcFile -DestDir $weaselDataDst
    Assert-CopyFile -Source $srcFile -DestDir $rimeStageDir
}

# 4. translator_core.dll (/MD) and its CPU-only runtime DLLs
$coreDlls = @(
    "translator_core.dll",
    "ctranslate2.dll",
    "dnnl.dll",
    "libprotobuf-lite.dll",
    "abseil_dll.dll",
    "spdlog.dll",
    "fmt.dll"
)
foreach ($dll in $coreDlls) {
    Assert-CopyFile -Source (Join-Path $CoreOut $dll) -DestDir $StageDir
}

# Hard safety assertion: ZERO CUDA/NVIDIA/DirectML DLLs in staged release
$forbiddenDlls = Get-ChildItem -Path $StageDir -Recurse -Filter "*.dll" | Where-Object {
    $_.Name -match "(cuda|cublas|cudnn|nvrtc|nvcuda|cudart|directml)"
}
if ($forbiddenDlls) {
    $names = ($forbiddenDlls | ForEach-Object { $_.Name }) -join ", "
    throw "Forbidden GPU/CUDA DLL(s) detected in staged release: $names"
}

# 5. Bilingual-IME config + 4 Tier-1 SQLite dicts + manifest.json
$stageConfigDir = Join-Path $StageDir "assets\config"
$stageDictsDir = Join-Path $StageDir "assets\dicts"
$stageModelsDir = Join-Path $StageDir "assets\models"

Assert-CopyFile -Source (Join-Path $AssetsDir "config\bilingual.yaml") -DestDir $stageConfigDir

foreach ($lang in @("en", "ja", "ko", "fr")) {
    Assert-CopyFile -Source (Join-Path $AssetsDir "dicts\dict_$lang.db") -DestDir $stageDictsDir
}

Assert-CopyFile -Source (Join-Path $AssetsDir "models\manifest.json") -DestDir $stageModelsDir

# 6. Optional (default ON) Candidate C INT8 models
$lockedModels = @(
    "opus-mt-zh-en-int8",
    "opus-mt-tc-big-zh-ja-int8",
    "opus-mt-en-fr-int8",
    "opus-mt-tc-big-en-ko-int8"
)
if ($IncludeModels) {
    foreach ($m in $lockedModels) {
        $srcModelDir = Join-Path $AssetsDir "models\$m"
        if (-not (Test-Path $srcModelDir -PathType Container)) {
            throw "Required Candidate C model directory missing: $srcModelDir"
        }
        foreach ($req in @("model.bin", "source.spm", "target.spm")) {
            if (-not (Test-Path (Join-Path $srcModelDir $req) -PathType Leaf)) {
                throw "Model file missing: $srcModelDir\$req"
            }
        }
        $dstModelDir = Join-Path $stageModelsDir $m
        Copy-Item -Recurse -Force -Path $srcModelDir -Destination $dstModelDir
    }
}

$allFiles = Get-ChildItem -Path $StageDir -Recurse -File
$totalMb = [math]::Round((($allFiles | Measure-Object -Property Length -Sum).Sum / 1MB), 2)

Write-Output "STAGE_DIR=$StageDir"
Write-Output "INCLUDE_MODELS=$($IncludeModels.IsPresent)"
Write-Output "FILE_COUNT=$($allFiles.Count)"
Write-Output "TOTAL_MB=$totalMb"
Write-Output "CUDA_DLL_COUNT=0"
