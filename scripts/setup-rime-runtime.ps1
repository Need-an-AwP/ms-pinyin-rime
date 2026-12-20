<#
.SYNOPSIS
    自动拉取 librime 预编译二进制与裁剪版 rime-ice 雾凇词库到 rime-runtime/，并执行离线部署。

.DESCRIPTION
    幂等脚本：可用于首次初始化或后续更新词库/引擎。
    不会覆盖 Git 跟踪的 *.custom.yaml 补丁文件，也不会删除 *.userdb 用户词频数据。

.EXAMPLE
    .\scripts\setup-rime-runtime.ps1
    .\scripts\setup-rime-runtime.ps1 -LibrimeVersion 1.18.0 -SkipBinaries
#>

[CmdletBinding()]
param(
    [string]$LibrimeVersion = "1.18.0",
    [string]$RimeIceRepo = "https://github.com/iDvel/rime-ice.git",
    [switch]$SkipBinaries,
    [switch]$SkipDicts,
    [switch]$SkipDeploy,
    [switch]$IncludeX64
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$RuntimeDir = Join-Path $RepoRoot "rime-runtime"
$BinDir = Join-Path $RuntimeDir "bin"
$DataDir = Join-Path $RuntimeDir "data"
$LogsDir = Join-Path $RuntimeDir "logs"

$TempDir = Join-Path ([System.IO.Path]::GetTempPath()) ("ms-pinyin-rime-setup-" + [System.Guid]::NewGuid().ToString("N"))

function Invoke-Checked {
    param(
        [string]$FilePath,
        [string[]]$ArgumentList
    )
    & $FilePath @ArgumentList
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed (exit=$LASTEXITCODE): $FilePath $($ArgumentList -join ' ')"
    }
}

function Install-LibrimeArch {
    param(
        [string]$Arch,
        [string]$Version,
        [string]$WorkDir,
        [string]$TargetDir
    )
    $archiveName = "rime-$Version-Windows-msvc-$Arch.7z"
    $url = "https://github.com/rime/librime/releases/download/$Version/$archiveName"
    $archivePath = Join-Path $WorkDir $archiveName
    $extractDir = Join-Path $WorkDir ("librime-$Arch")

    Write-Host "[librime] Downloading $archiveName ..." -ForegroundColor Cyan
    Invoke-Checked -FilePath "curl.exe" -ArgumentList @("-fL", "--retry", "3", "-o", $archivePath, $url)

    New-Item -ItemType Directory -Force -Path $extractDir, $TargetDir | Out-Null
    Invoke-Checked -FilePath "tar.exe" -ArgumentList @("-xf", $archivePath, "-C", $extractDir)

    Copy-Item (Join-Path $extractDir "dist\lib\rime.dll") $TargetDir -Force
    Copy-Item (Join-Path $extractDir "dist\bin\*.exe") $TargetDir -Force

    $headerSrc = Join-Path $extractDir "dist\include\rime_api.h"
    if (Test-Path $headerSrc) {
        Copy-Item $headerSrc $BinDir -Force
    }
}

