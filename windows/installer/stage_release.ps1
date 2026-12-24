[CmdletBinding()]
param(
    [string]$RepoRoot = "",
    [string]$StageDir = "",
    [ValidateSet("en", "all", "none")]
    [string]$ModelPack = "en",
    [switch]$IncludeModels = $true,
    [switch]$Clean = $true
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $scriptDir = if (-not [string]::IsNullOrWhiteSpace($PSScriptRoot)) { $PSScriptRoot } else { Split-Path -Parent $MyInvocation.MyCommand.Path }
    $RepoRoot = (Resolve-Path (Join-Path $scriptDir "..\..")).Path
}

# Backward-compatibility with legacy -IncludeModels:$false flag
if ($PSBoundParameters.ContainsKey("IncludeModels") -and (-not $IncludeModels)) {
    $ModelPack = "none"
}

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
#    WinSparkle.dll intentionally omitted (replaced by Like_En native WinHTTP updater in WeaselSetup.exe)
$weaselFiles = @(
    "weasel.dll",
    "weaselx64.dll",
    "WeaselServer.exe",
    "WeaselSetup.exe",
    "WeaselDeployer.exe",
    "rime.dll",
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

# Bundle versioned Like_En icon files into $INSTDIR so TSF RegisterProfiles &
# CLangBarItemButton load icons from a versioned path (<WeaselRoot>\*.ico),
# bypassing stale System32\weasel.dll icon caching across upgrades.
$weaselResDir = Join-Path $RepoRoot "windows\third_party\weasel\resource"
foreach ($ico in @("weasel.ico", "zh.ico", "en.ico")) {
    Assert-CopyFile -Source (Join-Path $weaselResDir $ico) -DestDir $StageDir
}

# 2. Slim Weasel shared data (ONLY luna_pinyin_simp + its luna_pinyin/stroke/opencc dependencies)
#    Removes unused legacy schemas/dicts: bopomofo, cangjie5, terra_pinyin, detenele, zhuyin, STPhrases, etc.
$weaselDataSrc = Join-Path $WeaselOut "data"
$weaselDataDst = Join-Path $StageDir "data"
if (-not (Test-Path $weaselDataSrc -PathType Container)) {
    throw "Required Weasel data directory missing: $weaselDataSrc"
}
New-Item -ItemType Directory -Force -Path $weaselDataDst | Out-Null

$requiredDataFiles = @(
    "default.yaml",
    "weasel.yaml",
    "key_bindings.yaml",
    "punctuation.yaml",
    "symbols.yaml",
    "pinyin.yaml",
    "essay.txt",
    "luna_pinyin.dict.yaml",
    "luna_pinyin.schema.yaml",
    "luna_pinyin_simp.schema.yaml",
    "stroke.dict.yaml",
    "stroke.schema.yaml"
)
foreach ($df in $requiredDataFiles) {
    Assert-CopyFile -Source (Join-Path $weaselDataSrc $df) -DestDir $weaselDataDst
}

$openccSrc = Join-Path $weaselDataSrc "opencc"
$openccDst = Join-Path $weaselDataDst "opencc"
if (-not (Test-Path $openccSrc -PathType Container)) {
    throw "Required Weasel opencc directory missing: $openccSrc"
}
New-Item -ItemType Directory -Force -Path $openccDst | Out-Null
$requiredOpenccFiles = @(
    "t2s.json",
    "t2hk.json",
    "t2tw.json",
    "CJK_Compatibility_Ideographs.ocd2",
    "TSPhrases.ocd2",
    "TSCharactersExt.ocd2",
    "TSCharacters.ocd2",
    "HKVariantsPhrases.ocd2",
    "HKVariants.ocd2",
    "TWVariantsPhrases.ocd2",
    "TWVariants.ocd2"
)
foreach ($of in $requiredOpenccFiles) {
    Assert-CopyFile -Source (Join-Path $openccSrc $of) -DestDir $openccDst
}

# 3. Rewrite staged data\default.yaml base schema_list to luna_pinyin_simp ONLY
#    (keep luna_pinyin/stroke dict+schema files on disk so __include: luna_pinyin.schema:/ & reverse_lookup work cleanly)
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

# 4. Bilingual-IME Rime overrides + modern Simplified Chinese lexicon (Rime Ice) & Qwen Octagram model
#    -> staged into both data\ (active shared_data_dir) and assets\rime\
$rimeSrcDir = Join-Path $AssetsDir "rime"
$rimeStageDir = Join-Path $StageDir "assets\rime"
New-Item -ItemType Directory -Force -Path $rimeStageDir | Out-Null
foreach ($rf in @(
    "weasel.custom.yaml",
    "default.custom.yaml",
    "luna_pinyin.custom.yaml",
    "luna_pinyin_simp.custom.yaml",
    "like_en_pinyin.dict.yaml",
    "qwen-zh-hans.gram"
)) {
    $srcFile = Join-Path $rimeSrcDir $rf
    Assert-CopyFile -Source $srcFile -DestDir $weaselDataDst
    Assert-CopyFile -Source $srcFile -DestDir $rimeStageDir
}

$cnDictsSrcDir = Join-Path $rimeSrcDir "cn_dicts"
$cnDictsDataDst = Join-Path $weaselDataDst "cn_dicts"
$cnDictsRimeDst = Join-Path $rimeStageDir "cn_dicts"
New-Item -ItemType Directory -Force -Path $cnDictsDataDst | Out-Null
New-Item -ItemType Directory -Force -Path $cnDictsRimeDst | Out-Null
foreach ($cdf in @("8105.dict.yaml", "base.dict.yaml", "ext.dict.yaml", "others.dict.yaml", "like_en_en_mix.dict.yaml")) {
    $srcDict = Join-Path $cnDictsSrcDir $cdf
    Assert-CopyFile -Source $srcDict -DestDir $cnDictsDataDst
    Assert-CopyFile -Source $srcDict -DestDir $cnDictsRimeDst
}

# 5. translator_core.dll (/MD) and its CPU-only runtime DLLs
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

# Hard safety assertions: ZERO CUDA/NVIDIA/DirectML DLLs and ZERO WinSparkle.dll
$forbiddenDlls = Get-ChildItem -Path $StageDir -Recurse -Filter "*.dll" | Where-Object {
    $_.Name -match "(cuda|cublas|cudnn|nvrtc|nvcuda|cudart|directml|winsparkle)"
}
if ($forbiddenDlls) {
    $names = ($forbiddenDlls | ForEach-Object { $_.Name }) -join ", "
    throw "Forbidden DLL(s) detected in staged release: $names"
}

# 6. Bilingual-IME config + ALL 4 Tier-1 SQLite dicts (6.86 MB total) + manifest.json
$stageConfigDir = Join-Path $StageDir "assets\config"
$stageDictsDir = Join-Path $StageDir "assets\dicts"
$stageModelsDir = Join-Path $StageDir "assets\models"

Assert-CopyFile -Source (Join-Path $AssetsDir "config\bilingual.yaml") -DestDir $stageConfigDir

foreach ($lang in @("en", "ja", "ko", "fr")) {
    Assert-CopyFile -Source (Join-Path $AssetsDir "dicts\dict_$lang.db") -DestDir $stageDictsDir
}

Assert-CopyFile -Source (Join-Path $AssetsDir "models\manifest.json") -DestDir $stageModelsDir

# 7. Candidate C INT8 NMT models according to -ModelPack ("en" slim default, "all" full offline, "none")
$selectedModels = switch ($ModelPack) {
    "en" {
        @("opus-mt-zh-en-int8")
    }
    "all" {
        @(
            "opus-mt-zh-en-int8",
            "opus-mt-tc-big-zh-ja-int8",
            "opus-mt-en-fr-int8",
            "opus-mt-tc-big-en-ko-int8"
        )
    }
    "none" {
        @()
    }
}

foreach ($m in $selectedModels) {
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

$allFiles = Get-ChildItem -Path $StageDir -Recurse -File
$totalMb = [math]::Round((($allFiles | Measure-Object -Property Length -Sum).Sum / 1MB), 2)

Write-Output "STAGE_DIR=$StageDir"
Write-Output "MODEL_PACK=$ModelPack"
Write-Output "BUNDLED_MODELS=$($selectedModels -join ',')"
Write-Output "FILE_COUNT=$($allFiles.Count)"
Write-Output "TOTAL_MB=$totalMb"
Write-Output "CUDA_DLL_COUNT=0"
Write-Output "WINSPARKLE_COUNT=0"