try {
    New-Item -ItemType Directory -Force -Path $TempDir, $BinDir, $DataDir, $LogsDir | Out-Null

    if (-not $SkipBinaries) {
        $x86Dir = Join-Path $BinDir "x86"
        Install-LibrimeArch -Arch "x86" -Version $LibrimeVersion -WorkDir $TempDir -TargetDir $x86Dir
        # Keep a top-level copy of x86 rime.dll for fallback compatibility
        Copy-Item (Join-Path $x86Dir "rime.dll") (Join-Path $BinDir "rime.dll") -Force

        if ($IncludeX64) {
            $x64Dir = Join-Path $BinDir "x64"
            Install-LibrimeArch -Arch "x64" -Version $LibrimeVersion -WorkDir $TempDir -TargetDir $x64Dir
        }
    }

    if (-not $SkipDicts) {
        $iceDir = Join-Path $TempDir "rime-ice"
        Write-Host "[rime-ice] Cloning $RimeIceRepo (shallow) ..." -ForegroundColor Cyan
        Invoke-Checked -FilePath "git" -ArgumentList @("clone", "--depth", "1", $RimeIceRepo, $iceDir)

        New-Item -ItemType Directory -Force -Path `
            (Join-Path $DataDir "cn_dicts"), `
            (Join-Path $DataDir "en_dicts"), `
            (Join-Path $DataDir "opencc"), `
            (Join-Path $DataDir "lua") | Out-Null

        Write-Host "[rime-ice] Copying dictionaries, schemas & Lua scripts into rime-runtime\data ..." -ForegroundColor Cyan
        $cnFiles = @("8105.dict.yaml", "base.dict.yaml", "ext.dict.yaml", "tencent.dict.yaml", "others.dict.yaml")
        foreach ($f in $cnFiles) {
            Copy-Item (Join-Path $iceDir "cn_dicts\$f") (Join-Path $DataDir "cn_dicts\") -Force
        }

        $enFiles = @("en.dict.yaml", "en_ext.dict.yaml", "cn_en.txt")
        foreach ($f in $enFiles) {
            Copy-Item (Join-Path $iceDir "en_dicts\$f") (Join-Path $DataDir "en_dicts\") -Force
        }

        $openccFiles = @("emoji.json", "emoji.txt", "others.txt")
        foreach ($f in $openccFiles) {
            Copy-Item (Join-Path $iceDir "opencc\$f") (Join-Path $DataDir "opencc\") -Force
        }

        Write-Host "[opencc] Downloading Simplified-to-Traditional dictionaries (s2t) ..." -ForegroundColor Cyan
        $openccDir = Join-Path $DataDir "opencc"
        $openccBaseUrl = "https://raw.githubusercontent.com/BYVoid/OpenCC/master/data/dictionary"
        foreach ($dictFile in @("STPhrases.txt", "STCharacters.txt")) {
            Invoke-Checked -FilePath "curl.exe" -ArgumentList @(
                "-fL", "--retry", "3",
                "-o", (Join-Path $openccDir $dictFile),
                "$openccBaseUrl/$dictFile"
            )
        }
        $s2tJson = @'
{
  "name": "Simplified Chinese to Traditional Chinese",
  "segmentation": {
    "type": "mmseg",
    "dict": {
      "type": "text",
      "file": "STPhrases.txt"
    }
  },
  "conversion_chain": [
    {
      "dict": {
        "type": "group",
        "dicts": [
          {
            "type": "text",
            "file": "STPhrases.txt"
          },
          {
            "type": "text",
            "file": "STCharacters.txt"
          }
        ]
      }
    }
  ]
}
'@
        [System.IO.File]::WriteAllText((Join-Path $openccDir "s2t.json"), $s2tJson, (New-Object System.Text.UTF8Encoding($false)))

        $rootFiles = @(
            "default.yaml",
            "rime_ice.schema.yaml",
            "rime_ice.dict.yaml",
            "melt_eng.dict.yaml",
            "melt_eng.schema.yaml",
            "radical_pinyin.dict.yaml",
            "radical_pinyin.schema.yaml",
            "custom_phrase.txt",
            "symbols_v.yaml"
        )
        foreach ($f in $rootFiles) {
            Copy-Item (Join-Path $iceDir $f) $DataDir -Force
        }
        if (Test-Path (Join-Path $iceDir "rime.lua")) {
            Copy-Item (Join-Path $iceDir "rime.lua") $DataDir -Force
        }

        Copy-Item (Join-Path $iceDir "lua\*") (Join-Path $DataDir "lua\") -Recurse -Force
    }

    if (-not $SkipDeploy) {
        $deployer = Join-Path $BinDir "x86\rime_deployer.exe"
        if (-not (Test-Path $deployer)) {
            $deployer = Join-Path $BinDir "x64\rime_deployer.exe"
        }
        if (-not (Test-Path $deployer)) {
            throw "rime_deployer.exe not found under $BinDir. Run without -SkipBinaries first."
        }

        Write-Host "[deploy] Building Rime dictionaries into rime-runtime\data\build ..." -ForegroundColor Cyan
        Invoke-Checked -FilePath $deployer -ArgumentList @("--build", $DataDir, $DataDir)
    }

    Write-Host "`n[done] rime-runtime is ready at: $RuntimeDir" -ForegroundColor Green
}
finally {
    if (Test-Path $TempDir) {
        Remove-Item -Path $TempDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}
